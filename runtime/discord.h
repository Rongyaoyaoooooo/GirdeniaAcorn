// Discord status ("Rich Presence"): runtime/discord.c
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void discord_start(void);  // once the settings are loaded (the window's first start): the thread that keeps it
// What the status says now, for the menu: "Shown on Discord", "Discord isn't running on this PC"...
const char *discord_status_text(void);
bool discord_available(void);  // (this build has an application on Discord)

#ifdef __cplusplus
}
#endif
