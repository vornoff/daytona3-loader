/* Pause menu. The game stands still inside its own Present call while the menu is open (pause.c holds its threads, clock
 * and sound). The menu is painted by the CPU into one texture, only when something changes, and laid
 * over the last picture. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"

enum { N_UP = 1, N_DOWN = 2, N_LEFT = 4, N_RIGHT = 8, N_OK = 16, N_BACK = 32, N_PREV = 64, N_NEXT = 128, N_START = 256, N_MENU = 512 };
#define BG 0x0b0d12
#define WHITE 0xf3f5f9
#define DIM 0x8b94a7
#define HOT 0xff3b2f
#define GOLD 0xffc21a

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

static HDC dc; static HBITMAP bmp; static DWORD *ink; static int iw, ih;
static HFONT font[2][12]; static int made[2][12];
/* face: 0 semi bold, 1 extra bold italic; align: 0 left, 1 centre, 2 right. Returns the width in units. */
static float text(float x, float y, float size, int face, int align, DWORD rgb, float a, const char *s)
{
    int i, j, hp = (int)(size * u + .5f), n = lstrlenA(s); SIZE e; HFONT f = NULL; float X;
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
static int prepare(IDXGISwapChain *sc)      /* all objects are our own; their descriptions differ from the game's so they are never shared */
{
    ID3D11Texture2D *b; D3D11_TEXTURE2D_DESC d; D3D11_BLEND_DESC bd; D3D11_RASTERIZER_DESC rd; ID3D10Blob *c = NULL; compile_fn comp; int ok = 0;
    if (rs) return 1;
    if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&b))) return 0;
    ID3D11Texture2D_GetDesc(b, &d); ID3D11Texture2D_GetDevice(b, &dev); ID3D11Device_GetImmediateContext(dev, &ctx); ID3D11Texture2D_Release(b); fmt = d.Format;
    if (!canvas(d.Width, d.Height)) return 0;
    d.Usage = D3D11_USAGE_DEFAULT; d.CPUAccessFlags = 0; d.MiscFlags = 0; d.MipLevels = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.SampleDesc.Count = 1; d.SampleDesc.Quality = 0;
    comp = (compile_fn)(void *)GetProcAddress(LoadLibraryA("d3dcompiler_46.dll"), "D3DCompile"); if (!comp || FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &shot))) goto end;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &layer)) || FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)layer, NULL, &layer_v))) goto end;
    if (FAILED(comp(shader, sizeof(shader) - 1, NULL, NULL, NULL, "V", "vs_4_0", 0, 0, &c, NULL)) || FAILED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &vs))) goto end;
    ID3D10Blob_Release(c); if (FAILED(comp(shader, sizeof(shader) - 1, NULL, NULL, NULL, "P", "ps_4_0", 0, 0, &c, NULL)) || FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &ps))) goto end;
    ID3D10Blob_Release(c); memset(&bd, 0, sizeof(bd)); bd.RenderTarget[0].BlendEnable = TRUE; bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_MAX; bd.RenderTarget[0].RenderTargetWriteMask = 7;
    memset(&rd, 0, sizeof(rd)); rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthBias = 4711; rd.DepthClipEnable = TRUE;
    ok = SUCCEEDED(ID3D11Device_CreateBlendState(dev, &bd, &bs)) && SUCCEEDED(ID3D11Device_CreateRasterizerState(dev, &rd, &rs));
end:
    if (!ok) d3log("menu: no graphics");
    return ok;
}
static ID3D11Texture2D *back(IDXGISwapChain *sc) { ID3D11Texture2D *b = NULL; IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&b); return b; }
static void copy_back(IDXGISwapChain *sc, int restore) { ID3D11Texture2D *b = back(sc); if (!b) return; ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)(restore ? b : shot), (ID3D11Resource *)(restore ? shot : b)); ID3D11Texture2D_Release(b); }
static void upload(void) { ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)layer, 0, NULL, px, pw * 4, 0); }
static void draw(IDXGISwapChain *sc)
{
    ID3D11Texture2D *b = back(sc); ID3D11RenderTargetView *v = NULL; D3D11_VIEWPORT p = { 0, 0, pw, ph, 0, 1 }; float f[4] = { 0 }; if (!b) return;
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)b, NULL, &v); 
    if (v) {
        ID3D11DeviceContext_ClearState(ctx); ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &v, NULL); ID3D11DeviceContext_OMSetBlendState(ctx, bs, f, ~0u); ID3D11DeviceContext_RSSetState(ctx, rs); ID3D11DeviceContext_RSSetViewports(ctx, 1, &p);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0); ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0); ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &layer_v); ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_Draw(ctx, 3, 0); ID3D11DeviceContext_ClearState(ctx); ID3D11RenderTargetView_Release(v);
    }
    ID3D11Texture2D_Release(b);
}
/* 0: keeps the pipeline of the game, 1: puts it back */
#define NSRV 32
typedef struct {      /* pointers first */
    void *il, *vb[16], *ib, *sh[6], *cb[6][14], *srv[6][NSRV], *smp[6][16], *rt[8], *ds, *bs, *dss, *rs;
    UINT vs[16], vo[16], ibo, mask, sref, nvp, nsc; DXGI_FORMAT ibf; D3D11_PRIMITIVE_TOPOLOGY top; float bf[4]; D3D11_VIEWPORT vp[16]; D3D11_RECT sc[16];
} pipeline;
static void game_graphics(int on)
{
    static pipeline g; void **p = (void **)&g;
#define STAGES(M) M(0, VS, ID3D11VertexShader) M(1, PS, ID3D11PixelShader) M(2, GS, ID3D11GeometryShader) M(3, HS, ID3D11HullShader) M(4, DS, ID3D11DomainShader) M(5, CS, ID3D11ComputeShader)
    if (!on) {
        memset(&g, 0, sizeof(g)); ID3D11DeviceContext_IAGetInputLayout(ctx, (void *)&g.il); ID3D11DeviceContext_IAGetVertexBuffers(ctx, 0, 16, (void *)g.vb, g.vs, g.vo); ID3D11DeviceContext_IAGetIndexBuffer(ctx, (void *)&g.ib, &g.ibf, &g.ibo); ID3D11DeviceContext_IAGetPrimitiveTopology(ctx, &g.top);
#define GET(i, X, T) ID3D11DeviceContext_##X##GetShader(ctx, (T **)&g.sh[i], NULL, NULL); ID3D11DeviceContext_##X##GetConstantBuffers(ctx, 0, 14, (void *)g.cb[i]); ID3D11DeviceContext_##X##GetShaderResources(ctx, 0, NSRV, (void *)g.srv[i]); ID3D11DeviceContext_##X##GetSamplers(ctx, 0, 16, (void *)g.smp[i]);
        STAGES(GET)
        ID3D11DeviceContext_OMGetRenderTargets(ctx, 8, (void *)g.rt, (void *)&g.ds); ID3D11DeviceContext_OMGetBlendState(ctx, (void *)&g.bs, g.bf, &g.mask); ID3D11DeviceContext_OMGetDepthStencilState(ctx, (void *)&g.dss, &g.sref); ID3D11DeviceContext_RSGetState(ctx, (void *)&g.rs);
        g.nvp = g.nsc = 16; ID3D11DeviceContext_RSGetViewports(ctx, &g.nvp, g.vp); ID3D11DeviceContext_RSGetScissorRects(ctx, &g.nsc, g.sc); record_free(1); return;
    }
    ID3D11DeviceContext_ClearState(ctx); ID3D11DeviceContext_IASetInputLayout(ctx, g.il); ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 16, (void *)g.vb, g.vs, g.vo); ID3D11DeviceContext_IASetIndexBuffer(ctx, g.ib, g.ibf, g.ibo); if (g.top) ID3D11DeviceContext_IASetPrimitiveTopology(ctx, g.top);
#define PUT(i, X, T) ID3D11DeviceContext_##X##SetShader(ctx, (T *)g.sh[i], NULL, 0); ID3D11DeviceContext_##X##SetConstantBuffers(ctx, 0, 14, (void *)g.cb[i]); ID3D11DeviceContext_##X##SetShaderResources(ctx, 0, NSRV, (void *)g.srv[i]); ID3D11DeviceContext_##X##SetSamplers(ctx, 0, 16, (void *)g.smp[i]);
    STAGES(PUT)
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 8, (void *)g.rt, g.ds); ID3D11DeviceContext_OMSetBlendState(ctx, g.bs, g.bf, g.mask); ID3D11DeviceContext_OMSetDepthStencilState(ctx, g.dss, g.sref); ID3D11DeviceContext_RSSetState(ctx, g.rs);
    if (g.nvp) ID3D11DeviceContext_RSSetViewports(ctx, g.nvp, g.vp);
    if (g.nsc) ID3D11DeviceContext_RSSetScissorRects(ctx, g.nsc, g.sc);
    for (; p < (void **)g.vs; p++) if (*p) IUnknown_Release((IUnknown *)*p);
    record_free(0);
}

/* ---- pages ---- */
enum { PG_MAIN, PG_OPTIONS, PG_QUIT, PG_CHAMP };
static int page, cur; static const char *const main_items[] = { "Continue", "Options", "Quit game" };      /* in the order of the pages */
#define MAIN_ITEMS 3
#define ROWS 9      /* visible rows of the options */
static int tab, top_row, learning;      /* options: cur = -1 is the row of tabs */
static void paint_options(void)
{
    int i, n; float x = 120, g, w; char s[200]; const opt_row *r;
    for (i = 0; i < OPT_PAGES; i++) {
        w = 52 + lstrlenA(opt_pages[i]) * 17.f; if (i == tab) box(x, 290, w, 58, 14, cur < 0 ? HOT : 0x39414f, 1); else box(x, 290, w, 58, 14, 0x151922, .75f);
        text(x + w / 2 + 6, 296, 36, 0, 1, i == tab ? 0xffffff : DIM, 1, opt_pages[i]); x += w + 14;
    }
    for (n = 0; opt_rows(tab, n); n++) {}
    if (cur < 0) top_row = 0; else if (cur < top_row) top_row = cur; else if (cur >= top_row + ROWS) top_row = cur - ROWS + 1;
    for (i = 0; i < ROWS && (r = opt_rows(tab, top_row + i)); i++) {
        int on = top_row + i == cur, v = opt_int(r->key); g = 370 + i * 62; box(120, g, 1640, 54, 0, on ? 0x2b3342 : 0x151922, on ? 1 : .8f); if (on) box(120, g, 8, 54, 0, HOT, 1);
        text(152, g + 3, 36, 0, 0, on ? 0xffffff : WHITE, on ? 1 : .85f, r->label); opt_text(r, s);
        if (r->kind == O_SLIDER) { w = (float)(v - r->lo) / (r->hi - r->lo); box(1180, g + 23, 400, 8, 0, 0x39414f, 1); box(1180, g + 23, 400 * w, 8, 0, HOT, 1); box(1180 + 400 * w - 8, g + 13, 16, 28, 0, 0xffffff, 1); text(1736, g + 3, 36, 0, 2, WHITE, 1, s); }
        else if (r->kind == O_ACTION) text(1736, g + 3, 36, 0, 2, on ? GOLD : DIM, 1, "Select");
        else text(1736, g + 3, 36, 0, 2, r->kind == O_BIND ? GOLD : r->kind == O_TOGGLE && !v ? DIM : WHITE, 1, s);
    }
    if (n > ROWS) { float h = ROWS * 62 - 8; box(1776, 370, 6, h, 0, 0x252b38, 1); box(1776, 370 + h * top_row / n, 6, h * ROWS / n, 0, DIM, 1); }
    if (cur >= 0 && (r = opt_rows(tab, cur))) text(120, 944, 34, 0, 0, DIM, 1, r->hint);
    if (learning && r) {
        box(0 - ox / u, 0 - oy / u, pw / u, ph / u, 0, BG, .85f); text(960, 380, 96, 1, 1, GOLD, 1, r->label); text(960, 510, 46, 0, 1, WHITE, 1, "Press a button, a key, or move an axis or pedal");
        text(960, 580, 34, 0, 1, DIM, 1, "Replaces the mapping for this type of device. Delete clears everything, waiting cancels.");
    }
}
/* the finished races of a saved championship */
static void paint_champ(void)
{
    static const char *const track[] = { "Daytona International Speedway", "Lakeside Castle", "Metro City" }, *const place[] = { "1st", "2nd", "3rd" }; char s[80]; int i;
    for (i = 0; i <= champ.race; i++) {
        float y = 590 + i * 62; int t = champ.time[i]; box(120, y, 1100, 54, 0, 0x151922, .8f); if (i == champ.race) box(120, y, 8, 54, 0, HOT, 1);
        wsprintfA(s, "Race %d", i + 1); text(152, y + 3, 36, 0, 0, DIM, 1, s); text(290, y + 3, 36, 0, 0, WHITE, 1, track[i]);
        if (i == champ.race) { text(1196, y + 3, 36, 0, 2, GOLD, 1, "Next"); continue; }
        text(960, y + 3, 36, 0, 2, GOLD, 1, place[champ.place[i]]); wsprintfA(s, "%d'%02d\"%02d", t / 3840, t / 64 % 60, t % 64 * 100 / 64); text(1196, y + 3, 36, 0, 2, WHITE, 1, s);
    }
}
static void paint(void)
{
    static const char *const titles[] = { "PAUSED", "OPTIONS", "QUIT GAME?", "CHAMPIONSHIP" }; static const char *const yesno[] = { "No, go back", "Yes, quit" };
    char go_on[40]; const char *const resume[] = { go_on, "Start over" };
    const char *const *it = page == PG_QUIT ? yesno : page == PG_CHAMP ? resume : main_items; int i, x, y, n = page == PG_MAIN ? MAIN_ITEMS : 2; float g; wsprintfA(go_on, "Continue with race %d", champ.race + 1);
    for (x = 0; x < pw; x++) { float a = .60f + (page == PG_OPTIONS ? .22f : .32f * edge(1 - (x - ox) / (1000 * u))); px[x] = (DWORD)(a * 255) << 24 | (DWORD)(a * (BG & 255)) << 16 | (DWORD)(a * (BG >> 8 & 255)) << 8 | (DWORD)(a * (BG >> 16)); }
    for (y = 1; y < ph; y++) memcpy(px + y * pw, px, pw * 4);
    box(120, 118, 10, 150, 0, HOT, 1);
    text(158, 92, 34, 0, 0, GOLD, 1, "DAYTONA CHAMPIONSHIP USA"); text(154, 124, 132, 1, 0, WHITE, 1, titles[page]);
    if (page != PG_OPTIONS) {
        for (i = 0; i < n; i++) { g = 360 + i * 92; if (i == cur) box(120, g, 560, 76, 20, HOT, 1); else box(120, g, 560, 76, 20, 0x151922, .75f); text(172, g + 9, 50, 0, 0, i == cur ? 0xffffff : WHITE, i == cur ? 1 : .8f, it[i]); }
        if (page == PG_CHAMP) paint_champ();
    } else paint_options();
    box(120, 1006, 1680, 2, 0, 0x252b38, 1);
    text(120, 1016, 30, 0, 0, DIM, 1, page == PG_OPTIONS ? "A / Cross / Enter:  Select        Left / Right:  Change        L1 / R1:  Page        B / Circle / Esc:  Back" : page == PG_CHAMP ? "A / Cross / Enter:  Select" : "A / Cross / Enter:  Select        B / Circle / Esc:  Back");
}

/* ---- input ---- */
static DWORD nav(void)
{
    static const BYTE vk[][2] = { { VK_UP, 0 }, { VK_DOWN, 1 }, { VK_LEFT, 2 }, { VK_RIGHT, 3 }, { VK_RETURN, 4 }, { VK_BACK, 5 }, { VK_PRIOR, 6 }, { VK_NEXT, 7 } }; DWORD r = shm->nav; int i;
    for (i = 0; i < 8; i++) if (shm->focus && shm->keys[vk[i][0] >> 5] >> (vk[i][0] & 31) & 1) r |= 1u << vk[i][1];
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
static void pump(void) { MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); } }
static void show_menu(IDXGISwapChain *sc) { copy_back(sc, 1); draw(sc); menu_present(sc); Sleep(4); }
/* the key that closes the menu must not reach the game, where it would start or select something */
static void released(IDXGISwapChain *sc)
{
    DWORD t = GetTickCount();
    while (nav() & (N_OK | N_START | N_BACK) && GetTickCount() - t < 1500) { pump(); show_menu(sc); }
}
/* waits for the new source of a function */
static void learn(IDXGISwapChain *sc, const char *key)
{
    static DWORD id; DWORD t, old[8], k; int i, src = 0; char s[64]; released(sc); learning = 1; paint(); upload(); t = GetTickCount(); id = shm->learn + 1; if (!id) id = 1;
    for (i = 0; i < 8; i++) old[i] = shm->keys[i];
    shm->learn = id;
    while (GetTickCount() - t < 8000 && !src) {
        pump(); show_menu(sc);
        if (shm->learn_id == id) { for (i = 0; i < 64; i++) s[i] = shm->learned[i]; s[63] = 0; src = 1; break; }
        if (!shm->focus) continue;
        for (i = 8; i < 0xA0 && !src; i++) if ((k = shm->keys[i >> 5] & 1u << (i & 31)) && !(old[i >> 5] & k)) { wsprintfA(s, "key:0x%02X", i); src = i == VK_DELETE ? 2 : 1; }
        for (i = 0; i < 8; i++) old[i] = shm->keys[i];
    }
    shm->learn = 0; learning = 0; if (src) opt_bind(key, src == 2 ? NULL : s);
    held = ~0u;
}
static void options(IDXGISwapChain *sc, DWORD k)      /* k: new presses */
{
    int n, d = k & N_RIGHT ? 1 : k & N_LEFT ? -1 : 0; const opt_row *r; for (n = 0; opt_rows(tab, n); n++) {}
    if (k & (N_PREV | N_NEXT)) { tab = (tab + (k & N_NEXT ? 1 : OPT_PAGES - 1)) % OPT_PAGES; if (cur >= 0) cur = 0; top_row = 0; return; }
    if (k & N_UP) cur = cur < 0 ? n - 1 : cur - 1;
    if (k & N_DOWN) cur = cur + 1 == n ? -1 : cur + 1;
    if (k & (N_UP | N_DOWN)) return;
    if (cur < 0) { if (d) { tab = (tab + d + OPT_PAGES) % OPT_PAGES; top_row = 0; } if (k & (N_OK | N_START)) cur = 0; return; }
    if (!(r = opt_rows(tab, cur))) return;
    if (d) opt_step(r, d, 0);
    if (!(k & (N_OK | N_START))) return;
    if (r->kind == O_BIND) learn(sc, r->key);
    else if (r->kind != O_ACTION) opt_step(r, 1, 1);
    else if (!strcmp(r->key, "reset_map")) opt_reset_map();
    else if (!strcmp(r->key, "test_rumble")) shm->test_rumble++;
    else if (!strcmp(r->key, "restart")) { d3log("restart from the menu"); shm->restart = 1; shm->quit = 1; ExitProcess(0); }
}
/* called once per logic step, before a picture is shown; 1: the game stood still */
int menu_step(IDXGISwapChain *sc)
{
    static DWORD last; static int broken; DWORD b = shm->buttons, e = b & ~last, k; int dirty = 1, i, ask = champ_step(); last = b;
    if (!(ask || e >> B_MENU & 1) || broken) return 0;
    if (!prepare(sc)) { broken = 1; return 0; }
    game_pause(1); shm->motor = 0; copy_back(sc, 0); game_graphics(0); page = ask ? PG_CHAMP : PG_MAIN; cur = 0; held = ~0u;
    for (;;) {
        pump(); k = pressed(); if (k) dirty = 1;
        if (page == PG_CHAMP) k &= ~(N_MENU | N_BACK);      /* has to be answered */
        if (k & N_MENU) { if (page == PG_MAIN) break; k = N_BACK; }
        if (k & N_BACK) { if (page == PG_MAIN) break; cur = page; page = PG_MAIN; k = 0; }
        if (page == PG_OPTIONS) { if (k) options(sc, k); k = 0; }
        i = page == PG_MAIN ? MAIN_ITEMS : 2; if (k & (N_UP | N_LEFT)) cur = (cur + i - 1) % i; if (k & (N_DOWN | N_RIGHT)) cur = (cur + 1) % i;      /* left and right as well: wheels have nothing else */
        if (k & (N_OK | N_START)) {
            if (page == PG_CHAMP) { if (cur) champ_forget(); else champ_resume(); break; }
            if (page == PG_MAIN) { if (cur == 0) break; page = cur; cur = tab = top_row = 0; }
            else { if (cur) { d3log("quit from the menu"); shm->quit = 1; ExitProcess(0); } page = PG_MAIN; cur = PG_QUIT; }
        }
        if (dirty) { paint(); upload(); dirty = 0; }
        show_menu(sc);
    }
    released(sc); copy_back(sc, 1); game_graphics(1); last = shm->buttons; game_pause(0); return 1;
}
