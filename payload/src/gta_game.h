// GTA VI game integration for the fused build (the station in the radio wheel, the
// silent-station cave, the radio-off cave, the name capture). See gta_game.c.
#pragma once
#include <stdint.h>

// Attach to a running GTA VI; 0 on success. Safe to call repeatedly.
int gta_attach(void);
// The game pid, or -1.
int gta_detach(void);

// Put our station in the radio wheel (or attach to VI-Patch's). 0 on success.
int gta_add_station(void);
// Install the code caves. 1 installed/reused, -1 failed.
int gta_install(void);
void gta_uninstall(void);

// 1 = our station is the one playing, 0 = not, -1 = no game.
int gta_is_custom(void);
// Write the current song title into the station name in the wheel.
void gta_set_name(const char *title);
// 1 in a vehicle, 0 not, -1 unknown.
int gta_in_vehicle(void);
// 1 = the game is paused (pause menu or map open), 0 = playing, -1 = can't tell.
int gta_game_paused(void);
// Wheel thumbnail. gta_set_icon: 1 = written, -2 = not available in this build,
// -1 = error, 0 = cleared. gta_icon_state: 1 = in use, -2 = unavailable.
int gta_set_icon(const unsigned char *rgba128);
int gta_icon_state(void);
// Copy a cover into an icon plane the caller already validated (128x128 RGBA).
int gta_write_icon(uint64_t plane, const unsigned char *rgba128);
// R1 + D-pad: 1 next, -1 previous, 0 nothing.
int gta_poll_pad(void);
void gta_tune_custom(void);
// 1 when the game rebuilt the radio list and our station is gone.
int gta_check_readd(void);
// Bitmask: 1 VI-Patch, 2 station hijacked in place, 4 station was VI-Patch's.
int gta_coexist_info(void);
