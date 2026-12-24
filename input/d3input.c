/* Input program of the Daytona loader: gamepads, wheels and other joysticks through SDL2, keyboard through the game.
 *
 *   d3input run SHM INI        feed the game until it ends (normal use, started by the launcher)
 *   d3input list               list devices as "name <tab> guid <tab> kind <tab> features"
 *   d3input learn SECONDS      print the first control that is moved, e.g. "pad:righttrigger" or "joy:GUID:a2~-"
 *   d3input monitor INI SECS   print "steer gas brake buttons menu" continuously (0 = until stdin is closed)
 *   d3input rumble INI         short vibration / force test on all devices
 *   d3input selftest           checks with virtual devices, no hardware needed
 *
 * Sources in the INI, several per function separated by commas (the strongest one counts):
 *   pad:BUTTON  pad:AXIS+  pad:AXIS-  pad:lefttrigger       any controller known to SDL
 *   joy:GUID:b3  joy:GUID:h0u  joy:GUID:a0+  joy:GUID:a0-  joy:GUID:a2~  joy:GUID:a2~-    raw joystick, GUID or *;
 *                                                             "~" = whole travel from -1 to 1 (pedal), "~-" = reversed
 *   key:0x26                                                Windows virtual key code, read by the game window
 * Units in the INI are those of the launcher: deadzone, range, rumble and force in percent, curve in tenths. */
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <signal.h>
#endif
#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../loader/shared.h"

enum { F_LEFT, F_RIGHT, F_GAS, F_BRAKE, F_BUTTON, F_COUNT = F_BUTTON + B_COUNT };
static const struct { const char *name, *def; } func_[F_COUNT] = { D3_BINDINGS };

typedef struct { int kind, code, mode; char guid[33]; } source;     /* kind: 0 pad button, 1 pad axis, 2 joy button, 3 joy hat, 4 joy axis, 5 key */
#define MAXSRC 8
static source src[F_COUNT][MAXSRC]; static int nsrc[F_COUNT];
static struct { double deadzone, curve, range, rumble, force, key_speed; int invert_force; } set = { 0.08, 1.4, 1.0, 1.0, 0.7, 4.0, 0 };

#define MAXDEV 16
typedef struct { SDL_Joystick *joy; SDL_GameController *pad; SDL_Haptic *haptic; int effect, id; char guid[33]; Sint16 rest[16]; Uint16 moved; float level; Uint16 r1, r2; Uint32 rt; } device;
static device dev[MAXDEV]; static d3_shared *shm; static d3_shared local; static volatile int stop_;

static char *trim(char *s) { char *e; while (*s == ' ' || *s == '\t') s++; e = s + strlen(s); while (e > s && strchr(" \t\r\n", e[-1])) *--e = 0; return s; }
static int parse(source *o, char *t)
{
    memset(o, 0, sizeof(*o));
    if (!strncmp(t, "key:", 4)) { o->kind = 5; o->code = (int)strtol(t + 4, NULL, 0) & 255; return o->code != 0; }
    if (!strncmp(t, "pad:", 4)) {
        char n[32]; size_t l; SDL_GameControllerAxis a; snprintf(n, sizeof(n), "%s", t + 4); l = strlen(n);
        if (l && (n[l - 1] == '+' || n[l - 1] == '-')) { o->mode = n[l - 1] == '-' ? -1 : 1; n[l - 1] = 0; }
        if ((a = SDL_GameControllerGetAxisFromString(n)) != SDL_CONTROLLER_AXIS_INVALID) { o->kind = 1; o->code = a; if (!o->mode) o->mode = 1; return 1; }
        o->kind = 0; o->code = SDL_GameControllerGetButtonFromString(n); return o->code >= 0;
    }
    if (!strncmp(t, "joy:", 4)) {
        char *c = strchr(t + 4, ':'), *e; int l = c ? (int)(c - t - 4) : 0; if (!c || l > 32) return 0;
        memcpy(o->guid, t + 4, l); o->guid[l] = 0; c++; o->code = (int)strtol(c + 1, &e, 10);
        if (*c == 'b') { o->kind = 2; return 1; }
        if (*c == 'h') { o->kind = 3; o->mode = *e == 'u' ? SDL_HAT_UP : *e == 'd' ? SDL_HAT_DOWN : *e == 'l' ? SDL_HAT_LEFT : SDL_HAT_RIGHT; return 1; }
        if (*c == 'a') { o->kind = 4; o->mode = *e == '~' ? (e[1] == '-' ? -2 : 2) : *e == '-' ? -1 : 1; return 1; }
    }
    return 0;
}
static void bind_(int f, const char *list)
{
    char b[512], *t, *n; snprintf(b, sizeof(b), "%s", list); nsrc[f] = 0;
    for (t = b; t; t = n) { n = strchr(t, ','); if (n) *n++ = 0; t = trim(t); if (*t && nsrc[f] < MAXSRC) { if (parse(&src[f][nsrc[f]], t)) nsrc[f]++; else fprintf(stderr, "d3input: unknown source \"%s\" for %s\n", t, func_[f].name); } }
}
static void load(const char *path)
{
    char l[600], *v, *k; int i; FILE *f = path ? fopen(path, "r") : NULL;
    for (i = 0; i < F_COUNT; i++) bind_(i, func_[i].def);
    if (!f) return;
    while (fgets(l, sizeof(l), f)) {
        k = trim(l); if (*k == '#' || *k == ';' || *k == '[' || !(v = strchr(k, '='))) continue;
        *v++ = 0; k = trim(k); v = trim(v);
        for (i = 0; i < F_COUNT; i++) if (!strcmp(k, func_[i].name)) bind_(i, v);
        if (!strcmp(k, "deadzone")) set.deadzone = atof(v) / 100; else if (!strcmp(k, "curve")) set.curve = atof(v) / 10; else if (!strcmp(k, "range")) set.range = atof(v) / 100;
        else if (!strcmp(k, "rumble")) set.rumble = atof(v) / 100; else if (!strcmp(k, "force")) set.force = atof(v) / 100; else if (!strcmp(k, "invert_force")) set.invert_force = atoi(v);
    }
    fclose(f);
    if (set.deadzone < 0 || set.deadzone > 0.9) set.deadzone = 0.08;
    if (set.curve < 0.2 || set.curve > 5) set.curve = 1;
    if (set.range < 0.1 || set.range > 1) set.range = 1;
}

/* ---- devices ---- */
static void add(int index)
{
    int i, a; device *d; SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(index);
    for (i = 0; i < MAXDEV; i++) if (dev[i].joy && dev[i].id == id) return;
    for (i = 0; i < MAXDEV && dev[i].joy; i++) {}
    if (i == MAXDEV) return;
    d = &dev[i]; memset(d, 0, sizeof(*d)); d->effect = -1;
    if (SDL_IsGameController(index) && (d->pad = SDL_GameControllerOpen(index))) d->joy = SDL_GameControllerGetJoystick(d->pad); else d->joy = SDL_JoystickOpen(index);
    if (!d->joy) return;
    d->id = SDL_JoystickInstanceID(d->joy); SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(d->joy), d->guid, sizeof(d->guid));
    for (a = 0; a < 16 && a < SDL_JoystickNumAxes(d->joy); a++) if (!SDL_JoystickGetAxisInitialState(d->joy, a, &d->rest[a])) d->rest[a] = 0;
    if (!d->pad && SDL_JoystickIsHaptic(d->joy) == 1 && (d->haptic = SDL_HapticOpenFromJoystick(d->joy))) {
        if (SDL_HapticQuery(d->haptic) & SDL_HAPTIC_CONSTANT) {
            SDL_HapticEffect e; memset(&e, 0, sizeof(e)); e.type = SDL_HAPTIC_CONSTANT; e.constant.direction.type = SDL_HAPTIC_CARTESIAN; e.constant.direction.dir[0] = 1; e.constant.length = SDL_HAPTIC_INFINITY;
            if (SDL_HapticQuery(d->haptic) & SDL_HAPTIC_AUTOCENTER) SDL_HapticSetAutocenter(d->haptic, 0);
            if (SDL_HapticQuery(d->haptic) & SDL_HAPTIC_GAIN) SDL_HapticSetGain(d->haptic, 100);
            if ((d->effect = SDL_HapticNewEffect(d->haptic, &e)) >= 0) SDL_HapticRunEffect(d->haptic, d->effect, 1);
        }
        if (d->effect < 0) { SDL_HapticClose(d->haptic); d->haptic = NULL; }
    }
    fprintf(stderr, "d3input: %s (%s)%s\n", SDL_JoystickName(d->joy), d->pad ? "controller" : "joystick", d->haptic ? ", force feedback" : SDL_JoystickHasRumble(d->joy) ? ", rumble" : "");
}
static void drop(int id)
{
    int i; for (i = 0; i < MAXDEV; i++) if (dev[i].joy && dev[i].id == id) {
        if (dev[i].haptic) SDL_HapticClose(dev[i].haptic);
        if (dev[i].pad) SDL_GameControllerClose(dev[i].pad); else SDL_JoystickClose(dev[i].joy);
        memset(&dev[i], 0, sizeof(dev[i]));
    }
}
static void events(void) { SDL_Event e; while (SDL_PollEvent(&e)) { if (e.type == SDL_JOYDEVICEADDED) add(e.jdevice.which); else if (e.type == SDL_JOYDEVICEREMOVED) drop(e.jdevice.which); else if (e.type == SDL_QUIT) stop_ = 1; } }

/* ---- reading, 0..1 ---- */
static double axis_part(Sint16 v, int mode) { double x = v < -32767 ? -1 : v / 32767.0; return mode == 1 ? (x > 0 ? x : 0) : mode == -1 ? (x < 0 ? -x : 0) : mode == 2 ? (x + 1) / 2 : (1 - x) / 2; }
static double read_source(const source *s)
{
    double best = 0, v; int i;
    if (s->kind == 5) return shm && shm->focus && shm->keys[s->code >> 5] >> (s->code & 31) & 1;
    for (i = 0; i < MAXDEV; i++) {
        device *d = &dev[i]; if (!d->joy) continue; v = 0;
        if (s->kind <= 1) { if (!d->pad) continue; v = s->kind == 0 ? SDL_GameControllerGetButton(d->pad, s->code) : axis_part(SDL_GameControllerGetAxis(d->pad, s->code), s->mode); }
        else {
            if (s->guid[0] == '*' ? d->pad != NULL : strcmp(s->guid, d->guid) != 0) continue;
            if (s->kind == 2) v = SDL_JoystickGetButton(d->joy, s->code); else if (s->kind == 3) v = (SDL_JoystickGetHat(d->joy, s->code) & s->mode) != 0;
            else {
                Sint16 raw; if (s->code >= SDL_JoystickNumAxes(d->joy) || s->code > 15) continue;
                raw = SDL_JoystickGetAxis(d->joy, s->code); if (abs(raw - d->rest[s->code]) > 1500) d->moved |= 1 << s->code;
                if (abs(s->mode) == 2 && !(d->moved >> s->code & 1)) continue;      /* pedals often report 0 until they are moved once */
                v = axis_part(raw, s->mode);
            }
        }
        if (v > best) best = v;
    }
    return best;
}
static double func(int f, int digital) { double b = 0, v; int i; for (i = 0; i < nsrc[f]; i++) if ((src[f][i].kind == 5) == digital && (v = read_source(&src[f][i])) > b) b = v; return b; }

static void poll_state(d3_shared *o, double dt)
{
    static double key_steer, key_pedal[2]; double s, k, v; int i; uint32_t b = 0;
    s = func(F_RIGHT, 0) - func(F_LEFT, 0); v = fabs(s); v = v <= set.deadzone ? 0 : (v - set.deadzone) / (1 - set.deadzone); if (v > 1) v = 1;
    v = pow(v, set.curve) * set.range; s = s < 0 ? -v : v;
    k = func(F_RIGHT, 1) - func(F_LEFT, 1);                      /* keyboard: steering builds up and returns */
    if (key_steer < k) { key_steer += dt * set.key_speed; if (key_steer > k) key_steer = k; } else if (key_steer > k) { key_steer -= dt * set.key_speed; if (key_steer < k) key_steer = k; }
    if (fabs(key_steer) > fabs(s)) s = key_steer;
    o->steer = (int32_t)(s * 32767);
    for (i = 0; i < 2; i++) {
        v = func(F_GAS + i, 0); v = v < 0.04 ? 0 : (v - 0.04) / 0.94; if (v > 1) v = 1;
        k = func(F_GAS + i, 1); key_pedal[i] += (k > key_pedal[i] ? 1 : -1) * dt * 8; if (key_pedal[i] < 0) key_pedal[i] = 0; if (key_pedal[i] > 1) key_pedal[i] = 1;
        if (key_pedal[i] > v) v = key_pedal[i];
        if (i) o->brake = (int32_t)(v * 65535); else o->gas = (int32_t)(v * 65535);
    }
    for (i = 0; i < B_COUNT; i++) if (func(F_BUTTON + i, 0) > 0.5 || func(F_BUTTON + i, 1) > 0.5) b |= 1u << i;
    o->buttons = b;
}

/* ---- output ----
 * The game commands the wheel motor 60 times per second: strength 0..15 and a direction. Between two strengths and for
 * vibrations it switches quickly. Wheels get the value as constant force. A gamepad has no torque, so the steady part is
 * removed: quick reversals (rough ground, sliding) and steps (contact, kerbs) become rumble, a held curve stays quiet. */
typedef struct { double force, slow, shake, hit, last; } motor_state;
static void motor_step(motor_state *m, uint32_t cmd, double dt, double *strong, double *weak)
{
    double raw = (cmd & 15) / 15.0 * (cmd & 16 ? -1 : 1), d, k;
    m->force += (raw - m->force) * (1 - exp(-dt / 0.012));       /* smooths the switching between two strengths */
    m->slow += (raw - m->slow) * (1 - exp(-dt / 0.25)); d = fabs(raw - m->slow);
    k = raw - m->last; m->last = raw;
    if (fabs(k) > 0.3 && fabs(k) > m->hit) m->hit = fabs(k) > 1 ? 1 : fabs(k);
    m->hit *= exp(-dt / 0.09); d = d < 0.08 ? 0 : (d - 0.08) * 1.6;
    if (d > m->shake) m->shake = d; else m->shake += (d - m->shake) * (1 - exp(-dt / 0.08));
    *strong = m->hit > m->shake * 0.7 ? m->hit : m->shake * 0.7; *weak = m->shake;
    if (*strong > 1) *strong = 1;
    if (*weak > 1) *weak = 1;
}
static void output(double force, double strong, double weak)
{
    int i; Uint32 t = SDL_GetTicks(); double s = strong * set.rumble, w = weak * set.rumble; Uint16 a, b;
    a = (Uint16)((s > 1 ? 1 : s) * 65535); b = (Uint16)((w > 1 ? 1 : w) * 65535); if (a < 1500) a = 0; if (b < 1500) b = 0;
    force *= set.force * (set.invert_force ? -1 : 1); if (force > 1) force = 1; if (force < -1) force = -1;
    for (i = 0; i < MAXDEV; i++) {
        device *d = &dev[i]; if (!d->joy) continue;
        if (d->haptic) {
            SDL_HapticEffect e; if (fabs(force - d->level) < 0.004) continue;
            memset(&e, 0, sizeof(e)); e.type = SDL_HAPTIC_CONSTANT; e.constant.direction.type = SDL_HAPTIC_CARTESIAN; e.constant.direction.dir[0] = 1; e.constant.length = SDL_HAPTIC_INFINITY;
            e.constant.level = (Sint16)(force * 32767); SDL_HapticUpdateEffect(d->haptic, d->effect, &e); d->level = (float)force;
        } else if (((abs(a - d->r1) > 1200 || abs(b - d->r2) > 1200 || (!a && d->r1) || (!b && d->r2)) && t - d->rt >= 16) || ((a || b) && t - d->rt > 300)) {
            SDL_JoystickRumble(d->joy, a, b, 500); d->r1 = a; d->r2 = b; d->rt = t;      /* at most 60 reports per second (Bluetooth) */
        }
    }
}

static d3_shared *map(const char *path)
{
#ifdef _WIN32
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS, 0, NULL), m;
    if (f == INVALID_HANDLE_VALUE) return NULL;
    m = CreateFileMappingA(f, NULL, PAGE_READWRITE, 0, sizeof(d3_shared), NULL); return m ? MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(d3_shared)) : NULL;
#else
    int f = open(path, O_RDWR | O_CREAT, 0600); void *p; if (f < 0) return NULL;
    if (lseek(f, 0, SEEK_END) < (off_t)sizeof(d3_shared) && ftruncate(f, sizeof(d3_shared))) { close(f); return NULL; }
    p = mmap(NULL, sizeof(d3_shared), PROT_READ | PROT_WRITE, MAP_SHARED, f, 0); close(f); return p == MAP_FAILED ? NULL : p;
#endif
}
#ifndef _WIN32
static void on_signal(int s) { (void)s; stop_ = 1; }
#endif

static unsigned game_nav(void); static int learn_step(int first, char *o, size_t n);
static int run(const char *path, const char *ini)
{
    uint32_t options, learning = 0, last_learn, test; double testing = 0;
    Uint64 f = SDL_GetPerformanceFrequency(), t0 = SDL_GetPerformanceCounter(), t; motor_state m = { 0 }; double dt, s, w; int i;
    if (!(shm = map(path))) { fprintf(stderr, "d3input: cannot open %s\n", path); return 1; }
    shm->quit = 0; shm->motor = 0; for (i = 0; i < 8; i++) shm->keys[i] = 0;
    options = shm->options; last_learn = shm->learn; test = shm->test_rumble;
    while (!stop_ && !shm->quit) {
        SDL_Delay(2); t = SDL_GetPerformanceCounter(); dt = (double)(t - t0) / f; t0 = t; if (dt > 0.1) dt = 0.1;
        events(); SDL_JoystickUpdate(); poll_state(shm, dt); shm->nav = game_nav(); shm->in_alive++;
        /* requests of the pause menu */
        if (shm->options != options) { options = shm->options; load(ini); }
        if (shm->learn != last_learn) { last_learn = learning = shm->learn; if (learning) learn_step(1, NULL, 0); }
        if (learning) { char o[64]; if (learn_step(0, o, sizeof(o))) { for (i = 0; i < 64; i++) shm->learned[i] = o[i]; shm->learn_id = learning; learning = 0; } }
        if (shm->test_rumble != test) { test = shm->test_rumble; testing = 1.44; }
        motor_step(&m, shm->motor, dt, &s, &w);
        if (testing > 0) { int a = testing > 0.72; testing -= dt; output(a ? 0.4 : -0.4, a ? 0.8 : 0, a ? 0 : 0.8); } else output(m.force, s, w);
    }
    output(0, 0, 0); shm->steer = shm->gas = shm->brake = 0; shm->buttons = shm->nav = 0; return 0;
}

static void list(void)
{
    int i; events(); SDL_Delay(300); events();
    for (i = 0; i < MAXDEV; i++) if (dev[i].joy) printf("%s\t%s\t%s\t%s\n", SDL_JoystickName(dev[i].joy), dev[i].guid, dev[i].pad ? "controller" : "joystick", dev[i].haptic ? "force" : SDL_JoystickHasRumble(dev[i].joy) ? "rumble" : "-");
}
/* 1 when a control was moved, its source is in o then */
static int learn_step(int first, char *o, size_t len)
{
    static Sint16 base[MAXDEV][16]; static Uint8 known[MAXDEV]; int i, k, n; if (first) { memset(known, 0, sizeof(known)); return 0; }
    memset(o, 0, len);
    for (i = 0; i < MAXDEV; i++) {
        device *d = &dev[i]; if (!d->joy) { known[i] = 0; continue; }
        if (d->pad) {
            if (!known[i]) { known[i] = 1; for (k = 0; k < SDL_CONTROLLER_AXIS_MAX; k++) base[i][k] = SDL_GameControllerGetAxis(d->pad, k); }
            for (k = 0; k < SDL_CONTROLLER_BUTTON_MAX; k++) if (SDL_GameControllerGetButton(d->pad, k)) { snprintf(o, len, "pad:%s", SDL_GameControllerGetStringForButton(k)); return 1; }
            for (k = 0; k < SDL_CONTROLLER_AXIS_MAX; k++) if (abs(n = SDL_GameControllerGetAxis(d->pad, k)) > 18000 && abs(n - base[i][k]) > 12000) {
                snprintf(o, len, "pad:%s%s", SDL_GameControllerGetStringForAxis(k), k >= SDL_CONTROLLER_AXIS_TRIGGERLEFT ? "" : n < 0 ? "-" : "+"); return 1; }
        } else {
            if (!known[i]) { known[i] = 1; for (k = 0; k < 16; k++) base[i][k] = SDL_JoystickGetAxis(d->joy, k); }
            for (k = 0; k < SDL_JoystickNumButtons(d->joy); k++) if (SDL_JoystickGetButton(d->joy, k)) { snprintf(o, len, "joy:%s:b%d", d->guid, k); return 1; }
            for (k = 0; k < SDL_JoystickNumHats(d->joy); k++) if ((n = SDL_JoystickGetHat(d->joy, k))) { snprintf(o, len, "joy:%s:h%d%c", d->guid, k, n & SDL_HAT_UP ? 'u' : n & SDL_HAT_DOWN ? 'd' : n & SDL_HAT_LEFT ? 'l' : 'r'); return 1; }
            for (k = 0; k < 16 && k < SDL_JoystickNumAxes(d->joy); k++) { n = SDL_JoystickGetAxis(d->joy, k);
                if (abs(base[i][k]) > 20000) { if (abs(n - base[i][k]) > 24000) { snprintf(o, len, "joy:%s:a%d~%s", d->guid, k, base[i][k] > 0 ? "-" : ""); return 1; } }      /* rests at one end: pedal */
                else if (abs(n - base[i][k]) > 14000) { snprintf(o, len, "joy:%s:a%d%c", d->guid, k, n < base[i][k] ? '-' : '+'); return 1; } }
        }
    }
    return 0;
}
static int learn(double secs)
{
    Uint32 end; char o[64]; events(); SDL_Delay(300); events(); end = SDL_GetTicks() + (Uint32)(secs * 1000); learn_step(1, NULL, 0);
    while (!stop_ && (Sint32)(end - SDL_GetTicks()) > 0) { SDL_Delay(5); events(); SDL_JoystickUpdate(); if (learn_step(0, o, sizeof(o))) { printf("%s\n", o); return 0; } }
    return 2;
}
/* fixed buttons for the launcher window: 1 up, 2 down, 4 left, 8 right, 16 accept, 32 back, 64 previous page, 128 next page, 256 start */
static unsigned menu_buttons(void)
{
    static const int map[][2] = { { SDL_CONTROLLER_BUTTON_DPAD_UP, 1 }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, 2 }, { SDL_CONTROLLER_BUTTON_DPAD_LEFT, 4 }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 8 }, { SDL_CONTROLLER_BUTTON_A, 16 },
        { SDL_CONTROLLER_BUTTON_B, 32 }, { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 64 }, { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 128 }, { SDL_CONTROLLER_BUTTON_START, 256 } };
    unsigned r = 0; int i, k, x, y;
    for (i = 0; i < MAXDEV; i++) if (dev[i].pad) {
        for (k = 0; k < 9; k++) if (SDL_GameControllerGetButton(dev[i].pad, map[k][0])) r |= map[k][1];
        x = SDL_GameControllerGetAxis(dev[i].pad, SDL_CONTROLLER_AXIS_LEFTX); y = SDL_GameControllerGetAxis(dev[i].pad, SDL_CONTROLLER_AXIS_LEFTY);
        if (abs(x) > abs(y)) { if (x < -20000) r |= 4; else if (x > 20000) r |= 8; } else if (y < -20000) r |= 1; else if (y > 20000) r |= 2;
    }
    return r;
}
/* the same for the menu in the game, where wheels and other joysticks count too: steering, view buttons, paddles, pedals, start */
static unsigned game_nav(void)
{
    static const int map[][2] = { { F_LEFT, 4 }, { F_RIGHT, 8 }, { F_GAS, 16 }, { F_BRAKE, 32 }, { F_BUTTON + B_START, 256 }, { F_BUTTON + B_VIEW1, 1 }, { F_BUTTON + B_VIEW2, 2 }, { F_BUTTON + B_VIEW3, 4 }, { F_BUTTON + B_VIEW4, 8 }, { F_BUTTON + B_UP, 1 }, { F_BUTTON + B_DOWN, 2 } };
    unsigned r = menu_buttons(); int i, k; for (i = 0; i < 11; i++) for (k = 0; k < nsrc[map[i][0]]; k++) { source *s = &src[map[i][0]][k]; if (s->kind >= 2 && s->kind <= 4 && read_source(s) > 0.5) r |= map[i][1]; }
    return r;
}
static int SDLCALL wait_stdin(void *p) { (void)p; while (getchar() != EOF) {} stop_ = 1; return 0; }
static void monitor(double secs)
{
    Uint32 end = SDL_GetTicks() + (Uint32)(secs * 1000); shm = NULL;
    if (secs <= 0) SDL_DetachThread(SDL_CreateThread(wait_stdin, "stdin", NULL));
    while (!stop_ && (secs <= 0 || (Sint32)(end - SDL_GetTicks()) > 0)) {
        SDL_Delay(25); events(); SDL_JoystickUpdate(); poll_state(&local, 0.025);
        printf("%d %d %d %u %u\n", local.steer, local.gas, local.brake, local.buttons, menu_buttons()); if (fflush(stdout)) return;
    }
}
static void rumble_test(void)
{
    int i; events(); SDL_Delay(300); events();
    for (i = 0; i < 90 && !stop_; i++) { events(); output(i < 45 ? 0.4 : -0.4, i < 45 ? 0.8 : 0, i < 45 ? 0 : 0.8); SDL_Delay(16); }
    output(0, 0, 0); SDL_Delay(50);
}

/* ---- self test with virtual devices ---- */
static int bad; static Uint16 got1, got2;
static void expect(const char *what, double have, double want, double tol) { int ok = fabs(have - want) <= tol; printf("%-46s %10.0f %10.0f  %s\n", what, have, want, ok ? "ok" : "WRONG"); bad += !ok; }
static int SDLCALL v_rumble(void *u, Uint16 a, Uint16 b) { (void)u; got1 = a; got2 = b; return 0; }
static void settle(void) { int i; for (i = 0; i < 3; i++) { SDL_JoystickUpdate(); events(); } poll_state(&local, 1.0); }
static int selftest(void)
{
    SDL_VirtualJoystickDesc d; int pi, wi, i; SDL_Joystick *p = NULL, *w = NULL; motor_state m = { 0 }; double s = 0, k = 0, mx = 0;
    SDL_zero(d); d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION; d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER; d.naxes = 6; d.nbuttons = 15; d.vendor_id = 0x1234; d.product_id = 0x5678; d.name = "Test pad"; d.Rumble = v_rumble;
    pi = SDL_JoystickAttachVirtualEx(&d); add(pi);
    for (i = 0; i < MAXDEV; i++) if (dev[i].joy && !strcmp(SDL_JoystickName(dev[i].joy), "Test pad")) p = dev[i].joy;
    if (!p) { printf("no virtual pad: %s\n", SDL_GetError()); return 1; }
    for (i = 0; i < MAXDEV; i++) if (dev[i].joy && dev[i].joy != p) drop(dev[i].id);      /* real devices would disturb */
    SDL_EventState(SDL_JOYDEVICEADDED, SDL_IGNORE);
    set.curve = 1; set.deadzone = 0.1;
    SDL_JoystickSetVirtualAxis(p, SDL_CONTROLLER_AXIS_TRIGGERLEFT, -32768); SDL_JoystickSetVirtualAxis(p, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, -32768); settle();
    expect("rest: steering", local.steer, 0, 0); expect("rest: gas", local.gas, 0, 0); expect("rest: brake", local.brake, 0, 0); expect("rest: buttons", local.buttons, 0, 0);
    SDL_JoystickSetVirtualAxis(p, 0, 2600); settle(); expect("inside dead zone", local.steer, 0, 0);
    SDL_JoystickSetVirtualAxis(p, 0, 32767); settle(); expect("full right", local.steer, 32767, 1);
    SDL_JoystickSetVirtualAxis(p, 0, -32768); settle(); expect("full left", local.steer, -32767, 1);
    SDL_JoystickSetVirtualAxis(p, 0, (Sint16)(0.55 * 32767)); settle(); expect("half right", local.steer, 16383, 40);
    SDL_JoystickSetVirtualAxis(p, 0, 0); SDL_JoystickSetVirtualAxis(p, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 32767); settle(); expect("gas full", local.gas, 65535, 0); expect("brake stays 0", local.brake, 0, 0);
    SDL_JoystickSetVirtualAxis(p, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, -32768); SDL_JoystickSetVirtualAxis(p, SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767); settle(); expect("brake full", local.brake, 65535, 0);
    SDL_JoystickSetVirtualAxis(p, SDL_CONTROLLER_AXIS_TRIGGERLEFT, -32768);
    { static const int btn[][2] = { { SDL_CONTROLLER_BUTTON_START, B_START }, { SDL_CONTROLLER_BUTTON_DPAD_UP, B_VIEW1 }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, B_VIEW2 }, { SDL_CONTROLLER_BUTTON_DPAD_LEFT, B_VIEW3 }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, B_VIEW4 }, { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, B_UP }, { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, B_DOWN }, { SDL_CONTROLLER_BUTTON_BACK, B_MENU } };
      for (i = 0; i < 8; i++) { SDL_JoystickSetVirtualButton(p, btn[i][0], 1); settle(); expect(func_[F_BUTTON + btn[i][1]].name, local.buttons, 1u << btn[i][1], 0); SDL_JoystickSetVirtualButton(p, btn[i][0], 0); } }
    SDL_JoystickSetVirtualButton(p, SDL_CONTROLLER_BUTTON_B, 1); settle(); expect("menu: back", game_nav(), 32, 0); SDL_JoystickSetVirtualButton(p, SDL_CONTROLLER_BUTTON_B, 0);
    /* mapping from the pause menu: what is moved after the request is reported, and a changed file is used */
    { char o[64]; FILE *f; learn_step(1, NULL, 0); settle(); expect("learn: nothing moved", learn_step(0, o, sizeof(o)), 0, 0);
      SDL_JoystickSetVirtualButton(p, SDL_CONTROLLER_BUTTON_Y, 1); settle(); i = learn_step(0, o, sizeof(o)); expect("learn: button", i && !strcmp(o, "pad:y"), 1, 0); SDL_JoystickSetVirtualButton(p, SDL_CONTROLLER_BUTTON_Y, 0);
      SDL_JoystickSetVirtualAxis(p, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 32767); settle(); i = learn_step(0, o, sizeof(o)); expect("learn: trigger", i && !strcmp(o, "pad:righttrigger"), 1, 0); SDL_JoystickSetVirtualAxis(p, SDL_CONTROLLER_AXIS_TRIGGERRIGHT, -32768);
      SDL_JoystickSetVirtualAxis(p, 0, -32768); settle(); i = learn_step(0, o, sizeof(o)); expect("learn: stick", i && !strcmp(o, "pad:leftx-"), 1, 0); SDL_JoystickSetVirtualAxis(p, 0, 0);
      if ((f = fopen("d3input-test.ini", "w"))) {
          fputs("start=pad:y\ndeadzone=20\ncurve=20\nrange=50\nrumble=30\nforce=40\n", f); fclose(f); load("d3input-test.ini"); remove("d3input-test.ini");
          expect("file: dead zone, curve, range (x100)", (set.deadzone + set.curve + set.range) * 100, 270, 0.01); expect("file: rumble, force (x100)", (set.rumble + set.force) * 100, 70, 0.01);
          SDL_JoystickSetVirtualButton(p, SDL_CONTROLLER_BUTTON_Y, 1); settle(); expect("file: new button", local.buttons, 1u << B_START, 0); SDL_JoystickSetVirtualButton(p, SDL_CONTROLLER_BUTTON_Y, 0);
          load(NULL); set.curve = 1; set.deadzone = 0.1; set.range = set.rumble = set.force = 1; }
    }
    /* motor to rumble */
    for (i = 0; i < 600; i++) { motor_step(&m, i % 16 < 8 ? 0x1c : 0x1e, 0.002, &s, &k); if (i > 500 && s > mx) mx = s; } expect("held curve: no rumble (x100)", mx * 100, 0, 5); expect("held curve: force (x100)", m.force * 100, -87, 5);
    for (i = 0, mx = 0; i < 600; i++) { motor_step(&m, i % 100 < 50 ? 0x04 : 0x14, 0.002, &s, &k); if (i > 400 && k > mx) mx = k; } expect("rough ground: rumble (x100)", mx * 100, 45, 25);
    memset(&m, 0, sizeof(m)); motor_step(&m, 0, 0.002, &s, &k); motor_step(&m, 0x0f, 0.002, &s, &k); expect("hit: strong motor (x100)", s * 100, 98, 5);
    output(0, 1, 0.5); expect("rumble strong at device", got1, 65535, 0); expect("rumble weak at device", got2, 32767, 1); SDL_Delay(20); output(0, 0, 0); expect("rumble off at device", got1 + got2, 0, 0);
    drop(SDL_JoystickInstanceID(p)); SDL_JoystickDetachVirtual(pi);
    /* wheel: pedals resting at +1, reporting 0 before they are moved */
    SDL_zero(d); d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION; d.type = SDL_JOYSTICK_TYPE_WHEEL; d.naxes = 4; d.nbuttons = 20; d.nhats = 1; d.vendor_id = 0x4321; d.product_id = 0x1111; d.name = "Test wheel";
    wi = SDL_JoystickAttachVirtualEx(&d); add(wi); for (i = 0; i < MAXDEV; i++) if (dev[i].joy && !strcmp(SDL_JoystickName(dev[i].joy), "Test wheel")) w = dev[i].joy;
    if (!w) { printf("no virtual wheel\n"); return 1; }
    settle(); expect("wheel: untouched pedal", local.gas, 0, 0);
    SDL_JoystickSetVirtualAxis(w, 2, 32767); SDL_JoystickSetVirtualAxis(w, 3, 32767); settle(); expect("wheel: pedal released", local.gas, 0, 0);
    SDL_JoystickSetVirtualAxis(w, 2, -32768); settle(); expect("wheel: gas pressed", local.gas, 65535, 0); expect("wheel: brake released", local.brake, 0, 0);
    SDL_JoystickSetVirtualAxis(w, 0, -32768); settle(); expect("wheel: full left", local.steer, -32767, 1);
    expect("wheel: menu left and select", game_nav(), 4 | 16, 0);
    bind_(F_BUTTON + B_GEAR1, "joy:*:b12"); SDL_JoystickSetVirtualButton(w, 12, 1); settle(); expect("wheel: H shifter gear 1", local.buttons, 1u << B_GEAR1, 0);
    bind_(F_BUTTON + B_VIEW1, "joy:*:h0u"); SDL_JoystickSetVirtualHat(w, 0, SDL_HAT_UP); settle(); expect("wheel: hat", local.buttons, 1u << B_GEAR1 | 1u << B_VIEW1, 0);
    printf("%s\n", bad ? "FAILED" : "all ok"); return bad != 0;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : ""; int r = 0;
#ifndef _WIN32
    signal(SIGTERM, on_signal); signal(SIGINT, on_signal);
#else
    timeBeginPeriod(1);
#endif
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");      /* XInput instead: under Wine raw input delivers the triggers only, no sticks and no buttons */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1"); SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
    if (SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC | SDL_INIT_EVENTS)) { fprintf(stderr, "d3input: %s\n", SDL_GetError()); return 1; }
    load(!strcmp(mode, "run") && argc > 3 ? argv[3] : (!strcmp(mode, "monitor") || !strcmp(mode, "rumble")) && argc > 2 ? argv[2] : NULL);
    if (!strcmp(mode, "run") && argc > 2) r = run(argv[2], argc > 3 ? argv[3] : NULL);
    else if (!strcmp(mode, "list")) list();
    else if (!strcmp(mode, "learn")) r = learn(argc > 2 ? atof(argv[2]) : 8);
    else if (!strcmp(mode, "monitor")) monitor(argc > 3 ? atof(argv[3]) : 10);
    else if (!strcmp(mode, "rumble")) rumble_test();
    else if (!strcmp(mode, "selftest")) r = selftest();
    else { fprintf(stderr, "usage: d3input run SHM INI | list | learn SECONDS | monitor INI SECONDS | rumble INI | selftest\n"); r = 64; }
    SDL_Quit(); return r;
}
