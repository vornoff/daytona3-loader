/* Stand-ins for Direct3D and sound objects.
 *
 * The game never sees a real object, only a proxy at a fixed address (state.h). Every proxy knows how its object was
 * made, so another process can make the same object again and the pointers in the stored memory of the game stay right.
 * Methods without object arguments go straight on (fwd_N); all others are written out below. The loader itself and
 * record.c work with the real objects behind them.
 *
 * Contents: initial data is hashed when a resource is made and written to the store when a state needs it. Resources
 * written later ("dirty") are part of the state itself. Render targets are drawn anew in every picture, so only small
 * ones and those not drawn lately are stored. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "state.h"
#include <dxgi.h>
#include <mmsystem.h>
#include <dsound.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

typedef DWORD W;
typedef struct proxy proxy;
typedef struct { DWORD ver, vses, last, seen; int dirty, haskey; key128 key; proxy *dep; DWORD n; BYTE d[4]; } rec;
struct proxy { void **vt; volatile LONG ref, inner; IUnknown *real; DWORD uid[2]; DWORD kind; rec *r; };      /* fwd_N relies on the offset of "real" */
#define P ((proxy *)PROXIES)
#define VTAB(k) ((void **)(THUNKS + 0x10000 + (k) * 0x400))
static DWORD top = 5, nfree, *freelist, session, serial, version, frame = 1; static CRITICAL_SECTION wl; static int nlive;
#define RD ((ID3D11Device *)P[0].real)
#define RC ((ID3D11DeviceContext *)P[1].real)

static int is_proxy(const void *p) { return (DWORD)p - PROXIES < MAXPROXY * sizeof(proxy); }
void *wrap_real(void *p) { return is_proxy(p) ? ((proxy *)p)->real : p; }
#define U(p) wrap_real((void *)(p))
int wrap_live(void) { return nlive; }

/* ---- real object -> proxy ---- */
#define MAPN (1u << 20)
static DWORD *map;
static DWORD mh(const void *p) { return ((DWORD)p * 2654435761u) >> 12; }
static proxy *rfind(const void *real) { DWORD i = mh(real); for (; map[i]; i = (i + 1) & (MAPN - 1)) if (P[map[i] - 1].real == real) return &P[map[i] - 1]; return NULL; }
static void map_add(proxy *p) { DWORD i = mh(p->real); while (map[i]) i = (i + 1) & (MAPN - 1); map[i] = p - P + 1; }
static void map_del(proxy *p)
{
    DWORD i = mh(p->real), j, k; while (map[i] && map[i] != (DWORD)(p - P) + 1) i = (i + 1) & (MAPN - 1);
    if (!map[i]) return;
    for (j = i;;) { map[i] = 0; for (;;) { j = (j + 1) & (MAPN - 1); if (!map[j]) return; k = mh(P[map[j] - 1].real); if (i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue; break; } map[i] = map[j]; i = j; }
}

/* ---- life ---- */
static IUnknown **grave; static DWORD ngrave, cgrave;      /* released after the picture: record.c may still use them */
static void bury(IUnknown *u) { if (!u) return; if (ngrave == cgrave) { IUnknown **q = realloc(grave, (cgrave = cgrave * 2 + 256) * 4); if (!q) return; grave = q; } grave[ngrave++] = u; }
void wrap_frame(void)
{
    IUnknown *t[256]; DWORD n; frame++;
    while (ngrave) { EnterCriticalSection(&wl); n = ngrave < 256 ? ngrave : 256; memcpy(t, grave + ngrave - n, n * 4); ngrave -= n; LeaveCriticalSection(&wl); while (n--) IUnknown_Release(t[n]); }
}
static proxy *make(int kind, void *real, rec *r)
{
    proxy *p; EnterCriticalSection(&wl); p = nfree ? &P[freelist[--nfree]] : top < MAXPROXY ? &P[top++] : NULL;
    if (!p) { LeaveCriticalSection(&wl); d3log("state: no room for objects"); return NULL; }
    p->vt = VTAB(kind); p->ref = 1; p->inner = 0; p->real = real; p->uid[0] = session; p->uid[1] = ++serial; p->r = r; p->kind = kind; if (r) { r->ver = ++version; r->vses = session; }
    if (r && r->dep) InterlockedIncrement(&r->dep->inner);
    map_add(p); nlive++; LeaveCriticalSection(&wl); return p;
}
static void destroy(proxy *p)
{
    proxy *d = p->r ? p->r->dep : NULL; map_del(p); bury(p->real); free(p->r); p->r = NULL; p->real = NULL; p->kind = K_FREE; nlive--; freelist[nfree++] = p - P;
    if (d && !InterlockedDecrement(&d->inner) && !d->ref) destroy(d);
}
static ULONG WINAPI w_AddRef(proxy *p) { return InterlockedIncrement(&p->ref); }
static ULONG WINAPI w_Release(proxy *p)
{
    LONG r = InterlockedDecrement(&p->ref); if (r) return r;
    EnterCriticalSection(&wl); if (p >= P + 5 && p->kind && !p->ref && !p->inner) destroy(p); LeaveCriticalSection(&wl); return 0;
}
static HRESULT WINAPI w_QI(proxy *p, const IID *id, void **out)
{
    HRESULT hr; if (!out) return E_POINTER;
    if (p->kind == K_SBUF || p->kind == K_DSOUND) { if (IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IDirectSoundBuffer) || IsEqualIID(id, &IID_IDirectSoundBuffer8) || IsEqualIID(id, &IID_IDirectSound) || IsEqualIID(id, &IID_IDirectSound8)) { w_AddRef(p); *out = p; return S_OK; } }
    hr = IUnknown_QueryInterface(p->real, id, out); if (FAILED(hr)) return hr;
    if (*out == p->real || (p->kind == K_DEVICE && IsEqualIID(id, &IID_ID3D11Device))) { IUnknown_Release((IUnknown *)*out); w_AddRef(p); *out = p; return hr; }
    d3log("state: interface %08lx of object kind %lu is not covered", id->Data1, p->kind); return hr;
}
void *wrap_single(int kind, void *real)
{
    proxy *p = &P[kind - 1]; EnterCriticalSection(&wl); p->vt = VTAB(kind); p->ref = 1; p->inner = 1; p->real = real; p->kind = kind; p->uid[0] = 0; p->uid[1] = kind; map_add(p); LeaveCriticalSection(&wl); return p;
}
/* the proxy of an object the runtime handed out; its own reference is given back */
static void *known(void *real) { proxy *p; if (!real) return NULL; EnterCriticalSection(&wl); if ((p = rfind(real))) w_AddRef(p); LeaveCriticalSection(&wl); IUnknown_Release((IUnknown *)real); return p; }

static rec *new_rec(DWORD n) { rec *r = calloc(1, sizeof(rec) + n); if (r) r->n = n; return r; }

/* ---- shader code, kept once ---- */
typedef struct { key128 k; void *p; DWORD n; } blob;
static blob *blobs; static DWORD nblob, cblob;
static const key128 seed0;
static key128 blob_keep(const void *p, DWORD n)
{
    key128 k = hash128(p, n, seed0); DWORD i; EnterCriticalSection(&wl);
    if ((nblob + 1) * 2 > cblob) { blob *o = blobs, *q = calloc(cblob = cblob ? cblob * 2 : 8192, sizeof(blob)); DWORD c = nblob ? cblob / 2 : 0, j; if (q) { for (j = 0; j < c; j++) if (o[j].p) { for (i = o[j].k.w[0] & (cblob - 1); q[i].p; i = (i + 1) & (cblob - 1)) {} q[i] = o[j]; } blobs = q; free(o); } }
    for (i = k.w[0] & (cblob - 1); blobs[i].p && memcmp(&blobs[i].k, &k, 16); i = (i + 1) & (cblob - 1)) {}
    if (!blobs[i].p && (blobs[i].p = malloc(n))) { memcpy(blobs[i].p, p, n); blobs[i].n = n; blobs[i].k = k; nblob++; }
    LeaveCriticalSection(&wl); return k;
}
static const blob *blob_find(const key128 *k)
{
    DWORD i, n; void *p; if (cblob) { for (i = k->w[0] & (cblob - 1); blobs[i].p; i = (i + 1) & (cblob - 1)) if (!memcmp(&blobs[i].k, k, 16)) return &blobs[i]; }
    if (!(p = store_get(k, &n))) return NULL;
    blob_keep(p, n); free(p); for (i = k->w[0] & (cblob - 1); blobs[i].p; i = (i + 1) & (cblob - 1)) if (!memcmp(&blobs[i].k, k, 16)) return &blobs[i];
    return NULL;
}

/* ---- shape of resources ---- */
static void fmt_info(int f, DWORD *bw, DWORD *by)
{
    *bw = 1;
    if (f <= 0) *by = 1; else if (f <= 4) *by = 16; else if (f <= 8) *by = 12; else if (f <= 22) *by = 8; else if (f <= 47) *by = 4; else if (f <= 59) *by = 2; else if (f <= 65) *by = 1; else if (f == 67) *by = 4;
    else if (f >= 70 && f <= 72) { *bw = 4; *by = 8; } else if (f >= 73 && f <= 78) { *bw = 4; *by = 16; } else if (f >= 79 && f <= 81) { *bw = 4; *by = 8; } else if (f >= 82 && f <= 84) { *bw = 4; *by = 16; } else if (f == 85 || f == 86) *by = 2; else if (f <= 93) *by = 4; else { *bw = 4; *by = 16; }
}
typedef struct { DWORD w, h, d, mips, arr, fmt, bind, usage, ms; } shape;
static void get_shape(const proxy *p, shape *s)
{
    const DWORD *d = (const DWORD *)p->r->d; memset(s, 0, sizeof(*s)); s->h = s->d = s->mips = s->arr = s->ms = 1;
    if (p->kind == K_BUFFER) { const D3D11_BUFFER_DESC *b = (void *)d; s->w = b->ByteWidth; s->usage = b->Usage; s->bind = b->BindFlags; }
    if (p->kind == K_TEX1) { const D3D11_TEXTURE1D_DESC *b = (void *)d; s->w = b->Width; s->mips = b->MipLevels; s->arr = b->ArraySize; s->fmt = b->Format; s->usage = b->Usage; s->bind = b->BindFlags; }
    if (p->kind == K_TEX2) { const D3D11_TEXTURE2D_DESC *b = (void *)d; s->w = b->Width; s->h = b->Height; s->mips = b->MipLevels; s->arr = b->ArraySize; s->fmt = b->Format; s->usage = b->Usage; s->bind = b->BindFlags; s->ms = b->SampleDesc.Count; }
    if (p->kind == K_TEX3) { const D3D11_TEXTURE3D_DESC *b = (void *)d; s->w = b->Width; s->h = b->Height; s->d = b->Depth; s->mips = b->MipLevels; s->fmt = b->Format; s->usage = b->Usage; s->bind = b->BindFlags; }
}
typedef struct { DWORD row, rows, slices; } sub_;
static sub_ get_sub(const proxy *p, const shape *s, DWORD i)
{
    sub_ r; DWORD m = i % s->mips, bw, by, w, h; if (p->kind == K_BUFFER) { r.row = s->w; r.rows = r.slices = 1; return r; }
    fmt_info(s->fmt, &bw, &by); w = s->w >> m; h = s->h >> m; if (!w) w = 1;
    if (!h) h = 1;
    r.row = (w + bw - 1) / bw * by; r.rows = (h + bw - 1) / bw; r.slices = s->d >> m ? s->d >> m : 1; return r;
}
static DWORD total_size(const proxy *p, const shape *s) { DWORD i, n = 0; for (i = 0; i < s->mips * s->arr; i++) { sub_ q = get_sub(p, s, i); n += q.row * q.rows * q.slices; } return n; }
static void tight(BYTE *d, const void *src, DWORD rp, DWORD dp, sub_ q) { DWORD y, z; for (z = 0; z < q.slices; z++) for (y = 0; y < q.rows; y++, d += q.row) memcpy(d, (const BYTE *)src + z * dp + y * rp, q.row); }
static void first_data(proxy *p, const D3D11_SUBRESOURCE_DATA *s)
{
    shape sh; DWORD i; key128 k = seed0; BYTE *t = NULL; get_shape(p, &sh);
    for (i = 0; i < sh.mips * sh.arr; i++) {
        sub_ q = get_sub(p, &sh, i); DWORD n = q.row * q.rows * q.slices;
        if (q.rows * q.slices == 1 || (s[i].SysMemPitch == q.row && (q.slices == 1 || s[i].SysMemSlicePitch == q.row * q.rows))) k = hash128(s[i].pSysMem, n, k);
        else { t = realloc(t, n); if (!t) { p->r->dirty = 1; return; } tight(t, s[i].pSysMem, s[i].SysMemPitch, s[i].SysMemSlicePitch, q); k = hash128(t, n, k); }
    }
    free(t); p->r->key = k; p->r->haskey = 1;
}
static void touch(void *q) { proxy *p = q; if (is_proxy(p) && p->r) { p->r->dirty = 1; p->r->seen = frame; p->r->ver = ++version; p->r->vses = session; } }
static void drawn(void *view) { proxy *p = view; if (is_proxy(p) && p->r && p->r->dep && p->r->dep->r) { p->r->dep->r->last = frame; p->r->dep->r->ver = ++version; p->r->dep->r->vses = session; } }

/* ---- device ---- */
#define DEV(n) ((HRESULT(WINAPI *)())(*(void ***)RD)[n])
static HRESULT resource(int kind, int slot, const void *d, DWORD n, const D3D11_SUBRESOURCE_DATA *s, void **out)
{
    HRESULT hr; void *real = NULL; rec *r; proxy *p; if (!out) return ((HRESULT(WINAPI *)(void *, const void *, const void *, void **))(*(void ***)RD)[slot])(RD, d, s, NULL);
    hr = ((HRESULT(WINAPI *)(void *, const void *, const void *, void **))(*(void ***)RD)[slot])(RD, d, s, &real); *out = NULL; if (FAILED(hr)) return hr;
    if (!(r = new_rec(n))) { IUnknown_Release((IUnknown *)real); return E_OUTOFMEMORY; }
    memcpy(r->d, d, n); if (kind == K_TEX1) ID3D11Texture1D_GetDesc((ID3D11Texture1D *)real, (void *)r->d); if (kind == K_TEX2) ID3D11Texture2D_GetDesc((ID3D11Texture2D *)real, (void *)r->d); if (kind == K_TEX3) ID3D11Texture3D_GetDesc((ID3D11Texture3D *)real, (void *)r->d);
    if (!(p = make(kind, real, r))) { free(r); IUnknown_Release((IUnknown *)real); return E_OUTOFMEMORY; }
    if (s) first_data(p, s);
    *out = p; return hr;
}
static HRESULT WINAPI d3(void *t, const void *d, const void *s, void **o) { (void)t; return resource(K_BUFFER, 3, d, sizeof(D3D11_BUFFER_DESC), s, o); }
static HRESULT WINAPI d4(void *t, const void *d, const void *s, void **o) { (void)t; return resource(K_TEX1, 4, d, sizeof(D3D11_TEXTURE1D_DESC), s, o); }
static HRESULT WINAPI d5(void *t, const void *d, const void *s, void **o) { (void)t; return resource(K_TEX2, 5, d, sizeof(D3D11_TEXTURE2D_DESC), s, o); }
static HRESULT WINAPI d6(void *t, const void *d, const void *s, void **o) { (void)t; return resource(K_TEX3, 6, d, sizeof(D3D11_TEXTURE3D_DESC), s, o); }
static HRESULT finish(HRESULT hr, int kind, void *real, rec *r, void **out)
{
    proxy *p; if (FAILED(hr)) { free(r); return hr; }
    if (!r || !(p = make(kind, real, r))) { free(r); IUnknown_Release((IUnknown *)real); return E_OUTOFMEMORY; }
    *out = p; return hr;
}
static HRESULT view(int kind, int slot, proxy *res, const void *d, DWORD n, void **out)
{
    HRESULT hr; void *real = NULL; rec *r; HRESULT(WINAPI *f)(void *, void *, const void *, void **) = (*(void ***)RD)[slot]; if (!out) return f(RD, U(res), d, NULL);
    *out = NULL; hr = f(RD, U(res), d, &real); r = new_rec(d ? n : 0); if (r) { if (d) memcpy(r->d, d, n); r->dep = is_proxy(res) ? res : NULL; }
    return finish(hr, kind, real, r, out);
}
static HRESULT WINAPI d7(void *t, void *r, const void *d, void **o) { (void)t; return view(K_SRV, 7, r, d, sizeof(D3D11_SHADER_RESOURCE_VIEW_DESC), o); }
static HRESULT WINAPI d8(void *t, void *r, const void *d, void **o) { (void)t; return view(K_UAV, 8, r, d, sizeof(D3D11_UNORDERED_ACCESS_VIEW_DESC), o); }
static HRESULT WINAPI d9(void *t, void *r, const void *d, void **o) { (void)t; return view(K_RTV, 9, r, d, sizeof(D3D11_RENDER_TARGET_VIEW_DESC), o); }
static HRESULT WINAPI d10(void *t, void *r, const void *d, void **o) { (void)t; return view(K_DSV, 10, r, d, sizeof(D3D11_DEPTH_STENCIL_VIEW_DESC), o); }
static HRESULT WINAPI d11(void *t, const D3D11_INPUT_ELEMENT_DESC *e, UINT n, const void *bc, SIZE_T len, ID3D11InputLayout **out)
{
    HRESULT hr; ID3D11InputLayout *real = NULL; rec *r; DWORD i, sz = 4 + n * sizeof(*e), at; D3D11_INPUT_ELEMENT_DESC *q; (void)t;
    if (!out) return ID3D11Device_CreateInputLayout(RD, e, n, bc, len, NULL);
    *out = NULL; hr = ID3D11Device_CreateInputLayout(RD, e, n, bc, len, &real); if (FAILED(hr)) return hr;
    for (i = 0; i < n; i++) sz += lstrlenA(e[i].SemanticName) + 1;
    if ((r = new_rec(sz))) { *(DWORD *)r->d = n; q = (void *)(r->d + 4); at = 4 + n * sizeof(*e); for (i = 0; i < n; i++) { q[i] = e[i]; lstrcpyA((char *)r->d + at, e[i].SemanticName); q[i].SemanticName = (char *)at; at += lstrlenA(e[i].SemanticName) + 1; } r->key = blob_keep(bc, len); r->haskey = 1; }
    return finish(hr, K_LAYOUT, real, r, (void **)out);
}
typedef HRESULT(WINAPI *mkshader)(void *, const void *, SIZE_T, void *, void **);
static HRESULT shader(int kind, int slot, const void *bc, SIZE_T len, void *link, void **out)
{
    void *real = NULL; HRESULT hr; rec *r; mkshader f = (*(void ***)RD)[slot]; if (!out) return f(RD, bc, len, link, NULL);
    *out = NULL; hr = f(RD, bc, len, link, &real); if (FAILED(hr)) return hr;
    if ((r = new_rec(0))) { r->key = blob_keep(bc, len); r->haskey = 1; }
    return finish(hr, kind, real, r, out);
}
#define SHADER(slot, kind) static HRESULT WINAPI d##slot(void *t, const void *b, SIZE_T n, void *l, void **o) { (void)t; return shader(kind, slot, b, n, l, o); }
SHADER(12, K_VS) SHADER(13, K_GS) SHADER(15, K_PS) SHADER(16, K_HS) SHADER(17, K_DS) SHADER(18, K_CS)
static HRESULT simple(int kind, int slot, const void *d, DWORD n, void **out)
{
    void *real = NULL; HRESULT hr; rec *r; proxy *p; HRESULT(WINAPI *f)(void *, const void *, void **) = (*(void ***)RD)[slot]; if (!out) return f(RD, d, NULL);
    *out = NULL; hr = f(RD, d, &real); if (FAILED(hr)) return hr;
    EnterCriticalSection(&wl); p = rfind(real); if (p) { w_AddRef(p); LeaveCriticalSection(&wl); IUnknown_Release((IUnknown *)real); *out = p; return hr; } LeaveCriticalSection(&wl);      /* equal states are one object */
    if ((r = new_rec(n))) memcpy(r->d, d, n);
    return finish(hr, kind, real, r, out);
}
#define SIMPLE(slot, kind, T) static HRESULT WINAPI d##slot(void *t, const void *d, void **o) { (void)t; return simple(kind, slot, d, sizeof(T), o); }
SIMPLE(20, K_BLEND, D3D11_BLEND_DESC) SIMPLE(21, K_DEPTH, D3D11_DEPTH_STENCIL_DESC) SIMPLE(22, K_RASTER, D3D11_RASTERIZER_DESC) SIMPLE(23, K_SAMPLER, D3D11_SAMPLER_DESC) SIMPLE(24, K_QUERY, D3D11_QUERY_DESC) SIMPLE(25, K_PREDICATE, D3D11_QUERY_DESC) SIMPLE(26, K_COUNTER, D3D11_COUNTER_DESC)
static void WINAPI d40(void *t, void **o) { (void)t; w_AddRef(&P[1]); *o = &P[1]; }

/* ---- children ---- */
static void WINAPI c_device(void *t, void **o) { (void)t; w_AddRef(&P[0]); *o = &P[0]; }
static void WINAPI c_resource(proxy *p, void **o) { proxy *d = p->r ? p->r->dep : NULL; if (d) w_AddRef(d); *o = d; }

/* ---- context ---- */
#define CT(slot, decl) ((void(WINAPI *) decl)(*(void ***)RC)[slot])
static void **list(void **a, DWORD n, void **t) { DWORD i; if (!a) return NULL; for (i = 0; i < n && i < 128; i++) t[i] = U(a[i]); return t; }
#define SETARR(s) static void WINAPI x##s(void *c, W a, W n, void **p) { void *t[128]; (void)c; CT(s, (void *, W, W, void **))(RC, a, n, list(p, n, t)); }
SETARR(7) SETARR(8) SETARR(10) SETARR(16) SETARR(22) SETARR(25) SETARR(26) SETARR(31) SETARR(32) SETARR(59) SETARR(61) SETARR(62) SETARR(63) SETARR(65) SETARR(66) SETARR(67) SETARR(70) SETARR(71)
#define SETSH(s) static void WINAPI x##s(void *c, void *p, W i, W n) { (void)c; CT(s, (void *, void *, W, W))(RC, U(p), i, n); }
SETSH(9) SETSH(11) SETSH(23) SETSH(60) SETSH(64) SETSH(69)
#define ONE(s) static void WINAPI x##s(void *c, void *p) { (void)c; CT(s, (void *, void *))(RC, U(p)); }
ONE(17) ONE(27) ONE(43)
#define TWO(s) static void WINAPI x##s(void *c, void *p, W a) { (void)c; CT(s, (void *, void *, W))(RC, U(p), a); }
TWO(30) TWO(36) TWO(39) TWO(40) TWO(42) TWO(55)
static HRESULT WINAPI x14(void *c, void *r, W sub, W type, W fl, D3D11_MAPPED_SUBRESOURCE *m) { (void)c; if (type != D3D11_MAP_READ) touch(r); return ID3D11DeviceContext_Map(RC, (ID3D11Resource *)U(r), sub, type, fl, m); }
static void WINAPI x15(void *c, void *r, W sub) { (void)c; ID3D11DeviceContext_Unmap(RC, (ID3D11Resource *)U(r), sub); }
static void WINAPI x18(void *c, W a, W n, void **p, W s, W o) { void *t[128]; (void)c; CT(18, (void *, W, W, void **, W, W))(RC, a, n, list(p, n, t), s, o); }
static void WINAPI x19(void *c, void *b, W f, W o) { (void)c; CT(19, (void *, void *, W, W))(RC, U(b), f, o); }
static BYTE asked[MAXPROXY / 8];      /* queries that were ended in this process */
static void WINAPI x28(void *c, void *p) { DWORD i = (proxy *)p - P; (void)c; if (is_proxy(p)) asked[i >> 3] |= 1 << (i & 7); CT(28, (void *, void *))(RC, U(p)); }
static HRESULT WINAPI x29(void *c, void *p, void *d, W n, W f)
{
    DWORD i = (proxy *)p - P; (void)c; if (is_proxy(p) && !(asked[i >> 3] >> (i & 7) & 1)) { if (d) memset(d, 0, n); return S_OK; }      /* asked before the state was loaded: nobody would ever answer */
    return ID3D11DeviceContext_GetData(RC, (ID3D11Asynchronous *)U(p), d, n, f);
}
static void WINAPI x33(void *c, W n, void **p, void *d) { void *t[128]; W i; (void)c; if (p) for (i = 0; i < n; i++) drawn(p[i]); drawn(d); CT(33, (void *, W, void **, void *))(RC, n, list(p, n, t), U(d)); }
static void WINAPI x34(void *c, W n, void **p, void *d, W a, W m, void **u, W k)
{
    void *t[128], *v[128]; W i; (void)c; if (p && n <= 8) for (i = 0; i < n; i++) drawn(p[i]);
    drawn(d); if (u && m <= 64) for (i = 0; i < m; i++) { drawn(u[i]); if (u[i]) touch(((proxy *)u[i])->r->dep); }
    CT(34, (void *, W, void **, void *, W, W, void **, W))(RC, n, list(p, n <= 8 ? n : 0, t), U(d), a, m, list(u, m <= 64 ? m : 0, v), k);
}
static void WINAPI x35(void *c, void *p, W f, W m) { (void)c; CT(35, (void *, void *, W, W))(RC, U(p), f, m); }
static void WINAPI x37(void *c, W n, void **p, W o) { void *t[128]; W i; (void)c; if (p) for (i = 0; i < n; i++) touch(p[i]); CT(37, (void *, W, void **, W))(RC, n, list(p, n, t), o); }
static void WINAPI x46(void *c, void *d, W ds, W x, W y, W z, void *s, W ss, W b) { (void)c; touch(d); CT(46, (void *, void *, W, W, W, W, void *, W, W))(RC, U(d), ds, x, y, z, U(s), ss, b); }
static void WINAPI x47(void *c, void *d, void *s) { (void)c; touch(d); CT(47, (void *, void *, void *))(RC, U(d), U(s)); }
static void WINAPI x48(void *c, void *d, W s, W b, W p, W r, W q) { (void)c; touch(d); CT(48, (void *, void *, W, W, W, W, W))(RC, U(d), s, b, p, r, q); }
static void WINAPI x49(void *c, void *d, W o, void *v) { (void)c; touch(d); CT(49, (void *, void *, W, void *))(RC, U(d), o, U(v)); }
#define CLEAR(s) static void WINAPI x##s(void *c, void *v, W a) { (void)c; drawn(v); CT(s, (void *, void *, W))(RC, U(v), a); }
CLEAR(50) CLEAR(51) CLEAR(52)
static void WINAPI x53(void *c, void *v, W f, W d, W s) { (void)c; drawn(v); CT(53, (void *, void *, W, W, W))(RC, U(v), f, d, s); }
static void WINAPI x54(void *c, void *v) { (void)c; if (is_proxy(v)) touch(((proxy *)v)->r->dep); CT(54, (void *, void *))(RC, U(v)); }
static void WINAPI x57(void *c, void *d, W a, void *s, W b, W f) { (void)c; touch(d); if (is_proxy(d)) ((proxy *)d)->r->last = frame; CT(57, (void *, void *, W, void *, W, W))(RC, U(d), a, U(s), b, f); }
static void WINAPI x68(void *c, W a, W n, void **p, W k) { void *t[128]; W i; (void)c; if (p) for (i = 0; i < n; i++) if (p[i]) { drawn(p[i]); touch(((proxy *)p[i])->r->dep); } CT(68, (void *, W, W, void **, W))(RC, a, n, list(p, n, t), k); }
#define GETARR(s) static void WINAPI x##s(void *c, W a, W n, void **p) { W i; (void)c; CT(s, (void *, W, W, void **))(RC, a, n, p); if (p) for (i = 0; i < n; i++) p[i] = known(p[i]); }
GETARR(72) GETARR(73) GETARR(75) GETARR(77) GETARR(81) GETARR(84) GETARR(85) GETARR(87) GETARR(88) GETARR(97) GETARR(99) GETARR(100) GETARR(101) GETARR(103) GETARR(104) GETARR(105) GETARR(106) GETARR(108) GETARR(109)
#define GETSH(s) static void WINAPI x##s(void *c, void **p, W i, W *n) { (void)c; CT(s, (void *, void **, W, W *))(RC, p, 0, NULL); (void)i; if (n) *n = 0; *p = known(*p); }
GETSH(74) GETSH(76) GETSH(82) GETSH(98) GETSH(102) GETSH(107)
#define GETONE(s) static void WINAPI x##s(void *c, void **p) { (void)c; CT(s, (void *, void **))(RC, p); *p = known(*p); }
GETONE(78) GETONE(94)
static void WINAPI x79(void *c, W a, W n, void **p, W s, W o) { W i; (void)c; CT(79, (void *, W, W, void **, W, W))(RC, a, n, p, s, o); if (p) for (i = 0; i < n; i++) p[i] = known(p[i]); }
static void WINAPI x80(void *c, void **p, W f, W o) { (void)c; CT(80, (void *, void **, W, W))(RC, p, f, o); if (p) *p = known(*p); }
static void WINAPI x86(void *c, void **p, W v) { (void)c; CT(86, (void *, void **, W))(RC, p, v); if (p) *p = known(*p); }
static void WINAPI x89(void *c, W n, void **p, void **d) { W i; (void)c; CT(89, (void *, W, void **, void **))(RC, n, p, d); if (p) for (i = 0; i < n; i++) p[i] = known(p[i]); if (d) *d = known(*d); }
static void WINAPI x91(void *c, void **p, W f, W m) { (void)c; CT(91, (void *, void **, W, W))(RC, p, f, m); if (p) *p = known(*p); }
static void WINAPI x92(void *c, void **p, W r) { (void)c; CT(92, (void *, void **, W))(RC, p, r); if (p) *p = known(*p); }
static float WINAPI x56(void *c, void *p) { (void)c; return ID3D11DeviceContext_GetResourceMinLOD(RC, (ID3D11Resource *)U(p)); }

/* ---- swap chain ---- */
static HRESULT WINAPI s_buffer(void *t, UINT i, const IID *id, void **out)
{
    void *real; HRESULT hr; proxy *p; rec *r; (void)t; hr = IDXGISwapChain_GetBuffer((IDXGISwapChain *)P[2].real, i, id, &real); if (FAILED(hr)) return hr;
    if ((p = known(real))) { *out = p; return hr; }
    IUnknown_AddRef((IUnknown *)real); r = new_rec(4); return finish(hr, K_BACK, real, r, out);
}

/* ---- sound ---- */
static LONG volume;      /* hundredths of a decibel */
static HRESULT make_sound(const DSBUFFERDESC *desc, IUnknown **real)
{
    DSBUFFERDESC v = { 0 }, *d = &v; IDirectSoundBuffer *b, *b8; HRESULT hr; memcpy(d, desc, desc->dwSize < sizeof(v) ? desc->dwSize : sizeof(v)); if (!(d->dwFlags & DSBCAPS_PRIMARYBUFFER)) d->dwFlags |= DSBCAPS_CTRLVOLUME;
    hr = IDirectSound8_CreateSoundBuffer((IDirectSound8 *)P[3].real, d, &b, NULL); if (FAILED(hr)) return hr;
    if (!(d->dwFlags & DSBCAPS_PRIMARYBUFFER) && SUCCEEDED(IDirectSoundBuffer_QueryInterface(b, &IID_IDirectSoundBuffer8, (void **)&b8))) { IDirectSoundBuffer_Release(b); b = b8; }
    if (d->dwFlags & DSBCAPS_CTRLVOLUME) IDirectSoundBuffer_SetVolume(b, volume);
    *real = (IUnknown *)b; return hr;
}
static HRESULT WINAPI a3(void *t, const DSBUFFERDESC *d, void **out, IUnknown *u)
{
    IUnknown *real = NULL; HRESULT hr = make_sound(d, &real); rec *r; DWORD w = d->lpwfxFormat ? sizeof(WAVEFORMATEX) + (d->lpwfxFormat->wFormatTag == WAVE_FORMAT_PCM ? 0 : d->lpwfxFormat->cbSize) : 0; (void)t; (void)u;
    if (FAILED(hr)) return hr;
    if ((r = new_rec(sizeof(DSBUFFERDESC) + w))) { memcpy(r->d, d, d->dwSize < sizeof(DSBUFFERDESC) ? d->dwSize : sizeof(DSBUFFERDESC)); if (w) memcpy(r->d + sizeof(DSBUFFERDESC), d->lpwfxFormat, w); }
    return finish(hr, K_SBUF, real, r, out);
}
static HRESULT WINAPI a5(void *t, proxy *s, void **out)
{
    IDirectSoundBuffer *b = NULL; rec *r; HRESULT hr = IDirectSound8_DuplicateSoundBuffer((IDirectSound8 *)P[3].real, (IDirectSoundBuffer *)s->real, &b); (void)t; if (FAILED(hr)) return hr;
    if ((r = new_rec(s->r->n))) { memcpy(r->d, s->r->d, s->r->n); r->key = s->r->key; }
    return finish(hr, K_SBUF, b, r, out);
}
#define SB(p) ((IDirectSoundBuffer *)(p)->real)
#define SDESC(p) ((DSBUFFERDESC *)(p)->r->d)
static int streaming(const proxy *p) { return p->kind == K_SBUF && !(SDESC(p)->dwFlags & DSBCAPS_PRIMARYBUFFER); }
/* the volume the game has set comes on top of the one from the options; sounds have no key in the store, its place holds it */
#define OWNVOL(p) (*(LONG *)&(p)->r->key.w[0])
static HRESULT apply_volume(proxy *p) { LONG v = volume + OWNVOL(p); return IDirectSoundBuffer_SetVolume(SB(p), v < DSBVOLUME_MIN ? DSBVOLUME_MIN : v > 0 ? 0 : v); }
static HRESULT WINAPI s15(proxy *p, LONG v) { if (!streaming(p)) return IDirectSoundBuffer_SetVolume(SB(p), v); if (v > 0 || v < DSBVOLUME_MIN) return DSERR_INVALIDPARAM; OWNVOL(p) = v; return apply_volume(p); }
static HRESULT WINAPI s6(proxy *p, LONG *v) { if (!streaming(p)) return IDirectSoundBuffer_GetVolume(SB(p), v); if (!v) return DSERR_INVALIDPARAM; *v = OWNVOL(p); return DS_OK; }
static struct { proxy *p; DWORD st; } held[256]; static int nheld;
void sound_hold(int on)
{
    DWORD i, s; int k;
    if (on) { nheld = 0; for (i = 5; i < top; i++) if (P[i].kind == K_SBUF && nheld < 256 && streaming(&P[i])) { s = 0; IDirectSoundBuffer_GetStatus(SB(&P[i]), &s); if (s & DSBSTATUS_PLAYING) { IDirectSoundBuffer_Stop(SB(&P[i])); held[nheld].p = &P[i]; held[nheld++].st = s; } } }
    else { for (k = 0; k < nheld; k++) if (held[k].p->kind == K_SBUF) IDirectSoundBuffer_Play(SB(held[k].p), 0, 0, held[k].st & DSBSTATUS_LOOPING ? DSBPLAY_LOOPING : 0); nheld = 0; }
}
void sound_forget(void) { nheld = 0; }
void sound_volume(int percent)
{
    DWORD i; volume = percent <= 0 ? DSBVOLUME_MIN : (LONG)(2000 * log10(percent / 100.)); if (!map) return;
    for (i = 5; i < top; i++) if (P[i].kind == K_SBUF && streaming(&P[i])) apply_volume(&P[i]);
}
typedef struct { DWORD st, play, freq; LONG vol, pan; } sstate;
static int sound_save(proxy *p)
{
    sstate s = { 0 }; void *a, *b; DWORD n, m, w, z = SDESC(p)->dwBufferBytes; int k, ok; BYTE *t; IDirectSoundBuffer_GetStatus(SB(p), &s.st); for (k = 0; k < nheld; k++) if (held[k].p == p) s.st = held[k].st;
    IDirectSoundBuffer_GetCurrentPosition(SB(p), &s.play, &w); IDirectSoundBuffer_GetFrequency(SB(p), &s.freq); s.vol = OWNVOL(p); IDirectSoundBuffer_GetPan(SB(p), &s.pan);
    if (!(t = calloc(1, z))) return 0;
    if (SUCCEEDED(IDirectSoundBuffer_Lock(SB(p), 0, 0, &a, &n, &b, &m, DSBLOCK_ENTIREBUFFER))) { memcpy(t, a, n < z ? n : z); IDirectSoundBuffer_Unlock(SB(p), a, n, b, m); }
    ok = pack_write(&s, sizeof(s)) && pack_write(t, z); free(t); return ok;
}
static int sound_load(proxy *p)
{
    sstate s; void *a, *b; DWORD n, m, z = SDESC(p)->dwBufferBytes; BYTE *t = malloc(z); if (!t || !pack_read(&s, sizeof(s)) || !pack_read(t, z)) { free(t); return 0; }
    IDirectSoundBuffer_Stop(SB(p)); if (SUCCEEDED(IDirectSoundBuffer_Lock(SB(p), 0, 0, &a, &n, &b, &m, DSBLOCK_ENTIREBUFFER))) { memcpy(a, t, n < z ? n : z); IDirectSoundBuffer_Unlock(SB(p), a, n, b, m); }
    OWNVOL(p) = s.vol; apply_volume(p); IDirectSoundBuffer_SetFrequency(SB(p), s.freq); IDirectSoundBuffer_SetPan(SB(p), s.pan); IDirectSoundBuffer_SetCurrentPosition(SB(p), s.play);
    if (s.st & DSBSTATUS_PLAYING && nheld < 256) { held[nheld].p = p; held[nheld++].st = s.st; }      /* starts with the game */
    free(t); return 1;
}

/* ---- pipeline state, by proxy ---- */
#define NSRV 32
typedef struct {
    void *il, *vb[16], *ib, *sh[6], *cb[6][14], *srv[6][NSRV], *smp[6][16], *rt[8], *ds, *bs, *dss, *rs;      /* pointers first, see gpu_name */
    UINT vs[16], vo[16], ibo, mask, sref, nvp, nsc; DXGI_FORMAT ibf; D3D11_PRIMITIVE_TOPOLOGY top; float bf[4]; D3D11_VIEWPORT vp[16]; D3D11_RECT sc[16];
} gpu_state;
#define NPTR (offsetof(gpu_state, vs) / 4)
static void gpu_get(gpu_state *g)
{
    void **q = (void **)g; DWORD i; ID3D11DeviceContext *c = RC; memset(g, 0, sizeof(*g));
    ID3D11DeviceContext_IAGetInputLayout(c, (void *)&g->il); ID3D11DeviceContext_IAGetVertexBuffers(c, 0, 16, (void *)g->vb, g->vs, g->vo); ID3D11DeviceContext_IAGetIndexBuffer(c, (void *)&g->ib, &g->ibf, &g->ibo); ID3D11DeviceContext_IAGetPrimitiveTopology(c, &g->top);
#define ST(i, X) ID3D11DeviceContext_##X##GetShader(c, (void *)&g->sh[i], NULL, NULL); ID3D11DeviceContext_##X##GetConstantBuffers(c, 0, 14, (void *)g->cb[i]); ID3D11DeviceContext_##X##GetShaderResources(c, 0, NSRV, (void *)g->srv[i]); ID3D11DeviceContext_##X##GetSamplers(c, 0, 16, (void *)g->smp[i]);
    ST(0, VS) ST(1, PS) ST(2, GS) ST(3, HS) ST(4, DS) ST(5, CS)
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, (void *)g->rt, (void *)&g->ds); ID3D11DeviceContext_OMGetBlendState(c, (void *)&g->bs, g->bf, &g->mask); ID3D11DeviceContext_OMGetDepthStencilState(c, (void *)&g->dss, &g->sref); ID3D11DeviceContext_RSGetState(c, (void *)&g->rs);
    g->nvp = g->nsc = 16; ID3D11DeviceContext_RSGetViewports(c, &g->nvp, g->vp); ID3D11DeviceContext_RSGetScissorRects(c, &g->nsc, g->sc);
    for (i = 0; i < NPTR; i++) if (q[i]) IUnknown_Release((IUnknown *)q[i]);      /* the context keeps them */
}
static void gpu_set(gpu_state *g)
{
    ID3D11DeviceContext *c = RC; ID3D11DeviceContext_ClearState(c);
    ID3D11DeviceContext_IASetInputLayout(c, g->il); ID3D11DeviceContext_IASetVertexBuffers(c, 0, 16, (void *)g->vb, g->vs, g->vo); ID3D11DeviceContext_IASetIndexBuffer(c, g->ib, g->ibf, g->ibo); if (g->top) ID3D11DeviceContext_IASetPrimitiveTopology(c, g->top);
#define SS(i, X) ID3D11DeviceContext_##X##SetShader(c, g->sh[i], NULL, 0); ID3D11DeviceContext_##X##SetConstantBuffers(c, 0, 14, (void *)g->cb[i]); ID3D11DeviceContext_##X##SetShaderResources(c, 0, NSRV, (void *)g->srv[i]); ID3D11DeviceContext_##X##SetSamplers(c, 0, 16, (void *)g->smp[i]);
    SS(0, VS) SS(1, PS) SS(2, GS) SS(3, HS) SS(4, DS) SS(5, CS)
    ID3D11DeviceContext_OMSetRenderTargets(c, 8, (void *)g->rt, g->ds); ID3D11DeviceContext_OMSetBlendState(c, g->bs, g->bf, g->mask); ID3D11DeviceContext_OMSetDepthStencilState(c, g->dss, g->sref); ID3D11DeviceContext_RSSetState(c, g->rs);
    if (g->nvp) ID3D11DeviceContext_RSSetViewports(c, g->nvp, g->vp);
    if (g->nsc) ID3D11DeviceContext_RSSetScissorRects(c, g->nsc, g->sc);
}
/* 0: keeps the pipeline state of the game, 1: puts it back */
void state_graphics(int on)
{
    static gpu_state g; void **q = (void **)&g; DWORD i;
    if (!on) { gpu_get(&g); for (i = 0; i < NPTR; i++) if (q[i]) IUnknown_AddRef((IUnknown *)q[i]); record_free(1); }
    else { gpu_set(&g); for (i = 0; i < NPTR; i++) if (q[i]) IUnknown_Release((IUnknown *)q[i]); record_free(0); }
}

/* ---- saving ---- */
enum { C_NONE, C_STORE, C_STATE, C_SETTLE };      /* where the contents are */
static int content(const proxy *p)
{
    shape s; const rec *r = p->r; if (p->kind < K_BUFFER || p->kind > K_TEX3) return p->kind == K_SBUF && streaming(p) ? C_STATE : C_NONE;
    if (r->last) { get_shape(p, &s); if (s.ms > 1) return C_NONE; if (s.w * s.h > 65536 && frame - r->last < 3) return C_NONE; return C_STATE; }
    return r->dirty ? C_STATE : r->haskey ? C_STORE : C_NONE;
}
static gpu_state gs_now;
/* what a state needs from the store, for the tidying in launcher/core.py */
void wrap_save_keys(buf *b) { DWORD i; for (i = 5; i < top; i++) if (P[i].kind && P[i].r && P[i].r->haskey && (content(&P[i]) == C_STORE || P[i].kind >= K_LAYOUT)) b_put(b, &P[i].r->key, 16); }
int wrap_save_list(buf *b)
{
    DWORD i, n = 0; void **q = (void **)&gs_now;
    for (i = 0; i < top; i++) if (P[i].kind) n++;
    b_u32(b, top); b_u32(b, n);
    for (i = 0; i < top; i++) if (P[i].kind) {
        proxy *p = &P[i]; rec *r = p->r; DWORD h[8] = { i, p->kind, p->ref, p->inner, p->uid[0], p->uid[1], r != NULL, 0 }; b_put(b, h, 32); if (!r) continue;
        { DWORD k[11] = { r->ver, r->vses, r->last ? frame - r->last + 1 : 0, r->dirty, r->haskey, r->key.w[0], r->key.w[1], r->key.w[2], r->key.w[3], r->dep ? (DWORD)(r->dep - P) + 1 : 0, r->n }; b_put(b, k, 44); b_u32(b, content(p)); b_put(b, r->d, r->n); }
    }
    gpu_get(&gs_now); EnterCriticalSection(&wl); for (i = 0; i < NPTR; i++) if (q[i]) { proxy *p = rfind(q[i]); q[i] = p; } LeaveCriticalSection(&wl);
    b_put(b, &gs_now, sizeof(gs_now)); return !b->bad;
}
typedef struct { proxy *p; int c; ID3D11Resource *st; DWORD off, n; } readback;
static HRESULT staging_like(proxy *p, const D3D11_SUBRESOURCE_DATA *init, ID3D11Resource **o)
{
    if (p->kind == K_TEX1) { D3D11_TEXTURE1D_DESC d = *(D3D11_TEXTURE1D_DESC *)p->r->d; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE; return ID3D11Device_CreateTexture1D(RD, &d, init, (ID3D11Texture1D **)o); }
    if (p->kind == K_TEX2) { D3D11_TEXTURE2D_DESC d = *(D3D11_TEXTURE2D_DESC *)p->r->d; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE; return ID3D11Device_CreateTexture2D(RD, &d, init, (ID3D11Texture2D **)o); }
    if (p->kind == K_TEX3) { D3D11_TEXTURE3D_DESC d = *(D3D11_TEXTURE3D_DESC *)p->r->d; d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE; return ID3D11Device_CreateTexture3D(RD, &d, init, (ID3D11Texture3D **)o); }
    { D3D11_BUFFER_DESC d = { 0 }; d.ByteWidth = ((D3D11_BUFFER_DESC *)p->r->d)->ByteWidth; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE; return ID3D11Device_CreateBuffer(RD, &d, init, (ID3D11Buffer **)o); }
}
#define RB (32u << 20)
static DWORD st_mb[4];
static int emit(readback *l, int n, ID3D11Buffer *pool)
{
    static BYTE *t; static DWORD ct; D3D11_MAPPED_SUBRESOURCE m, pm = { 0 }; int i, ok = 1; if (pool) ID3D11DeviceContext_Map(RC, (ID3D11Resource *)pool, 0, D3D11_MAP_READ, 0, &pm);
    for (i = 0; i < n && ok; i++) {
        proxy *p = l[i].p; const BYTE *src = NULL;
        if (!l[i].st) src = pm.pData ? (BYTE *)pm.pData + l[i].off : NULL;
        else {
            shape s; DWORD k, at = 0; get_shape(p, &s); if (ct < l[i].n) { free(t); t = malloc(ct = l[i].n + 65536); if (!t) { ct = 0; return 0; } }
            for (k = 0; k < s.mips * s.arr; k++) { sub_ q = get_sub(p, &s, k); if (FAILED(ID3D11DeviceContext_Map(RC, l[i].st, k, D3D11_MAP_READ, 0, &m))) memset(t + at, 0, q.row * q.rows * q.slices); else { tight(t + at, m.pData, m.RowPitch, m.DepthPitch, q); ID3D11DeviceContext_Unmap(RC, l[i].st, k); } at += q.row * q.rows * q.slices; }
            src = t; ID3D11Resource_Release(l[i].st); l[i].st = NULL;
        }
        if (!src) ok = 0; else if (l[i].c == C_SETTLE) { p->r->key = hash128(src, l[i].n, seed0); p->r->haskey = 1; p->r->dirty = 0; ok = store_put(&p->r->key, src, l[i].n); }
        else if (l[i].c == C_STORE) ok = store_put(&p->r->key, src, l[i].n); else ok = pack_write(&l[i].n, 4) && pack_write(src, l[i].n);
        st_mb[l[i].c] += l[i].n;
    }
    if (pm.pData) ID3D11DeviceContext_Unmap(RC, (ID3D11Resource *)pool, 0);
    return ok;
}
/* settle: contents that were written later but not lately move to the store, so the state does not carry them */
static int sweep(int settle)
{
    D3D11_BUFFER_DESC d = { 0 }; ID3D11Buffer *pool = NULL; static readback l[1024]; int n = 0, ok = 1, c; DWORD i, off = 0, sum = 0; shape s;
    d.ByteWidth = RB; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; if (FAILED(ID3D11Device_CreateBuffer(RD, &d, NULL, &pool))) return 0;
    for (i = 5; i < top && ok; i++) if ((c = content(&P[i])) != C_NONE) {
        proxy *p = &P[i]; readback *r; if (p->kind == K_SBUF) continue;
        if (settle) { if (c == C_STATE) { if (p->r->last || frame - p->r->seen < 60) continue; c = C_SETTLE; } }
        else if (c == C_STORE) continue;
        if (c == C_STORE && store_has(&p->r->key)) continue;
        get_shape(p, &s); r = &l[n]; r->p = p; r->c = c; r->st = NULL; r->n = total_size(p, &s);
        if (n == 1023 || off + r->n + 16 > RB || sum > 2 * RB) { readback x = *r; ok = emit(l, n, pool); n = 0; off = sum = 0; l[0] = x; r = &l[0]; if (!ok) break; }
        if (p->kind == K_BUFFER && r->n <= RB) { D3D11_BOX bx = { 0, 0, 0, r->n, 1, 1 }; r->off = off; ID3D11DeviceContext_CopySubresourceRegion(RC, (ID3D11Resource *)pool, 0, off, 0, 0, (ID3D11Resource *)p->real, 0, &bx); off += (r->n + 15) & ~15u; }
        else { if (FAILED(staging_like(p, NULL, &r->st))) { d3log("state: no copy of object %lu (format %lu)", i, s.fmt); ok = 0; break; } ID3D11DeviceContext_CopyResource(RC, r->st, (ID3D11Resource *)p->real); sum += r->n; }
        n++;
    }
    if (ok) ok = emit(l, n, pool); else while (n > 0) if (l[--n].st) ID3D11Resource_Release(l[n].st);
    ID3D11Buffer_Release(pool); return ok;
}
int wrap_save_settle(void)
{
    DWORD i; int ok = store_open(); st_mb[1] = st_mb[2] = st_mb[3] = 0; for (i = 0; i < cblob && ok; i++) if (blobs[i].p) ok = store_put(&blobs[i].k, blobs[i].p, blobs[i].n);
    return ok && sweep(1) && store_flush();
}
int wrap_save_data(void)
{
    DWORD i; int ok = sweep(0); for (i = 5; i < top && ok; i++) if (P[i].kind == K_SBUF && streaming(&P[i])) ok = sound_save(&P[i]);
    d3log("state: contents: %lu MB new in the store, %lu MB in the state", (st_mb[1] + st_mb[3]) >> 20, st_mb[2] >> 20); return ok;
}

/* ---- loading ---- */
typedef struct { DWORD i, kind, ref, inner, uid[2], has, x, ver, vses, age, dirty, haskey; key128 key; DWORD dep, n, c; const BYTE *d; int same, fresh; } item;
static item *L; static DWORD nl, ltop;
void wrap_free_list(void) { free(L); L = NULL; nl = 0; }
int wrap_load_check(buf *b, int resized)      /* resized: nothing that belongs to the back buffer can stay */
{
    DWORD i, miss = 0; const void *g; wrap_free_list(); ltop = b_r32(b); nl = b_r32(b); if (ltop > MAXPROXY || nl > ltop || !(L = calloc(nl + 1, sizeof(item)))) return 0;
    if (!store_open()) return 0;
    for (i = 0; i < nl && !b->bad; i++) {
        item *t = &L[i]; proxy *p; b_get(b, t, 32); if (t->has) { b_get(b, &t->ver, 44); t->c = b_r32(b); t->d = b_ref(b, t->n); }
        if (t->i >= ltop || t->kind >= K_COUNT || !t->kind) return 0;
        p = &P[t->i]; t->same = p->kind == t->kind && p->uid[0] == t->uid[0] && p->uid[1] == t->uid[1];
        if (resized && t->same && (t->kind == K_BACK || (t->has && t->dep && P[t->dep - 1].kind == K_BACK))) t->same = 0;
        if (t->i < 4 && !t->same) { d3log("state: object kind %lu does not exist here", t->kind); return t->kind == K_DSOUND ? -1 : 0; }
        if (!t->same && t->haskey && (t->c == C_STORE || t->kind >= K_LAYOUT) && !store_has(&t->key) && !(t->kind >= K_LAYOUT && blob_find(&t->key))) miss++;
    }
    g = b_ref(b, sizeof(gpu_state)); if (b->bad || !g) return 0;
    memcpy(&gs_now, g, sizeof(gs_now)); if (miss) { d3log("state: %lu parts are missing in the store", miss); return 0; }
    return 1;
}
int wrap_load_list(buf *b)
{
    DWORD i, k; (void)b; sound_forget(); EnterCriticalSection(&wl);
    for (i = 5, k = 0; i < top; i++) if (P[i].kind) {      /* what the state does not know */
        while (k < nl && L[k].i < i) k++;
        if (k < nl && L[k].i == i && L[k].same) continue;
        if (P[i].kind == K_SBUF) IDirectSoundBuffer_Stop(SB(&P[i]));
        map_del(&P[i]); bury(P[i].real); free(P[i].r); P[i].r = NULL; P[i].real = NULL; P[i].kind = K_FREE;
    }
    nlive = 0;
    for (k = 0; k < nl; k++) {
        item *t = &L[k]; proxy *p = &P[t->i]; rec *r; p->ref = t->ref; p->inner = t->inner; nlive++; if (t->i < 5) continue;
        if (!t->same) { p->vt = VTAB(t->kind); p->kind = t->kind; p->uid[0] = t->uid[0]; p->uid[1] = t->uid[1]; p->r = t->has ? new_rec(t->n) : NULL; p->real = NULL; if (t->has && !p->r) { LeaveCriticalSection(&wl); return 0; } asked[t->i >> 3] &= ~(1 << (t->i & 7)); }
        if ((r = p->r)) { t->fresh = !t->same || r->ver != t->ver || r->vses != t->vses; r->ver = t->ver; r->vses = t->vses; r->last = t->age ? frame - t->age + 1 : 0; r->dirty = t->dirty; r->haskey = t->haskey; r->key = t->key; r->dep = t->dep ? &P[t->dep - 1] : NULL; memcpy(r->d, t->d, t->n); }
    }
    top = ltop; nfree = 0; for (i = top; i-- > 5;) if (!P[i].kind) freelist[nfree++] = i;
    LeaveCriticalSection(&wl); return 1;
}
static int subs(proxy *p, const shape *s, const BYTE *d, D3D11_SUBRESOURCE_DATA *o) { DWORD i; for (i = 0; i < s->mips * s->arr; i++) { sub_ q = get_sub(p, s, i); o[i].pSysMem = d; o[i].SysMemPitch = q.row; o[i].SysMemSlicePitch = q.row * q.rows; d += q.row * q.rows * q.slices; } return i; }
static int put_content(proxy *p, const BYTE *d)      /* makes the resource if it is missing, else writes into it; d may be NULL */
{
    static const BYTE slot[] = { 3, 4, 5, 6 }; shape s; D3D11_SUBRESOURCE_DATA *o = NULL; D3D11_MAPPED_SUBRESOURCE m; DWORD i, n; HRESULT hr = S_OK; int by_copy; get_shape(p, &s); n = s.mips * s.arr;
    if (d) { if (!(o = malloc(n * sizeof(*o)))) return 0; subs(p, &s, d, o); }
    by_copy = d && (s.bind & D3D11_BIND_DEPTH_STENCIL);
    if (!p->real) {
        hr = ((HRESULT(WINAPI *)(void *, const void *, const void *, void **))(*(void ***)RD)[slot[p->kind - K_BUFFER]])(RD, p->r->d, by_copy ? NULL : o, (void **)&p->real);
        if (FAILED(hr)) { d3log("state: object kind %lu cannot be made (%08lx), %lux%lu format %lu", p->kind, hr, s.w, s.h, s.fmt); free(o); return 0; }
        map_add(p); if (!by_copy) { free(o); return 1; }
    }
    if (!d) return 1;
    if (by_copy || s.usage == D3D11_USAGE_STAGING) { ID3D11Resource *t; if (SUCCEEDED(staging_like(p, o, &t))) { ID3D11DeviceContext_CopyResource(RC, (ID3D11Resource *)p->real, t); ID3D11Resource_Release(t); } }
    else if (s.usage == D3D11_USAGE_DYNAMIC) { for (i = 0; i < n; i++) if (SUCCEEDED(ID3D11DeviceContext_Map(RC, (ID3D11Resource *)p->real, i, D3D11_MAP_WRITE_DISCARD, 0, &m))) { sub_ q = get_sub(p, &s, i); DWORD y, z; if (p->kind == K_BUFFER) memcpy(m.pData, d, q.row); else for (z = 0; z < q.slices; z++) for (y = 0; y < q.rows; y++) memcpy((BYTE *)m.pData + z * m.DepthPitch + y * m.RowPitch, (BYTE *)o[i].pSysMem + z * q.row * q.rows + y * q.row, q.row); ID3D11DeviceContext_Unmap(RC, (ID3D11Resource *)p->real, i); } }
    else if (s.usage == D3D11_USAGE_DEFAULT) for (i = 0; i < n; i++) ID3D11DeviceContext_UpdateSubresource(RC, (ID3D11Resource *)p->real, i, NULL, o[i].pSysMem, o[i].SysMemPitch, o[i].SysMemSlicePitch);
    free(o); return 1;
}
static int remake(proxy *p)
{
    static const BYTE slot[K_COUNT] = { [K_SRV] = 7, [K_UAV] = 8, [K_RTV] = 9, [K_DSV] = 10, [K_VS] = 12, [K_GS] = 13, [K_PS] = 15, [K_HS] = 16, [K_DS] = 17, [K_CS] = 18, [K_BLEND] = 20, [K_DEPTH] = 21, [K_RASTER] = 22, [K_SAMPLER] = 23, [K_QUERY] = 24, [K_PREDICATE] = 25, [K_COUNTER] = 26 };
    void *f = (*(void ***)RD)[slot[p->kind]]; rec *r = p->r; HRESULT hr = E_FAIL; const blob *b;
    if (p->kind == K_BACK) hr = IDXGISwapChain_GetBuffer((IDXGISwapChain *)P[2].real, 0, &IID_ID3D11Texture2D, (void **)&p->real);
    else if (p->kind >= K_SRV && p->kind <= K_DSV) hr = r->dep ? ((HRESULT(WINAPI *)(void *, void *, const void *, void **))f)(RD, r->dep->real, r->n ? r->d : NULL, (void **)&p->real) : E_FAIL;
    else if (p->kind == K_LAYOUT) {
        DWORD n = *(DWORD *)r->d, i; D3D11_INPUT_ELEMENT_DESC e[32]; if (!(b = blob_find(&r->key)) || n > 32) return 0;
        memcpy(e, r->d + 4, n * sizeof(*e)); for (i = 0; i < n; i++) e[i].SemanticName = (char *)r->d + (DWORD)e[i].SemanticName;
        hr = ID3D11Device_CreateInputLayout(RD, e, n, b->p, b->n, (ID3D11InputLayout **)&p->real);
    } else if (p->kind >= K_VS && p->kind <= K_CS) { if ((b = blob_find(&r->key))) hr = ((mkshader)f)(RD, b->p, b->n, NULL, (void **)&p->real); }
    else if (p->kind >= K_BLEND && p->kind <= K_COUNTER) hr = ((HRESULT(WINAPI *)(void *, const void *, void **))f)(RD, r->d, (void **)&p->real);
    else if (p->kind == K_SBUF) { DSBUFFERDESC d = *SDESC(p); d.lpwfxFormat = r->n > sizeof(d) ? (void *)(r->d + sizeof(d)) : NULL; hr = make_sound(&d, &p->real); }
    if (FAILED(hr)) { d3log("state: object %lu kind %lu cannot be made (%08lx)", (DWORD)(p - P), p->kind, hr); p->real = NULL; return 0; }
    map_add(p); return 1;
}
int wrap_load_data(void)
{
    DWORD k, n, i, made = 0; BYTE *t = NULL; DWORD ct = 0; void **q = (void **)&gs_now; int pass;
    for (k = 0; k < nl; k++) {
        item *x = &L[k]; proxy *p = &P[x->i]; if (x->i < 5 || x->kind < K_BUFFER || x->kind > K_TEX3) continue;
        made += !p->real;
        if (x->c == C_STATE) {
            if (!pack_read(&n, 4)) return 0;
            if (!x->fresh) { if (!pack_read(NULL, n)) return 0; continue; }
            if (ct < n) { free(t); if (!(t = malloc(ct = n + 65536))) return 0; }
            if (!pack_read(t, n) || !put_content(p, t)) return 0;
        } else if (x->c == C_STORE) { void *d; if (!x->fresh) continue; if (!(d = store_get(&x->key, &n))) return 0; if (!put_content(p, d)) return 0; free(d); }
        else if (!p->real && !put_content(p, NULL)) return 0;
    }
    free(t);
    for (pass = 0; pass < 2; pass++) for (k = 0; k < nl; k++) { proxy *p = &P[L[k].i]; if (L[k].i < 5 || p->real || (p->kind != K_BACK) == !pass) continue; made++; if (!remake(p)) return 0; }
    for (k = 0; k < nl; k++) { proxy *p = &P[L[k].i]; if (p->kind == K_SBUF && streaming(p) && !sound_load(p)) return 0; }
    for (i = 0; i < NPTR; i++) if (q[i]) q[i] = ((proxy *)q[i])->real;
    record_free(1); gpu_set(&gs_now); record_free(0); d3log("state: %lu objects made anew, %lu kept", made, nl - made); return 1;
}

/* ---- method tables ---- */
#define FWD(n) __attribute__((naked)) static void fwd_##n(void) { __asm__("movl 4(%esp),%eax\n\t movl 12(%eax),%eax\n\t movl %eax,4(%esp)\n\t movl (%eax),%ecx\n\t jmp *4*" #n "(%ecx)"); }
#define EACH(X) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31) X(32) X(33) X(34) X(35) X(36) X(37) X(38) X(39) X(41) X(42) X(43) X(44) X(45) X(83) X(90) X(93) X(95) X(96) X(110) X(111) X(112) X(113) X(114) X(58)
EACH(FWD)
/* not used by the game as far as known; the log tells if that is wrong */
__attribute__((used)) static void WINAPI odd(int kind, int slot) { static BYTE seen[K_COUNT][128]; if (!seen[kind][slot]) { seen[kind][slot] = 1; d3log("state: method %d of object kind %d is not covered", slot, kind); } }
#define ODD(k, n) __attribute__((naked)) static void odd_##k##_##n(void) { __asm__("pushl $" #n "\n\t pushl %0\n\t call _odd@8\n\t jmp _fwd_" #n : : "i"(k)); }
ODD(1, 14) ODD(1, 19) ODD(1, 27) ODD(1, 28) ODD(2, 58) ODD(2, 90) ODD(2, 93) ODD(2, 114) ODD(3, 7) ODD(3, 13)
void wrap_init(void)
{
    int k; void **v; LARGE_INTEGER t; QueryPerformanceCounter(&t); session = (t.LowPart * 2654435761u) ^ GetCurrentProcessId() ^ (GetTickCount() << 12) ^ (DWORD)t.HighPart; if (!session) session = 1;
    InitializeCriticalSection(&wl); map = VirtualAlloc(NULL, MAPN * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); freelist = VirtualAlloc(NULL, MAXPROXY * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    for (k = 1; k < K_COUNT; k++) {
        v = VTAB(k); v[0] = w_QI; v[1] = w_AddRef; v[2] = w_Release;
#define PUT(n) v[n] = fwd_##n;
        EACH(PUT)
        if (k >= K_BACK && k != K_SBUF) v[3] = c_device;
        if (k >= K_SRV && k <= K_DSV) v[7] = c_resource;
    }
    v = VTAB(K_DEVICE);
#define D(n) v[n] = d##n;
    D(3) D(4) D(5) D(6) D(7) D(8) D(9) D(10) D(11) D(12) D(13) D(15) D(16) D(17) D(18) D(20) D(21) D(22) D(23) D(24) D(25) D(26) D(40) v[14] = odd_1_14; v[19] = odd_1_19; v[27] = odd_1_27; v[28] = odd_1_28;
    v = VTAB(K_CONTEXT); v[3] = c_device;
#define X(n) v[n] = x##n;
    X(7) X(8) X(9) X(10) X(11) X(14) X(15) X(16) X(17) X(18) X(19) X(22) X(23) X(25) X(26) X(27) X(28) X(29) X(30) X(31) X(32) X(33) X(34) X(35) X(36) X(37) X(39) X(40) X(42) X(43) X(46) X(47) X(48) X(49) X(50) X(51) X(52) X(53) X(54) X(55) X(56) X(57)
    X(59) X(60) X(61) X(62) X(63) X(64) X(65) X(66) X(67) X(68) X(69) X(70) X(71) X(72) X(73) X(74) X(75) X(76) X(77) X(78) X(79) X(80) X(81) X(82) X(84) X(85) X(86) X(87) X(88) X(89) X(91) X(92) X(94) X(97) X(98) X(99) X(100) X(101) X(102) X(103) X(104) X(105) X(106) X(107) X(108) X(109)
    v[58] = odd_2_58; v[90] = odd_2_90; v[93] = odd_2_93; v[114] = odd_2_114;
    v = VTAB(K_SWAP); v[7] = odd_3_7; v[8] = present_stub; v[9] = s_buffer; v[13] = odd_3_13;
    v = VTAB(K_DSOUND); v[3] = a3; v[5] = a5; v = VTAB(K_SBUF); v[6] = s6; v[15] = s15;
}

