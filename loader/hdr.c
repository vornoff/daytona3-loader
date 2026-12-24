/* HDR output (HDR10), only when it is switched on in the settings and the display is in HDR mode.
 *
 * The game draws the 3D scene in floating point, turns it into display values with one tone mapping shader that writes
 * straight into the back buffer, and draws race display and menus over it. For HDR
 *   - that shader gets a curve that stays the same up to a point and then goes on in a straight line, instead of
 *     flattening out towards white. The strongest colour channel sets the brightness, so all colours keep the tint of the
 *     original. The HLSL text of the shader is part of the EXE and is changed in memory before it is compiled,
 *   - the game gets a floating point texture in place of the back buffer, so values above 1 survive. 1 is the white of the
 *     original picture and of the menus,
 *   - before every Present the texture is converted: 1 becomes the chosen brightness, what lies above is rolled off towards
 *     the peak brightness of the display.
 * If anything of this fails, the picture is the normal one. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <string.h>
#include "loader.h"

int hdr_on; static ID3D11Texture2D *pic; static int display_peak;
static ID3D11Device *dev; static ID3D11DeviceContext *ctx; static ID3D11ShaderResourceView *pic_v; static ID3D11RenderTargetView *out_v; static ID3D11Buffer *cb;
static ID3D11VertexShader *vs; static ID3D11PixelShader *ps; static ID3D11RasterizerState *rs; static ID3D11DepthStencilState *dss; static UINT pw, ph;

static const char shader[] =
    "Texture2D t : register(t0); cbuffer c : register(b0) { float white, peak, r0, r1; };"
    "float4 V(uint i : SV_VertexID) : SV_Position { return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1); }"
    "float4 P(float4 p : SV_Position) : SV_Target {"
    " float3 l = pow(min(max(t.Load(int3(p.xy, 0)).rgb, 0), 16), 2.2); float room = peak / white - 1;"
    " l = min(l, 1) + room * (1 - exp(-max(l - 1, 0) / room));"
    " l = float3(dot(l, float3(.627404, .329283, .043313)), dot(l, float3(.069097, .919540, .011362)), dot(l, float3(.016391, .088013, .895595)));"      /* BT.709 to BT.2020 */
    " float3 y = pow(saturate(l * white / 10000), .1593017578125);"
    " return float4(pow((.8359375 + 18.8515625 * y) / (1 + 18.6875 * y), 78.84375), 1); }";      /* SMPTE ST 2084 */

/* ---- the tone mapping shader of the game ---- */
#define TONE ((char *)0x1419220)
#define TONE_LEN 9538
static int put_text(char *o, int *n, const char *from, const char *to, const char *add) { int k = to - from, a = lstrlenA(add); if (k < 0 || *n + k + a > TONE_LEN) return 0; memcpy(o + *n, from, k); memcpy(o + *n + k, add, a); *n += k + a; return 1; }
static int patch_tone(void)
{
    static const char curve[] = "TONE_TARGET = 1.0 - exp( -toneRate * TONE_TARGET );", gamma[] = "pow( ret.xyz, ColorGamma.xyz )";
    static char o[TONE_LEN + 1]; const char *a, *b, *c, *g; int n = 0;
    if (memcmp(TONE, "#ifdef HLSL", 11) || TONE[TONE_LEN]) goto bad;
    /* the parts for other platforms make room */
    a = strstr(TONE, "#elif defined(PSSL)"); b = a ? strstr(a, "#endif\r\n\r\n// ---") : NULL; c = b ? strstr(b, curve) : NULL; g = c ? strstr(c, gamma) : NULL; if (!g) goto bad;
    if (!put_text(o, &n, TONE, a, "") || !put_text(o, &n, b, c, "float3 hx = max( toneRate * TONE_TARGET, 0.0 ); float hm = max( max( hx.x, hx.y ), max( hx.z, 0.0001 ) );\n"
            "TONE_TARGET = ( 1.0 - exp( -hx ) ) * ( ( 1.0 - exp( -min( hm, 0.9 ) ) + 0.40657 * max( hm - 0.9, 0.0 ) ) / ( 1.0 - exp( -hm ) ) );")
        || !put_text(o, &n, c + sizeof(curve) - 1, g, "pow( max( ret.xyz, 0.0 ), ColorGamma.xyz )") || !put_text(o, &n, g + sizeof(gamma) - 1, TONE + TONE_LEN, "")) goto bad;
    memset(o + n, '\n', TONE_LEN - n); return patch((DWORD)TONE, o, TONE_LEN);
bad:
    d3log("hdr: unexpected tone mapping shader"); return 0;
}

/* ---- display ---- */
static int display_is_hdr(IDXGIFactory *f, HWND w)
{
    IDXGIAdapter *a; IDXGIOutput *o; IDXGIOutput6 *o6; DXGI_OUTPUT_DESC1 d; UINT i, j; int r = 0; HMONITOR m = MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY); IDXGIFactory1 *fresh = NULL;
    /* a factory of our own: the one of the game may be older than the last change of the display mode */
    HRESULT(WINAPI *make)(REFIID, void **) = (void *)GetProcAddress(GetModuleHandleA("dxgi.dll"), "CreateDXGIFactory1"); if (make && SUCCEEDED(make(&IID_IDXGIFactory1, (void **)&fresh))) f = (IDXGIFactory *)fresh;
    for (i = 0; IDXGIFactory_EnumAdapters(f, i, &a) == S_OK; i++) {
        for (j = 0; IDXGIAdapter_EnumOutputs(a, j, &o) == S_OK; j++) {
            if (SUCCEEDED(IDXGIOutput_QueryInterface(o, &IID_IDXGIOutput6, (void **)&o6))) {
                if (SUCCEEDED(IDXGIOutput6_GetDesc1(o6, &d)) && d.Monitor == m) { d3log("hdr: display colour space %d, %d to %d nits, full screen %d", d.ColorSpace, (int)d.MinLuminance, (int)d.MaxLuminance, (int)d.MaxFullFrameLuminance); if (d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) { r = 1; display_peak = cfg.peak ? cfg.peak : (int)d.MaxLuminance; } }
                IDXGIOutput6_Release(o6);
            }
            IDXGIOutput_Release(o);
        }
        IDXGIAdapter_Release(a);
    }
    if (fresh) IDXGIFactory1_Release(fresh);
    return r;
}
static int white(void) { int w = opt_int("hdr_white"); return w < 80 ? 80 : w > 500 ? 500 : w; }
int hdr_peak(void) { int p = opt_int("hdr_peak"); if (p <= 0) p = display_peak >= 250 && display_peak <= 10000 ? display_peak : 1000; return p; }      /* "auto" is 0 */
/* brightness of the options, also while the game runs */
void hdr_levels(IDXGISwapChain *sc)
{
    static IDXGISwapChain *last; static int w, p; int nw = white(), np = hdr_peak(); float c[4]; IDXGISwapChain4 *s4; DXGI_HDR_METADATA_HDR10 m; if (!hdr_on) return;
    if (np < nw + 50) np = nw + 50;
    if (sc == last && nw == w && np == p) return;
    last = sc; w = nw; p = np; c[0] = w; c[1] = p; c[2] = c[3] = 0; ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, c, 0, 0);
    if (SUCCEEDED(IDXGISwapChain_QueryInterface(sc, &IID_IDXGISwapChain4, (void **)&s4))) {
        memset(&m, 0, sizeof(m)); m.RedPrimary[0] = 35400; m.RedPrimary[1] = 14600; m.GreenPrimary[0] = 8500; m.GreenPrimary[1] = 39850; m.BluePrimary[0] = 6550; m.BluePrimary[1] = 2300; m.WhitePoint[0] = 15635; m.WhitePoint[1] = 16450;
        m.MaxMasteringLuminance = p; m.MinMasteringLuminance = 1; m.MaxContentLightLevel = p; m.MaxFrameAverageLightLevel = w;
        IDXGISwapChain4_SetHDRMetaData(s4, DXGI_HDR_METADATA_TYPE_HDR10, sizeof(m), &m); IDXGISwapChain4_Release(s4);
    }
    d3log("hdr: white %d nits, peak %d nits", w, p);
}

/* ---- what the game sees ---- */
static HRESULT(WINAPI *real_buffer)(IDXGISwapChain *, UINT, REFIID, void **);
static HRESULT WINAPI my_buffer(IDXGISwapChain *sc, UINT i, REFIID id, void **o) { return pic && !i ? ID3D11Texture2D_QueryInterface(pic, id, o) : real_buffer(sc, i, id, o); }
static HRESULT(WINAPI *real_rtv)(ID3D11Device *, ID3D11Resource *, const D3D11_RENDER_TARGET_VIEW_DESC *, ID3D11RenderTargetView **);
static HRESULT WINAPI my_rtv(ID3D11Device *d, ID3D11Resource *r, const D3D11_RENDER_TARGET_VIEW_DESC *v, ID3D11RenderTargetView **o) { return real_rtv(d, r, r == (ID3D11Resource *)pic ? NULL : v, o); }      /* it asks for the 8 bit format */
/* the buffer that is really shown; the caller releases it */
ID3D11Texture2D *hdr_screen(IDXGISwapChain *sc) { ID3D11Texture2D *b = NULL; if (FAILED(pic ? real_buffer(sc, 0, &IID_ID3D11Texture2D, (void **)&b) : IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&b))) return NULL; return b; }

int hdr_wanted(IDXGIFactory *f, HWND w) { if (!opt_int("hdr")) return 0; if (display_is_hdr(f, w)) return 1; d3log("hdr: the display is not in HDR mode"); return 0; }
/* turns a new R10G10B10A2 swap chain into an HDR one; 0: not possible, nothing has changed */
int hdr_init(IUnknown *device, IDXGISwapChain *sc)
{
    IDXGISwapChain3 *s3; UINT sup = 0; int ok = 0; ID3D11Texture2D *b = NULL, *t = NULL; D3D11_TEXTURE2D_DESC d; D3D11_BUFFER_DESC bd; D3D11_RASTERIZER_DESC rd; D3D11_DEPTH_STENCIL_DESC dd; ID3D10Blob *c = NULL; void *o; const char *at = "colour space";
    HRESULT(WINAPI *comp)(const void *, SIZE_T, const char *, const void *, void *, const char *, const char *, UINT, UINT, ID3D10Blob **, ID3D10Blob **) = (void *)GetProcAddress(LoadLibraryA("d3dcompiler_46.dll"), "D3DCompile");
    if (!comp || FAILED(IUnknown_QueryInterface(device, &IID_ID3D11Device, (void **)&dev))) return 0;
    ID3D11Device_GetImmediateContext(dev, &ctx); if (FAILED(IDXGISwapChain_QueryInterface(sc, &IID_IDXGISwapChain3, (void **)&s3))) goto end;
    if (FAILED(IDXGISwapChain3_CheckColorSpaceSupport(s3, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &sup)) || !(sup & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)) goto end;
    at = "objects"; if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&b)) || FAILED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)b, NULL, &out_v))) goto end;
    ID3D11Texture2D_GetDesc(b, &d); pw = d.Width; ph = d.Height; d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE; d.Usage = D3D11_USAGE_DEFAULT; d.CPUAccessFlags = 0; d.MiscFlags = 0; d.MipLevels = d.ArraySize = 1;
    memset(&bd, 0, sizeof(bd)); bd.ByteWidth = 16; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    memset(&rd, 0, sizeof(rd)); rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthBias = 4712; rd.DepthClipEnable = TRUE;
    memset(&dd, 0, sizeof(dd)); dd.DepthFunc = D3D11_COMPARISON_ALWAYS; dd.StencilReadMask = 0x47; dd.FrontFace.StencilFailOp = dd.FrontFace.StencilDepthFailOp = dd.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP; dd.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS; dd.BackFace = dd.FrontFace;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &t)) || FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)t, NULL, &pic_v)) || FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb)) || FAILED(ID3D11Device_CreateRasterizerState(dev, &rd, &rs)) || FAILED(ID3D11Device_CreateDepthStencilState(dev, &dd, &dss))) goto end;
    at = "shader"; if (FAILED(comp(shader, sizeof(shader) - 1, NULL, NULL, NULL, "V", "vs_4_0", 0, 0, &c, NULL)) || FAILED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &vs))) goto end;
    ID3D10Blob_Release(c); if (FAILED(comp(shader, sizeof(shader) - 1, NULL, NULL, NULL, "P", "ps_4_0", 0, 0, &c, NULL)) || FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &ps))) goto end;
    ID3D10Blob_Release(c); at = "output"; if (FAILED(IDXGISwapChain3_SetColorSpace1(s3, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)) || !patch_tone()) { IDXGISwapChain3_SetColorSpace1(s3, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709); goto end; }
    if ((o = hook_vt(sc, 9, my_buffer))) real_buffer = o;
    if ((o = hook_vt(dev, 9, my_rtv))) real_rtv = o;
    pic = t; hdr_on = ok = 1; hdr_levels(sc);
end:
    if (s3) IDXGISwapChain3_Release(s3);
    if (b) ID3D11Texture2D_Release(b);
    if (!ok) { if (out_v) { ID3D11RenderTargetView_Release(out_v); out_v = NULL; } if (t) ID3D11Texture2D_Release(t); ID3D11DeviceContext_ClearState(ctx); ID3D11DeviceContext_Flush(ctx); }
    d3log(ok ? "hdr: on" : "hdr: not possible (%s)", at); return ok;
}

/* converts the finished picture; the game keeps its pipeline, it does not set again what it believes to be set */
void hdr_convert(IDXGISwapChain *sc)
{
    void *il, *sh[5], *srv, *buf, *rt[8], *ds, *bs, *ods, *ors; UINT mask, ref, nvp = 16, nsc = 16, i; float bf[4]; D3D11_PRIMITIVE_TOPOLOGY top; D3D11_VIEWPORT vp[16], full = { 0, 0, pw, ph, 0, 1 }; D3D11_RECT cut[16];
    if (!pic) return;
    hdr_levels(sc); record_free(1);
    ID3D11DeviceContext_IAGetInputLayout(ctx, (void *)&il); ID3D11DeviceContext_IAGetPrimitiveTopology(ctx, &top);
    ID3D11DeviceContext_VSGetShader(ctx, (void *)&sh[0], NULL, NULL); ID3D11DeviceContext_PSGetShader(ctx, (void *)&sh[1], NULL, NULL); ID3D11DeviceContext_GSGetShader(ctx, (void *)&sh[2], NULL, NULL); ID3D11DeviceContext_HSGetShader(ctx, (void *)&sh[3], NULL, NULL); ID3D11DeviceContext_DSGetShader(ctx, (void *)&sh[4], NULL, NULL);
    ID3D11DeviceContext_PSGetShaderResources(ctx, 0, 1, (void *)&srv); ID3D11DeviceContext_PSGetConstantBuffers(ctx, 0, 1, (void *)&buf); ID3D11DeviceContext_OMGetRenderTargets(ctx, 8, (void *)rt, (void *)&ds);
    ID3D11DeviceContext_OMGetBlendState(ctx, (void *)&bs, bf, &mask); ID3D11DeviceContext_OMGetDepthStencilState(ctx, (void *)&ods, &ref); ID3D11DeviceContext_RSGetState(ctx, (void *)&ors); ID3D11DeviceContext_RSGetViewports(ctx, &nvp, vp); ID3D11DeviceContext_RSGetScissorRects(ctx, &nsc, cut);

    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &out_v, NULL); ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, ~0u); ID3D11DeviceContext_OMSetDepthStencilState(ctx, dss, 0); ID3D11DeviceContext_RSSetState(ctx, rs); ID3D11DeviceContext_RSSetViewports(ctx, 1, &full);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL); ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0); ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_GSSetShader(ctx, NULL, NULL, 0); ID3D11DeviceContext_HSSetShader(ctx, NULL, NULL, 0); ID3D11DeviceContext_DSSetShader(ctx, NULL, NULL, 0); ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &pic_v); ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cb);
    ID3D11DeviceContext_Draw(ctx, 3, 0);

    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, (void *)&srv); ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, (void *)&buf); ID3D11DeviceContext_OMSetRenderTargets(ctx, 8, (void *)rt, ds);
    ID3D11DeviceContext_OMSetBlendState(ctx, bs, bf, mask); ID3D11DeviceContext_OMSetDepthStencilState(ctx, ods, ref); ID3D11DeviceContext_RSSetState(ctx, ors); if (nvp) ID3D11DeviceContext_RSSetViewports(ctx, nvp, vp); if (nsc) ID3D11DeviceContext_RSSetScissorRects(ctx, nsc, cut);
    ID3D11DeviceContext_IASetInputLayout(ctx, il); if (top) ID3D11DeviceContext_IASetPrimitiveTopology(ctx, top);
    ID3D11DeviceContext_VSSetShader(ctx, sh[0], NULL, 0); ID3D11DeviceContext_PSSetShader(ctx, sh[1], NULL, 0); ID3D11DeviceContext_GSSetShader(ctx, sh[2], NULL, 0); ID3D11DeviceContext_HSSetShader(ctx, sh[3], NULL, 0); ID3D11DeviceContext_DSSetShader(ctx, sh[4], NULL, 0);
    { void *all[] = { il, sh[0], sh[1], sh[2], sh[3], sh[4], srv, buf, ds, bs, ods, ors }; for (i = 0; i < 12; i++) if (all[i]) IUnknown_Release((IUnknown *)all[i]); for (i = 0; i < 8; i++) if (rt[i]) IUnknown_Release((IUnknown *)rt[i]); }
    record_free(0);
}
