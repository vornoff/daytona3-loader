/* Save states: the whole game (memory, threads, open files, Direct3D and sound objects) is stored and put back.
 *
 * The game runs inside this process, so a state is a copy of everything the game can see, taken while it stands still:
 *   memory   all heap memory of the game comes from an arena of our own (IAT hooks below). The arena, the big blocks of
 *            the engine and the data section are written to a file and read back to the same addresses.
 *   threads  every blocking call of the game runs through wait_stub. The registers are on the stack of the thread then,
 *            and the call itself is made on a private stack. A thread in such a call can be moved to any earlier one by
 *            restoring its stack and returning through the old frame. "Gate": threads that wake up are held there.
 *   objects  Direct3D and sound objects get one reference more, so they survive as long as a state needs them; the
 *            number of references the game holds is part of the state. Handles that the game closes stay open likewise.
 *   clock    timeGetTime, GetTickCount and QueryPerformanceCounter continue at the stored time.
 * A state is valid until the game ends. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

/* ---- import table ---- */
static DWORD *import(const char *dll, const char *name, int ordinal)
{
    BYTE *b = (BYTE *)0x400000; IMAGE_NT_HEADERS32 *nt = (void *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *d = (void *)(b + nt->OptionalHeader.DataDirectory[1].VirtualAddress);
    for (; d->Name; d++) {
        DWORD *n = (DWORD *)(b + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk)), *f = (DWORD *)(b + d->FirstThunk);
        if (lstrcmpiA((char *)b + d->Name, dll)) continue;
        for (; *n; n++, f++) if (*n >> 31 ? (int)(*n & 0xffff) == ordinal : name && !strcmp((char *)b + *n + 2, name)) return f;
    }
    return NULL;
}
static void *hook_import(const char *dll, const char *name, int ordinal, void *fn)
{
    DWORD *p = import(dll, name, ordinal); void *old; if (!p) { d3log("state: import %s missing", name ? name : dll); return NULL; }
    old = (void *)*p; patch((DWORD)p, &fn, 4); return old;
}

/* ---- arena ----
 * Boundary tag allocator with 16 size classes per power of two. Chunk: size (multiple of 16, bit 0 used, bit 1 the chunk
 * before is used), requested size, payload (16 byte aligned). Free chunks hold their list links and their size at the
 * end. The control block lies in the first segment, so it is restored together with the memory it describes. */
#define SEG (256u << 20)
#define MAXSEG 4
#define BIG (32u << 20)
typedef struct chunk { DWORD size, req; struct chunk *next, *prev; } chunk;
typedef struct { int nseg; BYTE *seg[MAXSEG], *top[MAXSEG]; DWORD map[32]; chunk *bin[32][16]; DWORD live, count; } arena;
static arena *A; static BYTE *committed[MAXSEG]; static CRITICAL_SECTION heap_cs;      /* committed: not restored, only grows */
static struct { BYTE *base; DWORD size, used; } big[64]; static int nbig;                 /* large blocks of the engine */

static int in_arena(const void *p) { int i; for (i = 0; i < A->nseg; i++) if ((DWORD)p - (DWORD)A->seg[i] < SEG) return 1; return 0; }
static int add_segment(void)
{
    int i = A ? A->nseg : 0; BYTE *p; if (i == MAXSEG) return 0;
    for (p = committed[i] ? committed[i] - ((DWORD)committed[i] & (SEG - 1)) : NULL; !p;) { p = VirtualAlloc(NULL, SEG, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE); if (!p) return 0; break; }
    if (!committed[i]) { if (!VirtualAlloc(p, 1 << 20, MEM_COMMIT, PAGE_READWRITE)) return 0; committed[i] = p + (1 << 20); }
    if (!A) { A = (arena *)p; A->seg[0] = p; A->top[0] = p + ((sizeof(arena) + 31) & ~15u) + 8; } else { A->seg[i] = p; A->top[i] = p + 8; }
    ((chunk *)A->top[i])->size = 2; A->nseg = i + 1; return 1;
}
static void bins(DWORD size, int *f, int *s) { int l = 31 - __builtin_clz(size); *f = l; *s = (size >> (l - 4)) & 15; }
static void link_(chunk *c) { int f, s; bins(c->size & ~15u, &f, &s); c->prev = NULL; c->next = A->bin[f][s]; if (c->next) c->next->prev = c; A->bin[f][s] = c; A->map[f] |= 1u << s; }
static void unlink_(chunk *c)
{
    int f, s; bins(c->size & ~15u, &f, &s); if (c->next) c->next->prev = c->prev;
    if (c->prev) c->prev->next = c->next; else if (!(A->bin[f][s] = c->next)) A->map[f] &= ~(1u << s);
}
#define NEXT(c, n) ((chunk *)((BYTE *)(c) + (n)))
static void *a_alloc(DWORD req)
{
    DWORD n = req < 8 ? 32 : (req + 8 + 15) & ~15u, r, m; int f, s, i; chunk *c = NULL;
    if (req > SEG - (1 << 20)) return NULL;
    if (n < 32) n = 32;
    r = n + (1u << (27 - __builtin_clz(n))) - 1;       /* every chunk of the class found is large enough */
    bins(r, &f, &s); m = A->map[f] & (~0u << s);
    while (!m && ++f < 32) m = A->map[f];
    if (m) { c = A->bin[f][__builtin_ctz(m)]; unlink_(c); }
    else {
        for (i = 0; ; i++) {
            if (i == A->nseg && !add_segment()) return NULL;
            c = (chunk *)A->top[i]; if ((DWORD)((BYTE *)c - A->seg[i]) + n + 32 > SEG) continue;      /* a segment may end at 4 GB */
            while ((DWORD)((BYTE *)c - A->seg[i]) + n + 32 > (DWORD)(committed[i] - A->seg[i])) {
                DWORD g = SEG - (DWORD)(committed[i] - A->seg[i]); if (g > (4u << 20)) g = 4u << 20;
                if (!VirtualAlloc(committed[i], g, MEM_COMMIT, PAGE_READWRITE)) return NULL;
                committed[i] += g;
            }
            c->size = n | (c->size & 2) | 1; A->top[i] = (BYTE *)c + n; ((chunk *)A->top[i])->size = 2; break;
        }
        c->req = req; A->live += n; A->count++; return &c->next;
    }
    r = c->size & ~15u;
    if (r >= n + 32) { chunk *q = NEXT(c, n); q->size = (r - n) | 2; *(DWORD *)((BYTE *)c + r - 4) = r - n; link_(q); c->size = n | (c->size & 2); r = n; }      /* the chunk behind stays "before is free" */
    else NEXT(c, r)->size |= 2;
    c->size |= 1; c->req = req; A->live += r; A->count++; return &c->next;
}
static int is_top(chunk *c) { int i; for (i = 0; i < A->nseg; i++) if ((BYTE *)c == A->top[i]) return i + 1; return 0; }
static void a_free(void *p)
{
    chunk *c = (chunk *)((BYTE *)p - 8), *q; DWORD n = c->size & ~15u; int t;
    if (!(c->size & 1)) { d3log("state: double free %p", p); return; }
    A->live -= n; A->count--;
    if (!(c->size & 2)) { DWORD b = *(DWORD *)((BYTE *)c - 4); c = (chunk *)((BYTE *)c - b); unlink_(c); n += b; }
    q = NEXT(c, (n));
    if ((t = is_top(q))) { c->size = (c->size & 2); A->top[t - 1] = (BYTE *)c; return; }
    if (!(q->size & 1)) { unlink_(q); n += q->size & ~15u; q = NEXT(c, n); if ((t = is_top(q))) { c->size &= 2; A->top[t - 1] = (BYTE *)c; return; } }
    c->size = n | (c->size & 2); *(DWORD *)((BYTE *)c + n - 4) = n; q->size &= ~2u; link_(c);
}
#define LOCK EnterCriticalSection(&heap_cs)
#define UNLOCK LeaveCriticalSection(&heap_cs)
static LPVOID(WINAPI *r_HeapAlloc)(HANDLE, DWORD, SIZE_T); static BOOL(WINAPI *r_HeapFree)(HANDLE, DWORD, LPVOID); static LPVOID(WINAPI *r_HeapReAlloc)(HANDLE, DWORD, LPVOID, SIZE_T);
static SIZE_T(WINAPI *r_HeapSize)(HANDLE, DWORD, LPCVOID); static LPVOID(WINAPI *r_VirtualAlloc)(LPVOID, SIZE_T, DWORD, DWORD); static BOOL(WINAPI *r_VirtualFree)(LPVOID, SIZE_T, DWORD);
static LPVOID WINAPI h_HeapAlloc(HANDLE h, DWORD fl, SIZE_T n)
{
    void *p; (void)h; LOCK; p = a_alloc(n); UNLOCK; if (p && fl & HEAP_ZERO_MEMORY) memset(p, 0, n);
    if (!p) { d3log("state: out of memory, %lu bytes", (DWORD)n); SetLastError(ERROR_NOT_ENOUGH_MEMORY); }
    return p;
}
static BOOL WINAPI h_HeapFree(HANDLE h, DWORD fl, LPVOID p) { if (!p) return TRUE; if (!in_arena(p)) return r_HeapFree(h, fl, p); LOCK; a_free(p); UNLOCK; return TRUE; }
static SIZE_T WINAPI h_HeapSize(HANDLE h, DWORD fl, LPCVOID p) { return in_arena(p) ? ((chunk *)((BYTE *)p - 8))->req : r_HeapSize(h, fl, p); }
static LPVOID WINAPI h_HeapReAlloc(HANDLE h, DWORD fl, LPVOID p, SIZE_T n)
{
    chunk *c = (chunk *)((BYTE *)p - 8); DWORD old; void *q; if (!in_arena(p)) return r_HeapReAlloc(h, fl, p, n);
    old = c->req;
    if (n + 8 <= (c->size & ~15u)) { c->req = n; if (n > old && fl & HEAP_ZERO_MEMORY) memset((BYTE *)p + old, 0, n - old); return p; }
    if (fl & HEAP_REALLOC_IN_PLACE_ONLY || !(q = h_HeapAlloc(h, fl, n))) return NULL;
    memcpy(q, p, old < n ? old : n); h_HeapFree(h, 0, p); return q;
}
static LPVOID WINAPI h_VirtualAlloc(LPVOID a, SIZE_T n, DWORD t, DWORD prot)
{
    int i, b = -1; if (a || !(t & MEM_COMMIT) || prot != PAGE_READWRITE) { d3log("state: VirtualAlloc %p %lu %lx %lx", a, (DWORD)n, t, prot); return r_VirtualAlloc(a, n, t, prot); }
    if (n < 65536) return h_HeapAlloc(NULL, HEAP_ZERO_MEMORY, n);
    n = (n + 65535) & ~65535u; LOCK;
    for (i = 0; i < nbig; i++) if (!big[i].used && big[i].size >= n && (b < 0 || big[i].size < big[b].size)) b = i;
    if (b >= 0) { big[b].used = 1; UNLOCK; memset(big[b].base, 0, big[b].size); return big[b].base; }
    if (nbig < 64 && (a = r_VirtualAlloc(NULL, n, t, prot))) { big[nbig].base = a; big[nbig].size = n; big[nbig++].used = 1; if (cfg.diag) d3log("state: block %d at %p, %lu KB", nbig, a, (DWORD)n >> 10); }
    UNLOCK; return a;
}
static BOOL WINAPI h_VirtualFree(LPVOID a, SIZE_T n, DWORD t)
{
    int i; if (in_arena(a)) return h_HeapFree(NULL, 0, a);
    LOCK; for (i = 0; i < nbig; i++) if (big[i].base == a) { big[i].used = 0; UNLOCK; return TRUE; }
    UNLOCK; return r_VirtualFree(a, n, t);
}

/* ---- threads ---- */
enum { W_PARK, W_SINGLE, W_MULTI, W_SIGNAL, W_SLEEP, W_SWITCH, W_ENTER, W_SELECT, W_ACCEPT, W_RECV, W_RECVFROM, W_POLL, W_CONNECT, W_EXIT, W_SUSPEND, W_COUNT };
static const BYTE nargs[W_COUNT] = { 0, 2, 5, 4, 1, 0, 1, 5, 3, 4, 6, 3, 3, 0, 1 };
__attribute__((used)) static void *real[W_COUNT];
typedef struct frame { DWORD fs0, edi, esi, ebx, ebp, idx, ret, a[1]; } frame;
typedef struct slot {
    BYTE *stack; DWORD base, limit; BYTE *low; DWORD *out;           /* used by wait_stub, keep the order */
    volatile LONG parked; frame *f; int done; DWORD result, err;
    frame *volatile nf; int ndone; DWORD nresult, nerr;              /* where to go on after a load */
    volatile LONG zombie; HANDLE kick; DWORD tid; BYTE *teb; LPTHREAD_START_ROUTINE fn; void *arg; int dead, kept; volatile LONG asleep; HANDLE wake; HANDLE handle;      /* kept: ended, but a state needs it */
} slot;
#define MAXSLOT 96
static slot slots[MAXSLOT]; static volatile LONG nslots; __attribute__((used)) static DWORD tls_off; static DWORD tls_index;
static volatile LONG gate; static HANDLE park_done; static DWORD game_tls[2];

#define KICKED 0xDEAD0001u      /* woken by us */
#define HELD 0xDEAD0002u        /* gave up because the gate is closed */
static DWORD any(slot *s, HANDLE *h, DWORD n, DWORD ms, BOOL alert) { DWORD r; h[n] = s->kick; r = WaitForMultipleObjectsEx(n + 1, h, FALSE, ms, alert); return r == n ? KICKED : r; }
static DWORD do_wait(slot *s, frame *f)
{
    DWORD *a = f->a, r; HANDLE h[64];
    switch (f->idx & 255) {
    case W_PARK: h[0] = park_done; return any(s, h, 1, INFINITE, FALSE);
    case W_SINGLE: h[0] = (HANDLE)a[0]; if (a[1]) for (r = 0; r < (DWORD)nslots; r++) if (slots[r].kept && slots[r].handle == h[0]) return 0;
        return a[1] ? any(s, h, 1, a[1], FALSE) : WaitForSingleObject(h[0], 0);
    case W_SIGNAL:
        if (!(f->idx & 256)) { f->idx |= 256; if (!SetEvent((HANDLE)a[0]) && !ReleaseSemaphore((HANDLE)a[0], 1, NULL)) ReleaseMutex((HANDLE)a[0]); }
        h[0] = (HANDLE)a[1]; return any(s, h, 1, a[2], a[3]);
    case W_MULTI:
        if (a[0] > 63) return WAIT_FAILED;
        memcpy(h, (void *)a[1], a[0] * 4);
        if (!a[2] || a[0] == 1) return any(s, h, a[0], a[3], a[4]);
        for (r = 0; ; r += 5) { DWORD x = WaitForMultipleObjectsEx(a[0], h, TRUE, a[3] - r < 5 ? a[3] - r : 5, a[4]); if (x != WAIT_TIMEOUT || a[3] - r <= 5 || s->nf) return x; }
    case W_SLEEP: if (a[0] < 2) { Sleep(a[0]); return 0; } return WaitForSingleObject(s->kick, a[0]) == WAIT_OBJECT_0 ? KICKED : 0;
    case W_SWITCH: return SwitchToThread();
    case W_ENTER: for (r = 0; !TryEnterCriticalSection((CRITICAL_SECTION *)a[0]); r++) { if (s->nf) return 0; if (r < 50) YieldProcessor(); else if (r < 2000) SwitchToThread(); else Sleep(1); if (gate) return HELD; } return 0;
    case W_SELECT: return ((DWORD(WINAPI *)(DWORD, DWORD, DWORD, DWORD, DWORD))real[W_SELECT])(a[0], a[1], a[2], a[3], a[4]);
    case W_ACCEPT: return ((DWORD(WINAPI *)(DWORD, DWORD, DWORD))real[W_ACCEPT])(a[0], a[1], a[2]);
    case W_RECV: return ((DWORD(WINAPI *)(DWORD, DWORD, DWORD, DWORD))real[W_RECV])(a[0], a[1], a[2], a[3]);
    case W_RECVFROM: return ((DWORD(WINAPI *)(DWORD, DWORD, DWORD, DWORD, DWORD, DWORD))real[W_RECVFROM])(a[0], a[1], a[2], a[3], a[4], a[5]);
    case W_CONNECT: return ((DWORD(WINAPI *)(DWORD, DWORD, DWORD))real[W_CONNECT])(a[0], a[1], a[2]);
    case W_SUSPEND: ResetEvent(s->wake); InterlockedExchange(&s->asleep, 1); h[0] = s->wake; return any(s, h, 1, INFINITE, FALSE);
    case W_EXIT: return any(s, h, 0, INFINITE, FALSE);
    case W_POLL: return ((DWORD(WINAPI *)(DWORD, DWORD, DWORD))real[W_POLL])(a[0], a[1], a[2]);
    }
    return 0;
}
/* Runs on the private stack; returns the frame to go on with. "parked" is set whenever the thread touches nothing of the
 * game: during the blocking call and while it is held at the gate afterwards. */
__attribute__((used)) static frame *__cdecl wait_handler(slot *s, frame *f)
{
    DWORD *to, r; int park; s->done = 0;
    for (;;) {
        s->f = f; park = (f->idx & 255) == W_PARK; InterlockedExchange(&s->parked, 1);
        if (!s->done && !s->nf) {
            do { r = do_wait(s, f); s->err = GetLastError(); } while (r == KICKED && !s->nf);
            if (!s->nf && r != HELD) { s->result = r; s->done = 1; }
        }
        for (;;) {
            if (s->nf) { f = s->nf; s->done = s->ndone; s->result = s->nresult; s->err = s->nerr; ResetEvent(s->kick); InterlockedExchangePointer((void **)&s->nf, NULL); break; }
            if (s->done) {
                InterlockedExchange(&s->parked, 0);
                if ((!gate || park) && !s->zombie) {
                    r = f->ret; to = f->a + nargs[f->idx & 255]; to[-1] = r; to[-2] = s->result; s->out = to - 2; SetLastError(s->err); return f;
                }
                InterlockedExchange(&s->parked, 1);
            } else if (!gate && !s->zombie) break;
            WaitForSingleObject(s->kick, s->zombie ? 200 : 10);
        }
    }
}
__attribute__((naked, used)) static void wait_stub(void)
{
    __asm__("pushl %ebp\n\t pushl %ebx\n\t pushl %esi\n\t pushl %edi\n\t pushl %fs:0\n\t movl _tls_off,%ecx\n\t movl %fs:(%ecx),%esi\n\t movl %esp,%edi\n\t testl %esi,%esi\n\t jz 1f\n\t"
            "movl %fs:4,%eax\n\t movl %eax,4(%esi)\n\t movl %fs:8,%eax\n\t movl %eax,8(%esi)\n\t movl (%esi),%esp\n\t movl %esp,%fs:4\n\t movl 12(%esi),%eax\n\t movl %eax,%fs:8\n\t"
            "pushl %edi\n\t pushl %esi\n\t call _wait_handler\n\t movl 16(%esi),%ecx\n\t movl 4(%esi),%edx\n\t movl %edx,%fs:4\n\t movl 8(%esi),%edx\n\t movl %edx,%fs:8\n\t"
            "movl (%eax),%edx\n\t movl %edx,%fs:0\n\t movl 4(%eax),%edi\n\t movl 8(%eax),%esi\n\t movl 12(%eax),%ebx\n\t movl 16(%eax),%ebp\n\t movl %ecx,%esp\n\t popl %eax\n\t ret\n"
            "1: addl $4,%esp\n\t popl %edi\n\t popl %esi\n\t popl %ebx\n\t popl %ebp\n\t popl %eax\n\t jmp *_real(,%eax,4)");
}
#define STUB(n, i) __attribute__((naked)) static void n(void) { __asm__("pushl $" #i "\n\t jmp _wait_stub"); }
__attribute__((naked, noinline)) static int state_point(void) { __asm__("pushl $0\n\t jmp _wait_stub"); }      /* the main thread offers itself for a request */
STUB(s_single, 1) STUB(s_multi, 2) STUB(s_signal, 3) STUB(s_sleep, 4) STUB(s_switch, 5) STUB(s_select, 7) STUB(s_accept, 8) STUB(s_recv, 9) STUB(s_recvfrom, 10) STUB(s_poll, 11) STUB(s_connect, 12) STUB(exit_point, 13)
__attribute__((used)) static BOOL(WINAPI *try_enter)(CRITICAL_SECTION *);
__attribute__((naked)) static void s_enter(void) { __asm__("pushl 4(%esp)\n\t call *_try_enter\n\t testl %eax,%eax\n\t jz 1f\n\t ret $4\n 1: pushl $6\n\t jmp _wait_stub"); }

static BYTE *teb(void) { BYTE *t; __asm__("movl %%fs:0x18,%0" : "=r"(t)); return t; }
static slot *new_slot(void)
{
    LONG i = InterlockedIncrement(&nslots) - 1; slot *s = &slots[i]; if (i >= MAXSLOT) { InterlockedDecrement(&nslots); return NULL; }
    s->low = VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); s->stack = s->low + 65536 - 64; s->kick = CreateEventA(NULL, FALSE, FALSE, NULL); s->wake = CreateEventA(NULL, FALSE, FALSE, NULL); return s;
}
static void own_slot(slot *s) { volatile BYTE deep[65536 * 2]; int i; for (i = sizeof(deep) - 1; i >= 0; i -= 4096) deep[i] = 0; s->tid = GetCurrentThreadId(); s->teb = teb(); TlsSetValue(tls_index, s); }
static HANDLE(WINAPI *r_CreateThread)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD);
static void track_handle(HANDLE h, int kind);
static VOID(WINAPI *r_ExitThread)(DWORD);
/* the sound system lets a thread suspend itself until it is resumed: made a normal wait */
__attribute__((used)) static int __cdecl own_thread(HANDLE h) { return GetThreadId(h) == GetCurrentThreadId() && TlsGetValue(tls_index); }
__attribute__((naked)) static void h_SuspendThread(void) { __asm__("pushl 4(%esp)\n\t call _own_thread\n\t addl $4,%esp\n\t testl %eax,%eax\n\t jnz 1f\n\t jmp *_real+56\n 1: pushl $14\n\t jmp _wait_stub"); }
static DWORD(WINAPI *r_ResumeThread)(HANDLE);
static DWORD WINAPI h_ResumeThread(HANDLE h)
{
    int i; DWORD id = GetThreadId(h); for (i = 0; i < nslots; i++) if (slots[i].tid == id && id && InterlockedExchange(&slots[i].asleep, 0)) { SetEvent(slots[i].wake); return 1; }
    return r_ResumeThread(h);
}
static int thread_needed(int i);
static VOID WINAPI h_ExitThread(DWORD c)
{
    slot *s = TlsGetValue(tls_index);
    if (s) { d3log("state: thread %d ended", (int)(s - slots)); if (thread_needed(s - slots)) { s->kept = 1; s->dead = 1; for (;;) exit_point(); } s->dead = 1; }
    r_ExitThread(c); for (;;) {}
}
/* a thread that the game kills is only put aside: it stays at the gate and can come back with a state */
static BOOL(WINAPI *r_TerminateThread)(HANDLE, DWORD), (WINAPI *r_GetExitCodeThread)(HANDLE, DWORD *);
static slot *slot_of(HANDLE h) { int i; DWORD id = GetThreadId(h); for (i = 0; i < nslots; i++) if (id && slots[i].tid == id) return &slots[i]; return NULL; }
static BOOL WINAPI h_TerminateThread(HANDLE h, DWORD c) { slot *s = slot_of(h); if (!s || !s->parked || s->dead) return r_TerminateThread(h, c); if (cfg.diag) d3log("state: thread %d put aside", (int)(s - slots)); InterlockedExchange(&s->zombie, 1); s->kept = 1; s->dead = 1; return TRUE; }
static BOOL WINAPI h_GetExitCodeThread(HANDLE h, DWORD *c) { slot *s = slot_of(h); if (s && s->kept) { *c = 0; return TRUE; } return r_GetExitCodeThread(h, c); }
static DWORD WINAPI thread_start(void *p) { slot *s = p; DWORD r; own_slot(s); r = s->fn(s->arg); h_ExitThread(r); return r; }
static HANDLE WINAPI h_CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T st, LPTHREAD_START_ROUTINE fn, LPVOID arg, DWORD fl, LPDWORD id)
{
    slot *s = new_slot(); HANDLE h; if (!s) { d3log("state: too many threads"); return r_CreateThread(sa, st, fn, arg, fl, id); }
    if (st && st < 262144) st = 262144;
    s->fn = fn; s->arg = arg; h = r_CreateThread(sa, st, thread_start, s, fl, id); s->handle = h; if (h) track_handle(h, 4); return h;
}
static DWORD(WINAPI *r_TlsAlloc)(void); static DWORD WINAPI h_TlsAlloc(void) { DWORD i = r_TlsAlloc(); if (i < 64) game_tls[i >> 5] |= 1u << (i & 31); else d3log("state: TLS slot %lu", i); return i; }
static BOOL(WINAPI *r_CSInitSpin)(CRITICAL_SECTION *, DWORD); static BOOL(WINAPI *cs_init_ex)(CRITICAL_SECTION *, DWORD, DWORD);
/* without debug info the structure owns no memory outside of the arena */
static BOOL WINAPI h_CSInitSpin(CRITICAL_SECTION *c, DWORD n) { return cs_init_ex(c, n, 0x01000000); }
static VOID WINAPI h_CSInit(CRITICAL_SECTION *c) { cs_init_ex(c, 0, 0x01000000); }
static VOID WINAPI h_CSDelete(CRITICAL_SECTION *c) { (void)c; }

/* ---- clock ---- */
static DWORD(WINAPI *r_timeGetTime)(void), (WINAPI *r_GetTickCount)(void); static BOOL(WINAPI *r_QPC)(LARGE_INTEGER *);
static volatile LONGLONG clock_off; static volatile LONGLONG clock_stop; static LONGLONG qpf;      /* in QPC units */
static LONGLONG raw_clock(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static LONGLONG clock_shift(void) { LONGLONG s = clock_stop; return clock_off + (s ? raw_clock() - s : 0); }
static DWORD WINAPI h_timeGetTime(void) { return timeGetTime() - (DWORD)(clock_shift() * 1000 / qpf); }
static DWORD WINAPI h_GetTickCount(void) { return GetTickCount() - (DWORD)(clock_shift() * 1000 / qpf); }
static BOOL WINAPI h_QPC(LARGE_INTEGER *t) { t->QuadPart = raw_clock() - clock_shift(); return TRUE; }

/* ---- handles: 1 file, 2 event, 3 semaphore, 4 thread, 5 mutex ---- */
typedef struct { HANDLE h; int kind, closed; } hent;
#define MAXH 4096
static hent handles[MAXH]; static int nhandles; static CRITICAL_SECTION obj_cs;
static HANDLE(WINAPI *r_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE); static HANDLE(WINAPI *r_CreateFileW)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static BOOL(WINAPI *r_CloseHandle)(HANDLE); static HANDLE(WINAPI *r_CEA)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCSTR); static HANDLE(WINAPI *r_CEW)(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR);
static HANDLE(WINAPI *r_CSA)(LPSECURITY_ATTRIBUTES, LONG, LONG, LPCSTR); static HANDLE(WINAPI *r_CSW)(LPSECURITY_ATTRIBUTES, LONG, LONG, LPCWSTR); static HANDLE(WINAPI *r_CSX)(LPSECURITY_ATTRIBUTES, LONG, LONG, LPCWSTR, DWORD, DWORD);
static HANDLE(WINAPI *r_CMA)(LPSECURITY_ATTRIBUTES, BOOL, LPCSTR);
static void track_handle(HANDLE h, int kind)
{
    int i, f = -1; if (!h || h == INVALID_HANDLE_VALUE) return;
    EnterCriticalSection(&obj_cs);
    for (i = 0; i < nhandles; i++) { if (handles[i].h == h) { f = i; break; } if (!handles[i].h && f < 0) f = i; }
    if (f < 0 && nhandles < MAXH) f = nhandles++;
    if (f >= 0) { handles[f].h = h; handles[f].kind = kind; handles[f].closed = 0; } else d3log("state: too many handles");
    LeaveCriticalSection(&obj_cs);
}
static HANDLE WINAPI h_CreateFileA(LPCSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES x, DWORD c, DWORD f, HANDLE t) { HANDLE h = r_CreateFileA(n, a, s, x, c, f, t); DWORD e = GetLastError(); track_handle(h, 1); SetLastError(e); return h; }
static HANDLE WINAPI h_CreateFileW(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES x, DWORD c, DWORD f, HANDLE t) { HANDLE h = r_CreateFileW(n, a, s, x, c, f, t); DWORD e = GetLastError(); track_handle(h, 1); SetLastError(e); return h; }
#define TRACKED(name, kind, decl, use) static HANDLE WINAPI h_##name decl { HANDLE h = r_##name use; DWORD e = GetLastError(); track_handle(h, kind); SetLastError(e); return h; }
TRACKED(CEA, 2, (LPSECURITY_ATTRIBUTES s, BOOL m, BOOL i, LPCSTR n), (s, m, i, n))
TRACKED(CEW, 2, (LPSECURITY_ATTRIBUTES s, BOOL m, BOOL i, LPCWSTR n), (s, m, i, n))
TRACKED(CSA, 3, (LPSECURITY_ATTRIBUTES s, LONG i, LONG m, LPCSTR n), (s, i, m, n))
TRACKED(CSW, 3, (LPSECURITY_ATTRIBUTES s, LONG i, LONG m, LPCWSTR n), (s, i, m, n))
TRACKED(CSX, 3, (LPSECURITY_ATTRIBUTES s, LONG i, LONG m, LPCWSTR n, DWORD f, DWORD a), (s, i, m, n, f, a))
TRACKED(CMA, 5, (LPSECURITY_ATTRIBUTES s, BOOL i, LPCSTR n), (s, i, n))

/* ---- COM objects: kind = slot of the creating method; 100 = sound buffer ---- */
typedef struct { IUnknown *p; int kind; DWORD bytes; int usage; } obj;
#define OBJTAB 262144
static obj objs[OBJTAB]; static int nobjs; static SRWLOCK obj_lock = SRWLOCK_INIT; static ID3D11Device *dev; static ID3D11DeviceContext *ctx;
static DWORD obj_hash(void *p) { return ((DWORD)p * 2654435761u) >> 14; }
static obj *obj_find(void *p) { DWORD i = obj_hash(p); for (; objs[i].p; i = (i + 1) % OBJTAB) if (objs[i].p == p) return &objs[i]; return NULL; }
static void obj_full(void) { static int n; if (!n++) d3log("state: object table full"); }
static obj *obj_add(void *p, int kind)
{
    DWORD i; obj *o; EnterCriticalSection(&obj_cs);
    if (!(o = obj_find(p)) && nobjs < OBJTAB * 3 / 4) { for (i = obj_hash(p); objs[i].p; i = (i + 1) % OBJTAB) {} o = &objs[i]; o->p = p; o->kind = kind; o->bytes = 0; o->usage = 0; nobjs++; IUnknown_AddRef(o->p); }
    LeaveCriticalSection(&obj_cs); if (!o) obj_full();
    return o;
}
static void obj_del(DWORD i)      /* open addressing: later entries of the same run move up */
{
    DWORD j = i, k; objs[i].p = NULL; nobjs--;
    for (;;) { j = (j + 1) % OBJTAB; if (!objs[j].p) return; k = obj_hash(objs[j].p); if (i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue; objs[i] = objs[j]; objs[j].p = NULL; i = j; }
}
static LONG refs(IUnknown *p) { IUnknown_AddRef(p); return IUnknown_Release(p); }

/* objects of the loader itself are not part of a state */
static volatile DWORD own_id; void state_own(int on) { own_id = on ? GetCurrentThreadId() : 0; }
static int own(void) { return own_id && own_id == GetCurrentThreadId(); }
typedef DWORD W; static void *dv[64];
#define DEVHOOK(slot, decl, use, out) static HRESULT WINAPI d##slot decl { HRESULT hr; AcquireSRWLockShared(&obj_lock); hr = ((HRESULT(WINAPI *) decl)dv[slot]) use; if (hr == S_OK && out && *(void **)out && !own()) obj_add(*(void **)out, slot); ReleaseSRWLockShared(&obj_lock); return hr; }
#define DH3(slot) DEVHOOK(slot, (void *t, W a, W b, W c), (t, a, b, c), c)
#define DH2(slot) DEVHOOK(slot, (void *t, W a, W b), (t, a, b), b)
#define DH4(slot) DEVHOOK(slot, (void *t, W a, W b, W c, W d), (t, a, b, c, d), d)
DH3(4) DH3(6) DH3(7) DH3(8) DH3(9) DH3(10) DEVHOOK(11, (void *t, W a, W b, W c, W d, W e), (t, a, b, c, d, e), e) DH4(12) DH4(13)
DEVHOOK(14, (void *t, W a, W b, W c, W d, W e, W f, W g, W h, W i), (t, a, b, c, d, e, f, g, h, i), i)
DH4(15) DH4(16) DH4(17) DH4(18) DH2(20) DH2(21) DH2(22) DH2(23) DH2(24) DH2(25) DH2(26)
static HRESULT WINAPI d3(void *t, const D3D11_BUFFER_DESC *d, W data, ID3D11Buffer **out)
{
    HRESULT hr; obj *o; AcquireSRWLockShared(&obj_lock); hr = ((HRESULT(WINAPI *)(void *, const void *, W, void *))dv[3])(t, d, data, out);
    if (hr == S_OK && out && !own() && (o = obj_add(*out, 3))) { o->bytes = d->ByteWidth; o->usage = d->Usage; }
    ReleaseSRWLockShared(&obj_lock); return hr;
}
static HRESULT WINAPI d5(void *t, const D3D11_TEXTURE2D_DESC *d, W data, ID3D11Texture2D **out)
{
    HRESULT hr; obj *o; AcquireSRWLockShared(&obj_lock); hr = ((HRESULT(WINAPI *)(void *, const void *, W, void *))dv[5])(t, d, data, out);
    if (hr == S_OK && out && !own() && (o = obj_add(*out, 5))) { o->bytes = d->Width * d->Height; o->usage = d->Usage | (d->BindFlags & 0x60 ? 16 : 0) | (data ? 32 : 0); }
    ReleaseSRWLockShared(&obj_lock); return hr;
}
void state_device(ID3D11Device *d, ID3D11DeviceContext *c)
{
    void **vt = *(void ***)d; DWORD old; if (dev) return;
    dev = d; ctx = c; VirtualProtect(vt, 256, PAGE_READWRITE, &old); memcpy(dv, vt, 43 * 4);
#define S(n) vt[n] = d##n;
    S(3) S(4) S(5) S(6) S(7) S(8) S(9) S(10) S(11) S(12) S(13) S(14) S(15) S(16) S(17) S(18) S(20) S(21) S(22) S(23) S(24) S(25) S(26)
    VirtualProtect(vt, 256, old, &old);
}

/* ---- sound ---- */
static HRESULT(WINAPI *r_dsc)(const GUID *, IDirectSound8 **, IUnknown *); static HRESULT(WINAPI *r_csb)(IDirectSound8 *, const DSBUFFERDESC *, IDirectSoundBuffer **, IUnknown *);
static HRESULT WINAPI h_csb(IDirectSound8 *ds, const DSBUFFERDESC *d, IDirectSoundBuffer **out, IUnknown *u)
{
    HRESULT hr = r_csb(ds, d, out, u);
    if (SUCCEEDED(hr) && !(d->dwFlags & DSBCAPS_PRIMARYBUFFER)) { obj *o = obj_add(*out, 100); if (o) o->bytes = d->dwBufferBytes; }
    return hr;
}
static HRESULT WINAPI h_dsc(const GUID *g, IDirectSound8 **out, IUnknown *u)
{
    HRESULT hr = r_dsc(g, out, u); DWORD old; void **vt; d3log("DirectSoundCreate8 -> %08lx", hr);
    if (SUCCEEDED(hr)) { vt = *(void ***)*out; if (vt[3] != (void *)h_csb) { VirtualProtect(vt + 3, 4, PAGE_READWRITE, &old); r_csb = vt[3]; vt[3] = h_csb; VirtualProtect(vt + 3, 4, old, &old); } }
    return hr;
}

/* ---- states ---- */
typedef struct { DWORD addr, len; } run_;                             /* stored memory; everything between is zero */
typedef struct { int used; frame *f; int done; DWORD result, err, tls[64], fbase; DWORD off; } tstate;
typedef struct { HANDLE h; int kind; DWORD a, b; LONGLONG pos; } hstate;
typedef struct { IUnknown *p; int kind; LONG refs; DWORD bytes, off; int usage; DWORD status, play, freq; LONG vol, pan; BYTE *data; } ostate;
#define NSRV 32
typedef struct {
    ID3D11InputLayout *il; ID3D11Buffer *vb[16], *ib; UINT vs[16], vo[16], ibo; DXGI_FORMAT ibf; D3D11_PRIMITIVE_TOPOLOGY top;
    IUnknown *sh[6]; ID3D11Buffer *cb[6][14]; ID3D11ShaderResourceView *srv[6][NSRV]; ID3D11SamplerState *smp[6][16];
    ID3D11RenderTargetView *rt[8]; ID3D11DepthStencilView *ds; ID3D11BlendState *bs; float bf[4]; UINT mask, sref; ID3D11DepthStencilState *dss; ID3D11RasterizerState *rs;
    UINT nvp, nsc; D3D11_VIEWPORT vp[16]; D3D11_RECT sc[16];
} gpu_state;
typedef struct {
    int valid; HANDLE file; run_ *runs; int nruns; struct { DWORD addr, len; int end; } reg[256]; int nreg; struct { BYTE *base; DWORD size; int used; } big[64]; int nbig; tstate t[MAXSLOT]; int nt; hstate *h; int nh; ostate *o; int no;
    gpu_state g; ID3D11Buffer *pool, *pool_dyn; LONGLONG clock; DWORD mb;
} state;
static state st[STATES];

static void gpu_get(gpu_state *g)
{
    memset(g, 0, sizeof(*g));
    ID3D11DeviceContext_IAGetInputLayout(ctx, &g->il); ID3D11DeviceContext_IAGetVertexBuffers(ctx, 0, 16, g->vb, g->vs, g->vo); ID3D11DeviceContext_IAGetIndexBuffer(ctx, &g->ib, &g->ibf, &g->ibo); ID3D11DeviceContext_IAGetPrimitiveTopology(ctx, &g->top);
#define ST(i, X, T) ID3D11DeviceContext_##X##GetShader(ctx, (T **)&g->sh[i], NULL, NULL); ID3D11DeviceContext_##X##GetConstantBuffers(ctx, 0, 14, g->cb[i]); ID3D11DeviceContext_##X##GetShaderResources(ctx, 0, NSRV, g->srv[i]); ID3D11DeviceContext_##X##GetSamplers(ctx, 0, 16, g->smp[i]);
    ST(0, VS, ID3D11VertexShader) ST(1, PS, ID3D11PixelShader) ST(2, GS, ID3D11GeometryShader) ST(3, HS, ID3D11HullShader) ST(4, DS, ID3D11DomainShader) ST(5, CS, ID3D11ComputeShader)
    ID3D11DeviceContext_OMGetRenderTargets(ctx, 8, g->rt, &g->ds); ID3D11DeviceContext_OMGetBlendState(ctx, &g->bs, g->bf, &g->mask); ID3D11DeviceContext_OMGetDepthStencilState(ctx, &g->dss, &g->sref); ID3D11DeviceContext_RSGetState(ctx, &g->rs);
    g->nvp = g->nsc = 16; ID3D11DeviceContext_RSGetViewports(ctx, &g->nvp, g->vp); ID3D11DeviceContext_RSGetScissorRects(ctx, &g->nsc, g->sc);
}
static void gpu_set(gpu_state *g)
{
    ID3D11DeviceContext_ClearState(ctx);
    ID3D11DeviceContext_IASetInputLayout(ctx, g->il); ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 16, g->vb, g->vs, g->vo); ID3D11DeviceContext_IASetIndexBuffer(ctx, g->ib, g->ibf, g->ibo); if (g->top) ID3D11DeviceContext_IASetPrimitiveTopology(ctx, g->top);
#define SS(i, X, T) ID3D11DeviceContext_##X##SetShader(ctx, (T *)g->sh[i], NULL, 0); ID3D11DeviceContext_##X##SetConstantBuffers(ctx, 0, 14, g->cb[i]); ID3D11DeviceContext_##X##SetShaderResources(ctx, 0, NSRV, g->srv[i]); ID3D11DeviceContext_##X##SetSamplers(ctx, 0, 16, g->smp[i]);
    SS(0, VS, ID3D11VertexShader) SS(1, PS, ID3D11PixelShader) SS(2, GS, ID3D11GeometryShader) SS(3, HS, ID3D11HullShader) SS(4, DS, ID3D11DomainShader) SS(5, CS, ID3D11ComputeShader)
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 8, g->rt, g->ds); ID3D11DeviceContext_OMSetBlendState(ctx, g->bs, g->bf, g->mask); ID3D11DeviceContext_OMSetDepthStencilState(ctx, g->dss, g->sref); ID3D11DeviceContext_RSSetState(ctx, g->rs);
    if (g->nvp) ID3D11DeviceContext_RSSetViewports(ctx, g->nvp, g->vp);
    if (g->nsc) ID3D11DeviceContext_RSSetScissorRects(ctx, g->nsc, g->sc);
}
static void gpu_unref(gpu_state *g)      /* the Get calls added a reference to every pointer */
{
#define DROP(a) { unsigned i_; for (i_ = 0; i_ < sizeof(a) / sizeof(void *); i_++) if (((IUnknown **)&(a))[i_]) IUnknown_Release(((IUnknown **)&(a))[i_]); }
    DROP(g->il) DROP(g->vb) DROP(g->ib) DROP(g->sh) DROP(g->cb) DROP(g->srv) DROP(g->smp) DROP(g->rt) DROP(g->ds) DROP(g->bs) DROP(g->dss) DROP(g->rs)
}

/* 0: keeps the pipeline state of the game, 1: puts it back */
void state_graphics(int on) { static gpu_state g; if (!on) { gpu_get(&g); gpu_unref(&g); record_free(1); } else { gpu_set(&g); record_free(0); } }

static int zero(const void *p) { const DWORD *q = p, *e = q + 1024; for (; q < e; q += 4) if (q[0] | q[1] | q[2] | q[3]) return 0; return 1; }
static int put(state *s, DWORD addr, DWORD len, int *cap)      /* stores [addr, addr + len) without empty pages */
{
    DWORD a = addr, e = addr + len, n, w;
    while (a < e) {
        while (a < e && a + 4096 <= e && !(a & 4095) && zero((void *)a)) a += 4096;
        for (n = a; n < e && n - a < (8u << 20) && !(n + 4096 <= e && !(n & 4095) && zero((void *)n)); n = (n & ~4095u) + 4096) {}
        if (n > e) n = e;
        if (n == a) break;
        if (s->nruns == *cap) { run_ *r = realloc(s->runs, (*cap = *cap * 2 + 256) * sizeof(run_)); if (!r) return 0; s->runs = r; }
        if (!WriteFile(s->file, (void *)a, n - a, &w, NULL) || w != n - a) { d3log("state: cannot write %08lx, %lu bytes (%lu)", a, n - a, GetLastError()); return 0; }
        s->runs[s->nruns].addr = a; s->runs[s->nruns++].len = n - a; a = n;
    }
    return 1;
}
static int region(state *s, DWORD addr, DWORD len, int *cap)
{
    if (s->nreg == 256 || !put(s, addr, len, cap)) return 0;
    s->reg[s->nreg].addr = addr; s->reg[s->nreg].len = len; s->reg[s->nreg++].end = s->nruns; return 1;
}
static void clear_gap(DWORD a, DWORD e) { DWORD n; for (; a < e; a = n) { n = (a & ~4095u) + 4096; if (n > e) n = e; if ((a & 4095) || n - a < 4096 || !zero((void *)a)) memset((void *)a, 0, n - a); } }

static LONG(NTAPI *q_event)(HANDLE, int, void *, ULONG, ULONG *), (NTAPI *q_sem)(HANDLE, int, void *, ULONG, ULONG *);
void state_drop(int n)
{
    state *s = &st[n]; int i, k, j; if (!s->valid) return;
    s->valid = 0; CloseHandle(s->file); if (s->pool) ID3D11Buffer_Release(s->pool); if (s->pool_dyn) ID3D11Buffer_Release(s->pool_dyn);
    for (i = 0; i < s->no; i++) free(s->o[i].data);
    /* handles the game closed and no other state needs */
    for (i = 0; i < s->nh; i++) {
        for (k = 0; k < STATES; k++) if (st[k].valid) { for (j = 0; j < st[k].nh && st[k].h[j].h != s->h[i].h; j++) {} if (j < st[k].nh) break; }
        if (k == STATES) for (j = 0; j < nhandles; j++) if (handles[j].h == s->h[i].h && handles[j].closed) { r_CloseHandle(handles[j].h); handles[j].h = NULL; }
    }
    free(s->runs); free(s->h); free(s->o); memset(s, 0, sizeof(*s));
}
static int thread_needed(int i) { int k; for (k = 0; k < STATES; k++) if (st[k].valid && i < st[k].nt && st[k].t[i].used) return 1; return 0; }
static int pinned_handle(HANDLE h) { int k, j; for (k = 0; k < STATES; k++) if (st[k].valid) for (j = 0; j < st[k].nh; j++) if (st[k].h[j].h == h) return 1; return 0; }
static BOOL WINAPI h_CloseHandle(HANDLE h)
{
    int i; EnterCriticalSection(&obj_cs);
    for (i = 0; i < nhandles; i++) if (handles[i].h == h) { if (pinned_handle(h)) { handles[i].closed = 1; LeaveCriticalSection(&obj_cs); return TRUE; } handles[i].h = NULL; }
    LeaveCriticalSection(&obj_cs); return r_CloseHandle(h);
}

/* objects only we still refer to */
static DWORD sweep_at;
static int by_ptr(const void *a, const void *b) { DWORD x = *(DWORD *)a, y = *(DWORD *)b; return x < y ? -1 : x > y; }
static int pinned(void *p) { int k; for (k = 0; k < STATES; k++) if (st[k].valid && bsearch(&p, st[k].o, st[k].no, sizeof(ostate), by_ptr)) return 1; return 0; }
static void sweep(int n)
{
    IUnknown *gone[64]; int ng = 0;
    AcquireSRWLockExclusive(&obj_lock); EnterCriticalSection(&obj_cs);
    for (; n > 0 && ng < 64; n--, sweep_at = (sweep_at + 1) % OBJTAB) if (objs[sweep_at].p && objs[sweep_at].kind != 100 && refs(objs[sweep_at].p) == 1 && !pinned(objs[sweep_at].p)) { gone[ng++] = objs[sweep_at].p; obj_del(sweep_at); }
    LeaveCriticalSection(&obj_cs); while (ng > 0) { ng--; IUnknown_Release(gone[ng]); }
    ReleaseSRWLockExclusive(&obj_lock);
}
void state_frame(void) { sweep(512); }

static void sound_get(ostate *o)
{
    IDirectSoundBuffer *b = (void *)o->p; void *p, *q; DWORD n, m, w;
    IDirectSoundBuffer_GetStatus(b, &o->status); IDirectSoundBuffer_GetCurrentPosition(b, &o->play, &w); IDirectSoundBuffer_GetFrequency(b, &o->freq); IDirectSoundBuffer_GetVolume(b, &o->vol); IDirectSoundBuffer_GetPan(b, &o->pan);
    if ((o->data = malloc(o->bytes)) && SUCCEEDED(IDirectSoundBuffer_Lock(b, 0, 0, &p, &n, &q, &m, DSBLOCK_ENTIREBUFFER))) { memcpy(o->data, p, n < o->bytes ? n : o->bytes); IDirectSoundBuffer_Unlock(b, p, n, q, m); }
}
static void sound_set(ostate *o)
{
    IDirectSoundBuffer *b = (void *)o->p; void *p, *q; DWORD n, m;
    IDirectSoundBuffer_Stop(b); if (o->data && SUCCEEDED(IDirectSoundBuffer_Lock(b, 0, 0, &p, &n, &q, &m, DSBLOCK_ENTIREBUFFER))) { memcpy(p, o->data, n < o->bytes ? n : o->bytes); IDirectSoundBuffer_Unlock(b, p, n, q, m); }
    IDirectSoundBuffer_SetFrequency(b, o->freq); IDirectSoundBuffer_SetVolume(b, o->vol); IDirectSoundBuffer_SetPan(b, o->pan); IDirectSoundBuffer_SetCurrentPosition(b, o->play);
    if (o->status & DSBSTATUS_PLAYING) IDirectSoundBuffer_Play(b, 0, 0, o->status & DSBSTATUS_LOOPING ? DSBPLAY_LOOPING : 0);
}
static struct { IDirectSoundBuffer *b; DWORD st; } held[64]; static int nheld;
static void sound_hold(int on)
{
    DWORD i; if (on) { nheld = 0; for (i = 0; i < OBJTAB; i++) if (objs[i].p && objs[i].kind == 100 && nheld < 64) { DWORD s = 0; IDirectSoundBuffer *b = (void *)objs[i].p; IDirectSoundBuffer_GetStatus(b, &s); if (s & DSBSTATUS_PLAYING) { IDirectSoundBuffer_Stop(b); held[nheld].b = b; held[nheld++].st = s; } } }
    else { for (i = 0; i < (DWORD)nheld; i++) IDirectSoundBuffer_Play(held[i].b, 0, 0, held[i].st & DSBSTATUS_LOOPING ? DSBPLAY_LOOPING : 0); nheld = 0; }
}

static int do_save(int n)
{
    state *s = &st[n]; int i, cap = 0; DWORD k, off = 0, doff = 0; char name[64]; D3D11_BUFFER_DESC bd = { 0 }; LONGLONG t0 = raw_clock(); LARGE_INTEGER li;
    state_drop(n); wsprintfA(name, "d3state-%d.tmp", n);
    s->file = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL); if (s->file == INVALID_HANDLE_VALUE) { d3log("state: cannot create %s", name); return 0; }
    s->valid = 1; s->clock = raw_clock() - clock_shift();
    if (!region(s, 0x1515000, 0x2364000 - 0x1515000, &cap)) goto fail;
    for (i = 0; i < A->nseg; i++) if (!region(s, (DWORD)A->seg[i], A->top[i] + 16 - A->seg[i], &cap)) goto fail;
    s->nbig = nbig; for (i = 0; i < nbig; i++) { s->big[i].base = big[i].base; s->big[i].size = big[i].size; s->big[i].used = big[i].used; if (big[i].used && !region(s, (DWORD)big[i].base, big[i].size, &cap)) goto fail; }
    s->nt = nslots;
    for (i = 0; i < s->nt; i++) {
        slot *q = &slots[i]; tstate *t = &s->t[i]; if (q->dead || q->zombie) continue;
        t->used = 1; t->f = q->f; t->done = q->done; t->result = q->result; t->err = q->err; t->fbase = q->base; memcpy(t->tls, q->teb + 0xE10, 256);
        if (!region(s, (DWORD)q->f, q->base - (DWORD)q->f, &cap)) goto fail;
    }
    s->h = calloc(nhandles + 1, sizeof(hstate));
    for (i = 0; i < nhandles; i++) if (handles[i].h && !handles[i].closed) {
        hstate *h = &s->h[s->nh++]; DWORD v[2] = { 0 }; h->h = handles[i].h; h->kind = handles[i].kind;
        if (h->kind == 1) { li.QuadPart = 0; SetFilePointerEx(h->h, li, &li, FILE_CURRENT); h->pos = li.QuadPart; }
        if (h->kind == 2) { q_event(h->h, 0, v, 8, NULL); h->a = v[1]; }
        if (h->kind == 3) { q_sem(h->h, 0, v, 8, NULL); h->a = v[0]; }
    }
    s->o = calloc(nobjs + 1, sizeof(ostate));
    for (k = 0; k < OBJTAB; k++) if (objs[k].p) { LONG r = refs(objs[k].p) - 1; ostate *o = &s->o[s->no++]; o->p = objs[k].p; o->kind = objs[k].kind; o->refs = r; o->bytes = objs[k].bytes; o->usage = objs[k].usage; if (o->kind == 100) sound_get(o); }
    gpu_get(&s->g); gpu_unref(&s->g);      /* the table keeps these objects alive */
    qsort(s->o, s->no, sizeof(ostate), by_ptr);
    { DWORD cnt[4] = { 0 }, by[4] = { 0 }; for (i = 0; i < s->no; i++) if (s->o[i].kind == 3) { ostate *o = &s->o[i]; cnt[o->usage & 3]++; by[o->usage & 3] += o->bytes; if (o->usage == D3D11_USAGE_DEFAULT) { o->off = off; off += (o->bytes + 15) & ~15u; } if (o->usage == D3D11_USAGE_DYNAMIC) { o->off = doff; doff += (o->bytes + 15) & ~15u; } }
      d3log("state: buffers default %lu/%lu KB, immutable %lu/%lu KB, dynamic %lu/%lu KB, staging %lu/%lu KB", cnt[0], by[0] >> 10, cnt[1], by[1] >> 10, cnt[2], by[2] >> 10, cnt[3], by[3] >> 10); }
    bd.ByteWidth = off; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    if (off && FAILED(((HRESULT(WINAPI *)(void *, const void *, const void *, void *))dv[3])(dev, &bd, NULL, &s->pool))) { d3log("state: no video memory"); goto fail; }
    bd.ByteWidth = doff; bd.BindFlags = 0; bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (doff && FAILED(((HRESULT(WINAPI *)(void *, const void *, const void *, void *))dv[3])(dev, &bd, NULL, &s->pool_dyn))) goto fail;
    for (i = 0; i < s->no; i++) if (s->o[i].kind == 3 && (s->o[i].usage == D3D11_USAGE_DEFAULT || s->o[i].usage == D3D11_USAGE_DYNAMIC)) ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)(s->o[i].usage ? s->pool_dyn : s->pool), 0, s->o[i].off, 0, 0, (ID3D11Resource *)s->o[i].p, 0, NULL);
    for (i = 0, off = 0; i < s->nruns; i++) off += s->runs[i].len >> 10;
    s->mb = off >> 10; d3log("state: slot %d saved, %lu MB in %d parts, %d threads, %d handles, %d objects, heap %lu KB, %lu ms", n, s->mb, s->nruns, s->nt, s->nh, s->no, A->live >> 10, (DWORD)((raw_clock() - t0) * 1000 / qpf)); return 1;
fail:
    d3log("state: saving failed (%lu)", GetLastError()); state_drop(n); return 0;
}

static frame *main_frame;
static int do_load(int n)
{
    state *s = &st[n]; int i, j, c = 0; DWORD k, r, at; LONGLONG t0 = raw_clock(); LARGE_INTEGER li; D3D11_MAPPED_SUBRESOURCE m, w;
    if (!s->valid) return 0;
    for (i = 0; i < s->nt; i++) if (s->t[i].used && slots[i].dead && !slots[i].kept) { d3log("state: thread %d has ended, slot %d cannot be loaded", i, n); return 0; }
    li.QuadPart = 0; SetFilePointerEx(s->file, li, NULL, FILE_BEGIN);
    for (i = 0; i < s->nreg; i++) {                  /* memory that is not stored was empty */
        for (at = s->reg[i].addr; c < s->reg[i].end; c++) {
            clear_gap(at, s->runs[c].addr);
            if (!ReadFile(s->file, (void *)s->runs[c].addr, s->runs[c].len, &r, NULL) || r != s->runs[c].len) { d3log("state: read error, the game cannot go on"); shm->quit = 1; ExitProcess(1); }
            at = s->runs[c].addr + s->runs[c].len;
        }
        clear_gap(at, s->reg[i].addr + s->reg[i].len);
    }
    for (i = 0; i < nbig; i++) big[i].used = i < s->nbig && s->big[i].used;
    /* handles */
    for (i = 0; i < nhandles; i++) if (handles[i].h) {
        hstate *h = NULL; for (j = 0; j < s->nh; j++) if (s->h[j].h == handles[i].h) h = &s->h[j];
        if (!h) { if (handles[i].kind == 1 && !handles[i].closed) { if (pinned_handle(handles[i].h)) handles[i].closed = 1; else { r_CloseHandle(handles[i].h); handles[i].h = NULL; } } continue; }
        handles[i].closed = 0;
        if (h->kind == 1) { li.QuadPart = h->pos; SetFilePointerEx(h->h, li, NULL, FILE_BEGIN); }
        if (h->kind == 2) { if (h->a) SetEvent(h->h); else ResetEvent(h->h); }
        if (h->kind == 3) { DWORD v[2] = { 0 }; q_sem(h->h, 0, v, 8, NULL); while (v[0] > h->a && WaitForSingleObject(h->h, 0) == WAIT_OBJECT_0) v[0]--; if (v[0] < h->a) ReleaseSemaphore(h->h, h->a - v[0], NULL); }
    }
    /* objects: the references the game held; what was created later is let go */
    for (k = 0; k < OBJTAB; k++) if (objs[k].p) {
        ostate *o = bsearch(&objs[k].p, s->o, s->no, sizeof(ostate), by_ptr); LONG want = o ? o->refs + 1 : 1, have = refs(objs[k].p);
        for (; have < want; have++) IUnknown_AddRef(objs[k].p);
        for (; have > want; have--) IUnknown_Release(objs[k].p);
        if (objs[k].kind == 100) { if (o) sound_set(o); else IDirectSoundBuffer_Stop((IDirectSoundBuffer *)objs[k].p); }
    }
    nheld = 0;
    m.pData = NULL; if (s->pool_dyn) ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)s->pool_dyn, 0, D3D11_MAP_READ, 0, &m);
    for (i = 0; i < s->no; i++) if (s->o[i].kind == 3) {
        ostate *o = &s->o[i];
        if (o->usage == D3D11_USAGE_DEFAULT) { D3D11_BOX b = { o->off, 0, 0, o->off + o->bytes, 1, 1 }; ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)o->p, 0, 0, 0, 0, (ID3D11Resource *)s->pool, 0, &b); }
        if (o->usage == D3D11_USAGE_DYNAMIC && m.pData && SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)o->p, 0, D3D11_MAP_WRITE_DISCARD, 0, &w))) { memcpy(w.pData, (BYTE *)m.pData + o->off, o->bytes); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)o->p, 0); }
    }
    if (m.pData) ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)s->pool_dyn, 0);
    record_free(1); gpu_set(&s->g); record_free(0);
    /* clock and threads */
    clock_off = raw_clock() - s->clock; if (clock_stop) clock_stop = raw_clock();
    for (i = nslots - 1; i >= 0; i--) {
        slot *q = &slots[i]; tstate *t = &s->t[i]; if (q->dead && !(q->kept && i < s->nt && t->used)) continue;
        q->dead = q->kept = 0; if (i >= s->nt || !t->used) { q->zombie = 1; continue; }      /* started later: stays at the gate for good */
        for (j = 0; j < 64; j++) if (game_tls[j >> 5] >> (j & 31) & 1) ((DWORD *)(q->teb + 0xE10))[j] = t->tls[j];
        q->ndone = t->done; q->nresult = t->result; q->nerr = t->err; if ((t->f->idx & 255) == W_PARK) { q->ndone = 1; q->nresult = 1; }
        q->zombie = 0; if (!i) { main_frame = t->f; continue; }      /* the main thread goes last, see state_thread */
        InterlockedExchangePointer((void **)&q->nf, t->f); SetEvent(q->kick);
    }
    d3log("state: slot %d loaded, %lu ms", n, (DWORD)((raw_clock() - t0) * 1000 / qpf)); return 1;
}

/* ---- requests of the main thread ---- */
static HANDLE work; static volatile int op, op_slot, op_ok; static int paused;
static int quiet(int ms, int first)      /* all threads of the game parked? */
{
    int i, t; for (t = 0; t < ms; t++) { for (i = first; i < nslots; i++) if (!slots[i].dead && !slots[i].parked) break; if (i == nslots) return 1; Sleep(1); }
    d3log("state: thread %d (%p) is busy, start %08lx", i, slots[i].arg ? ((DWORD *)slots[i].arg)[0x15] : 0); return 0;
}
static DWORD WINAPI state_thread(void *p)
{
    (void)p;
    for (;;) {
        WaitForSingleObject(work, INFINITE); op_ok = 0;
        if (quiet(300, 0)) { Sleep(2); op_ok = op == 1 ? do_save(op_slot) : do_load(op_slot); }
        if (!paused) InterlockedExchange(&gate, 0);
        if (op == 1 || !op_ok) SetEvent(park_done); else { InterlockedExchangePointer((void **)&slots[0].nf, main_frame); SetEvent(slots[0].kick); }
    }
    return 0;
}
/* 0 failed, 1 saved, 2 this is the continuation of a state that was just loaded */
int state_save(int n) { InterlockedExchange(&gate, 1); op = 1; op_slot = n; SetEvent(work); return state_point() ? 2 : op_ok; }
int state_load(int n) { if (!st[n].valid) return 0; InterlockedExchange(&gate, 1); op = 2; op_slot = n; SetEvent(work); state_point(); return 0; }
static int ready; int state_ready(void) { return ready && dev; }
int state_valid(int n) { return st[n].valid; }
/* game threads, clock and sound stand still while the menu is open */
void state_pause(int on)
{
    if (on == paused) return;
    if (on) { paused = 1; InterlockedExchange(&gate, 1); quiet(100, 1); clock_stop = raw_clock(); sound_hold(1); }
    else { paused = 0; clock_off += raw_clock() - clock_stop; clock_stop = 0; sound_hold(0); InterlockedExchange(&gate, 0); }
}

/* called before the game's own start code runs */
void state_init(void)
{
    HMODULE k = GetModuleHandleA("kernel32.dll"), nt = GetModuleHandleA("ntdll.dll"); LARGE_INTEGER f; slot *s;
    QueryPerformanceFrequency(&f); qpf = f.QuadPart; InitializeCriticalSection(&heap_cs); InitializeCriticalSection(&obj_cs);
    park_done = CreateEventA(NULL, FALSE, FALSE, NULL); work = CreateEventA(NULL, FALSE, FALSE, NULL);
    tls_index = TlsAlloc(); tls_off = 0xE10 + tls_index * 4; q_event = (void *)GetProcAddress(nt, "NtQueryEvent"); q_sem = (void *)GetProcAddress(nt, "NtQuerySemaphore");
    cs_init_ex = (void *)GetProcAddress(k, "InitializeCriticalSectionEx"); try_enter = (void *)GetProcAddress(k, "TryEnterCriticalSection");
    if (tls_index >= 64 || !q_event || !q_sem || !cs_init_ex || !add_segment()) { d3log("state: not available"); return; }
    s = new_slot(); own_slot(s);
#define K(n) r_##n = hook_import("KERNEL32.dll", #n, 0, h_##n)
    K(HeapAlloc); K(HeapFree); K(HeapReAlloc); K(HeapSize); K(VirtualAlloc); K(VirtualFree); K(CreateThread); K(ExitThread); K(TlsAlloc); K(CreateFileA); K(CreateFileW); K(CloseHandle); K(GetTickCount);
    r_CEA = hook_import("KERNEL32.dll", "CreateEventA", 0, h_CEA); r_CEW = hook_import("KERNEL32.dll", "CreateEventW", 0, h_CEW); r_CSA = hook_import("KERNEL32.dll", "CreateSemaphoreA", 0, h_CSA);
    r_CSW = hook_import("KERNEL32.dll", "CreateSemaphoreW", 0, h_CSW); r_CSX = hook_import("KERNEL32.dll", "CreateSemaphoreExW", 0, h_CSX); r_CMA = hook_import("KERNEL32.dll", "CreateMutexA", 0, h_CMA);
    r_QPC = hook_import("KERNEL32.dll", "QueryPerformanceCounter", 0, h_QPC); r_timeGetTime = hook_import("WINMM.dll", "timeGetTime", 0, h_timeGetTime);
    r_CSInitSpin = hook_import("KERNEL32.dll", "InitializeCriticalSectionAndSpinCount", 0, h_CSInitSpin); hook_import("KERNEL32.dll", "InitializeCriticalSection", 0, h_CSInit); hook_import("KERNEL32.dll", "DeleteCriticalSection", 0, h_CSDelete);
    real[W_SINGLE] = hook_import("KERNEL32.dll", "WaitForSingleObject", 0, s_single); real[W_MULTI] = hook_import("KERNEL32.dll", "WaitForMultipleObjectsEx", 0, s_multi); real[W_SIGNAL] = hook_import("KERNEL32.dll", "SignalObjectAndWait", 0, s_signal);
    real[W_SLEEP] = hook_import("KERNEL32.dll", "Sleep", 0, s_sleep); real[W_SWITCH] = hook_import("KERNEL32.dll", "SwitchToThread", 0, s_switch); real[W_ENTER] = hook_import("KERNEL32.dll", "EnterCriticalSection", 0, s_enter);
    real[W_SELECT] = hook_import("WS2_32.dll", NULL, 18, s_select); real[W_ACCEPT] = hook_import("WS2_32.dll", NULL, 1, s_accept); real[W_RECV] = hook_import("WS2_32.dll", NULL, 16, s_recv); real[W_RECVFROM] = hook_import("WS2_32.dll", NULL, 17, s_recvfrom); real[W_POLL] = hook_import("WS2_32.dll", "WSAPoll", 0, s_poll);
    real[W_SUSPEND] = hook_import("KERNEL32.dll", "SuspendThread", 0, h_SuspendThread); K(ResumeThread); K(TerminateThread); K(GetExitCodeThread); real[W_CONNECT] = hook_import("WS2_32.dll", NULL, 4, s_connect); r_dsc = hook_import("DSOUND.dll", NULL, 11, h_dsc);
    CreateThread(NULL, 0, state_thread, NULL, 0, NULL); ready = 1;
}
