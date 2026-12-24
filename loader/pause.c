/* Holds the game while the pause menu is open, and sets its volume.
 *
 * The main thread stands still inside Present then. The other threads of the game are held when they come back from a
 * blocking call: every such call in the import table goes through a wrapper with a gate. Clocks stop for the game, and
 * playing DirectSound buffers are stopped and started again. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <math.h>
#include <string.h>
#include "loader.h"

static void *hook_import(const char *dll, const char *name, int ordinal, void *fn)
{
    BYTE *b = (BYTE *)0x400000; IMAGE_NT_HEADERS32 *nt = (void *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *d = (void *)(b + nt->OptionalHeader.DataDirectory[1].VirtualAddress);
    for (; d->Name; d++) {
        DWORD *n = (DWORD *)(b + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk)), *f = (DWORD *)(b + d->FirstThunk);
        if (lstrcmpiA((char *)b + d->Name, dll)) continue;
        for (; *n; n++, f++) if (*n >> 31 ? (int)(*n & 0xffff) == ordinal : name && !strcmp((char *)b + *n + 2, name)) { void *old = (void *)*f; patch((DWORD)f, &fn, 4); return old; }
    }
    d3log("pause: import %s missing", name ? name : dll); return NULL;
}

/* ---- threads ---- */
static HANDLE go; static volatile LONG paused; static DWORD main_thread;      /* go: open while the game runs */
static void gate(void) { if (paused && GetCurrentThreadId() != main_thread) { DWORD e = GetLastError(); WaitForSingleObject(go, INFINITE); SetLastError(e); } }
#define GATED(name, decl, use) static DWORD(WINAPI *r_##name) decl; static DWORD WINAPI h_##name decl { DWORD r = r_##name use; gate(); return r; }
GATED(WaitForSingleObject, (HANDLE h, DWORD ms), (h, ms))
GATED(WaitForMultipleObjectsEx, (DWORD n, const HANDLE *h, BOOL all, DWORD ms, BOOL alert), (n, h, all, ms, alert))
GATED(SignalObjectAndWait, (HANDLE s, HANDLE h, DWORD ms, BOOL alert), (s, h, ms, alert))
GATED(SwitchToThread, (void), ())
GATED(select, (DWORD n, void *rd, void *wr, void *ex, void *t), (n, rd, wr, ex, t))
GATED(accept, (DWORD s, void *a, void *n), (s, a, n))
GATED(connect, (DWORD s, void *a, DWORD n), (s, a, n))
GATED(recv, (DWORD s, void *p, DWORD n, DWORD f), (s, p, n, f))
GATED(recvfrom, (DWORD s, void *p, DWORD n, DWORD f, void *a, void *l), (s, p, n, f, a, l))
GATED(WSAPoll, (void *p, DWORD n, DWORD ms), (p, n, ms))
static VOID(WINAPI *r_Sleep)(DWORD); static VOID WINAPI h_Sleep(DWORD ms) { r_Sleep(ms); gate(); }

/* ---- clock ---- */
static volatile LONGLONG clock_off, clock_stop; static LONGLONG qpf; static SRWLOCK clock_lock = SRWLOCK_INIT;      /* time spent in the menu; start of the pause */
static LONGLONG raw_clock(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static LONGLONG clock_shift(LONGLONG *t) { LONGLONG s; AcquireSRWLockShared(&clock_lock); *t = raw_clock(); s = clock_off + (clock_stop ? *t - clock_stop : 0); ReleaseSRWLockShared(&clock_lock); return s; }
static DWORD shift_ms(void) { LONGLONG t; return (DWORD)(clock_shift(&t) * 1000 / qpf); }
static DWORD WINAPI h_timeGetTime(void) { return timeGetTime() - shift_ms(); }
static DWORD WINAPI h_GetTickCount(void) { return GetTickCount() - shift_ms(); }
static BOOL WINAPI h_QPC(LARGE_INTEGER *o) { LONGLONG t, s = clock_shift(&t); o->QuadPart = t - s; return TRUE; }

/* ---- sound ----
 * One reference of our own keeps every buffer in the list valid. Buffers the game has released are dropped with the
 * next picture. The volume of the options comes on top of the one the game sets. */
#define MAXBUF 256
typedef struct { IDirectSoundBuffer *b; LONG own; DWORD resume; } sound;
static sound list[MAXBUF]; static int count; static CRITICAL_SECTION cs; static LONG volume;      /* hundredths of a decibel */
static struct { void **vt; HRESULT(WINAPI *get)(IDirectSoundBuffer *, LONG *), (WINAPI *set)(IDirectSoundBuffer *, LONG); } tables[4]; static int ntables;
static int table(IDirectSoundBuffer *b) { int i; for (i = 0; i < ntables - 1 && tables[i].vt != *(void ***)b; i++) {} return i; }
static sound *find(IDirectSoundBuffer *b) { int i; for (i = 0; i < count; i++) if (list[i].b == b) return &list[i]; return NULL; }
static HRESULT apply(sound *s) { LONG v = volume + s->own; return tables[table(s->b)].set(s->b, v < DSBVOLUME_MIN ? DSBVOLUME_MIN : v); }
static HRESULT WINAPI h_SetVolume(IDirectSoundBuffer *b, LONG v)
{
    sound *s; HRESULT hr; EnterCriticalSection(&cs); s = find(b);
    if (!s) hr = tables[table(b)].set(b, v); else if (v > 0 || v < DSBVOLUME_MIN) hr = DSERR_INVALIDPARAM; else { s->own = v; hr = apply(s); }
    LeaveCriticalSection(&cs); return hr;
}
static HRESULT WINAPI h_GetVolume(IDirectSoundBuffer *b, LONG *v)
{
    sound *s; HRESULT hr = DS_OK; EnterCriticalSection(&cs); s = find(b); if (s && v) *v = s->own; else hr = tables[table(b)].get(b, v); LeaveCriticalSection(&cs); return hr;
}
static void track(IDirectSoundBuffer *b, LONG own)
{
    void **vt = *(void ***)b; DWORD old; int i; EnterCriticalSection(&cs);
    for (i = 0; i < ntables && tables[i].vt != vt; i++) {}
    if (i == ntables && i < 4 && VirtualProtect(vt, 64, PAGE_READWRITE, &old)) { tables[i].vt = vt; tables[i].get = vt[6]; tables[i].set = vt[15]; ntables++; vt[6] = h_GetVolume; vt[15] = h_SetVolume; VirtualProtect(vt, 64, old, &old); i = 0; }
    if (i < ntables && count < MAXBUF) { sound *s = &list[count++]; IDirectSoundBuffer_AddRef(b); s->b = b; s->own = own; s->resume = 0; apply(s); } else d3log("pause: sound buffer not tracked");
    LeaveCriticalSection(&cs);
}
static HRESULT(WINAPI *r_create)(IDirectSound8 *, const DSBUFFERDESC *, IDirectSoundBuffer **, IUnknown *), (WINAPI *r_dup)(IDirectSound8 *, IDirectSoundBuffer *, IDirectSoundBuffer **), (WINAPI *r_dsc)(const GUID *, IDirectSound8 **, IUnknown *);
static HRESULT WINAPI h_create(IDirectSound8 *ds, const DSBUFFERDESC *d, IDirectSoundBuffer **out, IUnknown *u)
{
    DSBUFFERDESC v = { 0 }; HRESULT hr; if (!d || !out || d->dwSize > sizeof(v) || d->dwFlags & DSBCAPS_PRIMARYBUFFER) return r_create(ds, d, out, u);
    memcpy(&v, d, d->dwSize); v.dwFlags |= DSBCAPS_CTRLVOLUME; hr = r_create(ds, &v, out, u); if (SUCCEEDED(hr)) track(*out, 0);
    return hr;
}
static HRESULT WINAPI h_dup(IDirectSound8 *ds, IDirectSoundBuffer *b, IDirectSoundBuffer **out)
{
    LONG own = 0; HRESULT hr = r_dup(ds, b, out); if (SUCCEEDED(hr)) { h_GetVolume(b, &own); track(*out, own); }
    return hr;
}
static HRESULT WINAPI h_dsc(const GUID *g, IDirectSound8 **out, IUnknown *u)
{
    HRESULT hr = r_dsc(g, out, u); DWORD old; void **vt; d3log("DirectSoundCreate8 -> %08lx", hr);
    if (SUCCEEDED(hr) && (vt = *(void ***)*out)[3] != (void *)h_create && VirtualProtect(vt, 32, PAGE_READWRITE, &old)) { r_create = vt[3]; r_dup = vt[5]; vt[3] = h_create; vt[5] = h_dup; VirtualProtect(vt, 32, old, &old); }
    return hr;
}
void sound_frame(void)      /* once per picture */
{
    int i; EnterCriticalSection(&cs);
    for (i = 0; i < count; i++) { IDirectSoundBuffer_AddRef(list[i].b); if (IDirectSoundBuffer_Release(list[i].b) == 1) { IDirectSoundBuffer_Stop(list[i].b); IDirectSoundBuffer_Release(list[i].b); list[i--] = list[--count]; } }
    LeaveCriticalSection(&cs);
}
void sound_volume(int percent)
{
    int i; EnterCriticalSection(&cs); volume = percent <= 0 ? DSBVOLUME_MIN : (LONG)(2000 * log10(percent / 100.)); for (i = 0; i < count; i++) apply(&list[i]);
    LeaveCriticalSection(&cs);
}
static void sound_hold(int on)
{
    int i; EnterCriticalSection(&cs);
    for (i = 0; i < count; i++) {
        sound *s = &list[i]; DWORD st = 0;
        if (on) { IDirectSoundBuffer_GetStatus(s->b, &st); s->resume = st & DSBSTATUS_PLAYING ? st : 0; if (s->resume) IDirectSoundBuffer_Stop(s->b); }
        else if (s->resume) { IDirectSoundBuffer_Play(s->b, 0, 0, s->resume & DSBSTATUS_LOOPING ? DSBPLAY_LOOPING : 0); s->resume = 0; }
    }
    LeaveCriticalSection(&cs);
}

/* ---- main thread only ---- */
void game_pause(int on)
{
    if (on == paused) return;
    if (on) { main_thread = GetCurrentThreadId(); ResetEvent(go); InterlockedExchange(&paused, 1); Sleep(20) /* the others arrive at the gate */; AcquireSRWLockExclusive(&clock_lock); clock_stop = raw_clock(); ReleaseSRWLockExclusive(&clock_lock); sound_hold(1); }
    else { AcquireSRWLockExclusive(&clock_lock); clock_off += raw_clock() - clock_stop; clock_stop = 0; ReleaseSRWLockExclusive(&clock_lock); sound_hold(0); InterlockedExchange(&paused, 0); SetEvent(go); }
}
void pause_init(void)
{
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); qpf = f.QuadPart; InitializeCriticalSection(&cs); go = CreateEventA(NULL, TRUE, TRUE, NULL);
#define K(n) r_##n = hook_import("KERNEL32.dll", #n, 0, h_##n)
#define W(n, o) r_##n = hook_import("WS2_32.dll", #n, o, h_##n)
    K(WaitForSingleObject); K(WaitForMultipleObjectsEx); K(SignalObjectAndWait); K(SwitchToThread); K(Sleep); W(accept, 1); W(connect, 4); W(recv, 16); W(recvfrom, 17); W(select, 18); W(WSAPoll, -1);
    hook_import("KERNEL32.dll", "GetTickCount", 0, h_GetTickCount); hook_import("KERNEL32.dll", "QueryPerformanceCounter", 0, h_QPC); hook_import("WINMM.dll", "timeGetTime", 0, h_timeGetTime);
    r_dsc = hook_import("DSOUND.dll", NULL, 11, h_dsc);
}
