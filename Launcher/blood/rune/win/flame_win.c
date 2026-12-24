#include "flame_win.h"
#include <math.h>
#include <stdint.h>
#include <string.h>

static const uint8_t carry[] = {
#embed "shaders/flame_carry.cso"
};
static const uint8_t twist[] = {
#embed "shaders/flame_twist.cso"
};
static const uint8_t spread[] = {
#embed "shaders/flame_spread.cso"
};
static const uint8_t press_even[] = {
#embed "shaders/flame_press_even.cso"
};
static const uint8_t press_odd[] = {
#embed "shaders/flame_press_odd.cso"
};
static const uint8_t ease[] = {
#embed "shaders/flame_ease.cso"
};
static const uint8_t glow[] = {
#embed "shaders/flame_glow.cso"
};
static const uint8_t drift[] = {
#embed "shaders/flame_drift.cso"
};

#define DROP(p) do { if (p) { (p)->lpVtbl->Release(p); (p) = NULL; } } while (0)

enum { WIDE = 256, TALL = 384, MOTES = 256, ROUNDS = 4, MOST_STEPS = 6 };
enum { CARRY, TWIST, SPREAD, PRESS_EVEN, PRESS_ODD, EASE, GLOW, DRIFT, PASSES };
// Where things are in the torch's block.
enum { TURNED = 12, ELAPSED = 14, WARM = 15, POSE = 19, MOTE_COUNT = 24, MOTE_SPEED = 25 };

typedef struct { float h, time, fade_tint, mote_from, born, born_speed, idle[2]; } Step;

static void field_drop(Field *f) { DROP(f->uav); DROP(f->srv); DROP(f->res); }

static bool field_make(ID3D11Device *d, Field *f, DXGI_FORMAT format, bool mips) {
    D3D11_TEXTURE2D_DESC t = { .Width = WIDE, .Height = TALL, .MipLevels = mips ? 0 : 1, .ArraySize = 1, .Format = format, .SampleDesc = { 1, 0 },
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | (mips ? D3D11_BIND_RENDER_TARGET : 0), .MiscFlags = mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0 };
    return SUCCEEDED(d->lpVtbl->CreateTexture2D(d, &t, NULL, (ID3D11Texture2D **)&f->res))
        && SUCCEEDED(d->lpVtbl->CreateShaderResourceView(d, f->res, NULL, &f->srv))
        && SUCCEEDED(d->lpVtbl->CreateUnorderedAccessView(d, f->res, NULL, &f->uav));
}

static bool motes_make(ID3D11Device *d, Field *f) {
    D3D11_BUFFER_DESC b = { .ByteWidth = MOTES * 32, .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, .StructureByteStride = 32 };
    return SUCCEEDED(d->lpVtbl->CreateBuffer(d, &b, NULL, (ID3D11Buffer **)&f->res))
        && SUCCEEDED(d->lpVtbl->CreateShaderResourceView(d, f->res, NULL, &f->srv))
        && SUCCEEDED(d->lpVtbl->CreateUnorderedAccessView(d, f->res, NULL, &f->uav));
}

void flame_drop(Flame *f) {
    for (int i = 0; i < 2; i++) { field_drop(&f->flow[i]); field_drop(&f->gas[i]); }
    field_drop(&f->force); field_drop(&f->source); field_drop(&f->look); field_drop(&f->motes);
    for (int i = 0; i < PASSES; i++) DROP(f->pass[i]);
    DROP(f->step);
    memset(f, 0, sizeof *f);
}

bool flame_make(ID3D11Device *d, Flame *f) {
    static const struct { const uint8_t *code; size_t size; } passes[PASSES] = {
        { carry, sizeof carry }, { twist, sizeof twist }, { spread, sizeof spread }, { press_even, sizeof press_even }, { press_odd, sizeof press_odd }, { ease, sizeof ease }, { glow, sizeof glow }, { drift, sizeof drift },
    };
    flame_drop(f);
    bool ok = field_make(d, &f->force, DXGI_FORMAT_R32_FLOAT, false) && field_make(d, &f->source, DXGI_FORMAT_R16_FLOAT, false) && field_make(d, &f->look, DXGI_FORMAT_R16G16B16A16_FLOAT, true) && motes_make(d, &f->motes);
    for (int i = 0; i < 2 && ok; i++)
        ok = field_make(d, &f->flow[i], DXGI_FORMAT_R16G16_FLOAT, false) && field_make(d, &f->gas[i], DXGI_FORMAT_R16G16B16A16_FLOAT, false);
    for (int i = 0; i < PASSES && ok; i++) ok = SUCCEEDED(d->lpVtbl->CreateComputeShader(d, passes[i].code, passes[i].size, NULL, &f->pass[i]));
    D3D11_BUFFER_DESC b = { .ByteWidth = sizeof(Step), .Usage = D3D11_USAGE_DEFAULT, .BindFlags = D3D11_BIND_CONSTANT_BUFFER };
    ok = ok && SUCCEEDED(d->lpVtbl->CreateBuffer(d, &b, NULL, &f->step));
    if (!ok) flame_drop(f);
    f->made = ok;
    return ok;
}

// Runs a pass that writes one field, or two that follow each other in the register order.
static void run(ID3D11DeviceContext *c, Flame *f, int pass, ID3D11ShaderResourceView *const in[4], UINT slot, UINT outs, ID3D11UnorderedAccessView *const out[2]) {
    static ID3D11ShaderResourceView *const no_in[4] = { 0 };
    static ID3D11UnorderedAccessView *const no_out[2] = { 0 };
    c->lpVtbl->CSSetShader(c, f->pass[pass], NULL, 0);
    c->lpVtbl->CSSetShaderResources(c, 0, 4, in);
    c->lpVtbl->CSSetUnorderedAccessViews(c, slot, outs, out, NULL);
    if (pass == DRIFT) c->lpVtbl->Dispatch(c, MOTES / 64, 1, 1); else c->lpVtbl->Dispatch(c, pass == PRESS_EVEN || pass == PRESS_ODD ? WIDE / 16 : WIDE / 8, TALL / 8, 1);
    c->lpVtbl->CSSetUnorderedAccessViews(c, slot, outs, no_out, NULL);
    c->lpVtbl->CSSetShaderResources(c, 0, 4, no_in);
}

static void swap(Field f[2]) { Field t = f[0]; f[0] = f[1]; f[1] = t; }

static void move(ID3D11DeviceContext *c, Flame *f, Step s) {
    f->time += s.h;
    s.time = f->time;
    s.mote_from = f->cursor;
    f->cursor = fmodf(f->cursor + s.born, MOTES);
    c->lpVtbl->UpdateSubresource(c, (ID3D11Resource *)f->step, 0, NULL, &s, 0, 0);
    run(c, f, CARRY, (ID3D11ShaderResourceView *[4]){ f->flow[0].srv, f->gas[0].srv }, 0, 2, (ID3D11UnorderedAccessView *[2]){ f->flow[1].uav, f->gas[1].uav });
    swap(f->flow); swap(f->gas);
    run(c, f, TWIST, (ID3D11ShaderResourceView *[4]){ f->flow[0].srv, f->gas[0].srv }, 0, 1, &f->flow[1].uav);
    swap(f->flow);
    run(c, f, SPREAD, (ID3D11ShaderResourceView *[4]){ f->flow[0].srv, f->gas[0].srv }, 2, 1, &f->source.uav);
    for (int i = 0; i < ROUNDS * 2; i++) run(c, f, i % 2 ? PRESS_ODD : PRESS_EVEN, (ID3D11ShaderResourceView *[4]){ NULL, NULL, NULL, f->source.srv }, 2, 1, &f->force.uav);
    run(c, f, EASE, (ID3D11ShaderResourceView *[4]){ f->flow[0].srv, NULL, f->force.srv }, 0, 1, &f->flow[1].uav);
    swap(f->flow);
    run(c, f, DRIFT, (ID3D11ShaderResourceView *[4]){ f->flow[0].srv }, 3, 1, &f->motes.uav);
}

void flame_burn(ID3D11DeviceContext *c, Flame *f, ID3D11Buffer *block, ID3D11ShaderResourceView *noise, ID3D11SamplerState *const samplers[2], const float *torch) {
    // A torch that keeps still shows one moment of its fire, worked out when it changes.
    bool anew = !f->burning || (torch[POSE] != 0 && torch[POSE] != f->pose);
    int steps = anew ? (int)torch[WARM] : (int)ceilf(torch[ELAPSED] * 60.0f - 0.05f);
    float h = anew ? 1.0f / 60.0f : torch[ELAPSED] / (float)(steps > 0 ? steps : 1);
    if (!anew && steps > MOST_STEPS) steps = MOST_STEPS;
    if (anew) {
        static const float none[4] = { 0 };
        for (int i = 0; i < 2; i++) {
            c->lpVtbl->ClearUnorderedAccessViewFloat(c, f->flow[i].uav, none);
            c->lpVtbl->ClearUnorderedAccessViewFloat(c, f->gas[i].uav, none);
        }
        c->lpVtbl->ClearUnorderedAccessViewFloat(c, f->force.uav, none);
        c->lpVtbl->ClearUnorderedAccessViewUint(c, f->motes.uav, (const UINT[4]){ 0 });
        f->time = 0;
    } else if (steps <= 0) return;
    ID3D11Buffer *blocks[2] = { block, f->step };
    c->lpVtbl->CSSetConstantBuffers(c, 0, 2, blocks);
    c->lpVtbl->CSSetSamplers(c, 0, 2, samplers);
    c->lpVtbl->CSSetShaderResources(c, 4, 1, &noise);
    for (int i = 0; i < steps; i++) {
        bool first = i == 0 && !anew;
        move(c, f, (Step){ .h = h, .fade_tint = first && torch[TURNED] < f->turned, .born = first ? torch[MOTE_COUNT] : anew && i % 9 == 0, .born_speed = first ? torch[MOTE_SPEED] : 0 });
    }
    run(c, f, GLOW, (ID3D11ShaderResourceView *[4]){ NULL, f->gas[0].srv }, 1, 1, &f->look.uav);
    c->lpVtbl->GenerateMips(c, f->look.srv);
    f->turned = torch[TURNED];
    f->pose = torch[POSE];
    f->burning = true;
}
