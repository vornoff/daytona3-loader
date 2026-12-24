/* Records the Direct3D 11 commands of one picture and plays them again.
 *
 * The game empties its draw lists while drawing, so a second picture of the same logic step cannot be drawn by calling
 * the game again. Instead every state, draw, copy and clear call on the immediate context is stored (pointer arguments
 * with their data) and repeated, with the moving matrices replaced by interp.c. Contents of dynamic buffers are stored
 * when a buffer is written with DISCARD; NO_OVERWRITE parts and textures keep their contents, so they need no repeat.
 * Queries are not repeated. All 32 bit arguments are plain stack words (stdcall), which keeps the hooks generic. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdlib.h>
#include "loader.h"

typedef DWORD W;
int recording;                               /* 1 while the commands of a picture are stored */
static DWORD *cmd; static DWORD len, cap;    /* command: slot | nargs << 8, args..., appended data; first word = total length */
static void **vt; static void *real[128]; static ID3D11DeviceContext *ctx;

static DWORD *room(DWORD n) { if (len + n > cap) { DWORD c = (len + n) * 2 + 65536; DWORD *p = realloc(cmd, c * 4); if (!p) { recording = 0; len = 0; return NULL; } cmd = p; cap = c; } return cmd + len; }
enum { OP_BUFFER = 200, OP_TRACK = 201 };

/* number of 32 bit words behind argument i of the method, 0 = plain value */
static DWORD behind(int slot, int i, const W *a)
{
    switch (slot) {
    case 7: case 8: case 10: case 16: case 22: case 25: case 26: case 31: case 32: case 59: case 61: case 62: case 63: case 65: case 66: case 67: case 70: case 71:
        return i == 2 ? a[1] : 0;                                   /* (first, count, objects) */
    case 9: case 11: case 23: case 60: case 64: case 69: return i == 1 ? a[2] : 0;
    case 18: return i >= 2 ? a[1] : 0;
    case 33: return i == 1 ? a[0] : 0;
    case 34: return i == 1 ? (a[0] > 8 ? 0 : a[0]) : i >= 5 ? (a[4] > 64 ? 0 : a[4]) : 0;
    case 35: return i == 1 ? 4 : 0;
    case 37: return i >= 1 ? a[0] : 0;
    case 44: return i == 1 ? a[0] * 6 : 0;
    case 45: return i == 1 ? a[0] * 4 : 0;
    case 46: return i == 7 ? 6 : 0;
    case 50: case 51: case 52: return i == 1 ? 4 : 0;
    case 68: return i >= 2 ? a[1] : 0;
    }
    return 0;
}
static void store(int slot, int n, const W *a)
{
    DWORD need = 2 + n, *p, o; int i; for (i = 0; i < n; i++) need += behind(slot, i, a);
    if (!(p = room(need))) return;
    p[0] = need; p[1] = slot | n << 8; o = 2 + n;
    for (i = 0; i < n; i++) {
        DWORD w = a[i] ? behind(slot, i, a) : 0; p[2 + i] = a[i];
        if (w) { memcpy(p + o, (void *)a[i], w * 4); p[2 + i] = o; o += w; }      /* offset inside the command */
    }
    p[0] = o; len += o;
}

#define P0
#define P1 W a0
#define P2 P1, W a1
#define P3 P2, W a2
#define P4 P3, W a3
#define P5 P4, W a4
#define P6 P5, W a5
#define P7 P6, W a6
#define P8 P7, W a7
#define A1 a0
#define A2 A1, a1
#define A3 A2, a2
#define A4 A3, a3
#define A5 A4, a4
#define A6 A5, a5
#define A7 A6, a6
#define A8 A7, a7
#define HOOK(slot, n) static void WINAPI h##slot(void *c, P##n) { if (recording && c == (void *)ctx) { W a[] = { A##n }; store(slot, n, a); } ((void(WINAPI *)(void *, P##n))real[slot])(c, A##n); }
#define LIST(X) X(7,3) X(8,3) X(9,3) X(10,3) X(11,3) X(12,3) X(13,2) X(16,3) X(17,1) X(18,5) X(19,3) X(20,5) X(21,4) X(22,3) X(23,3) X(24,1) X(25,3) X(26,3) \
    X(31,3) X(32,3) X(33,3) X(34,7) X(35,3) X(36,2) X(37,3) X(39,2) X(40,2) X(41,3) X(42,2) X(43,1) X(46,8) X(47,2) X(49,3) X(50,2) X(51,2) X(52,2) \
    X(53,4) X(54,1) X(55,2) X(57,5) X(59,3) X(60,3) X(61,3) X(62,3) X(63,3) X(64,3) X(65,3) X(66,3) X(67,3) X(68,4) X(69,3) X(70,3) X(71,3)
LIST(HOOK)
/* ---- picture shapes other than 16:9 ----
 * The 3D scene fills the screen (its camera gets the real aspect ratio), everything else (menus, HUD) keeps its shape in
 * a centred 16:9 area: viewports and scissor rectangles that refer to the whole screen are moved there. */
static int sw, sh, wide; static float bx, by, bw, bh; int scene_3d; static int full_vp;
void record_shape(int w, int h) { sw = w; sh = h; wide = w * 9 != h * 16; bw = (float)w; bh = (float)h; if (w * 9 > h * 16) bw = h * 16 / 9.f; else bh = w * 9 / 16.f; bw = (float)(int)bw; bh = (float)(int)bh; bx = (float)(int)((w - bw) / 2); by = (float)(int)((h - bh) / 2); }
static int whole(const D3D11_VIEWPORT *v) { return v->TopLeftX == 0 && v->TopLeftY == 0 && v->Width == sw && v->Height == sh; }
static void WINAPI h44(void *c, W n, W v)
{
    D3D11_VIEWPORT b; W a[2] = { n, v };
    if (wide && c == (void *)ctx && n && v) {
        full_vp = whole((D3D11_VIEWPORT *)v);
        if (full_vp && !scene_3d) { b = *(D3D11_VIEWPORT *)v; b.TopLeftX = bx; b.TopLeftY = by; b.Width = bw; b.Height = bh; a[0] = 1; a[1] = (W)&b; }
    }
    if (recording && c == (void *)ctx) store(44, 2, a);
    ((void(WINAPI *)(void *, W, W))real[44])(c, a[0], a[1]);
}
static void WINAPI h45(void *c, W n, W r)
{
    D3D11_RECT b; W a[2] = { n, r };
    if (wide && !scene_3d && full_vp && c == (void *)ctx && n && r) {
        b = *(D3D11_RECT *)r; if (b.right <= sw && b.bottom <= sh) { b.left = bx + b.left * bw / sw; b.right = bx + b.right * bw / sw; b.top = by + b.top * bh / sh; b.bottom = by + b.bottom * bh / sh; a[0] = 1; a[1] = (W)&b; } }
    if (recording && c == (void *)ctx) store(45, 2, a);
    ((void(WINAPI *)(void *, W, W))real[45])(c, a[0], a[1]);
}
/* the engine skips setting a viewport that did not change, so the change between 3D and 2D is made here */
void record_scene(int on)
{
    D3D11_VIEWPORT v = { 0, 0, 0, 0, 0, 1 }; scene_3d = on; if (!wide || !ctx || !full_vp) return;
    v.Width = (float)sw; v.Height = (float)sh; ID3D11DeviceContext_RSSetViewports(ctx, 1, &v);
}

/* while the menu draws, and while the pipeline of the game is put back, viewports are taken as they are */
void record_free(int on) { static int old[2], depth; if (on ? depth++ : --depth) return; if (on) { old[0] = scene_3d; old[1] = full_vp; scene_3d = 1; } else { scene_3d = old[0]; full_vp = old[1]; } }

static void WINAPI h38(void *c) { if (recording) store(38, 0, NULL); ((void(WINAPI *)(void *))real[38])(c); }
static void WINAPI h110(void *c) { if (recording) store(110, 0, NULL); ((void(WINAPI *)(void *))real[110])(c); }

static void put_buffer(void *b, const void *data, DWORD size)
{
    DWORD w = (size + 3) / 4, *p = room(w + 4); if (!p) return;
    p[0] = w + 4; p[1] = OP_BUFFER; p[2] = (DWORD)b; p[3] = size; memcpy(p + 4, data, size); len += w + 4;
}
void record_tracked(void *entry) { DWORD *p; if (recording && (p = room(3))) { p[0] = 3; p[1] = OP_TRACK; p[2] = (DWORD)entry; len += 3; } }

/* Map with DISCARD hands out ordinary memory; Unmap copies it into the buffer and into the record. */
typedef HRESULT(WINAPI *map_fn)(void *, void *, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE *); typedef void(WINAPI *unmap_fn)(void *, void *, UINT);
static struct { void *res; BYTE *mem; DWORD size, cap; void *track; int used; } shadow[16];
int record_bypass;                           /* uploads made by interp.c itself */
static HRESULT WINAPI h14(void *c, void *res, UINT sub, D3D11_MAP type, UINT fl, D3D11_MAPPED_SUBRESOURCE *m)
{
    D3D11_RESOURCE_DIMENSION dim; D3D11_BUFFER_DESC d; int i;
    if (recording && !record_bypass && c == (void *)ctx && type == D3D11_MAP_WRITE_DISCARD && m) {
        ID3D11Resource_GetType((ID3D11Resource *)res, &dim);
        if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) for (i = 0; i < 16; i++) if (!shadow[i].used) {
            ID3D11Buffer_GetDesc((ID3D11Buffer *)res, &d);
            if (shadow[i].cap < d.ByteWidth) { free(shadow[i].mem); shadow[i].mem = calloc(1, d.ByteWidth); shadow[i].cap = shadow[i].mem ? d.ByteWidth : 0; }
            if (!shadow[i].mem) break;
            shadow[i].used = 1; shadow[i].res = res; shadow[i].size = d.ByteWidth; shadow[i].track = NULL;
            m->pData = shadow[i].mem; m->RowPitch = m->DepthPitch = d.ByteWidth; return S_OK;
        }
    }
    return ((map_fn)real[14])(c, res, sub, type, fl, m);
}
void record_mark(void *mem, void *entry) { int i; for (i = 0; i < 16; i++) if (shadow[i].used && shadow[i].mem == mem) shadow[i].track = entry; }
static void write_now(void *res, const void *data, DWORD size)
{
    D3D11_MAPPED_SUBRESOURCE m; if (SUCCEEDED(((map_fn)real[14])(ctx, res, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, data, size); ((unmap_fn)real[15])(ctx, res, 0); }
}
static void WINAPI h15(void *c, void *res, UINT sub)
{
    int i; for (i = 0; i < 16; i++) if (shadow[i].used && shadow[i].res == res && c == (void *)ctx) {
        shadow[i].used = 0; write_now(res, shadow[i].mem, shadow[i].size);
        if (shadow[i].track) record_tracked(shadow[i].track); else if (recording) put_buffer(res, shadow[i].mem, shadow[i].size);
        return;
    }
    ((unmap_fn)real[15])(c, res, sub);
}
typedef void(WINAPI *update_fn)(void *, void *, UINT, const D3D11_BOX *, const void *, UINT, UINT);
static void WINAPI h48(void *c, void *res, UINT sub, const D3D11_BOX *box, const void *data, UINT rp, UINT dp)
{
    D3D11_RESOURCE_DIMENSION dim; D3D11_BUFFER_DESC d; DWORD *p, n, w;
    if (recording && !record_bypass && c == (void *)ctx && data) {
        ID3D11Resource_GetType((ID3D11Resource *)res, &dim);
        if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
            ID3D11Buffer_GetDesc((ID3D11Buffer *)res, &d); n = box ? box->right - box->left : d.ByteWidth; w = (n + 3) / 4;
            if ((p = room(w + 6))) { p[0] = w + 6; p[1] = 48; p[2] = (DWORD)res; p[3] = box != NULL; p[4] = box ? box->left : 0; p[5] = n; memcpy(p + 6, data, n); len += w + 6; }
        }
    }
    ((update_fn)real[48])(c, res, sub, box, data, rp, dp);
}

#define REPLAY(slot, n) case slot: ((void(WINAPI *)(void *, P##n))real[slot])(ctx, R##n); break;
#define R1 a[0]
#define R2 R1, a[1]
#define R3 R2, a[2]
#define R4 R3, a[3]
#define R5 R4, a[4]
#define R7 R5, a[5], a[6]
#define R8 R7, a[7]
static void run(int slot, const W *a)
{
    switch (slot) { LIST(REPLAY) REPLAY(44, 2) REPLAY(45, 2)
    case 38: case 110: ((void(WINAPI *)(void *))real[slot])(ctx); }
}
/* repeats the stored picture; tracked matrices come from interp.c */
void record_play(void)
{
    DWORD i, *p; W a[8]; int k, n, slot;
    for (i = 0; i < len; i += p[0]) {
        p = cmd + i;
        if (p[1] == OP_BUFFER) { write_now((void *)p[2], p + 4, p[3]); continue; }
        if (p[1] == OP_TRACK) { interp_write((void *)p[2]); continue; }
        slot = p[1] & 255; n = p[1] >> 8;
        if (slot == 48) { D3D11_BOX b = { p[4], 0, 0, p[4] + p[5], 1, 1 }; ((update_fn)real[48])(ctx, (void *)p[2], 0, p[3] ? &b : NULL, p + 6, 0, 0); continue; }
        for (k = 0; k < n; k++) { DWORD v = p[2 + k]; a[k] = v; }
        for (k = 0; k < n; k++) { W o[8]; memcpy(o, p + 2, sizeof(W) * n); if (p[2 + k] && behind(slot, k, o)) a[k] = (W)(p + p[2 + k]); }
        run(slot, a);
    }
}
void record_write(void *res, const void *data, DWORD size) { write_now(res, data, size); }
void record_begin(void) { len = 0; recording = ctx != NULL; }
void record_end(void) { recording = 0; }
int record_on(void) { return ctx != NULL; }
DWORD record_size(void) { return len * 4; }

void record_init(ID3D11DeviceContext *c)
{
    DWORD old; if (ctx) return;
    vt = *(void ***)c; VirtualProtect(vt, 128 * 4, PAGE_READWRITE, &old); memcpy(real, vt, 111 * 4);
#define SET(slot, n) vt[slot] = h##slot;
    LIST(SET) SET(44, 2) SET(45, 2) vt[14] = h14; vt[15] = h15; vt[38] = h38; vt[48] = h48; vt[110] = h110;
    VirtualProtect(vt, 128 * 4, old, &old); ctx = c;
}
