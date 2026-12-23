/* Compressed streams for save states, and the store for data that several states share.
 *
 * Stream: blocks of up to 1 MB, each with the header { size, stored size }, LZ4 block format, packed by several threads.
 * Store: states/store.bin holds the contents of textures, buffers and shaders under their 128 bit hash; states refer to
 * the hash. store.idx lists { hash, offset, size, stored size }. Both only grow; the launcher can tidy them up. */
#define WIN32_LEAN_AND_MEAN
#include "state.h"
#include <stdlib.h>
#include <string.h>
#include "loader.h"

/* ---- MurmurHash3 x86_128 ---- */
#define ROTL(x, r) ((x) << (r) | (x) >> (32 - (r)))
static DWORD fmix(DWORD h) { h ^= h >> 16; h *= 0x85ebca6b; h ^= h >> 13; h *= 0xc2b2ae35; return h ^ h >> 16; }
key128 hash128(const void *data, DWORD len, key128 s)
{
    const DWORD c1 = 0x239b961b, c2 = 0xab0e9789, c3 = 0x38b34ae5, c4 = 0xa1e38b93, *b = data; DWORD n = len / 16, i, t[4] = { 0 }, h1 = s.w[0], h2 = s.w[1], h3 = s.w[2], h4 = s.w[3];
    for (i = 0; i <= n; i++, b += 4) {
        DWORD k1, k2, k3, k4; if (i == n) { memcpy(t, b, len & 15); b = t; }
        k1 = b[0]; k2 = b[1]; k3 = b[2]; k4 = b[3];
        k1 *= c1; k1 = ROTL(k1, 15); k1 *= c2; h1 ^= k1; if (i < n) { h1 = ROTL(h1, 19); h1 += h2; h1 = h1 * 5 + 0x561ccd1b; }
        k2 *= c2; k2 = ROTL(k2, 16); k2 *= c3; h2 ^= k2; if (i < n) { h2 = ROTL(h2, 17); h2 += h3; h2 = h2 * 5 + 0x0bcaa747; }
        k3 *= c3; k3 = ROTL(k3, 17); k3 *= c4; h3 ^= k3; if (i < n) { h3 = ROTL(h3, 15); h3 += h4; h3 = h3 * 5 + 0x96cd1c35; }
        k4 *= c4; k4 = ROTL(k4, 18); k4 *= c1; h4 ^= k4; if (i < n) { h4 = ROTL(h4, 13); h4 += h1; h4 = h4 * 5 + 0x32ac3b17; }
    }
    h1 ^= len; h2 ^= len; h3 ^= len; h4 ^= len; h1 += h2 + h3 + h4; h2 += h1; h3 += h1; h4 += h1;
    h1 = fmix(h1); h2 = fmix(h2); h3 = fmix(h3); h4 = fmix(h4); h1 += h2 + h3 + h4; h2 += h1; h3 += h1; h4 += h1;
    s.w[0] = h1; s.w[1] = h2; s.w[2] = h3; s.w[3] = h4; return s;
}

/* ---- LZ4 block format ---- */
#define RD32(p) (*(const DWORD *)(p))
#define HBITS 14
static DWORD lz_pack(const BYTE *s, DWORD n, BYTE *d, DWORD *tab)      /* d has room for n + n / 255 + 16 */
{
    const BYTE *p = s, *anchor = s, *end = s + n, *limit = end - 12, *mend = end - 5; BYTE *o = d; DWORD lit, m;
    memset(tab, 0, 4 << HBITS);
    if (n > 13) for (p++; p < limit;) {
        DWORD h, step = 1, tries = 64; const BYTE *q, *a; BYTE *tok;
        for (;;) {
            h = (RD32(p) * 2654435761u) >> (32 - HBITS); q = s + tab[h]; tab[h] = p - s;
            if (q < p && p - q < 65536 && RD32(q) == RD32(p)) break;
            p += step; step = tries++ >> 6; if (p >= limit) goto last;
        }
        while (p > anchor && q > s && p[-1] == q[-1]) { p--; q--; }
        lit = p - anchor; tok = o++; if (lit >= 15) { DWORD l = lit - 15; *tok = 0xF0; for (; l >= 255; l -= 255) *o++ = 255; *o++ = l; } else *tok = lit << 4;
        memcpy(o, anchor, lit); o += lit; *(WORD *)o = p - q; o += 2; a = p; p += 4; q += 4;
        while (p < mend - 4 && RD32(p) == RD32(q)) { p += 4; q += 4; }
        while (p < mend && *p == *q) { p++; q++; }
        m = p - a - 4; if (m >= 15) { *tok |= 15; for (m -= 15; m >= 255; m -= 255) *o++ = 255; *o++ = m; } else *tok |= m;
        anchor = p; if (p < limit) tab[(RD32(p - 2) * 2654435761u) >> (32 - HBITS)] = p - 2 - s;
    }
last:
    lit = end - anchor; if (lit >= 15) { DWORD l = lit - 15; *o++ = 0xF0; for (; l >= 255; l -= 255) *o++ = 255; *o++ = l; } else *o++ = lit << 4;
    memcpy(o, anchor, lit); return o + lit - d;
}
static int lz_unpack(const BYTE *s, DWORD n, BYTE *d, DWORD out)
{
    const BYTE *e = s + n; BYTE *o = d, *oe = d + out; DWORD t, l, b;
    while (s < e) {
        t = *s++; l = t >> 4; if (l == 15) do { if (s >= e) return 0; b = *s++; l += b; } while (b == 255);
        if (l > (DWORD)(e - s) || l > (DWORD)(oe - o)) return 0;
        memcpy(o, s, l); o += l; s += l; if (s >= e) break;
        if (e - s < 2) return 0;
        b = *(WORD *)s; s += 2; if (!b || b > (DWORD)(o - d)) return 0;
        l = t & 15; if (l == 15) { DWORD x; do { if (s >= e) return 0; x = *s++; l += x; } while (x == 255); }
        l += 4; if (l > (DWORD)(oe - o)) return 0;
        if (b >= 16 && l + 16 <= (DWORD)(oe - o)) { BYTE *q = o - b, *z = o + l; do { memcpy(o, q, 16); o += 16; q += 16; } while (o < z); o = z; } else { BYTE *q = o - b; while (l--) *o++ = *q++; }
    }
    return o == oe;
}

/* ---- blocks, packed by several threads and written in order ---- */
#define BLOCK (1u << 20)
#define JOBS 24
typedef struct { BYTE *in, *out; DWORD n, m, ent; int st; } job;      /* 0 free, 1 waiting, 2 done; -1 damaged */
static job jobs[JOBS]; static SRWLOCK lock = SRWLOCK_INIT; static CONDITION_VARIABLE todo = CONDITION_VARIABLE_INIT, done = CONDITION_VARIABLE_INIT;
static DWORD next_work, head, tail, fill; static int unpacking, broken, storing; static int append(const job *j); static HANDLE file; static int threads;
static DWORD WINAPI worker(void *p)
{
    DWORD *tab = malloc(4 << HBITS); (void)p;
    for (;;) {
        job *j; int r = 2, u; AcquireSRWLockExclusive(&lock); while (next_work == head) SleepConditionVariableSRW(&todo, &lock, INFINITE, 0);
        j = &jobs[next_work++ % JOBS]; u = unpacking; ReleaseSRWLockExclusive(&lock);
        if (u) { if (j->m < j->n && !lz_unpack(j->out, j->m, j->in, j->n)) r = -1; }
        else j->m = lz_pack(j->in, j->n, j->out, tab);
        AcquireSRWLockExclusive(&lock); j->st = r; ReleaseSRWLockExclusive(&lock); WakeAllConditionVariable(&done);
    }
    return 0;
}
static int start(void)
{
    SYSTEM_INFO si; int i; BYTE *m; if (threads) return 1;
    m = VirtualAlloc(NULL, JOBS * (2 * BLOCK + 16384), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); if (!m) return 0;
    for (i = 0; i < JOBS; i++) { jobs[i].in = m; jobs[i].out = m + BLOCK; m += 2 * BLOCK + 16384; }
    GetSystemInfo(&si); threads = si.dwNumberOfProcessors > 9 ? 8 : si.dwNumberOfProcessors > 2 ? si.dwNumberOfProcessors - 1 : 1;
    for (i = 0; i < threads; i++) CloseHandle(CreateThread(NULL, 262144, worker, NULL, 0, NULL));
    return 1;
}
static void submit(void) { AcquireSRWLockExclusive(&lock); jobs[head % JOBS].st = 1; head++; ReleaseSRWLockExclusive(&lock); WakeConditionVariable(&todo); }
static int wait_job(job *j) { int r; AcquireSRWLockExclusive(&lock); while (j->st == 1) SleepConditionVariableSRW(&done, &lock, INFINITE, 0); r = j->st; ReleaseSRWLockExclusive(&lock); return r; }
static int full_write(HANDLE f, const void *p, DWORD n) { DWORD w; return WriteFile(f, p, n, &w, NULL) && w == n; }
static int full_read(HANDLE f, void *p, DWORD n) { DWORD r; return ReadFile(f, p, n, &r, NULL) && r == n; }
static void drain_one(void)
{
    job *j = &jobs[tail % JOBS]; DWORD h[2]; wait_job(j); if (storing) { if (!broken && !append(j)) broken = 1; j->st = 0; tail++; return; }
    h[0] = j->n; h[1] = j->m < j->n ? j->m : j->n;
    if (!broken && (!full_write(file, h, 8) || !full_write(file, h[1] < h[0] ? j->out : j->in, h[1]))) broken = 1;
    j->st = 0; tail++;
}
int pack_open_write(HANDLE f) { if (!start()) return 0; file = f; broken = 0; fill = 0; unpacking = 0; tail = head; return 1; }
int pack_write(const void *p, DWORD n)
{
    const BYTE *s = p;
    while (n) {
        job *j = &jobs[head % JOBS]; DWORD k; if (head - tail == JOBS) drain_one();
        k = BLOCK - fill < n ? BLOCK - fill : n; memcpy(j->in + fill, s, k); fill += k; s += k; n -= k;
        if (fill == BLOCK) { j->n = fill; fill = 0; submit(); }
    }
    return !broken;
}
int pack_close_write(void) { DWORD z[2] = { 0, 0 }; if (fill) { if (head - tail == JOBS) drain_one(); jobs[head % JOBS].n = fill; fill = 0; submit(); } while (tail != head) drain_one(); if (!full_write(file, z, 8)) broken = 1; return !broken; }

static int eof; static DWORD rpos;
static void read_ahead(void)
{
    while (!eof && head - tail < JOBS) {
        job *j = &jobs[head % JOBS]; DWORD h[2]; if (!full_read(file, h, 8)) { eof = 1; return; }
        if (!h[0] || h[0] > BLOCK || h[1] > h[0]) { eof = 1; return; }
        j->n = h[0]; j->m = h[1]; if (!full_read(file, h[1] < h[0] ? j->out : j->in, h[1])) { eof = 1; return; }
        submit();
    }
}
int pack_open_read(HANDLE f) { if (!start()) return 0; file = f; unpacking = 1; eof = 0; rpos = 0; tail = head; read_ahead(); return 1; }
int pack_read(void *p, DWORD n)
{
    BYTE *d = p;
    while (n) {
        job *j = &jobs[tail % JOBS]; DWORD k; if (tail == head) return 0;
        if (!rpos && wait_job(j) != 2) return 0;
        k = j->n - rpos < n ? j->n - rpos : n; if (d) { memcpy(d, j->in + rpos, k); d += k; }
        rpos += k; n -= k; if (rpos == j->n) { rpos = 0; j->st = 0; tail++; read_ahead(); }
    }
    return 1;
}
void pack_close_read(void) { while (tail != head) { wait_job(&jobs[tail % JOBS]); jobs[tail++ % JOBS].st = 0; } }

/* ---- store ---- */
typedef struct { key128 k; LONGLONG at; DWORD n, m; } entry;
static entry *ent; static DWORD nent, cent, *tab, tabn, nsaved; static HANDLE bin = INVALID_HANDLE_VALUE, idx; static LONGLONG bin_end; static BYTE *wb; static DWORD wn;
#define WB (8u << 20)
static DWORD *find(const key128 *k) { DWORD i = k->w[0] & (tabn - 1); while (tab[i] && memcmp(&ent[tab[i] - 1].k, k, 16)) i = (i + 1) & (tabn - 1); return &tab[i]; }
static int add(const entry *e)
{
    if (nent == cent) { entry *q = realloc(ent, (cent = cent * 2 + 65536) * sizeof(entry)); if (!q) return 0; ent = q; }
    if ((nent + 1) * 2 > tabn) { DWORD i; free(tab); tabn = tabn ? tabn * 2 : 1 << 18; if (!(tab = calloc(tabn, 4))) return 0; for (i = 0; i < nent; i++) *find(&ent[i].k) = i + 1; }
    ent[nent++] = *e; *find(&e->k) = nent; return 1;
}
int store_open(void)
{
    LARGE_INTEGER s; entry e; DWORD n; if (bin != INVALID_HANDLE_VALUE) return 1;
    bin = CreateFileA("states\\store.bin", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL); idx = CreateFileA("states\\store.idx", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
    if (bin == INVALID_HANDLE_VALUE || idx == INVALID_HANDLE_VALUE) { d3log("state: cannot open the store (%lu)", GetLastError()); bin = INVALID_HANDLE_VALUE; return 0; }
    GetFileSizeEx(bin, &s); wb = malloc(WB); if (!wb) return 0;
    while (ReadFile(idx, &e, sizeof(e), &n, NULL) && n == sizeof(e)) { if (e.at + e.m > s.QuadPart || e.at != bin_end) break; bin_end = e.at + e.m; if (!add(&e)) return 0; }
    /* anything behind the last complete entry comes from an interrupted write */
    s.QuadPart = (LONGLONG)nent * sizeof(entry); SetFilePointerEx(idx, s, NULL, FILE_BEGIN); SetEndOfFile(idx); s.QuadPart = bin_end; SetFilePointerEx(bin, s, NULL, FILE_BEGIN); SetEndOfFile(bin); nsaved = nent;
    if (!tab && !(tab = calloc(tabn = 1 << 18, 4))) return 0;
    d3log("state: store has %lu entries, %lu MB", nent, (DWORD)(bin_end >> 20)); return 1;
}
int store_has(const key128 *k) { return store_open() && *find(k) != 0; }
static int flush_bin(void) { LARGE_INTEGER s; int ok; if (!wn) return 1; s.QuadPart = bin_end - wn; ok = SetFilePointerEx(bin, s, NULL, FILE_BEGIN) && full_write(bin, wb, wn); wn = 0; return ok; }
/* The threads of the stream pack the pieces as well, so no stream may be open meanwhile. Pieces of up to 1 MB: { stored size } data */
static int append(const job *j)
{
    entry *e = &ent[j->ent]; DWORD m = j->m < j->n ? j->m : j->n; if (!e->m) e->at = bin_end;
    if (wn + 4 + m > WB && !flush_bin()) return 0;
    *(DWORD *)(wb + wn) = m; memcpy(wb + wn + 4, m < j->n ? j->out : j->in, m); wn += 4 + m; e->m += 4 + m; bin_end += 4 + m; return 1;
}
int store_put(const key128 *k, const void *p, DWORD n)
{
    entry e = { 0 }; const BYTE *s = p; if (store_has(k)) return 1;
    if (bin == INVALID_HANDLE_VALUE || !n || !start()) return 0;
    if (!storing) { storing = 1; unpacking = 0; broken = 0; tail = head; }
    e.k = *k; e.n = n; if (!add(&e)) return 0;
    while (n) { job *j = &jobs[head % JOBS]; DWORD c = n < BLOCK ? n : BLOCK; if (head - tail == JOBS) drain_one(); memcpy(j->in, s, c); j->n = c; j->ent = nent - 1; submit(); s += c; n -= c; }
    return !broken;
}
int store_flush(void)
{
    LARGE_INTEGER s; if (bin == INVALID_HANDLE_VALUE) return 0;
    if (storing) { while (tail != head) drain_one(); storing = 0; }
    if (broken || !flush_bin()) { d3log("state: cannot write the store (%lu)", GetLastError()); return 0; }
    s.QuadPart = (LONGLONG)nsaved * sizeof(entry); SetFilePointerEx(idx, s, NULL, FILE_BEGIN);
    if (nent > nsaved && !full_write(idx, ent + nsaved, (nent - nsaved) * sizeof(entry))) return 0;
    nsaved = nent; return 1;
}
/* after a failed write: forget everything and read the index again when needed */
void store_reset(void)
{
    if (storing) { while (tail != head) { wait_job(&jobs[tail % JOBS]); jobs[tail++ % JOBS].st = 0; } storing = 0; }
    if (bin == INVALID_HANDLE_VALUE) return;
    CloseHandle(bin); CloseHandle(idx); bin = INVALID_HANDLE_VALUE; free(ent); free(tab); free(wb); ent = NULL; tab = NULL; wb = NULL; nent = cent = tabn = nsaved = wn = 0; bin_end = 0;
}
void *store_get(const key128 *k, DWORD *n)
{
    LARGE_INTEGER s; entry *e; BYTE *c, *d; DWORD i, at = 0, p = 0; if (!store_has(k)) return NULL;
    e = &ent[*find(k) - 1]; if (wn) flush_bin();
    c = malloc(e->m + 1); d = malloc(e->n + 1); s.QuadPart = e->at;
    if (!c || !d || !SetFilePointerEx(bin, s, NULL, FILE_BEGIN) || !full_read(bin, c, e->m)) goto bad;
    while (at < e->n) { DWORD u = e->n - at < BLOCK ? e->n - at : BLOCK; if (p + 4 > e->m) goto bad; i = *(DWORD *)(c + p); p += 4; if (i > e->m - p) goto bad; if (i == u) memcpy(d + at, c + p, u); else if (!lz_unpack(c + p, i, d + at, u)) goto bad; p += i; at += u; }
    free(c); *n = e->n; return d;
bad: d3log("state: damaged entry in the store"); free(c); free(d); return NULL;
}

/* ---- buffer ---- */
void b_put(buf *b, const void *p, DWORD n) { if (b->n + n > b->cap) { DWORD c = (b->n + n) * 2 + 65536; BYTE *q = realloc(b->p, c); if (!q) { b->bad = 1; return; } b->p = q; b->cap = c; } memcpy(b->p + b->n, p, n); b->n += n; }
void *b_ref(buf *b, DWORD n) { void *p = b->p + b->pos; if (n > b->n - b->pos) { b->bad = 1; return NULL; } b->pos += n; return p; }
void b_get(buf *b, void *p, DWORD n) { void *q = b_ref(b, n); if (q) memcpy(p, q, n); else memset(p, 0, n); }
