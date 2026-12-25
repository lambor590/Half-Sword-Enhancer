#include "rune_win.h"
#include "dcomp_c.h"
#include "flame_win.h"
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_3.h>
#include <dwmapi.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t uber_vs[] = {
#embed "shaders/uber_vs.cso"
};
static const uint8_t uber_fs[] = {
#embed "shaders/uber_fs.cso"
};
static const uint8_t torch_vs_main[] = {
#embed "shaders/torch_vs_main.cso"
};
static const uint8_t torch_fs_main[] = {
#embed "shaders/torch_fs_main.cso"
};
static const uint8_t torch_fs_ignite[] = {
#embed "shaders/torch_fs_ignite.cso"
};
static const uint8_t torch_vs_mote[] = {
#embed "shaders/torch_vs_mote.cso"
};
static const uint8_t torch_fs_mote[] = {
#embed "shaders/torch_fs_mote.cso"
};

#define PAGES 16
#define DEPTH 8
#define TORCH_FLOATS 140
#define DROP(p) do { if (p) { (p)->lpVtbl->Release(p); (p) = NULL; } } while (0)

enum { KIND_GLYPH = 1, KIND_IMAGE = 3, KIND_LAYER, KIND_LAYER_END, KIND_EFFECT };

typedef struct { ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv; ID3D11RenderTargetView *rtv; uint32_t w, h; } Target;
typedef struct { float x, y; uint32_t w, h; } Place;

struct RnGfx {
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGISwapChain1 *chain;
    DcDevice *comp;
    DcTarget *comp_target;
    DcVisual *visual;
    ID3D11InputLayout *layout;
    ID3D11VertexShader *uber_vs, *torch_vs, *mote_vs;
    ID3D11PixelShader *uber_fs, *torch_main, *torch_ignite, *mote_fs;
    ID3D11BlendState *over, *replace;
    ID3D11RasterizerState *raster;
    ID3D11SamplerState *repeat, *clamp;
    ID3D11Buffer *view, *torch, *quad, *list;
    uint32_t list_cap;
    ID3D11Texture2D *atlas[PAGES], *image[RN_IMAGES], *noise, *wood;
    ID3D11ShaderResourceView *atlas_srv[PAGES], *image_srv[RN_IMAGES], *noise_srv, *wood_srv;
    Target window, scene, layers[DEPTH];
    uint32_t deepest;
    uint32_t w, h;
    const RnInstance *items;
    uint32_t count;
    ID3D11ShaderResourceView *page, *picture;
    Flame flame;
    uint32_t frames;
    LONGLONG shown;
    UINT turns;
    bool torch_on, motes_over;
};

static bool target_make(RnGfx *g, Target *t, uint32_t w, uint32_t h, DXGI_FORMAT format) {
    if (t->tex && t->w == w && t->h == h) return true;
    DROP(t->rtv); DROP(t->srv); DROP(t->tex);
    D3D11_TEXTURE2D_DESC d = { .Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = { 1, 0 },
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE };
    if (FAILED(g->dev->lpVtbl->CreateTexture2D(g->dev, &d, NULL, &t->tex))) return false;
    if (FAILED(g->dev->lpVtbl->CreateRenderTargetView(g->dev, (ID3D11Resource *)t->tex, NULL, &t->rtv))) return false;
    if (FAILED(g->dev->lpVtbl->CreateShaderResourceView(g->dev, (ID3D11Resource *)t->tex, NULL, &t->srv))) return false;
    t->w = w; t->h = h;
    return true;
}

static bool texture_make(RnGfx *g, uint32_t w, uint32_t h, DXGI_FORMAT format, const void *data, uint32_t pitch, ID3D11Texture2D **tex, ID3D11ShaderResourceView **srv) {
    DROP(*srv); DROP(*tex);
    D3D11_TEXTURE2D_DESC d = { .Width = w, .Height = h, .MipLevels = 1, .ArraySize = 1, .Format = format, .SampleDesc = { 1, 0 }, .BindFlags = D3D11_BIND_SHADER_RESOURCE };
    D3D11_SUBRESOURCE_DATA init = { .pSysMem = data, .SysMemPitch = pitch };
    if (FAILED(g->dev->lpVtbl->CreateTexture2D(g->dev, &d, data ? &init : NULL, tex))) return false;
    return SUCCEEDED(g->dev->lpVtbl->CreateShaderResourceView(g->dev, (ID3D11Resource *)*tex, NULL, srv));
}

static ID3D11Buffer *buffer_make(RnGfx *g, uint32_t bytes, uint32_t bind) {
    D3D11_BUFFER_DESC d = { .ByteWidth = bytes, .Usage = D3D11_USAGE_DYNAMIC, .BindFlags = bind, .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE };
    ID3D11Buffer *b = NULL;
    g->dev->lpVtbl->CreateBuffer(g->dev, &d, NULL, &b);
    return b;
}

static void buffer_write(RnGfx *g, ID3D11Buffer *b, const void *data, size_t bytes) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g->ctx->lpVtbl->Map(g->ctx, (ID3D11Resource *)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, data, bytes);
    g->ctx->lpVtbl->Unmap(g->ctx, (ID3D11Resource *)b, 0);
}

static HRESULT error;

static bool window_target(RnGfx *g) {
    Target *t = &g->window;
    DROP(t->rtv); DROP(t->tex);
    if (FAILED(g->chain->lpVtbl->GetBuffer(g->chain, 0, &IID_ID3D11Texture2D, (void **)&t->tex))) return false;
    t->w = g->w; t->h = g->h;
    return SUCCEEDED(g->dev->lpVtbl->CreateRenderTargetView(g->dev, (ID3D11Resource *)t->tex, NULL, &t->rtv));
}

static bool swapchain_make(RnGfx *g, HWND hwnd) {
    IDXGIDevice1 *dxgi = NULL; IDXGIAdapter *adapter = NULL; IDXGIFactory2 *factory = NULL;
    bool ok = false;
    if (FAILED(g->dev->lpVtbl->QueryInterface(g->dev, &IID_IDXGIDevice1, (void **)&dxgi))) goto done;
    dxgi->lpVtbl->SetMaximumFrameLatency(dxgi, 1);
    if (FAILED(dxgi->lpVtbl->GetAdapter(dxgi, &adapter))) goto done;
    if (FAILED(adapter->lpVtbl->GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory))) goto done;
    DXGI_SWAP_CHAIN_DESC1 d = { .Width = g->w, .Height = g->h, .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc = { 1, 0 },
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
        .AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED };
    if (rn_wine()) {
        // It has no DirectComposition: the window itself is drawn on, and nothing shows through it.
        d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        error = factory->lpVtbl->CreateSwapChainForHwnd(factory, (IUnknown *)g->dev, hwnd, &d, NULL, NULL, &g->chain);
        ok = SUCCEEDED(error);
        goto done;
    }
    if (FAILED(factory->lpVtbl->CreateSwapChainForComposition(factory, (IUnknown *)g->dev, &d, NULL, &g->chain))) goto done;
    if (FAILED(DCompositionCreateDevice((IUnknown *)dxgi, &IID_DcDevice, (void **)&g->comp))) goto done;
    if (FAILED(g->comp->lpVtbl->CreateTargetForHwnd(g->comp, hwnd, TRUE, &g->comp_target))) goto done;
    if (FAILED(g->comp->lpVtbl->CreateVisual(g->comp, &g->visual))) goto done;
    g->visual->lpVtbl->SetContent(g->visual, (IUnknown *)g->chain);
    g->comp_target->lpVtbl->SetRoot(g->comp_target, g->visual);
    ok = SUCCEEDED(g->comp->lpVtbl->Commit(g->comp));
done:
    DROP(factory); DROP(adapter); DROP(dxgi);
    return ok;
}

static bool pipeline_make(RnGfx *g) {
    ID3D11Device *d = g->dev;
    bool ok = SUCCEEDED(d->lpVtbl->CreateVertexShader(d, uber_vs, sizeof uber_vs, NULL, &g->uber_vs))
        && SUCCEEDED(d->lpVtbl->CreatePixelShader(d, uber_fs, sizeof uber_fs, NULL, &g->uber_fs));
    D3D11_INPUT_ELEMENT_DESC in[8];
    for (uint32_t i = 0; i < 8; i++)
        in[i] = (D3D11_INPUT_ELEMENT_DESC){ "LOC", i, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, i * 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 };
    ok = ok && SUCCEEDED(d->lpVtbl->CreateInputLayout(d, in, 8, uber_vs, sizeof uber_vs, &g->layout));
    D3D11_BLEND_DESC b = { 0 };
    b.RenderTarget[0] = (D3D11_RENDER_TARGET_BLEND_DESC){ TRUE, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
        D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
    ok = ok && SUCCEEDED(d->lpVtbl->CreateBlendState(d, &b, &g->over));
    b.RenderTarget[0].BlendEnable = FALSE;
    ok = ok && SUCCEEDED(d->lpVtbl->CreateBlendState(d, &b, &g->replace));
    D3D11_RASTERIZER_DESC r = { .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE, .ScissorEnable = TRUE };
    ok = ok && SUCCEEDED(d->lpVtbl->CreateRasterizerState(d, &r, &g->raster));
    D3D11_SAMPLER_DESC s = { .Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, .AddressU = D3D11_TEXTURE_ADDRESS_WRAP, .AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = 32.0f };
    ok = ok && SUCCEEDED(d->lpVtbl->CreateSamplerState(d, &s, &g->repeat));
    s.AddressU = s.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    ok = ok && SUCCEEDED(d->lpVtbl->CreateSamplerState(d, &s, &g->clamp));
    g->view = buffer_make(g, 16, D3D11_BIND_CONSTANT_BUFFER);
    g->quad = buffer_make(g, sizeof(RnInstance), D3D11_BIND_VERTEX_BUFFER);
    return ok && g->view && g->quad;
}

static struct { HANDLE thread; ID3D11Device *dev; ID3D11DeviceContext *ctx; } early;

uint32_t rn_gfx_error(void) { return (uint32_t)error; }

static DWORD WINAPI device_make(void *unused) {
    static const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    static const D3D_DRIVER_TYPE drivers[] = { D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP };
    for (int i = 0; i < 2 && !early.dev; i++)
        error = D3D11CreateDevice(NULL, drivers[i], NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS, want, 2, D3D11_SDK_VERSION, &early.dev, NULL, &early.ctx);
    return 0;
}

// Loading the driver is most of what the first picture waits for, so it goes on beside the rest.
void rn_gfx_warm(void) { early.thread = CreateThread(NULL, 0, device_make, NULL, 0, NULL); }

uint64_t rn_gfx_create(uint64_t hwnd, uint32_t w, uint32_t h) {
    RnGfx *g = calloc(1, sizeof *g);
    if (!g) return 0;
    g->w = w; g->h = h;
    if (early.thread) { WaitForSingleObject(early.thread, INFINITE); CloseHandle(early.thread); early.thread = NULL; }
    else device_make(NULL);
    g->dev = early.dev; g->ctx = early.ctx;
    early.dev = NULL; early.ctx = NULL;
    if (!g->dev || !pipeline_make(g) || !swapchain_make(g, (HWND)(uintptr_t)hwnd) || !window_target(g)) {
        rn_gfx_destroy((uint64_t)(uintptr_t)g);
        return 0;
    }
    return (uint64_t)(uintptr_t)g;
}

uint32_t rn_gfx_card(uint64_t gfx, uint16_t *out, uint64_t cap) {
    RnGfx *g = (RnGfx *)(uintptr_t)gfx;
    IDXGIDevice1 *dxgi = NULL; IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC d = { 0 };
    if (g && SUCCEEDED(g->dev->lpVtbl->QueryInterface(g->dev, &IID_IDXGIDevice1, (void **)&dxgi)) && SUCCEEDED(dxgi->lpVtbl->GetAdapter(dxgi, &adapter)))
        adapter->lpVtbl->GetDesc(adapter, &d);
    DROP(adapter); DROP(dxgi);
    lstrcpynW(out, d.Description, (int)cap);
    return (uint32_t)lstrlenW(out);
}

static void target_drop(Target *t) { DROP(t->rtv); DROP(t->srv); DROP(t->tex); t->w = t->h = 0; }

void rn_gfx_destroy(uint64_t gfx) {
    RnGfx *g = (RnGfx *)(uintptr_t)gfx;
    if (!g) return;
    if (g->ctx) g->ctx->lpVtbl->ClearState(g->ctx);
    target_drop(&g->window); target_drop(&g->scene);
    for (int i = 0; i < DEPTH; i++) target_drop(&g->layers[i]);
    for (int i = 0; i < PAGES; i++) { DROP(g->atlas_srv[i]); DROP(g->atlas[i]); }
    for (int i = 0; i < RN_IMAGES; i++) { DROP(g->image_srv[i]); DROP(g->image[i]); }
    flame_drop(&g->flame);
    DROP(g->noise_srv); DROP(g->noise); DROP(g->wood_srv); DROP(g->wood);
    DROP(g->view); DROP(g->torch); DROP(g->quad); DROP(g->list);
    DROP(g->repeat); DROP(g->clamp); DROP(g->raster); DROP(g->over); DROP(g->replace);
    DROP(g->uber_vs); DROP(g->uber_fs); DROP(g->torch_vs); DROP(g->torch_main); DROP(g->torch_ignite); DROP(g->mote_vs); DROP(g->mote_fs); DROP(g->layout);
    DROP(g->visual); DROP(g->comp_target); DROP(g->comp); DROP(g->chain); DROP(g->ctx); DROP(g->dev);
    free(g);
    // Nothing is drawn while the window is hidden: what it used goes back to the system.
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

uint32_t rn_gfx_resize(uint64_t gfx, uint32_t w, uint32_t h) {
    RnGfx *g = (RnGfx *)(uintptr_t)gfx;
    if (!g || !w || !h) return 0;
    if (g->w == w && g->h == h) return 1;
    g->w = w; g->h = h;
    if (g->chain) {
        g->ctx->lpVtbl->OMSetRenderTargets(g->ctx, 0, NULL, NULL);
        target_drop(&g->window);
        if (FAILED(g->chain->lpVtbl->ResizeBuffers(g->chain, 0, w, h, DXGI_FORMAT_UNKNOWN, 0))) return 0;
    }
    return window_target(g);
}

uint32_t rn_gfx_glyph(uint64_t gfx, uint32_t page, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *texels) {
    RnGfx *g = (RnGfx *)(uintptr_t)gfx;
    if (!g || page >= PAGES || x + w > RN_ATLAS_SIZE || y + h > RN_ATLAS_SIZE || !w || !h) return 0;
    if (!g->atlas[page] && !texture_make(g, RN_ATLAS_SIZE, RN_ATLAS_SIZE, DXGI_FORMAT_R8_UNORM, NULL, 0, &g->atlas[page], &g->atlas_srv[page])) return 0;
    D3D11_BOX box = { x, y, 0, x + w, y + h, 1 };
    g->ctx->lpVtbl->UpdateSubresource(g->ctx, (ID3D11Resource *)g->atlas[page], 0, &box, texels, w, 0);
    return 1;
}

// Premultiplied RGBA for a slot; none empties it.
uint32_t rn_gfx_image(uint64_t gfx, uint32_t slot, uint32_t w, uint32_t h, const uint8_t *rgba) {
    RnGfx *g = (RnGfx *)(uintptr_t)gfx;
    if (!g || slot >= RN_IMAGES) return 0;
    if (!w || !h) { DROP(g->image_srv[slot]); DROP(g->image[slot]); return 1; }
    return texture_make(g, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, rgba, w * 4, &g->image[slot], &g->image_srv[slot]);
}

uint32_t rn_gfx_torch_luts(uint64_t gfx, const uint8_t *noise, const uint8_t *wood) {
    RnGfx *g = (RnGfx *)(uintptr_t)gfx;
    if (!g) return 0;
    ID3D11Device *d = g->dev;
    if (!g->torch) g->torch = buffer_make(g, TORCH_FLOATS * sizeof(float), D3D11_BIND_CONSTANT_BUFFER);
    return g->torch
        && texture_make(g, 256, 256, DXGI_FORMAT_R8_UNORM, noise, 256, &g->noise, &g->noise_srv)
        && texture_make(g, 512, 256, DXGI_FORMAT_R8G8B8A8_UNORM, wood, 2048, &g->wood, &g->wood_srv)
        && (g->torch_vs || SUCCEEDED(d->lpVtbl->CreateVertexShader(d, torch_vs_main, sizeof torch_vs_main, NULL, &g->torch_vs)))
        && (g->torch_main || SUCCEEDED(d->lpVtbl->CreatePixelShader(d, torch_fs_main, sizeof torch_fs_main, NULL, &g->torch_main)))
        && (g->torch_ignite || SUCCEEDED(d->lpVtbl->CreatePixelShader(d, torch_fs_ignite, sizeof torch_fs_ignite, NULL, &g->torch_ignite)))
        && (g->mote_vs || SUCCEEDED(d->lpVtbl->CreateVertexShader(d, torch_vs_mote, sizeof torch_vs_mote, NULL, &g->mote_vs)))
        && (g->mote_fs || SUCCEEDED(d->lpVtbl->CreatePixelShader(d, torch_fs_mote, sizeof torch_fs_mote, NULL, &g->mote_fs)))
        && (g->flame.made || flame_make(d, &g->flame));
}

static void bind_target(RnGfx *g, ID3D11RenderTargetView *rtv, Place at) {
    ID3D11DeviceContext *c = g->ctx;
    D3D11_VIEWPORT v = { 0, 0, (float)at.w, (float)at.h, 0, 1 };
    float view[4] = { at.x, at.y, (float)at.w, (float)at.h };
    c->lpVtbl->OMSetRenderTargets(c, 1, &rtv, NULL);
    c->lpVtbl->RSSetViewports(c, 1, &v);
    buffer_write(g, g->view, view, sizeof view);
}

static void bind_uber(RnGfx *g) {
    ID3D11DeviceContext *c = g->ctx;
    c->lpVtbl->IASetInputLayout(c, g->layout);
    c->lpVtbl->IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    c->lpVtbl->VSSetShader(c, g->uber_vs, NULL, 0);
    c->lpVtbl->PSSetShader(c, g->uber_fs, NULL, 0);
    c->lpVtbl->VSSetConstantBuffers(c, 0, 1, &g->view);
    c->lpVtbl->PSSetConstantBuffers(c, 0, 1, &g->view);
    c->lpVtbl->PSSetSamplers(c, 1, 1, &g->clamp);
    c->lpVtbl->OMSetBlendState(c, g->over, NULL, ~0u);
    g->page = g->picture = NULL;
}

static void bind_list(RnGfx *g) {
    uint32_t stride = sizeof(RnInstance), offset = 0;
    g->ctx->lpVtbl->IASetVertexBuffers(g->ctx, 0, 1, &g->list, &stride, &offset);
    g->picture = NULL;
}

// Instances a..b, split where the glyph page or the picture changes. A page is the whole part of
// uv.y / page size; the uploaded copy already has it taken off.
static void draw_plain(RnGfx *g, uint32_t a, uint32_t b) {
    ID3D11DeviceContext *c = g->ctx;
    uint32_t from = a;
    for (uint32_t i = a; i < b; i++) {
        const RnInstance *it = &g->items[i];
        bool glyph = it->params[1] == KIND_GLYPH;
        if (!glyph && it->params[1] != KIND_IMAGE) continue;
        uint32_t n = glyph ? (uint32_t)it->uv[1] / RN_ATLAS_SIZE : (uint32_t)it->params[2];
        if (n >= (glyph ? PAGES : RN_IMAGES)) continue;
        ID3D11ShaderResourceView *want = glyph ? g->atlas_srv[n] : g->image_srv[n], **bound = glyph ? &g->page : &g->picture;
        if (want == *bound) continue;
        if (i > from) { c->lpVtbl->DrawInstanced(c, 4, i - from, 0, from); from = i; }
        *bound = want;
        c->lpVtbl->PSSetShaderResources(c, glyph ? 1 : 2, 1, &want);
    }
    if (b > from) c->lpVtbl->DrawInstanced(c, 4, b - from, 0, from);
}

static void bind_torch(RnGfx *g, ID3D11PixelShader *fs) {
    ID3D11DeviceContext *c = g->ctx;
    ID3D11ShaderResourceView *fire[2] = { g->flame.look.srv, g->flame.motes.srv };
    ID3D11SamplerState *samplers[2] = { g->repeat, g->clamp };
    c->lpVtbl->IASetInputLayout(c, NULL);
    c->lpVtbl->IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->lpVtbl->VSSetShader(c, g->torch_vs, NULL, 0);
    c->lpVtbl->PSSetShader(c, fs, NULL, 0);
    c->lpVtbl->VSSetConstantBuffers(c, 0, 1, &g->torch);
    c->lpVtbl->PSSetConstantBuffers(c, 0, 1, &g->torch);
    c->lpVtbl->VSSetShaderResources(c, 5, 2, fire);
    c->lpVtbl->PSSetShaderResources(c, 5, 1, fire);
    c->lpVtbl->PSSetSamplers(c, 0, 2, samplers);
}

static void draw_motes(RnGfx *g) {
    ID3D11DeviceContext *c = g->ctx;
    c->lpVtbl->IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    c->lpVtbl->VSSetShader(c, g->mote_vs, NULL, 0);
    c->lpVtbl->PSSetShader(c, g->mote_fs, NULL, 0);
    c->lpVtbl->OMSetBlendState(c, g->over, NULL, ~0u);
    c->lpVtbl->DrawInstanced(c, 4, 256, 0, 0);
}

// The fire is a compute target too, so no stage may still be reading it when it burns on.
static void unbind_torch(RnGfx *g) {
    ID3D11ShaderResourceView *none[6] = { 0 };
    g->ctx->lpVtbl->VSSetShaderResources(g->ctx, 5, 2, none);
    g->ctx->lpVtbl->PSSetShaderResources(g->ctx, 1, 5, none);
}

static void draw_torch(RnGfx *g) {
    ID3D11DeviceContext *c = g->ctx;
    ID3D11ShaderResourceView *views[2] = { g->noise_srv, g->wood_srv };
    bind_torch(g, g->torch_main);
    c->lpVtbl->PSSetShaderResources(c, 1, 2, views);
    c->lpVtbl->Draw(c, 3, 0);
    if (!g->motes_over) draw_motes(g);
    unbind_torch(g);
    bind_uber(g);
    bind_list(g);
}

static uint32_t layer_end(RnGfx *g, uint32_t begin, uint32_t limit) {
    uint32_t depth = 0;
    for (uint32_t i = begin; i < limit; i++) {
        if (g->items[i].params[1] == KIND_LAYER) depth++;
        else if (g->items[i].params[1] == KIND_LAYER_END && --depth == 0) return i;
    }
    return limit;
}

// A clip of whole pixels with square corners and no fade is a scissor, so an opaque group under
// one draws straight into its parent.
static bool draws_inline(const RnInstance *l) {
    if (l->fill[3] < 1.0f || l->fade[0] != 0.0f || l->fade[3] != 0.0f) return false;
    for (int i = 0; i < 4; i++) if (fabsf(l->clip[i] - roundf(l->clip[i])) >= 1e-3f) return false;
    return true;
}

static int32_t clampi(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

static void draw_range(RnGfx *g, uint32_t a, uint32_t b, ID3D11RenderTargetView *rtv, Place at, bool layer, D3D11_RECT scissor, uint32_t depth) {
    ID3D11DeviceContext *c = g->ctx;
    uint32_t cursor = a;
    c->lpVtbl->RSSetScissorRects(c, 1, &scissor);
    for (uint32_t i = a; i < b; i++) {
        const RnInstance *l = &g->items[i];
        if (l->params[1] == KIND_EFFECT) {
            draw_plain(g, cursor, i);
            cursor = i + 1;
            if (g->torch_on && !layer) draw_torch(g);
            continue;
        }
        if (l->params[1] != KIND_LAYER) continue;
        draw_plain(g, cursor, i);
        uint32_t end = layer_end(g, i, b);
        cursor = end + 1;
        // The part of the group that can show, in window pixels.
        int32_t x0 = clampi((int32_t)floorf(l->clip[0]), (int32_t)at.x + scissor.left, (int32_t)at.x + scissor.right);
        int32_t y0 = clampi((int32_t)floorf(l->clip[1]), (int32_t)at.y + scissor.top, (int32_t)at.y + scissor.bottom);
        int32_t x1 = clampi((int32_t)ceilf(l->clip[2]), (int32_t)at.x + scissor.left, (int32_t)at.x + scissor.right);
        int32_t y1 = clampi((int32_t)ceilf(l->clip[3]), (int32_t)at.y + scissor.top, (int32_t)at.y + scissor.bottom);
        if (l->fill[3] > 0.0f && x1 > x0 && y1 > y0) {
            if (draws_inline(l) || depth >= DEPTH) {
                D3D11_RECT inner = { x0 - (int32_t)at.x, y0 - (int32_t)at.y, x1 - (int32_t)at.x, y1 - (int32_t)at.y };
                draw_range(g, i + 1, end, rtv, at, layer, inner, depth);
                c->lpVtbl->RSSetScissorRects(c, 1, &scissor);
            } else {
                Target *t = &g->layers[depth];
                if (g->deepest <= depth) g->deepest = depth + 1;
                uint32_t w = (uint32_t)(x1 - x0), h = (uint32_t)(y1 - y0);
                // Whole 64 px buckets, so a group that grows a little keeps its texture.
                uint32_t bw = (w + 63) & ~63u, bh = (h + 63) & ~63u;
                if (t->w > bw) bw = t->w;
                if (t->h > bh) bh = t->h;
                if (target_make(g, t, bw, bh, DXGI_FORMAT_R8G8B8A8_UNORM)) {
                    static const float none[4] = { 0 };
                    ID3D11ShaderResourceView *null_srv = NULL;
                    Place place = { (float)x0, (float)y0, w, h };
                    D3D11_RECT all = { 0, 0, (LONG)w, (LONG)h };
                    c->lpVtbl->PSSetShaderResources(c, 2, 1, &null_srv);
                    c->lpVtbl->ClearRenderTargetView(c, t->rtv, none);
                    bind_target(g, t->rtv, place);
                    bind_list(g);
                    draw_range(g, i + 1, end, t->rtv, place, true, all, depth + 1);
                    RnInstance q = { .rect = { (float)x0, (float)y0, (float)w, (float)h }, .fill = { 0, 0, 0, l->fill[3] }, .params = { 0, KIND_LAYER, 0, 0 } };
                    memcpy(q.clip, l->clip, sizeof q.clip);
                    memcpy(q.fade, l->fade, sizeof q.fade);
                    buffer_write(g, g->quad, &q, sizeof q);
                    bind_target(g, rtv, at);
                    c->lpVtbl->RSSetScissorRects(c, 1, &scissor);
                    uint32_t stride = sizeof(RnInstance), offset = 0;
                    c->lpVtbl->IASetVertexBuffers(c, 0, 1, &g->quad, &stride, &offset);
                    c->lpVtbl->PSSetShaderResources(c, 2, 1, &t->srv);
                    c->lpVtbl->DrawInstanced(c, 4, 1, 0, 0);
                    bind_list(g);
                }
            }
        }
        i = end;
    }
    if (cursor < b) draw_plain(g, cursor, b);
}

static bool list_upload(RnGfx *g) {
    if (g->count > g->list_cap || !g->list) {
        DROP(g->list);
        g->list_cap = g->count < 1024 ? 1024 : g->count + g->count / 2;
        g->list = buffer_make(g, g->list_cap * sizeof(RnInstance), D3D11_BIND_VERTEX_BUFFER);
        if (!g->list) { g->list_cap = 0; return false; }
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g->ctx->lpVtbl->Map(g->ctx, (ID3D11Resource *)g->list, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    RnInstance *out = m.pData;
    memcpy(out, g->items, g->count * sizeof *out);
    for (uint32_t i = 0; i < g->count; i++)
        if (g->items[i].params[1] == KIND_GLYPH && g->items[i].uv[1] >= RN_ATLAS_SIZE)
            out[i].uv[1] = (float)((uint32_t)g->items[i].uv[1] % RN_ATLAS_SIZE);
    g->ctx->lpVtbl->Unmap(g->ctx, (ID3D11Resource *)g->list, 0);
    return true;
}

// How many times the screen refreshes for each calm frame.
static UINT turns(RnGfx *g) {
    if (g->frames++ % 120 == 0) {
        DWM_TIMING_INFO t = { .cbSize = sizeof t };
        float rate = SUCCEEDED(DwmGetCompositionTimingInfo(NULL, &t)) && t.rateRefresh.uiDenominator ? (float)t.rateRefresh.uiNumerator / (float)t.rateRefresh.uiDenominator : 60.0f;
        g->turns = rate < 90.0f ? 1 : rate > 210.0f ? 4 : (UINT)(rate / 60.0f);
    }
    return g->turns;
}

// Draws one frame. `torch` is the torch's uniform block (empty: no torch); `post` runs its
// second pass over the finished scene; `calm` keeps to about 60 frames a second, evenly spaced on
// any screen. Returns 0 when the device is lost.
uint32_t rn_gfx_frame(uint64_t gfx, const RnInstance *list, uint32_t count, const float *torch, uint32_t torch_floats, uint32_t post, uint32_t calm) {
    RnGfx *g = (RnGfx *)(uintptr_t)gfx;
    if (!g || !g->window.rtv) return 0;
    ID3D11DeviceContext *c = g->ctx;
    static const float none[4] = { 0 };
    g->items = list; g->count = count;
    g->torch_on = torch_floats && g->flame.made;
    post = post && g->torch_on;
    if (count && !list_upload(g)) return 0;
    if (g->torch_on) {
        float block[TORCH_FLOATS] = { 0 };
        memcpy(block, torch, (torch_floats < TORCH_FLOATS ? torch_floats : TORCH_FLOATS) * sizeof(float));
        buffer_write(g, g->torch, block, sizeof block);
        flame_burn(c, &g->flame, g->torch, g->noise_srv, (ID3D11SamplerState *[2]){ g->repeat, g->clamp }, block);
        // While it is being lit, sparks fly in front of everything.
        g->motes_over = post && block[7] < 0.999f;
    }
    if (post) { if (!target_make(g, &g->scene, g->w, g->h, g->chain ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM)) return 0; }
    else target_drop(&g->scene);
    ID3D11RenderTargetView *into = post ? g->scene.rtv : g->window.rtv;
    Place all = { 0, 0, g->w, g->h };
    D3D11_RECT whole = { 0, 0, (LONG)g->w, (LONG)g->h };
    c->lpVtbl->RSSetState(c, g->raster);
    c->lpVtbl->ClearRenderTargetView(c, into, none);
    bind_target(g, into, all);
    bind_uber(g);
    bind_list(g);
    g->deepest = 0;
    draw_range(g, 0, count, into, all, false, whole, 0);
    for (uint32_t i = g->deepest; i < DEPTH; i++) target_drop(&g->layers[i]);
    if (post) {
        bind_target(g, g->window.rtv, all);
        c->lpVtbl->RSSetScissorRects(c, 1, &whole);
        c->lpVtbl->ClearRenderTargetView(c, g->window.rtv, none);
        ID3D11ShaderResourceView *views[4] = { g->noise_srv, g->wood_srv, g->scene.srv, g->image_srv[RN_TORCH_SEAL] };
        c->lpVtbl->OMSetBlendState(c, g->replace, NULL, ~0u);
        bind_torch(g, g->torch_ignite);
        c->lpVtbl->PSSetShaderResources(c, 1, 4, views);
        c->lpVtbl->Draw(c, 3, 0);
        if (g->motes_over) draw_motes(g);
        unbind_torch(g);
    }
    HRESULT hr = g->chain->lpVtbl->Present(g->chain, calm ? turns(g) : 1, 0);
    // Presenting is what waits between frames, and with the screen off it may not.
    LARGE_INTEGER now, rate;
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&rate);
    if (calm && (now.QuadPart - g->shown) * 250 < rate.QuadPart) Sleep(16);
    g->shown = now.QuadPart;
    return hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET;
}
