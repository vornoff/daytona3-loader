/* Shared state between the game (loader DLL) and the input program (input/d3input.c).
 * Both map the file "d3-input.bin" in the game's working folder. All fields are 32 bit and written by one side only,
 * so no locking is needed; a torn combination of fields lasts one poll (2 ms) at most. */
#ifndef D3_SHARED_H
#define D3_SHARED_H
#include <stdint.h>
#define D3_SHM_FILE "d3-input.bin"
#define D3_SHM_MAGIC 0x33444C44u          /* "DLD3" */
#define D3_SHM_VERSION 2u

enum { B_START, B_VIEW1, B_VIEW2, B_VIEW3, B_VIEW4, B_GEAR1, B_GEAR2, B_GEAR3, B_GEAR4, B_UP, B_DOWN, B_QUIT, B_MENU, B_SAVE, B_LOAD, B_COUNT };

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
} d3_shared;
#endif
