# Apply only to the unpacked SDL3 dependency used by this Android build.
from pathlib import Path
import sys

root = Path(sys.argv[1]) / "src/audio/aaudio"
header = root / "SDL_aaudiofuncs.h"
source = root / "SDL_aaudio.c"
h = header.read_text()
for name, kind in [('setBufferSizeInFrames', 'aaudio_result_t'), ('getFramesPerBurst', 'int32_t')]:
    marker = f'({kind}, AAudioStream_{name},'
    h = h.replace('SDL_PROC_UNUSED' + marker, 'SDL_PROC' + marker)
    if 'SDL_PROC' + marker not in h:
        raise ValueError(name)
s = source.read_text()
marker = '    device->spec.freq = ctx.AAudioStream_getSampleRate(hidden->stream);'
patch = '''
    // RG DDS: Bluetooth can allocate over 12000 frames even with a 240
    // frame callback. Limit active occupancy, leaving the capacity intact.
    if (!device->recording && device->sample_frames == 240) {
        int burst = ctx.AAudioStream_getFramesPerBurst(hidden->stream);
        int capacity = ctx.AAudioStream_getBufferCapacityInFrames(hidden->stream);
        if (burst > 0 && capacity > 4096) {
            int target = SDL_max(3 * burst, 3 * device->sample_frames);
            if (target < capacity) {
                int actual = ctx.AAudioStream_setBufferSizeInFrames(hidden->stream, target);
                SDL_Log("RG DDS AAudio burst=%d capacity=%d active=%d", burst, capacity, actual);
            }
        }
    }
'''
if patch not in s:
    if s.count(marker) != 1:
        raise ValueError("Unexpected SDL AAudio layout")
    s = s.replace(marker, patch + marker)
# AAudio may request several small callbacks back-to-back within one
# Bluetooth mixer burst. Keep that burst plus two callbacks in SDL's FIFO.
fifo = '''hidden->num_buffers = 3;
    if (!device->recording && device->sample_frames == 240) {
        int burst = ctx.AAudioStream_getFramesPerBurst(hidden->stream);
        int blocks = SDL_clamp((burst + 239) / 240, 1, 6);
        if (blocks > 1) hidden->num_buffers = blocks + 3;
        SDL_SetHint("RG_DDS_LARGE_BURST", blocks > 1 ? "1" : "0");
        SDL_Log("RG DDS AAudio FIFO %d blocks, burst %d", hidden->num_buffers, burst);
    }'''
if fifo not in s:
    if s.count('hidden->num_buffers = 3;') != 1:
        raise ValueError("Unexpected SDL output FIFO")
    s = s.replace('hidden->num_buffers = 3;', fifo)
if source.read_text() != s:
    source.write_text(s)
if header.read_text() != h:
    header.write_text(h)
