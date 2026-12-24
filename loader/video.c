/* Resolution and frame pacing. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include "loader.h"

void *hook_vt(void *obj, int slot, void *fn)
{
    void **vt = *(void ***)obj, *old = vt[slot]; DWORD p;
    if (old == fn) return NULL;
    VirtualProtect(&vt[slot], 4, PAGE_READWRITE, &p); vt[slot] = fn; VirtualProtect(&vt[slot], 4, p, &p); return old;
}

/* ---- pacing ----
 * The game computes exactly one logic step per frame it draws and relies on a 60 Hz display. Here a logic step starts
 * every 1/60 s. With FPS > 60 the pictures have a grid of their own: every picture shows the state between the last two
 * steps that belongs to its time, so any rate works, not only multiples of 60. Late pictures are dropped, never steps. */
static LONGLONG qpf, step_len, pic_len, step_t, pic_t; static HANDLE timer; static int smooth; static float shown_alpha;
static LONGLONG now(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static void wait_until(LONGLONG t)
{
    LONGLONG n = now(), us;
    if (n >= t) return;
    us = (t - n) * 1000000 / qpf - 1000;
    if (us > 0) { LARGE_INTEGER due; due.QuadPart = -us * 10; if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 100); else Sleep((DWORD)(us / 1000)); }
    while (now() < t) YieldProcessor();
}
static float alpha_at(LONGLONG t) { float a = (float)(t - step_t) / step_len; return shown_alpha = a < 0 ? 0 : a > 1 ? 1 : a; }

/* replaces the call of 0x4fe520 that draws a frame */
static void draw_frame(void)
{
    interp_begin(alpha_at(pic_t)); record_begin();
    ((void (*)(void))0x4fe520)();
}

static HRESULT(WINAPI *real_present)(IDXGISwapChain *, UINT, UINT);
static DWORD pictures, steps, stat_t;
/* test aid: with Diag=1 a change of in_reserved[7] writes the next 12 pictures (every 4th pixel, RGBA, with HDR 10:10:10:2 HDR10) to d3dump-NN.raw */
static void dump(IDXGISwapChain *sc)
{
    static DWORD last, left; ID3D11Texture2D *b, *st; ID3D11Device *dev; ID3D11DeviceContext *c; D3D11_TEXTURE2D_DESC d; D3D11_MAPPED_SUBRESOURCE m; char name[32]; HANDLE f; DWORD x, y, w; static DWORD row[4096];
    if (shm->in_reserved[7] != last) { last = shm->in_reserved[7]; left = 12; }
    if (!left || !(b = hdr_screen(sc))) return;
    ID3D11Texture2D_GetDesc(b, &d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; ID3D11Texture2D_GetDevice(b, &dev); ID3D11Device_GetImmediateContext(dev, &c);
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) {
        ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)st, (ID3D11Resource *)b);
        if (SUCCEEDED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            wsprintfA(name, "d3dump-%02lu.raw", 12 - left); f = CreateFileA(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
            for (y = 0; y + 3 < d.Height; y += 4) { for (x = 0; x < d.Width / 4 && x < 4096; x++) row[x] = ((DWORD *)((BYTE *)m.pData + y * m.RowPitch))[x * 4]; WriteFile(f, row, x * 4, &w, NULL); }
            CloseHandle(f); ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)st, 0); d3log("dump %lu alpha %.3f step %lu", 12 - left, shown_alpha, steps);
        }
        ID3D11Texture2D_Release(st);
    }
    ID3D11DeviceContext_Release(c); ID3D11Device_Release(dev); ID3D11Texture2D_Release(b); left--;
}
static int tearing; static ID3D11DeviceContext *game_ctx;
static HRESULT show(IDXGISwapChain *sc, UINT flags) { pictures++; hdr_convert(sc); if (cfg.diag) dump(sc); return real_present(sc, cfg.vsync ? 1 : 0, flags | (tearing && !cfg.vsync ? 0x200 /* DXGI_PRESENT_ALLOW_TEARING */ : 0)); }
void menu_present(IDXGISwapChain *sc) { hdr_convert(sc); if (cfg.diag) dump(sc); real_present(sc, 1, 0); }
static HRESULT WINAPI my_fullscreen(IDXGISwapChain *sc, BOOL on, IDXGIOutput *o) { (void)sc; (void)on; (void)o; return S_OK; }      /* borderless instead */
static HRESULT WINAPI my_present(IDXGISwapChain *sc, UINT sync, UINT flags)
{
    HRESULT hr; LONGLONG t; int drawn = recording;
    record_end(); steps++;
    if (cfg.diag) {
        DWORD ms = GetTickCount(); if (!stat_t) stat_t = ms;
        if (ms - stat_t >= 5000) { d3log("steps %.2f/s, pictures %.2f/s, record %lu bytes", steps * 1000.0 / (ms - stat_t), pictures * 1000.0 / (ms - stat_t), record_size()); steps = pictures = 0; stat_t = ms; }
    }
    sound_frame(); if (menu_step(sc)) step_t = 0;
    (void)sync; if (!cfg.limiter) return show(sc, flags);
    t = now(); if (!step_t || t > step_t + step_len * 4) step_t = pic_t = t;          /* start, or a long pause (loading) */
    if (!smooth) { wait_until(step_t); hr = show(sc, flags); step_t += step_len; return hr; }
    wait_until(pic_t); hr = show(sc, flags); pic_t += pic_len;
    for (; pic_t < step_t + step_len; pic_t += pic_len) {
        if (!drawn || now() > pic_t + pic_len / 2) continue;
        interp_repeat(alpha_at(pic_t)); record_play(); wait_until(pic_t); hr = show(sc, flags);
    }
    interp_end_step(); step_t += step_len; return hr;
}

/* ---- window ----
 * Fullscreen is a borderless window over the whole monitor; the render size may differ, DXGI then scales the picture. */
static WNDPROC game_proc; static HWND game_window; static int fullscreen_now;
static LRESULT CALLBACK window_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_CLOSE || (m == WM_SYSKEYDOWN && wp == VK_F4)) { shm->quit = 1; ExitProcess(0); }
    if (m == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) { SetCursor(NULL); return TRUE; }
    if (m == WM_SYSCOMMAND && ((wp & 0xfff0) == SC_SCREENSAVE || (wp & 0xfff0) == SC_MONITORPOWER)) return 0;
    if (m == WM_SIZE || m == WM_WINDOWPOSCHANGING || m == WM_WINDOWPOSCHANGED) return DefWindowProcA(w, m, wp, lp);      /* the game must not react to the size */
    return CallWindowProcA(game_proc, w, m, wp, lp);
}
static void setup_window(HWND w)
{
    MONITORINFO mi; RECT r; LONG style;
    game_window = w; fullscreen_now = cfg.fullscreen; if (!game_proc) game_proc = (WNDPROC)SetWindowLongPtrA(w, GWLP_WNDPROC, (LONG_PTR)window_proc);
    mi.cbSize = sizeof(mi); GetMonitorInfoA(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &mi);
    if (cfg.fullscreen) { style = WS_POPUP | WS_VISIBLE; r = mi.rcMonitor; }
    else {
        int x, y; style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE; SetRect(&r, 0, 0, cfg.width, cfg.height); AdjustWindowRect(&r, style, FALSE);
        x = (mi.rcWork.left + mi.rcWork.right - (r.right - r.left)) / 2; y = (mi.rcWork.top + mi.rcWork.bottom - (r.bottom - r.top)) / 2;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
        OffsetRect(&r, x - r.left, y - r.top);
    }
    SetWindowLongA(w, GWL_EXSTYLE, 0); SetWindowLongA(w, GWL_STYLE, style); SetWindowTextA(w, "Daytona Championship USA");
    SetWindowPos(w, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW); SetForegroundWindow(w);
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
    d3log("window %ld,%ld %ldx%ld", r.left, r.top, r.right - r.left, r.bottom - r.top);
}

static HRESULT(WINAPI *real_createsc)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **);
static HRESULT WINAPI my_createsc(IDXGIFactory *f, IUnknown *dev, DXGI_SWAP_CHAIN_DESC *d, IDXGISwapChain **out)
{
    HRESULT hr = E_FAIL; void *o; DXGI_SWAP_CHAIN_DESC n = *d;
    d3log("CreateSwapChain %ux%u fmt %d windowed %d buffers %u effect %d flags %x", d->BufferDesc.Width, d->BufferDesc.Height, d->BufferDesc.Format, d->Windowed, d->BufferCount, d->SwapEffect, d->Flags);
    setup_window(d->OutputWindow);
    /* flip model with tearing allowed: the only windowed mode with variable refresh rate on Windows */
    n.Windowed = TRUE; n.BufferDesc.RefreshRate.Numerator = n.BufferDesc.RefreshRate.Denominator = 0; n.BufferDesc.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
    n.SampleDesc.Count = 1; n.SampleDesc.Quality = 0; n.BufferCount = 3; n.SwapEffect = 4 /* FLIP_DISCARD */; n.Flags = 0x800 /* ALLOW_TEARING */;
    tearing = 1;
    if (hdr_wanted(f, d->OutputWindow)) {
        n.BufferDesc.Format = DXGI_FORMAT_R10G10B10A2_UNORM; hr = real_createsc(f, dev, &n, out);
        if (SUCCEEDED(hr) && !hdr_init(dev, *out)) { IDXGISwapChain_Release(*out); *out = NULL; if (game_ctx) ID3D11DeviceContext_Flush(game_ctx); hr = E_FAIL; }
        if (FAILED(hr)) n.BufferDesc.Format = d->BufferDesc.Format;
    }
    if (FAILED(hr)) hr = real_createsc(f, dev, &n, out);
    if (FAILED(hr)) { tearing = 0; n.Flags = 0; hr = real_createsc(f, dev, &n, out); }
    if (FAILED(hr)) { n = *d; n.Windowed = TRUE; hr = real_createsc(f, dev, &n, out); }
    d3log("  -> %08lx, effect %d, tearing %d", hr, n.SwapEffect, tearing);
    IDXGIFactory_MakeWindowAssociation(f, d->OutputWindow, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    if (SUCCEEDED(hr) && (o = hook_vt(*out, 8, my_present))) real_present = o;
    if (SUCCEEDED(hr) && (o = hook_vt(*out, 10, my_fullscreen))) (void)o;
    return hr;
}

static HRESULT(WINAPI *real_tex2d)(ID3D11Device *, const D3D11_TEXTURE2D_DESC *, const D3D11_SUBRESOURCE_DATA *, ID3D11Texture2D **);
static HRESULT WINAPI my_tex2d(ID3D11Device *dev, const D3D11_TEXTURE2D_DESC *d, const D3D11_SUBRESOURCE_DATA *s, ID3D11Texture2D **o)
{
    if (d->BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL)) d3log("target %ux%u mips %u arr %u fmt %d ms %u bind %x", d->Width, d->Height, d->MipLevels, d->ArraySize, d->Format, d->SampleDesc.Count, d->BindFlags);
    return real_tex2d(dev, d, s, o);
}
static HRESULT(WINAPI *real_create)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
static HRESULT WINAPI my_create(IDXGIAdapter *a, D3D_DRIVER_TYPE t, HMODULE m, UINT fl, const D3D_FEATURE_LEVEL *l, UINT nl, UINT sdk, ID3D11Device **dev, D3D_FEATURE_LEVEL *got, ID3D11DeviceContext **ctx)
{
    HRESULT hr = real_create(a, t, m, fl, l, nl, sdk, dev, got, ctx); IDXGIDevice *dx; IDXGIAdapter *ad; IDXGIFactory *f; void *o;
    d3log("D3D11CreateDevice -> %08lx", hr);
    if (FAILED(hr) || !dev || !*dev) return hr;
    if (SUCCEEDED(ID3D11Device_QueryInterface(*dev, &IID_IDXGIDevice, (void **)&dx))) {
        if (SUCCEEDED(IDXGIDevice_GetAdapter(dx, &ad))) {
            if (SUCCEEDED(IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void **)&f))) { if ((o = hook_vt(f, 10, my_createsc))) real_createsc = o; IDXGIFactory_Release(f); }
            IDXGIAdapter_Release(ad);
        }
        IDXGIDevice_Release(dx);
    }
    if (ctx) game_ctx = *ctx;
    if ((smooth || cfg.width * 9 != cfg.height * 16) && ctx && *ctx) { record_shape(cfg.width, cfg.height); record_init(*ctx); }
    if (cfg.diag) { if ((o = hook_vt(*dev, 5, my_tex2d))) real_tex2d = o; }
    return hr;
}

/* Projection of the 3D cameras: esi = camera, +0xa8 = aspect ratio. The game keeps its 16:9 there, because the depth of
 * field converts "angle * aspect" to a focal length and back, which fails above 180 degrees (21:9). */
__attribute__((used)) static float real_aspect, game_aspect = 16.f / 9.f;
__attribute__((naked)) static void aspect_hook(void)
{
    __asm__("movss 0xa8(%esi),%xmm0\n\t ucomiss _game_aspect,%xmm0\n\t jne 1f\n\t movss _real_aspect,%xmm0\n 1: ret");
}

static float fw, fh; static const float *pw = &fw, *ph = &fh;
static void shape_hooks(void)      /* pictures that are not 16:9 */
{
    unsigned char call[8] = { 0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90 }; real_aspect = (float)cfg.width / cfg.height;
    if (cfg.width * 9 == cfg.height * 16) return;
    scene_init(); *(DWORD *)(call + 1) = (DWORD)aspect_hook - 0x731478 - 5; patch(0x731478, call, 8);
}
static void set_resolution(void)
{
    /* pairs "push height; push width": render targets (0x42a540), window (0x4dbac0), and others */
    static const DWORD pairs[][2] = {
        {0x42b339,0x42b33e},{0x42b37a,0x42b385},{0x42b453,0x42b458},{0x42b497,0x42b4a2},{0x42b574,0x42b579},{0x42b7b2,0x42b7b7},{0x42b892,0x42b897},
        {0x42b972,0x42b977},{0x42ba52,0x42ba57},{0x42c160,0x42c165},{0x42c323,0x42c328},{0x42c79f,0x42c7a4},{0x42c7e6,0x42c7f1},{0x42c890,0x42c89b},
        {0x4dbb52,0x4dbb57} };
    int i, ok = 1; const float *a = &fw; unsigned char fld[7] = { 0xD9, 0x05, 0, 0, 0, 0, 0xC3 };
    /* The game lowers the scene width when a frame takes longer than 16.6 ms. With the pacing above every frame does, so
     * the width is fixed: 0x517b70 / 0x517b90 return maximum and minimum as float. */
    fw = (float)cfg.width; fh = (float)cfg.height; memcpy(fld + 2, &a, 4); patch(0x517b70, fld, 7); patch(0x517b90, fld, 7); patch(0x42afc2 + 6, &cfg.width, 4);
    if (cfg.width == 1920 && cfg.height == 1080) return;
    for (i = 0; i < (int)(sizeof(pairs) / sizeof(pairs[0])); i++) ok &= *(BYTE *)pairs[i][0] == 0x68 && *(int *)(pairs[i][0] + 1) == 1080 && *(BYTE *)pairs[i][1] == 0x68 && *(int *)(pairs[i][1] + 1) == 1920;
    if (!ok) { d3log("resolution: unexpected code, staying at 1920x1080"); return; }
    for (i = 0; i < (int)(sizeof(pairs) / sizeof(pairs[0])); i++) { patch(pairs[i][0] + 1, &cfg.height, 4); patch(pairs[i][1] + 1, &cfg.width, 4); }
    /* scene viewport inside the render targets and the matching texture scale */
    patch(0x42afcc + 6, &cfg.height, 4); patch(0x43fc5d + 4, &pw, 4); patch(0x444116 + 4, &pw, 4); patch(0x444141 + 4, &ph, 4);
    d3log("resolution patched: %dx%d", cfg.width, cfg.height);
}
void screen_size(int *w, int *h, int *hz)
{
    DEVMODEA dm; memset(&dm, 0, sizeof(dm)); dm.dmSize = sizeof(dm); if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm)) { dm.dmPelsWidth = 1920; dm.dmPelsHeight = 1080; dm.dmDisplayFrequency = 60; }
    *w = dm.dmPelsWidth; *h = dm.dmPelsHeight; if (hz) *hz = dm.dmDisplayFrequency;
}
static void set_rate(void)
{
    int w, h; cfg.fps = cfg.fps_set; if (cfg.fps <= 0) { screen_size(&w, &h, &cfg.fps); if (cfg.vrr) cfg.fps -= cfg.fps / 40; }      /* with VRR a little below the display rate */
    if (cfg.fps < 60) cfg.fps = 60;
    if (cfg.fps > 480) cfg.fps = 480;
    step_len = qpf / 60; pic_len = qpf / cfg.fps;
}
/* the pause menu has changed frame rate, VRR or window; the game stands still in Present */
void video_apply(void)
{
    int s;
    set_rate(); s = cfg.limiter && cfg.fps > 66;
    if (s && !smooth) { DWORD rel = (DWORD)draw_frame - 0x4dc5b3 - 5; patch(0x4dc5b3 + 1, &rel, 4); interp_init(); scene_init(); if (!record_on() && game_ctx) { record_shape(cfg.width, cfg.height); record_init(game_ctx); } }
    if (!s && smooth) { DWORD rel = 0x4fe520 - 0x4dc5b3 - 5; patch(0x4dc5b3 + 1, &rel, 4); interp_off(); }
    smooth = s; step_t = 0; if (cfg.fullscreen != fullscreen_now) setup_window(game_window);
    d3log("options: %d pictures, vsync %d, fullscreen %d", smooth ? cfg.fps : 60, cfg.vsync, cfg.fullscreen);
}
void video_init(void)
{
    LARGE_INTEGER f; void **iat = (void **)0x115b5e4, *fn = my_create;
    QueryPerformanceFrequency(&f); qpf = f.QuadPart;
    timer = CreateWaitableTimerExA(NULL, NULL, 2 /* high resolution */, TIMER_ALL_ACCESS); if (!timer) timer = CreateWaitableTimerA(NULL, FALSE, NULL);
    set_rate(); smooth = cfg.limiter && cfg.fps > 66;
    if (smooth) { DWORD rel = (DWORD)draw_frame - 0x4dc5b3 - 5; patch(0x4dc5b3 + 1, &rel, 4); interp_init(); scene_init(); }
    shape_hooks();
    d3log("60 logic steps per second, %d pictures", smooth ? cfg.fps : 60);
    if (cfg.limiter) { static const unsigned char skip[6] = { 0x90, 0xE9, 0x60, 1, 0, 0 }; patch(0x6b62e6, skip, 6); }   /* the engine's own 60 Hz sleep after Present */
    real_create = *iat; patch((DWORD)iat, &fn, 4);
    set_resolution();
}
