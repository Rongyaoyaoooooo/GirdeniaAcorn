"""Hand-written replacements for single guest instructions, by game (gen.py applies them while lifting).

Every game's main is generated at the same address (0x7000000000: they never run at the same time), so the tables
here are per module build id, and setup() picks the one of the module being generated. Each entry maps an address to a
function (gen, address) -> C statement that runs in place of that instruction. Any change here changes GAMELIB_ID
(Makefile): every player's game code is rebuilt after updating.
"""
from lifter import emit_asm_batch as _emit_asm_batch

PATCHES = {}   # (the module's: filled by setup)
VARIANTS = {}  # address -> (mod, instruction): a built-in mod's instruction while its setting is on (runtime rt_mod)
LIGHT_BUILD = set()  # functions the optimizer takes minutes over: compiled without its IR passes
LIGHT_MARK = '// gamebuild: light (tools/patches.py LIGHT_BUILD)\n'


def own(gen, a):
    """The instruction's own code, as gen.py would emit it (for a patch that adds something around it)."""
    li = gen.lift(a)
    return _emit_asm_batch([li.asm]) if li.kind == 'asm' else li.code


# Pikmin 1 v1.1.0 (main)
PIKMIN1_110 = '3a8e744d8f65cdea'
# Pikmin 2 v1.1.0 (main)
PIKMIN2_110 = '9a257fab83444214'


def before(call):
    """Runs `call` (a runtime function taking the Cpu) before the instruction."""
    return lambda gen, a: f'{{ extern void {call}(Cpu *); {call}(c); }} ' + own(gen, a)


def word(gen, a, want):
    """Checks the instruction there is the one a patch was written for."""
    assert gen.word(a) == want, f'{a:#x}: {gen.word(a):#x}, not {want:#x}'


def hagi_patches(resize, init_w, init_h, factor, efb_h, efb_clear, efb_frame, cap_init, cap_set, ctor, clamp):
    """Hagi's output size and render factor, from runtime/hle/hagi.c instead of 1920 x 1080 and hagi.config's.

    resize: each place it compares the size it has (x19 / x20 + 0x568, 0x56c) with a docked Switch's and keeps what it
    should be at + 0x570 (the dock handler, each frame): `mov x8, #1920`, `movk x8, #1080, lsl #32`, `str x8, [..]`,
    `ldr w8, [.., #0x568]`, `cmp w8, #1920`, `b.ne`, `ldr w8, [.., #0x56c]`, `cmp w8, #1080`. x9 is free there.
    init_w, init_h: `mov w4, #1920` and `mov w5, #1080` for the first swapchain. factor: `ldr w0, [x0, #8]`, the
    config's Upscale as it's read. efb_h: `mov w3, #1584` and, 8 on, `mov w2, #1920`, the frame buffer as it's made (once).
    efb_clear: the same size as floats (w8 each: a viewport) and as integers (w4, w5: a scissor) where all of it is
    cleared. efb_frame: `mov w2, #1584` and `mov w1, #1920`, its framebuffer's size.
    cap_init, cap_set: `cmp w8, #3` and `cmp w1, #3`, the factor held to at most 3 at the start and as it's set: 16.
    ctor: `mov x9, #1920` and `movk x9, #1080, lsl #32`, the window's size before any. clamp: `cmp w8, #1920` and, 0x1c
    on, `cmp w9, #1080`, a new size held to that: 32768."""
    ext = ('extern uint32_t rt_hagi_width(void), rt_hagi_height(void), rt_hagi_upscale(uint32_t), rt_hagi_efb_width(void), '
           'rt_hagi_efb_height(void), rt_float_bits(uint32_t);')
    p = {}

    def at(a, want, f):
        def patch(gen, b):
            word(gen, b, want)
            return f(gen, b)
        p[a] = patch
    cmp89 = lambda gen, a: gen.lifter.lift(0x6b09011f, a).code  # cmp w8, w9
    for a in resize:
        at(a, 0xd280f008, lambda gen, b: '{ %s c->x[8] = (uint64_t)rt_hagi_height() << 32 | rt_hagi_width(); }' % ext)
        at(a + 4, 0xf2c08708, lambda gen, b: ';')
        p[a + 12] = lambda gen, b: own(gen, b) + ' { %s c->x[9] = rt_hagi_width(); }' % ext
        at(a + 16, 0x711e011f, cmp89)
        p[a + 24] = lambda gen, b: own(gen, b) + ' { %s c->x[9] = rt_hagi_height(); }' % ext
        at(a + 28, 0x7110e11f, cmp89)
    at(init_w, 0x5280f004, lambda gen, b: '{ %s c->x[4] = rt_hagi_width(); }' % ext)
    at(init_h, 0x52808705, lambda gen, b: '{ %s c->x[5] = rt_hagi_height(); }' % ext)
    for a, want, r, f in ((efb_h, 0x5280c603, 3, 'rt_hagi_efb_height()'), (efb_h + 8, 0x5280f002, 2, 'rt_hagi_efb_width()'),
                          (efb_clear, 0x52a89e08, 8, 'rt_float_bits(rt_hagi_efb_width())'),
                          (efb_clear + 8, 0x52a898c8, 8, 'rt_float_bits(rt_hagi_efb_height())'),
                          (efb_clear + 0x2c, 0x5280f004, 4, 'rt_hagi_efb_width()'),
                          (efb_clear + 0x30, 0x5280c605, 5, 'rt_hagi_efb_height()'),
                          (efb_frame, 0x5280c602, 2, 'rt_hagi_efb_height()'), (efb_frame + 4, 0x5280f001, 1, 'rt_hagi_efb_width()')):
        at(a, want, lambda gen, b, r=r, f=f: '{ %s c->x[%d] = %s; }' % (ext, r, f))
    at(ctor, 0xd280f009, lambda gen, b: '{ %s c->x[9] = (uint64_t)rt_hagi_height() << 32 | rt_hagi_width(); }' % ext)
    at(ctor + 4, 0xf2c08709, lambda gen, b: ';')
    at(clamp, 0x711e011f, lambda gen, b: gen.lifter.lift(0x7140211f, b).code)
    at(clamp + 0x1c, 0x7110e13f, lambda gen, b: gen.lifter.lift(0x7140213f, b).code)
    at(cap_init, 0x71000d1f, lambda gen, b: gen.lifter.lift(0x7100411f, b).code)
    at(cap_set, 0x71000c3f, lambda gen, b: gen.lifter.lift(0x7100403f, b).code)
    at(factor, 0xb9400800, lambda gen, b: own(gen, b) + ' { %s c->x[0] = rt_hagi_upscale((uint32_t)c->x[0]); }' % ext)
    return p


def wide(gen, b):
    """The sides of what the camera sees, as the games work out what's in view: s0, set by the instruction at b, is how
    far out they are for the picture's height. Further in a wider window (runtime/hle/gvk_wide.c)."""
    return own(gen, b) + ' { extern void rt_wide_aspect(Cpu *); rt_wide_aspect(c); }'


def no_damage(gen, b):
    """Pikmin 1 takes a hit off a captain's health (s0 = s1, the health, - s0): not with the cheat on."""
    word(gen, b, 0x1e203820)
    return '{ extern int rt_cheat_hit(Cpu *, int); if (rt_cheat_hit(c, 0)) c->v[0] = (uint32_t)c->v[1]; else { ' + own(gen, b) + ' } }'


def packs(data, hashed, new, bound):
    """Texture packs (runtime/hle/gvk_pack.c): Hagi working out a texture's hash from its contents, and giving one of a
    draw's slots its texture."""
    return {data: before('rt_pack_data'), hashed: before('rt_pack_hashed'), new: before('rt_pack_new'), bound: before('rt_pack_bound')}


# Hagi's assertion reporter (file or expression, ..., a printf format and its arguments), at its first instruction: what
# it's given goes in the log (runtime/hle/game.c rt_hagi_assert). The same code in both games.
GAMES = {
    PIKMIN1_110: dict(patches={0x70001ba120: before('rt_hagi_assert'),
                               0x70000293b0: wide,  # CullFrustum::update: the aspect ratio for the side planes
                               # (the HUD's side pieces: runtime/hle/wide_hud.c)
                               0x7000108e0c: before('rt_hud_load1'),  # P2DScreen::set
                               0x700010918c: before('rt_hud_draw1'),  # P2DScreen::draw
                               # P2DPane::draw: not what's parked beside the 16:9 picture, which a wider one would show
                               # (cheats: runtime/hle/game.c)
                               **{a: no_damage for a in (0x700008514c, 0x70000852c0, 0x70000853fc, 0x7000085568, 0x7000085808,
                                                         0x7000085970, 0x7000085a44, 0x7000085b3c)},
                               0x7000085698: lambda gen, a: '{ extern int rt_cheat_hit(Cpu *, int); if (!rt_cheat_hit(c, 1)) { ' + own(gen, a) + ' } }',
                               0x7000001abc: before('rt_cheat_clock1'),  # WorldClock::update(how fast)
                               0x7000106aa8: lambda gen, a: '{ extern int rt_pane_off(Cpu *); if (rt_pane_off(c)) return; } ' + own(gen, a),
                               **packs(0x700016d264, 0x700016a284, 0x700016a29c, 0x700016a0e8),
                               **hagi_patches((0x70001cdf50, 0x70001dfa68), 0x70001ce488, 0x70001ce480, 0x70001b7c34,
                                              0x70001bfb34, 0x70001c6bfc, 0x70002e58b0,
                                              0x70002e5308, 0x70002e6208, 0x70002d8534, 0x7000156b50)}, variants={}, light=set()),
    PIKMIN2_110: dict(patches={0x70002a6ae0: before('rt_hagi_assert'),
                               0x7000133794: wide,  # CullFrustum::updatePlanes: aspect ratio x tan(half the angle)
                               0x700013e6a8: before('rt_hud_load2'),  # BloGroup::addBlo
                               0x700043dea8: before('rt_hud_draw2'),  # J2DScreen::draw
                               # (cheats: runtime/hle/game.c) Navi::addDamage and the one of a blow that knocks a captain down
                               0x70000d0be0: before('rt_cheat_damage2'), 0x70000d0a28: before('rt_cheat_damage2'),
                               # TimeMgr::update
                               0x70001c900c: lambda gen, a: '{ extern int rt_cheat_clock2(Cpu *); if (rt_cheat_clock2(c)) return; } ' + own(gen, a),
                               **packs(0x7000252b84, 0x700024fb7c, 0x700024fb94, 0x700024f9e0),
                               **hagi_patches((0x70002b2ed0, 0x70002c4f48), 0x70002b3408, 0x70002b3400, 0x70002c503c,
                                              0x700029f554, 0x70002ab7ec, 0x70004b0dd0,
                                              0x70004b0828, 0x70004b1728, 0x70004a3284, 0x700023c440)}, variants={}, light=set()),
}


def setup(gen):
    """Called by gen.py with each module before it's lifted."""
    g = GAMES.get(gen.nso.build_id[:16])
    if not g:
        return  # (an SDK module)
    PATCHES.update(g['patches'])
    VARIANTS.update(g['variants'])
    LIGHT_BUILD.update(g['light'])
