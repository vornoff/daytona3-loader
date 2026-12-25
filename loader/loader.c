/* Daytona Championship USA loader: dinput8.dll proxy, loaded by Daytona.exe through its normal import table.
 *   - replaces the cabinet I/O (joystick poll, wheel motor output) by the shared state of the input program
 *   - renders at any resolution and paces the game to its 60 logic steps per second
 * The EXE on disk is never changed; every patch site is compared with the expected bytes first (DllMain).
 * Settings: d3loader.ini in the working folder. Log: d3loader.log. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

static FILE *logf_; static CRITICAL_SECTION log_cs;
void d3log(const char *fmt, ...)
{
    va_list a; if (!logf_) return;
    EnterCriticalSection(&log_cs);
    va_start(a, fmt); fprintf(logf_, "%8lu ", (unsigned long)GetTickCount()); vfprintf(logf_, fmt, a); fputc('\n', logf_); fflush(logf_); va_end(a);
    LeaveCriticalSection(&log_cs);
}

/* ---- settings ---- */
struct d3cfg cfg;
static int ini(const char *key, int def) { return GetPrivateProfileIntA("Loader", key, def, ".\\d3loader.ini"); }
static void load_cfg(void)
{
    cfg.width = ini("Width", 0); cfg.height = ini("Height", 0);
    cfg.fullscreen = ini("Fullscreen", 1); cfg.vsync = ini("VSync", 0); cfg.limiter = ini("Limiter", 1); cfg.diag = ini("Diag", 0); cfg.fps_set = ini("FPS", 60); cfg.vrr = ini("VRR", 0); cfg.peak = ini("Peak", 0);
    if (cfg.width < 640 || cfg.height < 360 || cfg.width > 16384 || cfg.height > 16384) {     /* 0 = desktop resolution */
        DEVMODEA dm; memset(&dm, 0, sizeof(dm)); dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm) && dm.dmPelsWidth) { cfg.width = dm.dmPelsWidth; cfg.height = dm.dmPelsHeight; }
        else { cfg.width = 1920; cfg.height = 1080; }
    }
}

/* ---- code patches ---- */
int patch(DWORD va, const void *data, int n)
{
    DWORD old; if (!VirtualProtect((void *)va, n, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy((void *)va, data, n); VirtualProtect((void *)va, n, old, &old); FlushInstructionCache(GetCurrentProcess(), (void *)va, n); return 1;
}
static int check(DWORD va, const char *hex)
{
    const unsigned char *p = (const unsigned char *)va;
    for (; hex[0]; hex += 2, p++) { char b[3] = { hex[0], hex[1], 0 }; if (*p != (unsigned char)strtoul(b, NULL, 16)) { d3log("unexpected byte at %p", (void *)p); return 0; } }
    return 1;
}
/* Code the loader builds on, "address=bytes;". Everything else in the EXE may differ (other patches, other data).
 * The launcher reads this list from the DLL to check the EXE before the start (check_game in core.py). */
static const char sites[] = "D3SITES:"
    "47cdf0=558bec81eca0000000a1f8085701;529570=558bec83ec54a1f8085701;518ea0=a140015b0185c074048a4038c3;42b339=68380400006880070000;"
    "4dbb52=68380400006880070000;517b70=558bec51db0598915101;517b90=558bec51db059c915101;7aa620=558bec8b450c;"
    "4fe710=e8cb290800e846590200e8110a0200;730911=e8ba9d0700;6b62e6=0f8560010000;4dc5b3=e8681f0200;525586=c7442404398ee33f;"
    "731478=f30f1086a8000000;42afc2=c787a465000000050000c787a865000038040000;43fc5d=f30f5e0578e14601;444116=f30f590d78e14601;"
    "560ed0=a1788c620185c074048a400bc3;444141=f30f590d74e14601;";
static int check_sites(void)
{
    const char *p = sites + 8; char *e; int ok = 1;
    while (*p) { DWORD va = strtoul(p, &e, 16); char hex[64]; int n = strcspn(++e, ";"); memcpy(hex, e, n); hex[n] = 0; ok &= check(va, hex); p = e + n + 1; }
    return ok;
}
void jump(DWORD va, void *target) { unsigned char j[5] = { 0xE9 }; *(DWORD *)(j + 1) = (DWORD)target - va - 5; patch(va, j, 5); }

/* ---- shared state ---- */
static d3_shared dummy; d3_shared *shm = &dummy;
static void shm_open_(void)
{
    HANDLE f = CreateFileA(D3_SHM_FILE, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS, 0, NULL), m;
    void *p;
    if (f == INVALID_HANDLE_VALUE) { d3log("cannot open %s (%lu)", D3_SHM_FILE, GetLastError()); return; }
    m = CreateFileMappingA(f, NULL, PAGE_READWRITE, 0, sizeof(d3_shared), NULL);
    p = m ? MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(d3_shared)) : NULL;
    if (!p) { d3log("cannot map %s (%lu)", D3_SHM_FILE, GetLastError()); return; }
    shm = p; shm->quit = 0; shm->version = D3_SHM_VERSION; shm->magic = D3_SHM_MAGIC;
}

/* ---- joystick poll (replaces 0x47cdf0, thiscall) ----
 * State object of the game: +4 player index, +0x10 newly pressed, +0x20 released, +0x30 held (110 button bits each),
 * +0x40 steering 0..0xff00 (centre 0x7f00), +0x44 accelerator, +0x48 brake (0..0xff00). */
typedef struct { unsigned char valid, pad[3]; DWORD index, map, pad2; DWORD pressed[4], released[4], held[4]; int axis[16]; } pad_state;
static const unsigned char button_id[B_QUIT] = { 2, 3, 4, 5, 6, 7, 8, 9, 10, 14, 13 };
static void __fastcall poll_pad(pad_state *s)
{
    static DWORD last; DWORD prev[4], b, edge; int i;
    memcpy(prev, s->held, 16); memset(s->held, 0, 16);
    if ((DWORD)s == 0x1584220) {                          /* player 1; the second object is never used */
        s->valid = 1;
        b = shm->buttons; edge = b & ~last; last = b; shm->game_alive++;
        for (i = 0; i < B_QUIT; i++) {
            /* sequential shifting: the game shifts on every step while the bit is set, so it gets one step per press */
            DWORD on = (i == B_UP || i == B_DOWN) ? edge : b;
            if (on & (1u << i)) s->held[button_id[i] >> 5] |= 1u << (button_id[i] & 31);
        }
        i = shm->steer; s->axis[0] = 0x7f00 + (i < 0 ? -(-i * 0x7f00 / 32767) : i * 0x8000 / 32767);
        s->axis[1] = shm->gas * 0xff / 0x100; s->axis[2] = shm->brake * 0xff / 0x100;
        if (b & (1u << B_QUIT)) { d3log("quit requested"); shm->quit = 1; ExitProcess(0); }
    }
    for (i = 0; i < 4; i++) { s->pressed[i] = s->held[i] & ~prev[i]; s->released[i] = prev[i] & ~s->held[i]; }
}

/* ---- wheel motor (replaces 0x529570, thiscall with one stack argument) ---- */
static void __fastcall motor_out(unsigned char *obj, void *edx, DWORD v)
{
    (void)edx; v &= 0x1f; shm->effect = obj[0xb];
    if (cfg.diag && v != shm->motor) d3log("motor %02lx effect %02x", v, obj[0xb]);
    shm->motor = v; shm->motor_count++;
}

/* ---- keyboard for the input program ---- */
static DWORD WINAPI key_thread(void *p)
{
    (void)p;
    for (;; Sleep(4)) {
        DWORD pid = 0, k[8] = { 0 }; int i; GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        if (pid == GetCurrentProcessId()) { for (i = 1; i < 255; i++) if (GetAsyncKeyState(i) & 0x8000) k[i >> 5] |= 1u << (i & 31); shm->focus = 1; }
        else shm->focus = 0;
        for (i = 0; i < 8; i++) shm->keys[i] = k[i];
    }
    return 0;
}

/* ---- DirectInput proxy ---- */
typedef HRESULT(WINAPI *di8_t)(HINSTANCE, DWORD, const void *, void **, void *);
__declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE i, DWORD v, const void *iid, void **out, void *outer)
{
    static di8_t real;
    if (!real) {
        char path[MAX_PATH + 16]; GetSystemDirectoryA(path, MAX_PATH); lstrcatA(path, "\\dinput8.dll");
        real = (di8_t)(void *)GetProcAddress(LoadLibraryA(path), "DirectInput8Create"); if (!real) return E_FAIL;
    }
    return real(i, v, iid, out, outer);
}

static void at_exit(void) { shm->quit = 1; }
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void *res)
{
    (void)res;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst); SetProcessDPIAware(); InitializeCriticalSection(&log_cs); logf_ = fopen("d3loader.log", "w");
        load_cfg(); d3log("Daytona loader, render size %dx%d, fullscreen %d, limiter %d, vsync %d", cfg.width, cfg.height, cfg.fullscreen, cfg.limiter, cfg.vsync);
        if ((DWORD)GetModuleHandleA(NULL) != 0x400000 || !check_sites()) { d3log("unknown EXE version, nothing patched"); return TRUE; }
        shm_open_(); atexit(at_exit);
        jump(0x47cdf0, poll_pad); jump(0x529570, motor_out);
        /* "is a cabinet wheel connected": without one the selection menus ignore the steering and read XInput pads instead */
        patch(0x518ea0, "\xb0\x01\xc3", 3);
        /* "-t" (test menu) skips the setup of the cabinet link and then waits for it forever: take the normal way */
        if (strstr(GetCommandLineA(), " -t") && check(0x5ba861, "84c0740e")) patch(0x5ba863, "\xeb", 1);
        pause_init(); opt_init(); video_init();
        CreateThread(NULL, 0, key_thread, NULL, 0, NULL);
    } else if (reason == DLL_PROCESS_DETACH) { shm->quit = 1; d3log("exit"); }
    return TRUE;
}
