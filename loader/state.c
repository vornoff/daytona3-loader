/* Save states: the whole game (memory, threads, open files, Direct3D and sound objects) is written to a file and can be
 * put back, also by another process.
 *
 * Everything the memory of the game points to lies at the same address in every session (state.h):
 *   memory   heap functions of the game lead to an arena of our own, the large blocks of the engine to a fixed range.
 *   threads  the threads of the game run on stacks of ours, one fixed place per slot. The system threads behind them
 *            ("workers") are exchangeable. Every blocking call of the game goes through wait_stub: the registers are on
 *            the stack of the slot then and the call itself is made on the worker's own stack. A slot in such a call can
 *            be moved to any earlier one by restoring its stack and returning through the old frame. The main thread
 *            takes part in the same way: Present is such a call, and states are saved and loaded inside of it.
 *   handles  the game gets names; files, events, semaphores and threads behind them are made again from a table.
 *   objects  Direct3D and sound: wrap.c.
 *   the rest critical sections and thread local storage are our own, function addresses from GetProcAddress are jumps in
 *            a table, and the clock continues at the stored time.
 * "Gate": while it is closed, threads that wake up are held before they return to the game. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "state.h"
#include <mmsystem.h>
#include <dsound.h>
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
#define MAXSEG 2
typedef struct chunk { DWORD size, req; struct chunk *next, *prev; } chunk;
typedef struct { int nseg; BYTE *seg[MAXSEG], *top[MAXSEG]; DWORD map[32]; chunk *bin[32][16]; DWORD live, count; } arena;
static arena *A; static BYTE *committed[MAXSEG]; static DWORD seg_size[MAXSEG]; static CRITICAL_SECTION heap_cs;      /* committed: not restored, only grows */
static struct { BYTE *base; DWORD size, used; } big[64]; static int nbig;                 /* large blocks of the engine, from BIG_LO up */

static int in_arena(const void *p) { int i; for (i = 0; i < A->nseg; i++) if ((DWORD)p - (DWORD)A->seg[i] < SEG) return 1; return 0; }
static int add_segment(void)
{
    int i = A ? A->nseg : 0; BYTE *p = (BYTE *)ARENA + i * SEG; if (i == MAXSEG) return 0;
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
            c = (chunk *)A->top[i]; if ((DWORD)((BYTE *)c - A->seg[i]) + n + 32 > seg_size[i]) continue;
            while ((DWORD)((BYTE *)c - A->seg[i]) + n + 32 > (DWORD)(committed[i] - A->seg[i])) {
                DWORD g = seg_size[i] - (DWORD)(committed[i] - A->seg[i]); if (g > (4u << 20)) g = 4u << 20;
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
    int i, b = -1; DWORD at; if (a || !(t & MEM_COMMIT) || prot != PAGE_READWRITE) { d3log("state: VirtualAlloc %p %lu %lx %lx", a, (DWORD)n, t, prot); return r_VirtualAlloc(a, n, t, prot); }
    if (n < 65536) return h_HeapAlloc(NULL, HEAP_ZERO_MEMORY, n);
    n = (n + 65535) & ~65535u; LOCK;
    for (i = 0; i < nbig; i++) if (!big[i].used && big[i].size >= n && (b < 0 || big[i].size < big[b].size)) b = i;
    if (b >= 0) { big[b].used = 1; UNLOCK; memset(big[b].base, 0, big[b].size); return big[b].base; }
    at = nbig ? (DWORD)big[nbig - 1].base + big[nbig - 1].size : BIG_LO;
    if (nbig < 64 && n <= BIG_HI - at && VirtualAlloc((void *)at, n, MEM_COMMIT, PAGE_READWRITE)) { a = (void *)at; big[nbig].base = a; big[nbig].size = n; big[nbig++].used = 1; if (cfg.diag) d3log("state: block %d at %p, %lu KB", nbig, a, (DWORD)n >> 10); }
    else d3log("state: no room for a block of %lu KB", (DWORD)n >> 10);
    UNLOCK; return a;
}
static BOOL WINAPI h_VirtualFree(LPVOID a, SIZE_T n, DWORD t)
{
    int i; if (in_arena(a)) return h_HeapFree(NULL, 0, a);
    LOCK; for (i = 0; i < nbig; i++) if (big[i].base == a) { big[i].used = 0; UNLOCK; return TRUE; }
    UNLOCK; return r_VirtualFree(a, n, t);
}

/* ---- slots and workers ---- */
enum { W_PARK, W_SINGLE, W_MULTI, W_SIGNAL, W_SLEEP, W_SWITCH, W_ENTER, W_SELECT, W_ACCEPT, W_RECV, W_RECVFROM, W_POLL, W_CONNECT, W_PRESENT, W_SUSPEND, W_COUNT };
static const BYTE nargs[W_COUNT] = { 0, 2, 5, 4, 1, 0, 1, 5, 3, 4, 6, 3, 3, 3, 1 };
static void *real[W_COUNT];
typedef struct frame { DWORD fs0, edi, esi, ebx, ebp, idx, ret, a[1]; } frame;
typedef struct worker {
    void *stack; DWORD base, limit, fs0; DWORD *out; DWORD sbase, slimit;      /* used by wait_stub, keep the order */
    volatile LONG parked, gone; int slot; frame *f; int done; DWORD result, err, mxcsr; WORD fcw;
    frame *volatile nf; int ndone; DWORD nresult, nerr, nmxcsr; WORD nfcw;      /* where to go on: a new thread, or a loaded state */
    HANDLE kick, wake, thread; DWORD set[3][65], tv[2];
} worker;
typedef struct { int used; worker *w; volatile LONG asleep; int prio; DWORD tls[64]; } slot_t;
static slot_t slots[MAXSLOT + 1]; __attribute__((used)) static DWORD tls_off; static DWORD tls_index; static volatile LONG gate;      /* the last slot belongs to the timer thread, which has no stack of ours */
static CRITICAL_SECTION obj_cs;
#define SBASE(i) (STACKS + ((i) + 1) * 0x100000u)
#define THUNK_END (THUNKS + 0)

/* ---- handles: the game sees names, 0x00800000 + index * 4 ---- */
enum { H_FREE, H_FILE, H_EVENT, H_SEM, H_THREAD, H_MUTEX, H_STD };
typedef struct { int kind; HANDLE h; DWORD a, b, c, d; int over; char *path; } hent;      /* file: access, share, flags, wide path; event: manual; semaphore: limit; thread: slot, exit code, running; std: number */
#define MAXH 4096
static hent H[MAXH]; static int hfree = 1; static HANDLE old_h[MAXH]; static int nold;
#define NAME(i) ((HANDLE)(0x00800000u + (i) * 4))
static inline int hidx(HANDLE h) { DWORD v = (DWORD)h - 0x00800000u; return v < MAXH * 4 && !(v & 3) && H[v >> 2].kind ? (int)(v >> 2) : -1; }
__attribute__((used)) static HANDLE __cdecl tr(HANDLE h) { DWORD v = (DWORD)h - 0x00800000u; if (v < MAXH * 4) return H[v >> 2].kind ? H[v >> 2].h : INVALID_HANDLE_VALUE; return h; }
static HANDLE new_name(int kind, HANDLE h, DWORD a, DWORD b, DWORD c)
{
    int i, k; DWORD e = GetLastError(); if (!h || h == INVALID_HANDLE_VALUE) return h;
    EnterCriticalSection(&obj_cs); for (k = 0, i = hfree; k < MAXH && (!i || H[i].kind); k++) i = (i + 1) % MAXH;
    if (k == MAXH) { LeaveCriticalSection(&obj_cs); d3log("state: too many handles"); CloseHandle(h); return NULL; }
    hfree = (i + 1) % MAXH; memset(&H[i], 0, sizeof(hent)); H[i].h = h; H[i].a = a; H[i].b = b; H[i].c = c; H[i].kind = kind; LeaveCriticalSection(&obj_cs); SetLastError(e); return NAME(i);
}

/* ---- blocking calls ---- */
#define KICKED 0xDEAD0001u      /* woken by us */
#define HELD 0xDEAD0002u        /* gave up because the gate is closed */
static HRESULT(WINAPI *present)(void *, UINT, UINT); static BOOL try_enter(CRITICAL_SECTION *c);
static DWORD any(worker *w, HANDLE *h, DWORD n, DWORD ms, BOOL alert) { DWORD r; if (!w) return WaitForMultipleObjectsEx(n, h, FALSE, ms, alert); h[n] = w->kick; r = WaitForMultipleObjectsEx(n + 1, h, FALSE, ms, alert); return r == n ? KICKED : r; }
static DWORD do_wait(worker *w, frame *f)      /* w is NULL for threads that are not the game's own */
{
    DWORD *a = f->a, r; HANDLE h[65]; int i;
    switch (f->idx & 255) {
    case W_SINGLE: h[0] = tr((HANDLE)a[0]); return a[1] ? any(w, h, 1, a[1], FALSE) : WaitForSingleObject(h[0], 0);
    case W_SIGNAL:
        if (!(f->idx & 256)) { f->idx |= 256; h[0] = tr((HANDLE)a[0]); if (!SetEvent(h[0]) && !ReleaseSemaphore(h[0], 1, NULL)) ReleaseMutex(h[0]); }
        h[0] = tr((HANDLE)a[1]); return any(w, h, 1, a[2], a[3]);
    case W_MULTI:
        if (a[0] > 63) return WAIT_FAILED;
        for (r = 0; r < a[0]; r++) h[r] = tr(((HANDLE *)a[1])[r]);
        if (!a[2] || a[0] == 1) return any(w, h, a[0], a[3], a[4]);
        for (r = 0; ; r += 5) { DWORD x = WaitForMultipleObjectsEx(a[0], h, TRUE, a[3] - r < 5 ? a[3] - r : 5, a[4]); if (x != WAIT_TIMEOUT || a[3] - r <= 5 || (w && (w->nf || w->gone))) return x; }
    case W_SLEEP: if (a[0] < 2 || !w) { Sleep(a[0]); return 0; } return WaitForSingleObject(w->kick, a[0]) == WAIT_OBJECT_0 ? KICKED : 0;
    case W_SWITCH: return SwitchToThread();
    case W_ENTER: for (r = 0; !try_enter((CRITICAL_SECTION *)a[0]); r++) { if (w && (w->nf || w->gone)) return 0; if (r < 50) YieldProcessor(); else if (r < 2000) SwitchToThread(); else Sleep(1); if (gate && w) return HELD; } return 0;
    case W_SELECT:      /* works on copies: when a state has been loaded meanwhile, the lists are no longer there */
        for (i = 0; i < 3; i++) if (a[i + 1]) memcpy(w->set[i], (void *)a[i + 1], 260);
        r = ((DWORD(WINAPI *)(DWORD, void *, void *, void *, void *))real[W_SELECT])(a[0], a[1] ? w->set[0] : NULL, a[2] ? w->set[1] : NULL, a[3] ? w->set[2] : NULL, a[4] ? memcpy(w->tv, (void *)a[4], 8) : NULL); if (r == ~0u && GetLastError() == 10038) { r = 0; SetLastError(0); Sleep(10); } return r;
    case W_ACCEPT: r = ((DWORD(WINAPI *)(DWORD, DWORD, DWORD))real[W_ACCEPT])(a[0], a[1], a[2]); goto net;
    case W_RECV: r = ((DWORD(WINAPI *)(DWORD, DWORD, DWORD, DWORD))real[W_RECV])(a[0], a[1], a[2], a[3]); goto net;
    case W_RECVFROM: r = ((DWORD(WINAPI *)(DWORD, DWORD, DWORD, DWORD, DWORD, DWORD))real[W_RECVFROM])(a[0], a[1], a[2], a[3], a[4], a[5]); goto net;
    case W_CONNECT: return ((DWORD(WINAPI *)(DWORD, DWORD, DWORD))real[W_CONNECT])(a[0], a[1], a[2]);
    case W_POLL: return ((DWORD(WINAPI *)(DWORD, DWORD, DWORD))real[W_POLL])(a[0], a[1], a[2]);
    case W_SUSPEND: i = w->slot; if (!(f->idx & 256)) { f->idx |= 256; ResetEvent(w->wake); InterlockedExchange(&slots[i].asleep, 1); } h[0] = w->wake; for (;;) { if (!slots[i].asleep) return 0; r = any(w, h, 1, 50, FALSE); if (r == KICKED) return r; }
    }
    return 0;
net: if (r == ~0u && GetLastError() == 10038) SetLastError(10035);      /* a socket of an earlier session: nothing there */
    return r;
}
static void get_fp(worker *w) { __asm__("fnstcw %0" : "=m"(w->fcw)); __asm__("stmxcsr %0" : "=m"(w->mxcsr)); }
static void set_fp(worker *w) { __asm__("fnclex\n\t fldcw %0" : : "m"(w->fcw)); w->mxcsr &= ~63u; __asm__("ldmxcsr %0" : : "m"(w->mxcsr)); }
static VOID(WINAPI *r_ExitThread)(DWORD);
/* Runs on the worker's own stack; returns the frame to go on with, or waits for work if there is none. "parked" is set
 * whenever the thread touches nothing of the game: in the blocking call and while it is held at the gate. */
__attribute__((used)) static frame *__cdecl wait_handler(worker *w, frame *f)
{
    DWORD *to, r; get_fp(w); w->done = 0; w->f = f;
    if (f && (f->idx & 255) == W_PRESENT) { w->result = present(wrap_real((void *)f->a[0]), f->a[1], f->a[2]); w->err = 0; w->done = 1; wrap_frame(); }
    for (;;) {
        InterlockedExchange(&w->parked, 1);
        if (w->f && !w->done && !w->nf && !w->gone) {
            do { r = do_wait(w, w->f); w->err = GetLastError(); } while (r == KICKED && !w->nf && !w->gone);
            if (!w->nf && !w->gone && r != HELD && r != KICKED) { w->result = r; w->done = 1; }
        }
        for (;;) {
            if (w->gone) { CloseHandle(w->kick); CloseHandle(w->wake); CloseHandle(w->thread); free(w); r_ExitThread(0); }
            if (w->nf) { w->f = w->nf; w->done = w->ndone; w->result = w->nresult; w->err = w->nerr; w->fcw = w->nfcw; w->mxcsr = w->nmxcsr; ResetEvent(w->kick); InterlockedExchangePointer((void **)&w->nf, NULL); break; }
            if (w->f && w->done) {
                InterlockedExchange(&w->parked, 0);
                if (!gate) { f = w->f; if ((f->idx & 255) == W_SELECT) for (r = 0; r < 3; r++) if (f->a[r + 1]) memcpy((void *)f->a[r + 1], w->set[r], 260);
                     r = f->ret; to = f->a + nargs[f->idx & 255]; to[-1] = r; to[-2] = w->result; w->out = to - 2; w->f = NULL; set_fp(w); SetLastError(w->err); return f; }
                InterlockedExchange(&w->parked, 1);
            } else if (w->f && !gate) break;
            WaitForSingleObject(w->kick, w->f ? 10 : 1000);
        }
    }
}
/* the same call for a thread without a worker (the timer) */
__attribute__((used)) static DWORD *__cdecl plain_wait(frame *f) { DWORD r = do_wait(NULL, f), e = GetLastError(), ret = f->ret, *to = f->a + nargs[f->idx & 255]; to[-1] = ret; to[-2] = r; SetLastError(e); return to - 2; }
__attribute__((naked, used)) static void wait_stub(void)
{
    __asm__("pushl %ebp\n\t pushl %ebx\n\t pushl %esi\n\t pushl %edi\n\t pushl %fs:0\n\t movl _tls_off,%ecx\n\t movl %fs:(%ecx),%esi\n\t movl %esp,%edi\n\t testl %esi,%esi\n\t jz 1f\n\t"
            "movl (%esi),%esp\n\t movl 4(%esi),%eax\n\t movl %eax,%fs:4\n\t movl 8(%esi),%eax\n\t movl %eax,%fs:8\n\t movl 12(%esi),%eax\n\t movl %eax,%fs:0\n\t"
            "cld\n\t pushl %edi\n\t pushl %esi\n\t call _wait_handler\n"
            "_go_on: movl 16(%esi),%ecx\n\t movl 20(%esi),%edx\n\t movl %edx,%fs:4\n\t movl 24(%esi),%edx\n\t movl %edx,%fs:8\n"
            "2: movl (%eax),%edx\n\t movl %edx,%fs:0\n\t movl 4(%eax),%edi\n\t movl 8(%eax),%esi\n\t movl 12(%eax),%ebx\n\t movl 16(%eax),%ebp\n\t movl %ecx,%esp\n\t popl %eax\n\t ret\n"
            "1: pushl %edi\n\t call _plain_wait\n\t movl %eax,%ecx\n\t movl %edi,%eax\n\t jmp 2b");
}
/* a worker starts here, on its own stack, and never comes back */
__attribute__((naked, used)) static void __cdecl serve(worker *w)
{
    (void)w; __asm__("movl 4(%esp),%esi\n\t andl $-16,%esp\n\t subl $8,%esp\n\t movl %esp,(%esi)\n\t movl %fs:4,%eax\n\t movl %eax,4(%esi)\n\t movl %fs:8,%eax\n\t movl %eax,8(%esi)\n\t movl %fs:0,%eax\n\t movl %eax,12(%esi)\n\t pushl $0\n\t pushl %esi\n\t call _wait_handler\n\t jmp _go_on");
}
#define STUB(n, i) __attribute__((naked)) static void n(void) { __asm__("pushl $" #i "\n\t jmp _wait_stub"); }
STUB(s_single, 1) STUB(s_multi, 2) STUB(s_signal, 3) STUB(s_sleep, 4) STUB(s_switch, 5) STUB(s_select, 7) STUB(s_accept, 8) STUB(s_recv, 9) STUB(s_recvfrom, 10) STUB(s_poll, 11) STUB(s_connect, 12) STUB(s_present, 13)
void *present_stub = s_present;

static worker *me(void) { return TlsGetValue(tls_index); }
static int my_slot(void) { worker *w = me(); return w ? w->slot : MAXSLOT; }

/* ---- critical sections: LockCount = depth, OwningThread = slot + 1; no thread id of the system in them ---- */
static BOOL try_enter(CRITICAL_SECTION *c)
{
    LONG id = my_slot() + 1; if ((LONG)(LONG_PTR)c->OwningThread == id) { c->RecursionCount++; return TRUE; }
    if (InterlockedCompareExchange((volatile LONG *)&c->OwningThread, id, 0)) return FALSE;
    c->RecursionCount = 1; return TRUE;
}
__attribute__((used)) static BOOL WINAPI h_TryEnter(CRITICAL_SECTION *c) { return try_enter(c); }
__attribute__((naked)) static void s_enter(void) { __asm__("pushl 4(%esp)\n\t call _h_TryEnter@4\n\t testl %eax,%eax\n\t jz 1f\n\t ret $4\n 1: pushl $6\n\t jmp _wait_stub"); }
static VOID WINAPI h_Leave(CRITICAL_SECTION *c) { if (!--c->RecursionCount) InterlockedExchange((volatile LONG *)&c->OwningThread, 0); }
static BOOL WINAPI h_CSInitSpin(CRITICAL_SECTION *c, DWORD n) { memset(c, 0, sizeof(*c)); c->SpinCount = n; return TRUE; }
static VOID WINAPI h_CSInit(CRITICAL_SECTION *c) { memset(c, 0, sizeof(*c)); }
static VOID WINAPI h_CSDelete(CRITICAL_SECTION *c) { memset(c, 0, sizeof(*c)); }

/* ---- thread local storage ---- */
static struct { int used; void(WINAPI *cb)(void *); } fls[64];
static DWORD WINAPI h_FlsAlloc(void(WINAPI *cb)(void *)) { int i, k; EnterCriticalSection(&obj_cs); for (i = 1; i < 64 && fls[i].used; i++) {} if (i < 64) { fls[i].used = 1; fls[i].cb = cb; for (k = 0; k <= MAXSLOT; k++) slots[k].tls[i] = 0; } LeaveCriticalSection(&obj_cs); return i < 64 ? (DWORD)i : TLS_OUT_OF_INDEXES; }
static DWORD WINAPI h_TlsAlloc(void) { return h_FlsAlloc(NULL); }
static BOOL WINAPI h_FlsFree(DWORD i) { if (i >= 64) return FALSE; fls[i].used = 0; return TRUE; }
static void *WINAPI h_FlsGet(DWORD i) { void *p = i < 64 ? (void *)slots[my_slot()].tls[i] : NULL; SetLastError(i < 64 ? 0 : ERROR_INVALID_PARAMETER); return p; }
static BOOL WINAPI h_FlsSet(DWORD i, void *v) { if (i >= 64) return FALSE; slots[my_slot()].tls[i] = (DWORD)v; return TRUE; }
static DWORD WINAPI h_GetCurrentThreadId(void) { return 0x100 + my_slot() * 4; }

/* ---- threads ---- */
static DWORD last_handler(void) { DWORD *r; __asm__("movl %%fs:0,%0" : "=r"(r)); while (r != (DWORD *)~0u && r[0] != ~0u) r = (DWORD *)r[0]; return r == (DWORD *)~0u ? 0 : r[1]; }
static DWORD chain_end;      /* the system expects its own handler at the end of the exception chain */
static void end_of_chain(int i) { DWORD *t = (DWORD *)(SBASE(i) - 16); t[0] = ~0u; t[1] = chain_end; }
static DWORD WINAPI worker_main(void *p) { worker *w = p; TlsSetValue(tls_index, w); serve(w); return 0; }
static worker *new_worker(int i)
{
    worker *w = calloc(1, sizeof(worker)); if (!w) return NULL;
    w->slot = i; w->sbase = SBASE(i); w->slimit = SBASE(i) - 0x100000 + 4096; w->kick = CreateEventA(NULL, FALSE, FALSE, NULL); w->wake = CreateEventA(NULL, FALSE, FALSE, NULL); w->parked = 1; slots[i].w = w; return w;
}
static int spawn(int i) { worker *w = slots[i].w; if (w) return 1; if (!(w = new_worker(i))) return 0; w->thread = CreateThread(NULL, 262144, worker_main, w, 0, NULL); return w->thread != NULL; }
static void drop_worker(int i) { worker *w = slots[i].w; slots[i].w = NULL; if (w) { InterlockedExchange(&w->gone, 1); SetEvent(w->kick); } }      /* it ends as soon as its call returns */
static int stack_ready(int i) { return VirtualAlloc((void *)(SBASE(i) - 0x100000 + 4096), 0x100000 - 4096, MEM_COMMIT, PAGE_READWRITE) != NULL; }
/* a frame that enters fn(arg) and returns to THUNK_END */
static void first_frame(int i, void *fn, void *arg, int suspended)
{
    DWORD *t = (DWORD *)(SBASE(i) - 64); frame *f; worker *w = slots[i].w; int n = suspended ? 1 : 0;
    t[0] = THUNK_END; t[1] = (DWORD)arg; f = (frame *)(t - n - 7); memset(f, 0, 28); end_of_chain(i); f->fs0 = SBASE(i) - 16; f->ret = (DWORD)fn; f->idx = suspended ? W_SUSPEND | 256 : W_PARK;
    w->ndone = !suspended; w->nresult = w->nerr = 0; w->nfcw = 0x27f; w->nmxcsr = 0x1f80; InterlockedExchangePointer((void **)&w->nf, f); SetEvent(w->kick);
}
static void end_thread(int i, DWORD code)
{
    int k; EnterCriticalSection(&obj_cs); for (k = 0; k < MAXH; k++) if (H[k].kind == H_THREAD && H[k].a == (DWORD)i && H[k].c) { H[k].b = code; H[k].c = 0; SetEvent(H[k].h); }
    slots[i].used = 0; LeaveCriticalSection(&obj_cs);
}
__attribute__((used)) static int __cdecl leave_thread(void)      /* still on the stack of the game */
{
    int i = my_slot(), k; for (k = 1; k < 64; k++) if (fls[k].used && fls[k].cb && slots[i].tls[k]) { void *v = (void *)slots[i].tls[k]; slots[i].tls[k] = 0; fls[k].cb(v); }
    if (cfg.diag) d3log("state: thread %d ended", i);
    return i;
}
__attribute__((used)) static void __cdecl gone_thread(worker *w, int i, DWORD code) { slots[i].w = NULL; end_thread(i, code); w->gone = 1; wait_handler(w, NULL); }
/* leaves the stack of the slot first, because another thread may get it at once */
__attribute__((naked, used)) static void h_ExitThread(void)
{
    __asm__("movl 4(%esp),%ebx\n\t call _leave_thread\n\t movl _tls_off,%ecx\n\t movl %fs:(%ecx),%esi\n\t movl (%esi),%esp\n\t movl 4(%esi),%ecx\n\t movl %ecx,%fs:4\n\t movl 8(%esi),%ecx\n\t movl %ecx,%fs:8\n\t movl 12(%esi),%ecx\n\t movl %ecx,%fs:0\n\t"
            "pushl %ebx\n\t pushl %eax\n\t pushl %esi\n\t call _gone_thread\n\t hlt");
}
__attribute__((naked, used)) static void returned(void) { __asm__("pushl %eax\n\t pushl $0\n\t jmp _h_ExitThread"); }
static HANDLE WINAPI h_CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T st, LPTHREAD_START_ROUTINE fn, LPVOID arg, DWORD fl, LPDWORD id)
{
    int i; HANDLE h; (void)sa; EnterCriticalSection(&obj_cs); for (i = 1; i < MAXSLOT && slots[i].used; i++) {}
    if (i < MAXSLOT) slots[i].used = 1;
    LeaveCriticalSection(&obj_cs);
    if (i == MAXSLOT || st > 0x100000 || !stack_ready(i) || !(h = new_name(H_THREAD, CreateEventA(NULL, TRUE, FALSE, NULL), i, STILL_ACTIVE, 1))) { d3log("state: no thread, stack %lu", (DWORD)st); if (i < MAXSLOT) slots[i].used = 0; SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    memset(slots[i].tls, 0, sizeof(slots[i].tls)); slots[i].prio = 0; slots[i].asleep = (fl & CREATE_SUSPENDED) != 0; if (!spawn(i)) { d3log("state: no worker"); return NULL; }
    if (id) *id = 0x100 + i * 4;
    first_frame(i, fn, arg, fl & CREATE_SUSPENDED); return h;
}
static int thread_of(HANDLE h) { int k; if (h == GetCurrentThread()) return my_slot(); k = hidx(h); return k >= 0 && H[k].kind == H_THREAD && H[k].c ? (int)H[k].a : -1; }
/* the sound system lets a thread suspend itself until it is resumed: a normal wait */
__attribute__((used)) static int __cdecl own_thread(HANDLE h) { int i = thread_of(h); if (i >= 0 && i == my_slot() && i < MAXSLOT) return 1; d3log("state: another thread is suspended (%p)", h); return 0; }
__attribute__((naked)) static void h_SuspendThread(void) { __asm__("pushl 4(%esp)\n\t call _own_thread\n\t addl $4,%esp\n\t testl %eax,%eax\n\t jnz 1f\n\t movl $-1,%eax\n\t ret $4\n 1: pushl $14\n\t jmp _wait_stub"); }
static DWORD WINAPI h_ResumeThread(HANDLE h) { int i = thread_of(h); if (i < 0 || i == MAXSLOT) return ~0u; if (!InterlockedExchange(&slots[i].asleep, 0)) return 0; if (slots[i].w) SetEvent(slots[i].w->wake); return 1; }
static BOOL WINAPI h_TerminateThread(HANDLE h, DWORD c) { int i = thread_of(h); if (i <= 0 || i == MAXSLOT) return FALSE; if (cfg.diag) d3log("state: thread %d is killed, parked %ld", i, slots[i].w ? slots[i].w->parked : -1); if (slots[i].w && !slots[i].w->parked) TerminateThread(slots[i].w->thread, c), slots[i].w = NULL; else drop_worker(i); end_thread(i, c); return TRUE; }
static BOOL WINAPI h_GetExitCodeThread(HANDLE h, DWORD *c) { int k = hidx(h); if (k < 0 || H[k].kind != H_THREAD) return GetExitCodeThread(h, c); *c = H[k].b; return TRUE; }
static HANDLE os_thread(HANDLE h) { int i = thread_of(h); return i < 0 ? NULL : i == MAXSLOT ? GetCurrentThread() : slots[i].w ? slots[i].w->thread : NULL; }
static BOOL WINAPI h_SetThreadPriority(HANDLE h, int p) { int i = thread_of(h); if (i >= 0) slots[i].prio = p; return SetThreadPriority(os_thread(h), p); }
static int WINAPI h_GetThreadPriority(HANDLE h) { int i = thread_of(h); return i >= 0 ? slots[i].prio : THREAD_PRIORITY_ERROR_RETURN; }
static BOOL WINAPI h_GetThreadTimes(HANDLE h, FILETIME *a, FILETIME *b, FILETIME *c, FILETIME *d) { return GetThreadTimes(os_thread(h), a, b, c, d); }
static DWORD_PTR WINAPI h_SetThreadAffinityMask(HANDLE h, DWORD_PTR m) { return SetThreadAffinityMask(os_thread(h), m); }

/* ---- the timer of the sound system ---- */
static struct { DWORD id, ms, user, flags; LPTIMECALLBACK cb; } tm_; static volatile LONG in_cb; static HANDLE tm_thread;
static DWORD WINAPI timer_main(void *p)
{
    LARGE_INTEGER due; HANDLE t = CreateWaitableTimerA(NULL, FALSE, NULL); (void)p; due.QuadPart = -10000; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    SetWaitableTimer(t, &due, 1, NULL, NULL, FALSE); { DWORD n = 0; for (;;) { WaitForSingleObject(t, 20); if (!tm_.id || ++n < tm_.ms) continue; n = 0;
        InterlockedExchange(&in_cb, 1); if (gate || !tm_.id) { InterlockedExchange(&in_cb, 0); continue; }
        if (tm_.flags & TIME_CALLBACK_EVENT_SET) SetEvent(tr((HANDLE)tm_.cb)); else if (tm_.flags & TIME_CALLBACK_EVENT_PULSE) PulseEvent(tr((HANDLE)tm_.cb)); else tm_.cb(tm_.id, 0, tm_.user, 0, 0);
        if (!(tm_.flags & TIME_PERIODIC)) tm_.id = 0;
        InterlockedExchange(&in_cb, 0); } }
    return 0;
}
static MMRESULT WINAPI h_timeSetEvent(UINT ms, UINT res, LPTIMECALLBACK cb, DWORD_PTR user, UINT fl)
{
    (void)res; d3log("state: timer, every %u ms, flags %x", ms, fl); if (tm_.id) { d3log("state: a second timer is not covered"); return 0; }
    tm_.ms = ms ? ms : 1; tm_.cb = cb; tm_.user = user; tm_.flags = fl; tm_.id = 1; if (!tm_thread) tm_thread = CreateThread(NULL, 0, timer_main, NULL, 0, NULL);
    return 1;
}
static MMRESULT WINAPI h_timeKillEvent(UINT id) { if (id != 1 || !tm_.id) return MMSYSERR_INVALPARAM; tm_.id = 0; while (in_cb && my_slot() != MAXSLOT) Sleep(0); return 0; }

/* ---- clock ---- */
static volatile LONGLONG clock_off; static volatile LONGLONG clock_stop; static LONGLONG qpf;      /* in QPC units */
static LONGLONG raw_clock(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static LONGLONG clock_shift(void) { LONGLONG s = clock_stop; return clock_off + (s ? raw_clock() - s : 0); }
static DWORD game_ms(void) { return (DWORD)((raw_clock() - clock_shift()) * 1000 / qpf); }      /* all three clocks have the same origin, so they fit together after a load */
static DWORD WINAPI h_timeGetTime(void) { return game_ms(); }
static DWORD WINAPI h_GetTickCount(void) { return game_ms(); }
static BOOL WINAPI h_QPC(LARGE_INTEGER *t) { t->QuadPart = raw_clock() - clock_shift(); return TRUE; }

/* ---- handle functions ---- */
static HANDLE file_name(HANDLE h, const WCHAR *n, DWORD a, DWORD s, DWORD f)
{
    HANDLE r = new_name(H_FILE, h, a, s, f); int i = hidx(r); DWORD e = GetLastError(); if (i >= 0) { DWORD z = (lstrlenW(n) + 1) * 2; if ((H[i].path = malloc(z))) memcpy(H[i].path, n, z); if (f & FILE_FLAG_OVERLAPPED) d3log("state: overlapped file %ls", n); } SetLastError(e); return r;
}
static HANDLE WINAPI h_CreateFileW(LPCWSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES x, DWORD c, DWORD f, HANDLE t) { return file_name(CreateFileW(n, a, s, x, c, f, t), n, a, s, f); }
static HANDLE WINAPI h_CreateFileA(LPCSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES x, DWORD c, DWORD f, HANDLE t) { WCHAR w[1024]; HANDLE h = CreateFileA(n, a, s, x, c, f, t); DWORD e = GetLastError(); if (h == INVALID_HANDLE_VALUE) return h; MultiByteToWideChar(CP_ACP, 0, n, -1, w, 1024); SetLastError(e); return file_name(h, w, a, s, f); }
static HANDLE WINAPI h_CEA(LPSECURITY_ATTRIBUTES s, BOOL m, BOOL i, LPCSTR n) { return new_name(H_EVENT, CreateEventA(s, m, i, n), m, 0, 0); }
static HANDLE WINAPI h_CEW(LPSECURITY_ATTRIBUTES s, BOOL m, BOOL i, LPCWSTR n) { return new_name(H_EVENT, CreateEventW(s, m, i, n), m, 0, 0); }
static HANDLE WINAPI h_CSA(LPSECURITY_ATTRIBUTES s, LONG i, LONG m, LPCSTR n) { return new_name(H_SEM, CreateSemaphoreA(s, i, m, n), m, 0, 0); }
static HANDLE WINAPI h_CSW(LPSECURITY_ATTRIBUTES s, LONG i, LONG m, LPCWSTR n) { return new_name(H_SEM, CreateSemaphoreW(s, i, m, n), m, 0, 0); }
static HANDLE WINAPI h_CSX(LPSECURITY_ATTRIBUTES s, LONG i, LONG m, LPCWSTR n, DWORD f, DWORD a) { (void)f; (void)a; return new_name(H_SEM, CreateSemaphoreW(s, i, m, n), m, 0, 0); }
static HANDLE WINAPI h_CMA(LPSECURITY_ATTRIBUTES s, BOOL i, LPCSTR n) { return new_name(H_MUTEX, CreateMutexA(s, i, n), 0, 0, 0); }
static HANDLE WINAPI h_GetStdHandle(DWORD n) { int i; HANDLE h = GetStdHandle(n); if (!h || h == INVALID_HANDLE_VALUE) return h; for (i = 0; i < MAXH; i++) if (H[i].kind == H_STD && H[i].a == n) return NAME(i); DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS); return new_name(H_STD, h, n, 0, 0); }
static BOOL WINAPI h_CloseHandle(HANDLE h)
{
    int i = hidx(h); HANDLE r; if (i < 0) { if ((DWORD)h - 0x00800000u < MAXH * 4) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; } return CloseHandle(h); }
    EnterCriticalSection(&obj_cs); r = H[i].h; free(H[i].path); H[i].path = NULL; H[i].kind = H_FREE; LeaveCriticalSection(&obj_cs); return CloseHandle(r);
}
/* functions that take a handle first and nothing else of interest */
#define FIRST(X) X(0, SetEvent) X(1, ResetEvent) X(2, ReleaseSemaphore) X(3, ReleaseMutex) X(4, ReadFile) X(5, WriteFile) X(6, SetFilePointer) X(7, SetFilePointerEx) X(8, GetFileSize) X(9, GetFileSizeEx) X(10, GetFileTime) X(11, SetFileTime) X(12, GetFileType) \
    X(13, FlushFileBuffers) X(14, SetEndOfFile) X(15, GetFileInformationByHandle) X(16, PeekNamedPipe) X(17, GetConsoleMode) X(18, ReadConsoleW) X(19, WriteConsoleA) X(20, WriteConsoleW) X(21, CreateFileMappingA)
__attribute__((used)) static void *first_fn[22];
#define FN(i, n) __attribute__((naked)) static void t_##n(void) { __asm__("pushl 4(%esp)\n\t call _tr\n\t addl $4,%esp\n\t movl %eax,4(%esp)\n\t jmp *_first_fn+4*" #i); }
FIRST(FN)

/* ---- functions found at run time: the game keeps a jump in the table instead of the address ---- */
static struct { char dll[32], name[40]; } dyn[128]; static int ndyn; __attribute__((used)) static void *dyn_fn[128];
static void set_dyn(int i, void *fn) { BYTE *t = (BYTE *)THUNKS + 0x100 + i * 8; dyn_fn[i] = fn; t[0] = 0xFF; t[1] = 0x25; *(void **)(t + 2) = &dyn_fn[i]; }
static FARPROC WINAPI h_GetProcAddress(HMODULE m, LPCSTR n)
{
    FARPROC f = GetProcAddress(m, n); char path[MAX_PATH], *b; int i; DWORD e = GetLastError(); if (!f || (DWORD)n < 65536) { if (f) d3log("state: function by number %lu", (DWORD)n); return f; }
    if (!strcmp(n, "FlsAlloc")) f = (void *)h_FlsAlloc; else if (!strcmp(n, "FlsFree")) f = (void *)h_FlsFree; else if (!strcmp(n, "FlsGetValue")) f = (void *)h_FlsGet; else if (!strcmp(n, "FlsSetValue")) f = (void *)h_FlsSet;
    if (!strcmp(n, "GetTickCount64") || strstr(n, "Threadpool") || !strcmp(n, "InitializeCriticalSectionEx") || !strcmp(n, "GetCurrentProcessorNumber")) { SetLastError(ERROR_PROC_NOT_FOUND); return NULL; }      /* the runtime has replacements that go through the imports */
    GetModuleFileNameA(m, path, MAX_PATH); b = strrchr(path, '\\'); b = b ? b + 1 : path; EnterCriticalSection(&obj_cs); for (i = 0; i < ndyn && (strcmp(dyn[i].name, n) || lstrcmpiA(dyn[i].dll, b)); i++) {}
    if (i == ndyn) { if (ndyn == 128) { LeaveCriticalSection(&obj_cs); return f; } lstrcpynA(dyn[i].dll, b, 32); lstrcpynA(dyn[i].name, n, 40); set_dyn(i, (void *)f); ndyn++; d3log("state: function %s %s", b, n); }
    LeaveCriticalSection(&obj_cs); SetLastError(e); return (FARPROC)(THUNKS + 0x100 + i * 8);
}
static void *WINAPI same(void *p) { return p; }      /* EncodePointer and DecodePointer use a secret of the process */

/* ---- sound ---- */
static HRESULT(WINAPI *r_dsc)(const GUID *, IDirectSound8 **, IUnknown *);
static HRESULT WINAPI h_dsc(const GUID *g, IDirectSound8 **out, IUnknown *u) { HRESULT hr = r_dsc(g, out, u); d3log("DirectSoundCreate8 -> %08lx", hr); if (SUCCEEDED(hr)) *out = wrap_single(K_DSOUND, *out); return hr; }

/* ---- states ---- */
#define MAGIC 0x53334433u      /* "3D3S" */
#define VERSION 3
typedef struct { DWORD magic, version, w, h; SYSTEMTIME at; DWORD meta, nkeys, keys_at, res[5]; } header;      /* 64 bytes; preview; packed stream; keys of the store at keys_at */
static struct { int valid; SYSTEMTIME at; DWORD *thumb; int w, h; } st[STATES];
static void state_path(int n, char *o, const char *ext) { wsprintfA(o, "states\\slot%d.%s", n, ext); }
int state_valid(int n) { return st[n].valid; }
const DWORD *state_thumb(int n) { return st[n].thumb; }
const SYSTEMTIME *state_time(int n) { return &st[n].at; }
static int ready; int state_ready(void) { return ready; }

static int zero(const void *p) { const DWORD *q = p, *e = q + 1024; for (; q < e; q += 4) if (q[0] | q[1] | q[2] | q[3]) return 0; return 1; }
typedef struct { DWORD a, n; } run_;
/* splits [addr, addr + len) into runs without empty pages; everything between is zero */
static void runs(buf *b, DWORD addr, DWORD len)
{
    DWORD a = addr, e = addr + len, n, at = b->n, c = 0; b_u32(b, addr); b_u32(b, len); b_u32(b, 0);
    while (a < e) {
        while (a < e && a + 4096 <= e && !(a & 4095) && zero((void *)a)) a += 4096;
        for (n = a; n < e && !(n + 4096 <= e && !(n & 4095) && zero((void *)n)); n = (n & ~4095u) + 4096) {}
        if (n > e) n = e;
        if (n == a) break;
        { run_ r = { a, n - a }; b_put(b, &r, 8); } c++; a = n;
    }
    if (!b->bad) ((DWORD *)(b->p + at))[2] = c;
}
static void clear_gap(DWORD a, DWORD e) { DWORD n; for (; a < e; a = n) { n = (a & ~4095u) + 4096; if (n > e) n = e; if ((a & 4095) || n - a < 4096 || !zero((void *)a)) memset((void *)a, 0, n - a); } }
static LONG(NTAPI *q_event)(HANDLE, int, void *, ULONG, ULONG *), (NTAPI *q_sem)(HANDLE, int, void *, ULONG, ULONG *);

static int paused; static DWORD runs_at;
static int quiet(int ms)      /* all other threads of the game parked? */
{
    int i = 0, t; for (t = 0; t < ms; t++) { for (i = 1; i < MAXSLOT; i++) if (slots[i].used && slots[i].w && !slots[i].w->parked) break; if (i == MAXSLOT && !in_cb) return 1; Sleep(1); }
    if (i < MAXSLOT) d3log("state: thread %d is busy", i); else d3log("state: the timer is busy");
    return 0;
}
static int put_meta(buf *b, frame *f)
{
    int i; DWORD at, c; LARGE_INTEGER li; LONGLONG t = raw_clock() - clock_shift();
    b_u32(b, (DWORD)game_window); b_put(b, &t, 8); b_u32(b, nbig); b_put(b, big, sizeof(big)); b_put(b, fls, sizeof(fls)); b_put(b, &tm_, sizeof(tm_)); b_u32(b, ndyn); b_put(b, dyn, sizeof(dyn));
    for (i = 0; i <= MAXSLOT; i++) {
        slot_t *s = &slots[i]; worker *w = s->w; int used = i == MAXSLOT ? 1 : s->used; b_u32(b, used); if (!used) continue;
        b_u32(b, s->asleep); b_u32(b, s->prio); b_put(b, s->tls, sizeof(s->tls)); if (i == MAXSLOT) continue;
        if (!w || (i && w->nf)) { d3log("state: thread %d has no frame", i); return 0; }
        { DWORD v[6] = { (DWORD)(i ? w->f : f), i ? (DWORD)w->done : 1, i ? w->result : 0, w->err, w->fcw, w->mxcsr }; if (!v[0]) { d3log("state: thread %d has no frame", i); return 0; } b_put(b, v, 24); }
    }
    for (i = 0; i < MAXH; i++) if (H[i].kind) {
        hent *h = &H[i]; DWORD v[8] = { i, h->kind, h->a, h->b, h->c, 0, 0, 0 }, q[2] = { 0 };
        if (h->kind == H_FILE) { li.QuadPart = 0; if (SetFilePointerEx(h->h, li, &li, FILE_CURRENT)) { v[5] = li.LowPart; v[6] = li.HighPart; } v[7] = h->path ? (lstrlenW((WCHAR *)h->path) + 1) * 2 : 0; }
        if (h->kind == H_EVENT) { q_event(h->h, 0, q, 8, NULL); v[5] = q[1]; }
        if (h->kind == H_SEM) { q_sem(h->h, 0, q, 8, NULL); v[5] = q[0]; }
        b_put(b, v, 32); if (v[7]) b_put(b, h->path, v[7]);
    }
    b_u32(b, ~0u); if (!wrap_save_list(b)) return 0;
    runs_at = at = b->n; b_u32(b, 0); c = 0;
#define R(a, n) { runs(b, a, n); c++; }
    R(0x1515000, 0x2364000 - 0x1515000) for (i = 0; i < A->nseg; i++) R((DWORD)A->seg[i], A->top[i] + 16 - A->seg[i])
    for (i = 0; i < nbig; i++) if (big[i].used) R((DWORD)big[i].base, big[i].size)
    for (i = 0; i < MAXSLOT; i++) if (slots[i].used) { DWORD a = (DWORD)(i ? slots[i].w->f : f); R(a, SBASE(i) - a) }
    if (!b->bad) *(DWORD *)(b->p + at) = c;
    return !b->bad;
}
static int write_state(int n, frame *f, const DWORD *thumb)
{
    char tmp[64], name[64]; HANDLE file; header hd = { 0 }; buf b = { 0 }; DWORD w, k, c, i, mb = 0, mbf; int ok; LONGLONG t0 = raw_clock();
    CreateDirectoryA("states", NULL); state_path(n, tmp, "tmp"); state_path(n, name, "d3s");
    file = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL); if (file == INVALID_HANDLE_VALUE) { d3log("state: cannot create %s (%lu)", tmp, GetLastError()); return 0; }
    ok = wrap_save_settle() && put_meta(&b, f); hd.magic = MAGIC; hd.version = VERSION; hd.w = cfg.width; hd.h = cfg.height; GetLocalTime(&hd.at); hd.meta = b.n;
    ok = ok && WriteFile(file, &hd, sizeof(hd), &w, NULL) && WriteFile(file, thumb, THUMB_W * THUMB_H * 4, &w, NULL) && pack_open_write(file);
    if (ok) {
        ok = pack_write(b.p, b.n);
        ok = ok && wrap_save_data(); 
        if (ok) { DWORD at = runs_at;      /* the list of runs is the end of the description */
               c = *(DWORD *)(b.p + at); at += 4; while (c-- && ok) { k = ((DWORD *)(b.p + at))[2]; at += 12; for (i = 0; i < k && ok; i++, at += 8) { run_ *r = (run_ *)(b.p + at); ok = pack_write((void *)r->a, r->n); mb += r->n >> 10; } } }
        ok &= pack_close_write();
    }
    if (ok) {      /* at the end, not packed: which parts of the store are in use */
        b.n = 0; wrap_save_keys(&b); hd.nkeys = b.n / 16; hd.keys_at = SetFilePointer(file, 0, NULL, FILE_CURRENT); ok = !b.bad && WriteFile(file, b.p, b.n, &w, NULL) && w == b.n && !SetFilePointer(file, 0, NULL, FILE_BEGIN) && WriteFile(file, &hd, sizeof(hd), &w, NULL);
    }
    mbf = GetFileSize(file, NULL) >> 20; CloseHandle(file); free(b.p);
    if (ok) ok = MoveFileExA(tmp, name, MOVEFILE_REPLACE_EXISTING);
    if (!ok) { d3log("state: saving failed (%lu)", GetLastError()); DeleteFileA(tmp); store_reset(); return 0; }
    st[n].valid = 1; st[n].at = hd.at; st[n].w = hd.w; st[n].h = hd.h; if (!st[n].thumb) st[n].thumb = malloc(THUMB_W * THUMB_H * 4);
    if (st[n].thumb) memcpy(st[n].thumb, thumb, THUMB_W * THUMB_H * 4);
    d3log("state: slot %d saved, %lu MB of memory, file %lu MB, %d objects, heap %lu KB, %lu ms", n, mb >> 10, mbf, wrap_live(), A->live >> 10, (DWORD)((raw_clock() - t0) * 1000 / qpf)); return 1;
}
static void fatal(const char *why) { d3log("state: %s, the game cannot go on", why); shm->quit = 1; ExitProcess(1); }
static int read_state(int n)
{
    char name[64]; HANDLE file; header hd; buf b = { 0 }; DWORD r, i, k, c; DWORD window = 0, di = *(DWORD *)0x1721e50; LONGLONG t0 = raw_clock(), clk; LARGE_INTEGER li; int j = 0; static frame *fr[MAXSLOT]; static DWORD tv[MAXSLOT][6];
    state_path(n, name, "d3s"); file = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL); if (file == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(file, &hd, sizeof(hd), &r, NULL) || r != sizeof(hd) || hd.magic != MAGIC || hd.version != VERSION || GetFileSize(file, NULL) != hd.keys_at + hd.nkeys * 16) { CloseHandle(file); return 0; }
    li.QuadPart = THUMB_W * THUMB_H * 4; SetFilePointerEx(file, li, NULL, FILE_CURRENT);
    b.p = malloc(hd.meta); b.n = hd.meta; if (!b.p || !pack_open_read(file)) { free(b.p); CloseHandle(file); return 0; }
    /* everything that can go wrong is looked at before anything is changed */
    { static struct { BYTE *base; DWORD size, used; } nb[64]; static struct { int used; void(WINAPI *cb)(void *); } nfls[64]; static struct { DWORD id, ms, user, flags; LPTIMECALLBACK cb; } ntm; static char ndynt[sizeof(dyn)]; DWORD nnb, nd, hpos, wpos, oldtop, newtop;
        if (!pack_read(b.p, b.n)) goto damaged;
        window = b_r32(&b); b_get(&b, &clk, 8); nnb = b_r32(&b); b_get(&b, nb, sizeof(nb)); b_get(&b, nfls, sizeof(nfls)); b_get(&b, &ntm, sizeof(ntm)); nd = b_r32(&b); b_get(&b, ndynt, sizeof(ndynt)); if (nnb > 64 || nd > 128) goto damaged;
        k = b.pos; for (i = 0; i <= MAXSLOT; i++) { fr[i < MAXSLOT ? i : 0] = i < MAXSLOT ? NULL : fr[0]; if (!b_r32(&b)) continue; b_ref(&b, 8 + 256); if (i == MAXSLOT) continue; b_get(&b, tv[i], 24); fr[i] = (frame *)tv[i][0]; if (tv[i][0] < SBASE(i) - 0x100000 + 4096 || tv[i][0] >= SBASE(i)) goto damaged; }
        hpos = b.pos; while ((i = b_r32(&b)) != ~0u && !b.bad) { DWORD v[7]; b_get(&b, v, 28); b_ref(&b, v[6]); if (i >= MAXH) goto damaged; }
        wpos = b.pos; (void)wpos; if (b.bad || (j = wrap_load_check(&b, (int)hd.w != cfg.width || (int)hd.h != cfg.height)) != 1) { wrap_free_list(); pack_close_read(); free(b.p); CloseHandle(file); return b.bad ? 0 : j; }
        /* from here on there is no way back */
        for (i = 0; i < (DWORD)nold; i++) CloseHandle(old_h[i]);
        nold = 0;
        oldtop = nbig ? (DWORD)big[nbig - 1].base + big[nbig - 1].size : BIG_LO; newtop = nnb ? (DWORD)nb[nnb - 1].base + nb[nnb - 1].size : BIG_LO;
        if (oldtop > newtop) VirtualFree((void *)newtop, oldtop - newtop, MEM_DECOMMIT);
        if (newtop > oldtop && !VirtualAlloc((void *)oldtop, newtop - oldtop, MEM_COMMIT, PAGE_READWRITE)) fatal("no memory");
        nbig = nnb; memcpy(big, nb, sizeof(big)); memcpy(fls, nfls, sizeof(fls)); memcpy(&tm_, &ntm, sizeof(tm_)); if (tm_.id && !tm_thread) tm_thread = CreateThread(NULL, 0, timer_main, NULL, 0, NULL);
        memcpy(dyn, ndynt, sizeof(dyn)); ndyn = nd;
        for (j = 0; j < ndyn; j++) { void *f = !strcmp(dyn[j].name, "FlsAlloc") ? (void *)h_FlsAlloc : !strcmp(dyn[j].name, "FlsFree") ? (void *)h_FlsFree : !strcmp(dyn[j].name, "FlsGetValue") ? (void *)h_FlsGet : !strcmp(dyn[j].name, "FlsSetValue") ? (void *)h_FlsSet : (void *)GetProcAddress(LoadLibraryA(dyn[j].dll), dyn[j].name); set_dyn(j, f); }
        /* threads: tables now, the go comes last */
        i = b.pos; b.pos = k;
        for (j = 0; j <= MAXSLOT; j++) {
            slot_t *s = &slots[j]; if (!b_r32(&b)) { if (j < MAXSLOT) { if (s->used || s->w) drop_worker(j); s->used = 0; } continue; }
            s->asleep = b_r32(&b); s->prio = b_r32(&b); b_get(&b, s->tls, 256); if (j == MAXSLOT) continue;
            b_ref(&b, 24); s->used = 1; if (!stack_ready(j)) fatal("no memory for stacks");
        }
        /* handles: the old ones are closed at the next load, a worker may still wait for them */
        for (j = 0; j < MAXH; j++) if (H[j].kind) { if (H[j].kind == H_FILE) CloseHandle(H[j].h); else old_h[nold++] = H[j].h; free(H[j].path); memset(&H[j], 0, sizeof(hent)); }
        b.pos = hpos;
        while ((j = b_r32(&b)) != -1) {
            DWORD v[7]; hent *h = &H[j]; const WCHAR *p; b_get(&b, v, 28); p = b_ref(&b, v[6]); h->kind = v[0]; h->a = v[1]; h->b = v[2]; h->c = v[3];
            if (h->kind == H_FILE) {
                h->h = CreateFileW(p, h->a, h->b | FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, h->c, NULL); if ((h->path = malloc(v[6]))) memcpy(h->path, p, v[6]);
                if (h->h == INVALID_HANDLE_VALUE) d3log("state: file %ls cannot be opened again (%lu)", p, GetLastError()); else { li.LowPart = v[4]; li.HighPart = v[5]; SetFilePointerEx(h->h, li, NULL, FILE_BEGIN); }
            } else if (h->kind == H_EVENT) h->h = CreateEventA(NULL, h->a, v[4], NULL); else if (h->kind == H_SEM) h->h = CreateSemaphoreA(NULL, v[4], h->a, NULL); else if (h->kind == H_THREAD) h->h = CreateEventA(NULL, TRUE, !h->c, NULL);
            else if (h->kind == H_MUTEX) h->h = CreateMutexA(NULL, FALSE, NULL); else DuplicateHandle(GetCurrentProcess(), GetStdHandle(h->a), GetCurrentProcess(), &h->h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        }
        b.pos = i;
    }
    if (!wrap_load_list(&b) || (wrap_frame(), !video_resize(hd.w, hd.h)) || !wrap_load_data()) fatal("graphics or sound could not be restored");
    /* memory; the arena may be smaller or larger than now */
    for (c = b_r32(&b); c--;) {
        DWORD a = b_r32(&b), len = b_r32(&b), nr = b_r32(&b), at = a; if (a == ARENA || a == ARENA + SEG) { j = (a - ARENA) / SEG; if ((DWORD)committed[j] < a + len) { DWORD from = committed[j] ? (DWORD)committed[j] : a, to = a + ((len + 0xFFFFF) & ~0xFFFFFu); if (to - a > seg_size[j]) to = a + seg_size[j]; if (!VirtualAlloc((void *)from, to - from, MEM_COMMIT, PAGE_READWRITE)) fatal("no memory for the heap"); committed[j] = (BYTE *)to; } }
        for (i = 0; i < nr; i++) { run_ q; b_get(&b, &q, 8); if (q.a < at || q.a + q.n > a + len) fatal("damaged file"); clear_gap(at, q.a); if (!pack_read((void *)q.a, q.n)) fatal("damaged file"); at = q.a + q.n; }
        clear_gap(at, a + len);
    }
    pack_close_read(); wrap_free_list(); free(b.p); CloseHandle(file);
    /* what belongs to the process: the window (two variables, and in the message loop of the main thread) and the DirectInput object */
    if (*(DWORD *)0x1721e30 == window) *(DWORD *)0x1721e30 = (DWORD)game_window;
    if (*(DWORD *)0x1eaffec == window) *(DWORD *)0x1eaffec = (DWORD)game_window;
    if (window) for (i = (DWORD)fr[0]; i < SBASE(0); i += 4) if (*(DWORD *)i == window) *(DWORD *)i = (DWORD)game_window;
    *(DWORD *)0x1721e50 = di;
    clock_off = raw_clock() - clk; if (clock_stop) clock_stop = raw_clock();
    for (j = MAXSLOT - 1; j >= 0; j--) if (slots[j].used) {
        worker *w = slots[j].w; end_of_chain(j);
        if (w && j && (!w->parked || w->nf)) { drop_worker(j); w = NULL; }
        if (!w) { if (!spawn(j)) fatal("no thread"); w = slots[j].w; }
        w->ndone = tv[j][1]; w->nresult = tv[j][2]; w->nerr = tv[j][3]; w->nfcw = tv[j][4]; w->nmxcsr = tv[j][5]; if (j && slots[j].prio) SetThreadPriority(w->thread, slots[j].prio);
        InterlockedExchangePointer((void **)&w->nf, fr[j]); SetEvent(w->kick);
    }
    /* a worker inside a call that cannot be interrupted is replaced */
    for (k = 0; k < 40; k++) { for (j = 1; j < MAXSLOT; j++) if (slots[j].used && slots[j].w->nf) break; if (j == MAXSLOT) break; Sleep(1); }
    for (j = 1; j < MAXSLOT; j++) if (slots[j].used && slots[j].w->nf) { worker *o = slots[j].w, *w; d3log("state: thread %d gets a new worker", j); drop_worker(j); if (!spawn(j)) fatal("no thread"); w = slots[j].w; w->ndone = tv[j][1]; w->nresult = tv[j][2]; w->nerr = tv[j][3]; w->nfcw = tv[j][4]; w->nmxcsr = tv[j][5]; (void)o; InterlockedExchangePointer((void **)&w->nf, fr[j]); SetEvent(w->kick); }
    d3log("state: slot %d loaded, %lu ms", n, (DWORD)((raw_clock() - t0) * 1000 / qpf)); return 1;
damaged:
    d3log("state: slot %d is damaged", n); pack_close_read(); wrap_free_list(); free(b.p); CloseHandle(file); return 0;
}
/* Both are called inside Present, on the main thread's own stack. */
void state_pause(int on);
static int with_quiet(int n, const DWORD *thumb, int save)
{
    int r = 0, was; if (!ready) return 0;
    if (n < 0 || n >= STATES) return 0;
    was = paused; state_pause(1); if (quiet(400)) { Sleep(1); r = !save ? read_state(n) : write_state(n, slots[0].w->f, thumb) ? 1 : -1; }
    if (!was) state_pause(0);
    return r;
}
int state_save(int n, const DWORD *thumb) { return with_quiet(n, thumb, 1); }      /* 1, 0: not possible now, -1: cannot be written */
int state_load(int n) { return st[n].valid ? with_quiet(n, NULL, 0) : 0; }      /* 1: the game goes on from the state, 0: not possible now, -1: there is no sound device */
/* game threads, clock and sound stand still while the menu is open */
void state_pause(int on)
{
    if (on == paused) return;
    if (on) { paused = 1; InterlockedExchange(&gate, 1); quiet(100); clock_stop = raw_clock(); sound_hold(1); }
    else { paused = 0; clock_off += raw_clock() - clock_stop; clock_stop = 0; sound_hold(0); InterlockedExchange(&gate, 0); }
}
void state_size(int n, int *w, int *h) { *w = st[n].w; *h = st[n].h; }
void state_present(HRESULT(WINAPI *fn)(void *, UINT, UINT)) { present = fn; }

/* ---- start ---- */
static BYTE entry_old[5]; static BYTE *entry;
static void look_for_states(void)
{
    int i; char name[64]; HANDLE f; header h; DWORD r; for (i = 0; i < STATES; i++) {
        state_path(i, name, "d3s"); f = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL); if (f == INVALID_HANDLE_VALUE) continue;
        if (ReadFile(f, &h, sizeof(h), &r, NULL) && r == sizeof(h) && h.magic == MAGIC && h.version == VERSION && (st[i].thumb = malloc(THUMB_W * THUMB_H * 4)) && ReadFile(f, st[i].thumb, THUMB_W * THUMB_H * 4, &r, NULL)) { st[i].valid = 1; st[i].at = h.at; st[i].w = h.w; st[i].h = h.h; }
        CloseHandle(f);
    }
}
/* the entry point of the EXE leads here: the main thread becomes the worker of slot 0 */
__attribute__((used)) static void __cdecl begin(void)
{
    worker *w; patch((DWORD)entry, entry_old, 5); chain_end = last_handler(); stack_ready(0); slots[0].used = 1; w = new_worker(0); DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &w->thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    TlsSetValue(tls_index, w); first_frame(0, entry, NULL, 0); look_for_states(); ready = 1; serve(w);
}
/* Compilers keep addresses of imported functions in registers, and those end up in a state. So every entry of the import
 * table leads to a jump at a fixed address. Called when all hooks are in place. */
void state_fix_imports(void)
{
    static void *fn[2048]; BYTE *b = (BYTE *)0x400000, *t = (BYTE *)THUNKS + 0x18000; IMAGE_NT_HEADERS32 *nt = (void *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew); IMAGE_IMPORT_DESCRIPTOR *d = (void *)(b + nt->OptionalHeader.DataDirectory[1].VirtualAddress); int n = 0;
    for (; d->Name; d++) { DWORD *f = (DWORD *)(b + d->FirstThunk); for (; *f && n < 2048; f++, n++, t += 8) { DWORD a = (DWORD)t; fn[n] = (void *)*f; t[0] = 0xFF; t[1] = 0x25; *(void **)(t + 2) = &fn[n]; patch((DWORD)f, &a, 4); } }
    d3log("state: %d imports", n);
}
static int reserve(DWORD a, DWORD n) { if (VirtualAlloc((void *)a, n, MEM_RESERVE, PAGE_READWRITE) == (void *)a) return 1; d3log("state: address %08lx is taken", a); return 0; }
/* called before the game's own start code runs */
void state_init(void)
{
    HMODULE nt = GetModuleHandleA("ntdll.dll"); LARGE_INTEGER f; BYTE *b = (BYTE *)0x400000; BYTE *t; int ok; DWORD top;
    QueryPerformanceFrequency(&f); qpf = f.QuadPart; InitializeCriticalSection(&heap_cs); InitializeCriticalSection(&obj_cs);
    tls_index = TlsAlloc(); tls_off = 0xE10 + tls_index * 4; q_event = (void *)GetProcAddress(nt, "NtQueryEvent"); q_sem = (void *)GetProcAddress(nt, "NtQuerySemaphore");
    seg_size[0] = SEG; for (top = 0xFFF00000u; top > 0xF4000000u && !VirtualAlloc((void *)(ARENA + SEG), top - (ARENA + SEG), MEM_RESERVE, PAGE_READWRITE); top -= 0x100000) {}
    seg_size[1] = top > 0xF4000000u ? top - (ARENA + SEG) : 0; d3log("state: second heap segment %lu MB", seg_size[1] >> 20);
    ok = reserve(STACKS, MAXSLOT * 0x100000) & reserve(PROXIES, 0x1000000) & reserve(BIG_LO, BIG_HI - BIG_LO) & reserve(ARENA, SEG);
    ok = ok && VirtualAlloc((void *)THUNKS, 0x20000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE) == (void *)THUNKS && VirtualAlloc((void *)PROXIES, MAXPROXY * 32, MEM_COMMIT, PAGE_READWRITE);
    if (tls_index >= 64 || !q_event || !q_sem || !ok || !add_segment()) { MessageBoxA(NULL, "The memory layout of this system does not fit. Please report this with the log file.", "Daytona 3 Loader", MB_ICONERROR); ExitProcess(1); }
    wrap_init(); t = (BYTE *)THUNK_END; t[0] = 0xE9; *(DWORD *)(t + 1) = (DWORD)returned - (DWORD)t - 5;
#define K(n) hook_import("KERNEL32.dll", #n, 0, h_##n)
#define KK(n, f) hook_import("KERNEL32.dll", n, 0, f)
    r_HeapFree = K(HeapFree); r_HeapAlloc = K(HeapAlloc); r_HeapReAlloc = K(HeapReAlloc); r_HeapSize = K(HeapSize); r_VirtualAlloc = K(VirtualAlloc); r_VirtualFree = K(VirtualFree); K(CreateThread); r_ExitThread = (void *)K(ExitThread);
    K(TlsAlloc); KK("TlsFree", h_FlsFree); KK("TlsGetValue", h_FlsGet); KK("TlsSetValue", h_FlsSet); K(CreateFileA); K(CreateFileW); K(CloseHandle); K(GetTickCount); K(GetCurrentThreadId); K(GetProcAddress); KK("EncodePointer", same); KK("DecodePointer", same); K(GetStdHandle);
    KK("CreateEventA", h_CEA); KK("CreateEventW", h_CEW); KK("CreateSemaphoreA", h_CSA); KK("CreateSemaphoreW", h_CSW); KK("CreateSemaphoreExW", h_CSX); KK("CreateMutexA", h_CMA);
    KK("QueryPerformanceCounter", h_QPC); hook_import("WINMM.dll", "timeGetTime", 0, h_timeGetTime); hook_import("WINMM.dll", "timeSetEvent", 0, h_timeSetEvent); hook_import("WINMM.dll", "timeKillEvent", 0, h_timeKillEvent);
    KK("InitializeCriticalSectionAndSpinCount", h_CSInitSpin); KK("InitializeCriticalSection", h_CSInit); KK("DeleteCriticalSection", h_CSDelete); KK("EnterCriticalSection", s_enter); KK("TryEnterCriticalSection", h_TryEnter); KK("LeaveCriticalSection", h_Leave);
    KK("WaitForSingleObject", s_single); KK("WaitForMultipleObjectsEx", s_multi); KK("SignalObjectAndWait", s_signal); KK("Sleep", s_sleep); KK("SwitchToThread", s_switch);
    K(SuspendThread); K(ResumeThread); K(TerminateThread); K(GetExitCodeThread); K(SetThreadPriority); K(GetThreadPriority); K(GetThreadTimes); K(SetThreadAffinityMask);
#define HK(i, n) first_fn[i] = KK(#n, t_##n);
    FIRST(HK)
    real[W_SELECT] = hook_import("WS2_32.dll", NULL, 18, s_select); real[W_ACCEPT] = hook_import("WS2_32.dll", NULL, 1, s_accept); real[W_RECV] = hook_import("WS2_32.dll", NULL, 16, s_recv); real[W_RECVFROM] = hook_import("WS2_32.dll", NULL, 17, s_recvfrom); real[W_POLL] = hook_import("WS2_32.dll", "WSAPoll", 0, s_poll); real[W_CONNECT] = hook_import("WS2_32.dll", NULL, 4, s_connect);
    r_dsc = hook_import("DSOUND.dll", NULL, 11, h_dsc);
    entry = b + ((IMAGE_NT_HEADERS32 *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew))->OptionalHeader.AddressOfEntryPoint; memcpy(entry_old, entry, 5); jump((DWORD)entry, begin);
}
