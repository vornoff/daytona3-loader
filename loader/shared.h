/* Shared state between the game (loader DLL) and the input program (input/d3input.c).
 * Both map the file "d3-input.bin" in the game's working folder. All fields are 32 bit and written by one side only,
 * so no locking is needed; a torn combination of fields lasts one poll (2 ms) at most. */
#ifndef D3_SHARED_H
#define D3_SHARED_H
#include <stdint.h>
#define D3_SHM_FILE "d3-input.bin"
#define D3_SHM_MAGIC 0x33444C44u          /* "DLD3" */
#define D3_SHM_VERSION 3u

enum { B_START, B_VIEW1, B_VIEW2, B_VIEW3, B_VIEW4, B_GEAR1, B_GEAR2, B_GEAR3, B_GEAR4, B_UP, B_DOWN, B_QUIT, B_MENU, B_SAVE, B_LOAD, B_COUNT };

/* functions and their default sources, see input/d3input.c; the same list is in launcher/core.py */
#define D3_BINDINGS \
    { "steer_left", "pad:leftx-,key:0x25,joy:*:a0-" }, { "steer_right", "pad:leftx+,key:0x27,joy:*:a0+" }, { "gas", "pad:righttrigger,pad:a,key:0x26,joy:*:a2~-" }, { "brake", "pad:lefttrigger,pad:x,key:0x28,joy:*:a3~-" }, \
    { "start", "pad:start,key:0x0D" }, { "view1", "pad:dpup,key:0x31" }, { "view2", "pad:dpdown,key:0x32" }, { "view3", "pad:dpleft,key:0x33" }, { "view4", "pad:dpright,key:0x34" }, { "gear1", "" }, { "gear2", "" }, { "gear3", "" }, { "gear4", "" }, \
    { "gear_up", "pad:rightshoulder,key:0x41" }, { "gear_down", "pad:leftshoulder,key:0x5A" }, { "quit", "" }, { "menu", "pad:back,key:0x1B" }, { "quick_save", "key:0x74" }, { "quick_load", "key:0x77" }

typedef struct {
    volatile uint32_t magic, version;
    /* input program -> game */
    volatile uint32_t in_alive;           /* counts up on every poll */
    volatile int32_t  steer;              /* -32767 (left) .. 32767 (right) */
    volatile int32_t  gas, brake;         /* 0 .. 65535 */
    volatile uint32_t buttons;            /* bit field B_* */
    volatile uint32_t nav;                /* fixed controls of the menus, see menu_buttons() in d3input.c */
    volatile uint32_t in_reserved[8];
    /* game -> input program */
    volatile uint32_t game_alive;         /* counts up on every logic step */
    volatile uint32_t motor;              /* last wheel motor command: bits 0-3 strength, bit 4 direction */
    volatile uint32_t motor_count;        /* number of motor commands */
    volatile uint32_t effect;             /* effect code of the game (0x1X..0x6X) belonging to the command */
    volatile uint32_t focus;              /* 1 = game window has the keyboard focus */
    volatile uint32_t keys[8];            /* pressed Windows virtual keys (256 bits) */
    volatile uint32_t quit;               /* 1 = the game has ended */
    volatile uint32_t out_reserved[34];
    /* pause menu -> input program; offset 256 */
    volatile uint32_t options;            /* counts up when d3options.ini has changed */
    volatile uint32_t learn;              /* a new number: report the next control that is moved; 0: stop */
    volatile uint32_t test_rumble;        /* counts up: short vibration test */
    volatile uint32_t restart;            /* offset 268, read by the launcher: 1 = start the game again */
    /* input program -> pause menu */
    volatile uint32_t learn_id;           /* number of the request that "learned" answers */
    volatile char learned[64];            /* source, e.g. "pad:a" */
    volatile uint32_t more[43];           /* 512 bytes in all */
} d3_shared;
#endif
