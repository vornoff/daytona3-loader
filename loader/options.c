/* Settings that can be changed in the pause menu.
 *
 * The launcher writes them to d3options.ini ("key=value", units as in the launcher), the menu changes them there, the
 * input program reads the file again when shm->options changes, and the launcher takes over the changes when the game
 * has ended. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

#define OPT_FILE "d3options.ini"
static struct { char k[20], v[236], old[236]; } opt[64]; static int nopt;
static int find(const char *k) { int i; for (i = 0; i < nopt; i++) if (!strcmp(opt[i].k, k)) return i; return -1; }
const char *opt_get(const char *k) { int i = find(k); return i < 0 ? "" : opt[i].v; }
int opt_int(const char *k) { return atoi(opt_get(k)); }
static void put(const char *k, const char *v) { int i = find(k); if (i < 0) { if (nopt == 64) return; i = nopt++; lstrcpynA(opt[i].k, k, 20); } lstrcpynA(opt[i].v, v, 236); }
static void store(void)
{
    HANDLE f = CreateFileA(OPT_FILE ".new", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL); char l[280]; DWORD w; int i, ok = 1; if (f == INVALID_HANDLE_VALUE) return;
    for (i = 0; i < nopt; i++) { wsprintfA(l, "%s=%s\n", opt[i].k, opt[i].v); ok &= WriteFile(f, l, lstrlenA(l), &w, NULL); }
    CloseHandle(f); if (!ok || !MoveFileExA(OPT_FILE ".new", OPT_FILE, MOVEFILE_REPLACE_EXISTING)) d3log("options: cannot be written (%lu)", GetLastError());
}

static const struct { const char *name, *def; } functions[] = { D3_BINDINGS };
#define NFUNC ((int)(sizeof(functions) / sizeof(functions[0])))

void opt_init(void)
{
    static char b[16384]; char n[16], *p, *e, *v; DWORD r = 0; int i; HANDLE f = CreateFileA(OPT_FILE, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    /* without the launcher: what d3loader.ini says */
    if (cfg.width && cfg.height) wsprintfA(n, "%dx%d", cfg.width, cfg.height); else lstrcpyA(n, "auto");
    put("resolution", n); if (cfg.fps_set) wsprintfA(n, "%d", cfg.fps_set); else lstrcpyA(n, "auto");
    put("fps", n); put("vrr", cfg.vrr ? "1" : "0"); put("vsync", cfg.vsync ? "1" : "0"); put("fullscreen", cfg.fullscreen ? "1" : "0"); put("diag", cfg.diag ? "1" : "0"); put("volume", "100");
    put("hdr", "0"); put("hdr_white", "200"); put("hdr_peak", "auto"); put("rumble", "100"); put("force", "70"); put("invert_force", "0"); put("deadzone", "8"); put("curve", "14"); put("range", "100"); for (i = 0; i < NFUNC; i++) put(functions[i].name, functions[i].def);
    if (f != INVALID_HANDLE_VALUE) { ReadFile(f, b, sizeof(b) - 1, &r, NULL); CloseHandle(f); b[r] = 0; }
    for (p = b; *p; p = e) { e = p + strcspn(p, "\r\n"); if (*e) *e++ = 0; if (*p != '#' && (v = strchr(p, '='))) { *v++ = 0; put(p, v); } }
    for (i = 0; i < nopt; i++) lstrcpyA(opt[i].old, opt[i].v);
    sound_volume(opt_int("volume"));
}

/* ---- what the menu shows ---- */
static const opt_row picture[] = {
    { "resolution", "Resolution", "Render size of the game. Used after a restart of the game.", O_CHOICE, 0, 0, 0 },
    { "fps", "Frame rate", "Above 60, in-between pictures are drawn. The game speed always stays original.", O_CHOICE, 0, 0, 0 },
    { "vrr", "Variable refresh rate (VRR)", "Stays just below the refresh rate so that FreeSync / G-SYNC is active.", O_TOGGLE, 0, 0, 0 },
    { "vsync", "VSync", "Only useful without VRR: no tearing, slightly more latency.", O_TOGGLE, 0, 0, 0 },
    { "fullscreen", "Fullscreen", "Borderless fullscreen. Off: a normal window.", O_TOGGLE, 0, 0, 0 },
    { "hdr", "HDR", "Bright parts of the scene use the range of an HDR display. Used after a restart of the game.", O_TOGGLE, 0, 0, 0 },
    { "hdr_white", "HDR: brightness", "Brightness of the normal picture and of the menus. Takes effect at once.", O_SLIDER, 100, 400, 10 },
    { "hdr_peak", "HDR: peak brightness", "Brightest highlights. Should match what the display can do.", O_CHOICE, 0, 0, 0 },
    { "gamescope", "gamescope", "Runs the game inside gamescope. Used after a restart of the game.", O_TOGGLE, 0, 0, 0 },
    { "volume", "Volume", "Volume of the game.", O_SLIDER, 0, 100, 5 } };
static const opt_row controls[] = {
    { "rumble", "Vibration", "Strength for controllers: rough ground, sliding, contact.", O_SLIDER, 0, 100, 5 },
    { "force", "Force feedback", "Steering force for wheels.", O_SLIDER, 0, 100, 5 },
    { "invert_force", "Invert force feedback", "If the wheel pulls away from the centre.", O_TOGGLE, 0, 0, 0 },
    { "deadzone", "Dead zone", "Range around the centre that does not steer.", O_SLIDER, 0, 40, 1 },
    { "curve", "Steering curve", "Higher: finer around the centre.", O_SLIDER, 10, 30, 1 },
    { "range", "Steering range", "Largest angle with the stick fully moved.", O_SLIDER, 40, 100, 5 },
    { "test_rumble", "Test vibration", "First the strong, then the weak motor.", O_ACTION, 0, 0, 0 } };
static const opt_row mapping[] = {
#define BIND(k, l) { k, l, "Press select, then the new button, axis, pedal or key. Delete on the keyboard clears it.", O_BIND, 0, 0, 0 }
    BIND("steer_left", "Steer left"), BIND("steer_right", "Steer right"), BIND("gas", "Accelerate / select"), BIND("brake", "Brake"), BIND("start", "Start"), BIND("view1", "View 1"), BIND("view2", "View 2"), BIND("view3", "View 3"), BIND("view4", "View 4"),
    BIND("gear_up", "Shift up"), BIND("gear_down", "Shift down"), BIND("gear1", "Gear 1 (H shifter)"), BIND("gear2", "Gear 2 (H shifter)"), BIND("gear3", "Gear 3 (H shifter)"), BIND("gear4", "Gear 4 (H shifter)"),
    BIND("menu", "Pause menu"), BIND("quit", "Quit at once"),
    { "reset_map", "Reset mapping", "Restores the default mapping.", O_ACTION, 0, 0, 0 } };
static const opt_row system_[] = {
    { "camera", "Driver photo camera", "The cabinet takes photos of drivers. Used after a restart of the game.", O_TOGGLE, 0, 0, 0 },
    { "diag", "Diagnostics", "Writes detailed information to the log.", O_TOGGLE, 0, 0, 0 } };
static const opt_row restart_row = { "restart", "Restart the game now", "For the changes that need it. The running race is lost.", O_ACTION, 0, 0, 0 };
const char *const opt_pages[OPT_PAGES] = { "Display & Sound", "Controls", "Mapping", "System" };

static int changed(const char *k) { int i = find(k); return i >= 0 && strcmp(opt[i].v, opt[i].old); }
const opt_row *opt_rows(int page, int i)      /* NULL behind the last one */
{
    static const struct { const opt_row *r; int n; } pages[OPT_PAGES] = { { picture, 10 }, { controls, 7 }, { mapping, 18 }, { system_, 2 } }; int k;
    for (k = 0; k < pages[page].n; k++) { const opt_row *r = &pages[page].r[k]; if ((r->kind == O_TOGGLE && find(r->key) < 0) || (!strncmp(r->key, "hdr_", 4) && !hdr_on)) continue; if (!i--) return r; }
    return !i && (page == 0 || page == 3) && (changed("resolution") || changed("gamescope") || changed("hdr") || changed("camera")) ? &restart_row : NULL;
}

static void source_name(const char *s, char *o)
{
    static const char *const pad[][2] = { { "a", "A / Cross" }, { "b", "B / Circle" }, { "x", "X / Square" }, { "y", "Y / Triangle" }, { "start", "Start" }, { "back", "Back / Share" }, { "guide", "Guide" }, { "leftshoulder", "L1" }, { "rightshoulder", "R1" }, { "lefttrigger", "L2" }, { "righttrigger", "R2" }, { "leftstick", "L3" }, { "rightstick", "R3" },
        { "dpup", "D-Pad up" }, { "dpdown", "D-Pad down" }, { "dpleft", "D-Pad left" }, { "dpright", "D-Pad right" }, { "leftx-", "L-Stick left" }, { "leftx+", "L-Stick right" }, { "lefty-", "L-Stick up" }, { "lefty+", "L-Stick down" }, { "rightx-", "R-Stick left" }, { "rightx+", "R-Stick right" }, { "righty-", "R-Stick up" }, { "righty+", "R-Stick down" } };
    static const struct { int vk; const char *n; } key[] = { { 0x25, "Left" }, { 0x26, "Up" }, { 0x27, "Right" }, { 0x28, "Down" }, { 0x0D, "Enter" }, { 0x20, "Space" }, { 0x1B, "Esc" }, { 0x09, "Tab" }, { 0x08, "Backspace" }, { 0x10, "Shift" }, { 0x11, "Ctrl" }, { 0x12, "Alt" }, { 0x2D, "Ins" }, { 0x24, "Home" }, { 0x23, "End" }, { 0x21, "PgUp" }, { 0x22, "PgDn" }, { 0xBC, "," }, { 0xBE, "." }, { 0xBD, "-" }, { 0xBB, "+" }, { 0x6A, "Num *" }, { 0x6B, "Num +" }, { 0x6D, "Num -" }, { 0x6E, "Num ." }, { 0x6F, "Num /" } };
    int i, v; const char *c; lstrcpynA(o, s, 40);
    if (!strncmp(s, "key:", 4)) {
        v = strtol(s + 4, NULL, 0); wsprintfA(o, "Key %d", v); for (i = 0; i < (int)(sizeof(key) / sizeof(key[0])); i++) if (key[i].vk == v) lstrcpyA(o, key[i].n);
        if ((v >= '0' && v <= '9') || (v >= 'A' && v <= 'Z')) wsprintfA(o, "%c", v); else if (v >= 0x70 && v <= 0x87) wsprintfA(o, "F%d", v - 0x6F); else if (v >= 0x60 && v <= 0x69) wsprintfA(o, "Num %d", v - 0x60);
    } else if (!strncmp(s, "pad:", 4)) { lstrcpynA(o, s + 4, 40); for (i = 0; i < (int)(sizeof(pad) / sizeof(pad[0])); i++) if (!strcmp(pad[i][0], s + 4)) lstrcpyA(o, pad[i][1]); }
    else if (!strncmp(s, "joy:", 4) && (c = strchr(s + 4, ':'))) { c++; wsprintfA(o, "%s %s", *c == 'b' ? "Button" : *c == 'h' ? "Hat" : "Axis", c + 1); if ((o = strchr(o, '~'))) *o = 0; }
}
void opt_text(const opt_row *r, char *o)      /* o: 200 characters */
{
    const char *v = opt_get(r->key); char b[236], n[48], *t, *e; int x, y; o[0] = 0;
    if (r->kind == O_TOGGLE) lstrcpyA(o, atoi(v) ? "On" : "Off");
    else if (r->kind == O_SLIDER) { x = atoi(v); if (!strcmp(r->key, "hdr_white")) wsprintfA(o, "%d nits", x); else if (!strcmp(r->key, "curve")) wsprintfA(o, "%d.%d", x / 10, x % 10); else if (!x && strcmp(r->key, "deadzone")) lstrcpyA(o, "Off"); else wsprintfA(o, "%d %%", x); }
    else if (!strcmp(r->key, "resolution")) { if (!strcmp(v, "auto")) { screen_size(&x, &y, NULL); wsprintfA(o, "Screen (%d x %d)", x, y); } else lstrcpynA(o, v, 40); }
    else if (!strcmp(r->key, "fps")) { if (!strcmp(v, "auto")) wsprintfA(o, "Like the screen (%d fps)", cfg.fps); else wsprintfA(o, "%s fps", v); }
    else if (!strcmp(r->key, "hdr_peak")) { if (!strcmp(v, "auto")) wsprintfA(o, "Like the screen (%d nits)", hdr_peak()); else wsprintfA(o, "%s nits", v); }
    else if (r->kind == O_BIND) {
        lstrcpynA(b, v, 236); for (t = b; t; t = e) { e = strchr(t, ','); if (e) *e++ = 0; if (!*t || !strncmp(t, "joy:*", 5)) continue; source_name(t, n); if (lstrlenA(o) + lstrlenA(n) > 190) break; if (*o) lstrcatA(o, "   |   "); lstrcatA(o, n); }
        if (!*o) lstrcpyA(o, "not set");
    }
}

/* ---- changes ---- */
static void changed_now(const char *k)
{
    store(); if (!strcmp(k, "volume")) sound_volume(opt_int(k)); else if (!strcmp(k, "diag")) cfg.diag = opt_int(k);
    else if (!strcmp(k, "fps") || !strcmp(k, "vrr") || !strcmp(k, "vsync") || !strcmp(k, "fullscreen")) { cfg.fps_set = opt_int("fps"); cfg.vrr = opt_int("vrr"); cfg.vsync = opt_int("vsync"); cfg.fullscreen = opt_int("fullscreen"); video_apply(); }
    else if (strncmp(k, "hdr", 3)) shm->options++;      /* hdr.c looks at its options itself */
}
void opt_step(const opt_row *r, int d, int wrap)      /* wrap: with the select button, for devices without left and right */
{
    static const char *const res[] = { "auto", "1280x720", "1920x1080", "1920x1200", "2560x1440", "2560x1600", "3440x1440", "3840x1600", "3840x2160", "5120x1440", "5120x2160" }, *const rate[] = { "auto", "60", "90", "120", "144", "165", "180", "240", "360" }, *const peak[] = { "auto", "400", "500", "600", "800", "1000", "1200", "1500", "2000", "3000", "4000" };
    char n[16]; int x, i, c; const char *v = opt_get(r->key), *const *l;
    if (r->kind == O_TOGGLE) put(r->key, atoi(v) ? "0" : "1");
    else if (r->kind == O_SLIDER) { x = atoi(v) + d * r->step; if (x < r->lo) x = r->lo; if (x > r->hi) x = wrap ? r->lo : r->hi; if (x == atoi(v)) return; wsprintfA(n, "%d", x); put(r->key, n); }
    else if (r->kind == O_CHOICE) { x = !strcmp(r->key, "fps"); l = x ? rate : !strcmp(r->key, "hdr_peak") ? peak : res; c = x ? 9 : 11; for (i = 0; i < c && strcmp(l[i], v); i++) {} i = i == c ? 0 : (i + d + c) % c; put(r->key, l[i]); }
    else return;
    changed_now(r->key);
}
void opt_reset_map(void) { int i; for (i = 0; i < NFUNC; i++) put(functions[i].name, functions[i].def); changed_now("menu"); }
/* a new source replaces those of the same kind of device; NULL clears all */
void opt_bind(const char *k, const char *src)
{
    static const char *const kinds[] = { "pad:", "joy:", "key:" }; char b[236], o[320] = ""; const char *t; char *p, *e; int i;
    for (i = 0; src && i < 3; i++) {
        if (!strncmp(src, kinds[i], 4)) { if (*o) lstrcatA(o, ","); lstrcatA(o, src); continue; }
        lstrcpynA(b, opt_get(k), 236); for (p = b; p; p = e) { e = strchr(p, ','); if (e) *e++ = 0; if (strncmp(p, kinds[i], 4) || lstrlenA(o) + lstrlenA(p) > 230) continue; if (*o) lstrcatA(o, ","); lstrcatA(o, p); }
    }
    t = o; put(k, t); changed_now(k);
}
