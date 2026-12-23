/* Pause menu with save states. The game stands still inside its own Present call while the menu is open (state.c holds
 * its threads, clock and sound). The menu is painted by the CPU into one texture, only when something changes, and laid
 * over the last picture. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <math.h>
#include <stdlib.h>
#include "loader.h"

enum { N_UP = 1, N_DOWN = 2, N_LEFT = 4, N_RIGHT = 8, N_OK = 16, N_BACK = 32, N_START = 256, N_MENU = 512 };
#define BG 0x0b0d12
#define WHITE 0xf3f5f9
#define DIM 0x8b94a7
#define HOT 0xff3b2f
#define GOLD 0xffc21a
#define TW 384
#define TH 216
static DWORD *thumb[STATES], now_thumb[TW * TH]; static SYSTEMTIME saved_at[STATES];

/* ---- painting: premultiplied pixels, red in the lowest byte ---- */
static DWORD *px; static int pw, ph; static float u, ox, oy;      /* u: size of one unit; the layout is 1920 x 1080 units */
static inline void blend(DWORD *p, DWORD rgb, int a)      /* a: 0 to 256 */
{
    DWORD d = *p, k = 256 - a, r = ((rgb >> 16 & 255) * a + (d & 255) * k + 128) >> 8, g = ((rgb >> 8 & 255) * a + (d >> 8 & 255) * k + 128) >> 8, b = ((rgb & 255) * a + (d >> 16 & 255) * k + 128) >> 8, o = (255 * a + (d >> 24) * k + 128) >> 8;
    *p = r | g << 8 | b << 16 | o << 24;
}
static inline void over(int x, int y, DWORD rgb, float a) { if (x >= 0 && y >= 0 && x < pw && y < ph && a > 0) blend(&px[y * pw + x], rgb, a >= 1 ? 256 : (int)(a * 256 + .5f)); }
static float edge(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
/* box in layout units; slant moves the upper edge to the right */
static void box(float x, float y, float w, float h, float slant, DWORD rgb, float a)
{
    int i, j; float X = ox + x * u, Y = oy + y * u, W = w * u, H = h * u, S = slant * u;
    for (j = (int)Y; j < Y + H; j++) { float s = S * (1 - (j + .5f - Y) / H), l = X + s, r = X + W + s, v = a * edge(j + 1 - Y) * edge(Y + H - j); int in = (int)l + 1, end = (int)r, c = v >= 1 ? 256 : (int)(v * 256 + .5f);
        if (j < 0 || j >= ph) continue;
        for (i = (int)l; i < r; i++) if (i < in || i >= end) over(i, j, rgb, v * edge(i + 1 - l) * edge(r - i));
        for (i = in < 0 ? 0 : in; i < end && i < pw; i++) blend(&px[j * pw + i], rgb, c);
    }
}
static void frame_(float x, float y, float w, float h, float t, DWORD rgb, float a) { box(x - t, y - t, w + 2 * t, t, 0, rgb, a); box(x - t, y + h, w + 2 * t, t, 0, rgb, a); box(x - t, y, t, h, 0, rgb, a); box(x + w, y, t, h, 0, rgb, a); }

static HDC dc; static HBITMAP bmp; static DWORD *ink; static int iw, ih;
/* face: 0 semi bold, 1 extra bold italic; align: 0 left, 1 centre, 2 right. Returns the width in units. */
static float text(float x, float y, float size, int face, int align, DWORD rgb, float a, const char *s)
{
    static HFONT font[2][12]; static int made[2][12]; int i, j, hp = (int)(size * u + .5f), n = lstrlenA(s); SIZE e; HFONT f = NULL; float X;
    for (i = 0; i < 12 && !f; i++) if (made[face][i] == hp) f = font[face][i]; else if (!made[face][i]) {
        made[face][i] = hp; f = font[face][i] = CreateFontA(-hp, 0, 0, 0, face ? 800 : 600, face, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face ? "Barlow Condensed ExtraBold" : "Barlow Condensed SemiBold"); }
    if (!f || !dc) return 0;
    SelectObject(dc, f); GetTextExtentPoint32A(dc, s, n, &e); e.cx += (int)(size * u * .3f); if (e.cx > iw) e.cx = iw;
    if (e.cy > ih) e.cy = ih;
    for (j = 0; j < e.cy; j++) memset(ink + j * iw, 0, e.cx * 4);
    TextOutA(dc, 0, 0, s, n); GdiFlush();
    X = ox + x * u - (align == 1 ? e.cx / 2.f - size * u * .15f : align == 2 ? e.cx - size * u * .3f : 0);
    for (j = 0; j < e.cy; j++) for (i = 0; i < e.cx; i++) { int v = ink[j * iw + i] >> 8 & 255; if (v) over((int)X + i, (int)(oy + y * u) + j, rgb, a * v / 255); }
    return e.cx / u - size * .3f;
}
/* preview of a slot; scaled once, copied afterwards */
static DWORD *scaled[STATES];
static void picture(int n, float x, float y, float w, float h)
{
    const DWORD *t = thumb[n]; DWORD *o = scaled[n]; int i, j, X = ox + x * u, Y = oy + y * u, W = w * u, H = h * u;
    if (!o) {
        if (!(o = scaled[n] = malloc(W * H * 4))) return;
        for (j = 0; j < H; j++) for (i = 0; i < W; i++) {          /* bilinear */
            int sx = (int)((i + .5f) * TW * 256 / W) - 128, sy = (int)((j + .5f) * TH * 256 / H) - 128, fx, fy, x0, y0, k; const DWORD *q; DWORD c = 0xff000000u;
            if (sx < 0) sx = 0;
            if (sy < 0) sy = 0;
            if (sx > (TW - 1) * 256 - 1) sx = (TW - 1) * 256 - 1;
            if (sy > (TH - 1) * 256 - 1) sy = (TH - 1) * 256 - 1;
            x0 = sx >> 8; y0 = sy >> 8; fx = sx & 255; fy = sy & 255; q = t + y0 * TW + x0;
            for (k = 0; k < 24; k += 8) c |= (((q[0] >> k & 255) * (256 - fx) + (q[1] >> k & 255) * fx) * (256 - fy) + ((q[TW] >> k & 255) * (256 - fx) + (q[TW + 1] >> k & 255) * fx) * fy + 32768) >> 16 << k;
            o[j * W + i] = c;
        }
    }
    if (X >= 0 && Y >= 0 && X + W <= pw && Y + H <= ph) for (j = 0; j < H; j++) memcpy(px + (Y + j) * pw + X, o + j * W, W * 4);
}
static int canvas(int w, int h)
{
    BITMAPINFO b; if (px && pw == w && ph == h) return 1;
    free(px); px = malloc(w * h * 4); pw = w; ph = h; if (!px) return 0;
    if (w * 9 > h * 16) { u = h / 1080.f; } else u = w / 1920.f;
    ox = (w - 1920 * u) / 2; oy = (h - 1080 * u) / 2;
    AddFontResourceExA("d3menu1.ttf", FR_PRIVATE, NULL); AddFontResourceExA("d3menu2.ttf", FR_PRIVATE, NULL);
    iw = w; ih = (int)(200 * u) + 8; memset(&b, 0, sizeof(b)); b.bmiHeader.biSize = sizeof(b.bmiHeader); b.bmiHeader.biWidth = iw; b.bmiHeader.biHeight = -ih; b.bmiHeader.biPlanes = 1; b.bmiHeader.biBitCount = 32;
    dc = CreateCompatibleDC(NULL); bmp = CreateDIBSection(dc, &b, DIB_RGB_COLORS, (void **)&ink, NULL, 0); if (!bmp) { DeleteDC(dc); dc = NULL; return 1; }
    SelectObject(dc, bmp); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, 0xffffff); return 1;
}

/* ---- Direct3D ---- */
static ID3D11Device *dev; static ID3D11DeviceContext *ctx; static ID3D11Texture2D *shot, *layer; static ID3D11ShaderResourceView *layer_v; static ID3D11VertexShader *vs; static ID3D11PixelShader *ps; static ID3D11BlendState *bs; static ID3D11RasterizerState *rs;
static DXGI_FORMAT fmt;
static const char shader[] = "Texture2D t : register(t0); float4 V(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); } float4 P(float4 p : SV_Position) : SV_Target { return t.Load(int3(p.xy, 0)); }";
typedef HRESULT(WINAPI *compile_fn)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, ID3D10Blob **, ID3D10Blob **);
static int prepare(IDXGISwapChain *sc)      /* all objects are our own, not part of a state; their descriptions differ from the game's so they are never shared */
{
    ID3D11Texture2D *b; D3D11_TEXTURE2D_DESC d; D3D11_BLEND_DESC bd; D3D11_RASTERIZER_DESC rd; ID3D10Blob *c = NULL; compile_fn comp; int ok = 0;
    if (rs) return 1;
    if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&b))) return 0;
    ID3D11Texture2D_GetDesc(b, &d); ID3D11Texture2D_GetDevice(b, &dev); ID3D11Device_GetImmediateContext(dev, &ctx); ID3D11Texture2D_Release(b); fmt = d.Format;
    if (!canvas(d.Width, d.Height)) return 0;
    state_own(1); d.Usage = D3D11_USAGE_DEFAULT; d.CPUAccessFlags = 0; d.MiscFlags = 0; d.MipLevels = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.SampleDesc.Count = 1; d.SampleDesc.Quality = 0;
    comp = (compile_fn)(void *)GetProcAddress(LoadLibraryA("d3dcompiler_46.dll"), "D3DCompile"); if (!comp || FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &shot))) goto end;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &layer)) || FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)layer, NULL, &layer_v))) goto end;
    if (FAILED(comp(shader, sizeof(shader) - 1, NULL, NULL, NULL, "V", "vs_4_0", 0, 0, &c, NULL)) || FAILED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &vs))) goto end;
    ID3D10Blob_Release(c); if (FAILED(comp(shader, sizeof(shader) - 1, NULL, NULL, NULL, "P", "ps_4_0", 0, 0, &c, NULL)) || FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &ps))) goto end;
    ID3D10Blob_Release(c); memset(&bd, 0, sizeof(bd)); bd.RenderTarget[0].BlendEnable = TRUE; bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_MAX; bd.RenderTarget[0].RenderTargetWriteMask = 7;
    memset(&rd, 0, sizeof(rd)); rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthBias = 4711; rd.DepthClipEnable = TRUE;
    ok = SUCCEEDED(ID3D11Device_CreateBlendState(dev, &bd, &bs)) && SUCCEEDED(ID3D11Device_CreateRasterizerState(dev, &rd, &rs));
end:
    state_own(0); if (!ok) d3log("menu: no graphics"); return ok;
}
static ID3D11Texture2D *back(IDXGISwapChain *sc) { ID3D11Texture2D *b = NULL; IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&b); return b; }
static void copy_back(IDXGISwapChain *sc, int restore) { ID3D11Texture2D *b = back(sc); if (!b) return; ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)(restore ? b : shot), (ID3D11Resource *)(restore ? shot : b)); ID3D11Texture2D_Release(b); }
static void upload(void) { ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)layer, 0, NULL, px, pw * 4, 0); }
static void draw(IDXGISwapChain *sc)
{
    ID3D11Texture2D *b = back(sc); ID3D11RenderTargetView *v = NULL; D3D11_VIEWPORT p = { 0, 0, pw, ph, 0, 1 }; float f[4] = { 0 }; if (!b) return;
    state_own(1); ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)b, NULL, &v); state_own(0);
    if (v) {
        ID3D11DeviceContext_ClearState(ctx); ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &v, NULL); ID3D11DeviceContext_OMSetBlendState(ctx, bs, f, ~0u); ID3D11DeviceContext_RSSetState(ctx, rs); ID3D11DeviceContext_RSSetViewports(ctx, 1, &p);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0); ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0); ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &layer_v); ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_Draw(ctx, 3, 0); ID3D11DeviceContext_ClearState(ctx); ID3D11RenderTargetView_Release(v);
    }
    ID3D11Texture2D_Release(b);
}
static void take_thumb(void)      /* small copy of the held picture, 16:9 out of the middle */
{
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D *s = NULL; D3D11_MAPPED_SUBRESOURCE m; int i, j, x, y, w, h, x0, y0, bgr = fmt == DXGI_FORMAT_B8G8R8A8_UNORM || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    ID3D11Texture2D_GetDesc(shot, &d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; state_own(1); ID3D11Device_CreateTexture2D(dev, &d, NULL, &s); state_own(0); if (!s) return;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)s, (ID3D11Resource *)shot); w = d.Width; h = d.Height; if (w * 9 > h * 16) w = h * 16 / 9; else h = w * 9 / 16;
    x0 = (d.Width - w) / 2; y0 = (d.Height - h) / 2;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)s, 0, D3D11_MAP_READ, 0, &m))) {
        for (j = 0; j < TH; j++) for (i = 0; i < TW; i++) {
            int xa = x0 + i * w / TW, xb = x0 + (i + 1) * w / TW, ya = y0 + j * h / TH, yb = y0 + (j + 1) * h / TH; DWORD r = 0, g = 0, b = 0, n = 0;
            if (xb <= xa) xb = xa + 1;
            if (yb <= ya) yb = ya + 1;
            for (y = ya; y < yb; y++) for (x = xa; x < xb; x++) { DWORD c = ((DWORD *)((BYTE *)m.pData + y * m.RowPitch))[x]; r += c & 255; g += c >> 8 & 255; b += c >> 16 & 255; n++; }
            r /= n; g /= n; b /= n; now_thumb[j * TW + i] = bgr ? b | g << 8 | r << 16 : r | g << 8 | b << 16;
        }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)s, 0);
    }
    ID3D11Texture2D_Release(s);
}

/* ---- pages ---- */
enum { PG_MAIN, PG_SAVE, PG_LOAD, PG_QUIT };
static int page, cur, message; static const char *const main_items[] = { "Continue", "Save state", "Load state", "Quit game" };
static void slot_name(int i, char *o) { if (i) wsprintfA(o, "Slot %d", i); else lstrcpyA(o, "Quick slot"); }
static void paint(void)
{
    static const char *const titles[] = { "PAUSED", "SAVE STATE", "LOAD STATE", "QUIT GAME?" }; static const char *const yesno[] = { "No, go back", "Yes, quit" };
    const char *const *it = page == PG_QUIT ? yesno : main_items; int i, x, y, n = page == PG_QUIT ? 2 : 4; char s[64]; float g;
    for (x = 0; x < pw; x++) { float a = .60f + (page == PG_SAVE || page == PG_LOAD ? .22f : .32f * edge(1 - (x - ox) / (1000 * u))); px[x] = (DWORD)(a * 255) << 24 | (DWORD)(a * (BG & 255)) << 16 | (DWORD)(a * (BG >> 8 & 255)) << 8 | (DWORD)(a * (BG >> 16)); }
    for (y = 1; y < ph; y++) memcpy(px + y * pw, px, pw * 4);
    box(120, 118, 10, 150, 0, HOT, 1);
    text(158, 92, 34, 0, 0, GOLD, 1, "DAYTONA CHAMPIONSHIP USA"); text(154, 124, 132, 1, 0, WHITE, 1, titles[page]);
    if (page == PG_MAIN || page == PG_QUIT) {
        for (i = 0; i < n; i++) { g = 360 + i * 92; if (i == cur) box(120, g, 560, 76, 20, HOT, 1); else box(120, g, 560, 76, 20, 0x151922, .75f); text(172, g + 9, 50, 0, 0, i == cur ? 0xffffff : WHITE, i == cur ? 1 : .8f, it[i]); }
        if (page == PG_QUIT) text(124, 580, 34, 0, 0, DIM, 1, "Save states are lost when the game ends.");
    } else for (i = 0; i < STATES; i++) {
        float X = 120 + (i % 3) * 580, Y = 330 + (i / 3) * 330; int have = state_valid(i) && thumb[i];
        box(X, Y, 520, 292, 0, 0x151922, .95f); if (i == cur) frame_(X, Y, 520, 292, 6, HOT, 1);
        if (have) picture(i, X, Y, 520, 292); else text(X + 260, Y + 116, 40, 0, 1, DIM, .8f, "Empty");
        box(X, Y + 236, 520, 56, 0, BG, .82f); slot_name(i, s); text(X + 18, Y + 242, 34, 0, 0, WHITE, 1, s);
        if (have) { wsprintfA(s, "%02d:%02d", saved_at[i].wHour, saved_at[i].wMinute); text(X + 502, Y + 242, 34, 0, 2, GOLD, 1, s); }
    }
    if (message) text(1800, 200, 40, 0, 2, GOLD, 1, message == 1 ? "This is not possible right now, try again" : "This slot is empty");
    box(120, 1006, 1680, 2, 0, 0x252b38, 1);
    text(120, 1016, 30, 0, 0, DIM, 1, "A / Cross / Enter:  Select        B / Circle / Esc:  Back");
}

/* ---- input ---- */
static DWORD nav(void)
{
    static const BYTE vk[][2] = { { VK_UP, 0 }, { VK_DOWN, 1 }, { VK_LEFT, 2 }, { VK_RIGHT, 3 }, { VK_RETURN, 4 }, { VK_BACK, 5 } }; DWORD r = shm->nav; int i;
    for (i = 0; i < 6; i++) if (shm->focus && shm->keys[vk[i][0] >> 5] >> (vk[i][0] & 31) & 1) r |= 1u << vk[i][1];
    if (shm->buttons >> B_MENU & 1) r |= N_MENU;
    return r;
}
static DWORD held, repeat_t;
static DWORD pressed(void)
{
    DWORD b = nav(), e = b & ~held, t = GetTickCount(), m = b & 15; if (e) repeat_t = t + 420; else if (m && (LONG)(t - repeat_t) >= 0) { e = m; repeat_t = t + 130; }
    held = b; return e;
}

/* ---- running ---- */
static char toast[64]; static DWORD toast_end; static int toast_new;
static void say(const char *s) { lstrcpynA(toast, s, 64); toast_end = GetTickCount() + 2200; toast_new = 1; }
int menu_toast(IDXGISwapChain *sc)      /* a short message over the running game */
{
    if (!toast[0]) return 0;
    if ((LONG)(GetTickCount() - toast_end) > 0 || !prepare(sc)) { toast[0] = 0; return 0; }
    if (toast_new) { float w; toast_new = 0; memset(px, 0, pw * ph * 4); w = text(-4000, 0, 38, 0, 0, 0, 0, toast); box(960 - w / 2 - 40, 930, w + 80, 64, 0, BG, .88f); box(960 - w / 2 - 40, 930, 8, 64, 0, HOT, 1); text(960, 937, 38, 0, 1, WHITE, 1, toast); upload(); }
    state_graphics(0); draw(sc); state_graphics(1); return 1;
}
/* result of state_save: 0 failed, 1 saved, 2 a state was loaded and the game goes on from here */
static int save_to(int n)
{
    int r = state_save(n);
    if (r == 1) { if (!thumb[n]) thumb[n] = malloc(sizeof(now_thumb)); if (thumb[n]) memcpy(thumb[n], now_thumb, sizeof(now_thumb)); free(scaled[n]); scaled[n] = NULL; GetLocalTime(&saved_at[n]); }
    if (r == 2) { state_pause(0); interp_reset(); held = ~0u; say("State loaded"); }
    return r;
}
/* the key that closes the menu must not reach the game, where it would start or select something */
static void released(IDXGISwapChain *sc)
{
    DWORD t = GetTickCount();
    while (nav() & (N_OK | N_START | N_BACK) && GetTickCount() - t < 1500) { MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); } copy_back(sc, 1); draw(sc); menu_present(sc); Sleep(4); }
}
/* called before a picture is shown. 0: nothing happened, 1: the game stood still, 2: a state was loaded, there is no picture to show */
int menu_step(IDXGISwapChain *sc)
{
    static DWORD last; static int broken; DWORD b = shm->buttons, e = b & ~last, k; int dirty = 1, r, i; char s[64]; last = b;
    if (!(e & (1u << B_MENU | 1u << B_SAVE | 1u << B_LOAD)) || broken || !state_ready()) return 0;
    if (!prepare(sc)) { broken = 1; return 0; }
    if (!(e >> B_MENU & 1)) {
        if (e >> B_LOAD & 1) { if (state_valid(0)) state_load(0); say(state_valid(0) ? "Loading is not possible right now" : "The quick slot is empty"); return 1; }
        copy_back(sc, 0); take_thumb(); r = save_to(0); if (r == 2) return 2;
        say(r ? "State saved" : "Saving is not possible right now"); return 1;
    }
    state_pause(1); shm->motor = 0; copy_back(sc, 0); take_thumb(); state_graphics(0); page = PG_MAIN; cur = 0; message = 0; held = ~0u;
    for (;;) {
        MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
        k = pressed(); if (k) { dirty = 1; message = 0; }
        if (k & N_MENU) { if (page == PG_MAIN) break; k = N_BACK; }
        if (k & N_BACK) { if (page == PG_MAIN) break; cur = page == PG_SAVE ? 1 : page == PG_LOAD ? 2 : 3; page = PG_MAIN; k = 0; }
        if (page == PG_MAIN || page == PG_QUIT) { i = page == PG_QUIT ? 2 : 4; if (k & (N_UP | N_LEFT)) cur = (cur + i - 1) % i; if (k & (N_DOWN | N_RIGHT)) cur = (cur + 1) % i; }      /* left and right as well: wheels have nothing else */
        else { if (k & N_LEFT) cur = (cur + STATES - 1) % STATES; if (k & N_RIGHT) cur = (cur + 1) % STATES; if (k & (N_UP | N_DOWN)) cur = (cur + 3) % STATES; }
        if (k & (N_OK | N_START)) {
            if (page == PG_MAIN) { if (cur == 0) break; page = cur; cur = page == PG_SAVE ? 1 : 0; if (page == PG_LOAD) for (i = STATES - 1; i >= 0; i--) if (state_valid(i)) cur = i; }
            else if (page == PG_QUIT) { if (cur) { d3log("quit from the menu"); shm->quit = 1; ExitProcess(0); } page = PG_MAIN; cur = 3; }
            else if (page == PG_SAVE) {
                released(sc); state_graphics(1); i = cur; r = save_to(i); if (r == 2) return 2;
                if (r) { slot_name(i, s); lstrcatA(s, " saved"); say(s); state_graphics(0); break; }
                state_graphics(0); message = 1;
            } else if (!state_valid(cur)) message = 2;
            else { released(sc); state_graphics(1); state_load(cur); state_graphics(0); message = 1; }      /* comes back only if it failed */
        }
        if (dirty) { paint(); upload(); dirty = 0; }
        copy_back(sc, 1); draw(sc); menu_present(sc); Sleep(4);
    }
    released(sc); copy_back(sc, 1); state_graphics(1); last = shm->buttons; state_pause(0); return 1;
}
