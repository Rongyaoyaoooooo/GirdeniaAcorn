// What Liftoff changes in Nintendo's Hagi library (runtime/hle/hagi.c): the size Pikmin 1 and 2 draw at
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
enum { HAGI_RES = 5 };
extern const int g_hagi_lines[HAGI_RES];        // Video > Internal resolution (settings.h res_lines)
extern const char *const g_hagi_names[HAGI_RES];
int hagi_factor(void);          // times the GameCube's 640 pixels across
uint32_t rt_hagi_width(void);   // the picture's size, 16:9
uint32_t rt_hagi_height(void);
uint32_t rt_hagi_most_width(void);   // the largest it can become while the game runs
uint32_t rt_hagi_most_height(void);
bool hagi_drawing(void);        // a game is running and has asked
void hagi_frame(void);          // each presented frame (runtime/hle/gvk.c)
#ifdef __cplusplus
}
#endif
