#pragma once
#include <windows.h>
#include <d3d11_1.h>

typedef struct { ID3D11Resource *res; ID3D11ShaderResourceView *srv; ID3D11UnorderedAccessView *uav; } Field;

typedef struct {
    Field flow[2], gas[2], force, source, look, motes;
    ID3D11ComputeShader *pass[8];
    ID3D11Buffer *step;
    float time, turned, pose, cursor;
    bool made, burning;
} Flame;

bool flame_make(ID3D11Device *d, Flame *f);
void flame_drop(Flame *f);
// Moves the fire on by the time in `torch`, the torch's uniform block, already in `block`.
void flame_burn(ID3D11DeviceContext *c, Flame *f, ID3D11Buffer *block, ID3D11ShaderResourceView *noise, ID3D11SamplerState *const samplers[2], const float *torch);
