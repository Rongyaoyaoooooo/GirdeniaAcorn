// NSO loading, relocation, and symbol resolution.
#include <stdlib.h>
#include <string.h>

#include "rt.h"

Module g_modules[4];
int g_nmodules;

enum { DT_NULL = 0, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7, DT_RELASZ = 8,
       DT_JMPREL = 23, DT_INIT_ARRAY = 25, DT_FINI_ARRAY = 26, DT_INIT_ARRAYSZ = 27, DT_FINI_ARRAYSZ = 28 };
enum { R_ABS64 = 257, R_GLOB_DAT = 1025, R_JUMP_SLOT = 1026, R_RELATIVE = 1027 };

typedef struct { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; } Elf64Sym;
typedef struct { uint64_t off, info; int64_t addend; } Elf64Rela;
// a 32-bit game's (Pikmin 3): ELF32 tables, relocations without addends (the addend is the word relocated)
typedef struct { uint32_t name, value, size; uint8_t info, other; uint16_t shndx; } Elf32Sym;
enum { R_ARM_ABS32 = 2, R_ARM_GLOB_DAT = 21, R_ARM_JUMP_SLOT = 22, R_ARM_RELATIVE = 23 };
enum { DT_REL = 17, DT_RELSZ = 18 };

static size_t lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    const uint8_t *s = src, *se = src + srclen;
    uint8_t *d = dst, *de = dst + dstlen;
    while (s < se) {
        uint8_t tok = *s++;
        size_t lit = tok >> 4;
        if (lit == 15) { uint8_t b; do { b = *s++; lit += b; } while (b == 255); }
        if (d + lit > de || s + lit > se) break;
        memcpy(d, s, lit);
        d += lit; s += lit;
        if (s >= se) break;
        size_t off = s[0] | (s[1] << 8);
        s += 2;
        size_t ml = tok & 15;
        if (ml == 15) { uint8_t b; do { b = *s++; ml += b; } while (b == 255); }
        ml += 4;
        uint8_t *m = d - off;
        if (m < dst || d + ml > de) break;
        while (ml--) *d++ = *m++;
    }
    return d - dst;
}

// An NSO file's program image: its three segments unpacked to their places in memory, nothing relocated, no bss (the
// shipped shader list reads the shader binaries New Super Mario Bros. U Deluxe keeps in its main program from it:
// runtime/nvn/vulkan/exec.c, kind 4 - tools/shader_list.py lays it out the same way). NULL if it isn't one.
uint8_t *rt_nso_image(const uint8_t *raw, size_t n, size_t *out_n) {
    *out_n = 0;
    if (n < 0x100 || memcmp(raw, "NSO0", 4)) return NULL;
    uint32_t flags, seg[3][3], csize[3];
    memcpy(&flags, raw + 0xC, 4);
    for (int i = 0; i < 3; i++) memcpy(seg[i], raw + 0x10 + i * 0x10, 12), memcpy(&csize[i], raw + 0x60 + i * 4, 4);
    uint64_t size = (uint64_t)seg[2][1] + seg[2][2];
    if (size > (256u << 20)) return NULL;
    uint8_t *img = calloc(1, size ? (size_t)size : 1);
    for (int i = 0; img && i < 3; i++) {
        uint32_t take = flags & (1u << i) ? csize[i] : seg[i][2];
        if ((uint64_t)seg[i][0] + take > n || (uint64_t)seg[i][1] + seg[i][2] > size) { free(img); return NULL; }
        if (!(flags & (1u << i))) memcpy(img + seg[i][1], raw + seg[i][0], seg[i][2]);
        else if (lz4_decompress(raw + seg[i][0], take, img + seg[i][1], seg[i][2]) != seg[i][2]) { free(img); return NULL; }
    }
    if (img) *out_n = (size_t)size;
    return img;
}

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(*len);
    fread(p, 1, *len, f);
    fclose(f);
    return p;
}

static void load_nso(Module *m, const char *path, uint64_t base) {
    size_t len;
    uint8_t *raw = read_file(path, &len);
    if (!raw || memcmp(raw, "NSO0", 4)) FATAL("cannot load %s\n", path);
    uint32_t flags = *(uint32_t *)(raw + 0xC);
    uint32_t seg[3][3];  // file_off, mem_off, size
    for (int i = 0; i < 3; i++) memcpy(seg[i], raw + 0x10 + i * 0x10, 12);
    uint32_t bss = *(uint32_t *)(raw + 0x3C);
    uint64_t size = (seg[2][1] + seg[2][2] + bss + 0x3FFF) & ~0x3FFFull;
    plat_commit(base, size);  // inside the guest window: zero-filled, read/write
    for (int i = 0; i < 3; i++) {
        uint32_t csize = *(uint32_t *)(raw + 0x60 + i * 4);
        uint8_t *dst = (uint8_t *)base + seg[i][1];
        if (flags & (1 << i)) {
            size_t got = lz4_decompress(raw + seg[i][0], csize, dst, seg[i][2]);
            if (got != seg[i][2]) FATAL("lz4 %s seg %d: %zu != %u\n", path, i, got, seg[i][2]);
        } else {
            memcpy(dst, raw + seg[i][0], seg[i][2]);
        }
    }
    free(raw);
    m->base = base;
    m->size = size;
    m->text_off = seg[0][1]; m->text_size = seg[0][2];
    m->ro_off = seg[1][1];   m->ro_size = seg[1][2];
    m->data_off = seg[2][1]; m->data_size = seg[2][2] + bss;

    uint32_t mod0 = *(uint32_t *)(base + 4);
    uint64_t mod = base + mod0;
    m->dynamic = mod + *(int32_t *)(mod + 4);
    for (uint64_t i = 0;; i++) {  // (a 32-bit module's entries are two words)
        uint64_t tag = g_guest.a32 ? ((uint32_t *)m->dynamic)[2 * i] : ((uint64_t *)m->dynamic)[2 * i];
        uint64_t v = g_guest.a32 ? ((uint32_t *)m->dynamic)[2 * i + 1] : ((uint64_t *)m->dynamic)[2 * i + 1];
        if (tag == DT_NULL) break;
        switch (tag) {
        case DT_SYMTAB: m->symtab = base + v; break;
        case DT_STRTAB: m->strtab = base + v; break;
        case DT_HASH: m->nsyms = *(uint32_t *)(base + v + 4); break;
        case 12: m->init = base + v; break;  // DT_INIT
        case 13: m->fini = base + v; break;  // DT_FINI
        case DT_INIT_ARRAY: m->init_array = base + v; break;
        case DT_INIT_ARRAYSZ: m->init_array_sz = v; break;
        case DT_FINI_ARRAY: m->fini_array = base + v; break;
        case DT_FINI_ARRAYSZ: m->fini_array_sz = v; break;
        }
    }
    LOG("loaded %-5s at %llx size %llx syms %llu\n", m->name, base, size, m->nsyms);
}

// One symbol as the 64-bit form, from either table
static Elf64Sym sym(Module *m, uint64_t i) {
    if (!g_guest.a32) return ((Elf64Sym *)m->symtab)[i];
    const Elf32Sym *s = (const Elf32Sym *)m->symtab + i;
    return (Elf64Sym){s->name, s->info, s->other, s->shndx, s->value, s->size};
}
static const char *symname(Module *m, const Elf64Sym *s) { return (const char *)(m->strtab + s->name); }

uint64_t loader_find_symbol(const char *name) {
    for (int mi = 0; mi < g_nmodules; mi++) {
        Module *m = &g_modules[mi];
        for (uint64_t i = 1; i < m->nsyms; i++) {
            Elf64Sym s = sym(m, i);
            if (s.shndx && !strcmp(symname(m, &s), name)) return m->base + s.value;
        }
    }
    return 0;
}

const char *loader_symbol_at(uint64_t addr, uint64_t *offset) {
    const char *best = NULL;
    uint64_t best_addr = 0;
    for (int mi = 0; mi < g_nmodules; mi++) {
        Module *m = &g_modules[mi];
        if (addr < m->base || addr >= m->base + m->size) continue;
        for (uint64_t i = 1; i < m->nsyms; i++) {
            Elf64Sym s = sym(m, i);
            uint64_t a = m->base + s.value;
            if (s.shndx && (s.info & 0xF) == 2 && a <= addr && a > best_addr) {
                best = symname(m, &s);
                best_addr = a;
            }
        }
    }
    if (offset) *offset = addr - best_addr;
    return best;
}

static uint64_t resolve(Module *m, uint32_t symidx) {
    Elf64Sym s = sym(m, symidx);
    const char *name = symname(m, &s);
    if (s.shndx) return m->base + s.value;
    HostFn impl = hle_lookup_impl(name);
    if (impl && g_guest.a32 && !hle_sig32(name)) impl = NULL;  // (a 32-bit game: only functions whose arguments it knows)
    if (impl) return hle_register(name, impl);  // host implementation wins over the guest SDK's
    uint64_t a = loader_find_symbol(name);
    if (a) return a;
    if ((s.info >> 4) == 2) return 0;  // weak undefined
    return hle_register(name, NULL);
}

// A 32-bit module's relocations (REL: the addend is the word there)
static void relocate32(Module *m) {
    uint64_t rel = 0, relsz = 0, jmprel = 0, pltsz = 0;
    for (uint32_t *d = (uint32_t *)m->dynamic; d[0] != DT_NULL; d += 2) {
        if (d[0] == DT_REL) rel = m->base + d[1];
        if (d[0] == DT_RELSZ) relsz = d[1];
        if (d[0] == DT_JMPREL) jmprel = m->base + d[1];
        if (d[0] == DT_PLTRELSZ) pltsz = d[1];
    }
    int unresolved = 0;
    for (int pass = 0; pass < 2; pass++) {
        const uint32_t *r = (const uint32_t *)(uintptr_t)(pass ? jmprel : rel);
        uint64_t n = (pass ? pltsz : relsz) / 8;
        for (uint64_t i = 0; i < n; i++) {
            uint32_t *where = (uint32_t *)(uintptr_t)(m->base + r[2 * i]);
            uint32_t type = r[2 * i + 1] & 0xFF, si = r[2 * i + 1] >> 8;
            switch (type) {
            case R_ARM_RELATIVE: *where += (uint32_t)m->base; break;
            case R_ARM_ABS32: case R_ARM_GLOB_DAT: case R_ARM_JUMP_SLOT: {
                uint64_t s = resolve(m, si);
                *where = (uint32_t)s + (type == R_ARM_ABS32 ? *where : 0);  // (the window's start has 32 zero bits)
                if (s >= HLE_BASE && s < HLE_BASE + HLE_SIZE) unresolved++;
                break;
            }
            default: FATAL("%s: reloc type %u\n", m->name, type);
            }
        }
    }
    LOG("relocated %-5s (%d imports bound to host stubs)\n", m->name, unresolved);
}

static void relocate(Module *m) {
    if (g_guest.a32) { relocate32(m); return; }
    uint64_t rela = 0, relasz = 0, jmprel = 0, pltsz = 0;
    for (uint64_t *d = (uint64_t *)m->dynamic; d[0] != DT_NULL; d += 2) {
        if (d[0] == DT_RELA) rela = m->base + d[1];
        if (d[0] == DT_RELASZ) relasz = d[1];
        if (d[0] == DT_JMPREL) jmprel = m->base + d[1];
        if (d[0] == DT_PLTRELSZ) pltsz = d[1];
    }
    int unresolved = 0;
    for (int pass = 0; pass < 2; pass++) {
        Elf64Rela *r = (Elf64Rela *)(pass ? jmprel : rela);
        uint64_t n = (pass ? pltsz : relasz) / sizeof(Elf64Rela);
        for (uint64_t i = 0; i < n; i++) {
            uint64_t *where = (uint64_t *)(m->base + r[i].off);
            uint32_t type = (uint32_t)r[i].info, si = r[i].info >> 32;
            switch (type) {
            case R_RELATIVE: *where = m->base + r[i].addend; break;
            case R_ABS64:
            case R_GLOB_DAT:
            case R_JUMP_SLOT: {
                uint64_t s = resolve(m, si);
                *where = s ? s + r[i].addend : 0;
                if (s >= HLE_BASE && s < HLE_BASE + HLE_SIZE) unresolved++;
                break;
            }
            default: FATAL("%s: reloc type %u\n", m->name, type);
            }
        }
    }
    LOG("relocated %-5s (%d imports bound to host stubs)\n", m->name, unresolved);
}

void loader_load(const char *exefs) {
    char path[1024];
    static const char *const names[] = GAME_MODULE_NAMES;
    for (unsigned i = 0; i < GAME_NMODULES; i++) {
        Module *m = &g_modules[g_nmodules++];
        m->name = names[i];
        snprintf(path, sizeof path, "%s/%s", exefs, m->name);
        load_nso(m, path, game_module_base((int)i));
    }
    for (int i = 0; i < g_nmodules; i++) relocate(&g_modules[i]);
}
