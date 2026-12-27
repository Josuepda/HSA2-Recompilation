/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Direct3D 11 Native Windows x64 Hardware Backend
 */
#define COBJMACROS
#define CINTERFACE
#define INITGUID
#include "hm2_gfx_internal.h"
#include <initguid.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char g_hlsl_src[] =
    "cbuffer CbPerDraw : register(b0) {\n"
    "    column_major float4x4 uMvp;\n"
    "};\n"
    "struct VSIn {\n"
    "    float3 pos : POSITION;\n"
    "    float2 uv  : TEXCOORD0;\n"
    "    float4 col : COLOR0;\n"
    "};\n"
    "struct PSIn {\n"
    "    float4 pos : SV_POSITION;\n"
    "    float2 uv  : TEXCOORD0;\n"
    "    float4 col : COLOR0;\n"
    "};\n"
    "Texture2D    uTex : register(t0);\n"
    "SamplerState uSmp : register(s0);\n"
    "PSIn VSMain(VSIn i) {\n"
    "    PSIn o;\n"
    "    o.pos = mul(uMvp, float4(i.pos, 1.0));\n"
    "    o.uv  = i.uv;\n"
    "    o.col = i.col;\n"
    "    return o;\n"
    "}\n"
    "float4 PSMain(PSIn i) : SV_TARGET {\n"
    "    return uTex.Sample(uSmp, i.uv) * i.col;\n"
    "}\n";

typedef struct D3DVert {
    float x, y, z;
    float u, v;
    float r, g, b, a;
} D3DVert;

#define D3D_MAX_TEX  4096
#define D3D_DYN_VMAX 65536

typedef struct D3D11State {
    ID3D11Device              *dev;
    ID3D11DeviceContext       *ctx;
    IDXGISwapChain            *swap;
    ID3D11RenderTargetView    *rtv;
    ID3D11DepthStencilView    *dsv;
    ID3D11DepthStencilState   *dss_3d;
    ID3D11DepthStencilState   *dss_2d;
    ID3D11RasterizerState     *rs_solid;
    ID3D11RasterizerState     *rs_wire;
    ID3D11BlendState          *bs_alpha;
    ID3D11SamplerState        *smp;
    ID3D11VertexShader        *vs;
    ID3D11PixelShader         *ps;
    ID3D11InputLayout         *il;
    ID3D11Buffer              *cb_mvp;
    ID3D11Buffer              *vb_dyn;
    ID3D11Texture2D           *texs[D3D_MAX_TEX];
    ID3D11ShaderResourceView  *srvs[D3D_MAX_TEX];
} D3D11State;

static bool d3d_create_targets(D3D11State *st, int w, int h) {
    ID3D11Texture2D *backbuf = NULL;
    if (FAILED(IDXGISwapChain_GetBuffer(st->swap, 0, &IID_ID3D11Texture2D, (void **)&backbuf))) return false;
    HRESULT hr = ID3D11Device_CreateRenderTargetView(st->dev, (ID3D11Resource *)backbuf, NULL, &st->rtv);
    ID3D11Texture2D_Release(backbuf);
    if (FAILED(hr)) return false;

    D3D11_TEXTURE2D_DESC ddesc;
    memset(&ddesc, 0, sizeof(ddesc));
    ddesc.Width              = (UINT)w;
    ddesc.Height             = (UINT)h;
    ddesc.MipLevels          = 1;
    ddesc.ArraySize          = 1;
    ddesc.Format             = DXGI_FORMAT_D24_UNORM_S8_UINT;
    ddesc.SampleDesc.Count   = 1;
    ddesc.Usage              = D3D11_USAGE_DEFAULT;
    ddesc.BindFlags          = D3D11_BIND_DEPTH_STENCIL;

    ID3D11Texture2D *depthtex = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(st->dev, &ddesc, NULL, &depthtex))) return false;
    hr = ID3D11Device_CreateDepthStencilView(st->dev, (ID3D11Resource *)depthtex, NULL, &st->dsv);
    ID3D11Texture2D_Release(depthtex);
    return SUCCEEDED(hr);
}

static bool d3d_init(Hm2Gfx *gfx) {
    D3D11State *st = (D3D11State *)calloc(1, sizeof(D3D11State));
    if (!st) return false;

    DXGI_SWAP_CHAIN_DESC sd;
    memset(&sd, 0, sizeof(sd));
    sd.BufferCount                        = 2;
    sd.BufferDesc.Width                   = (UINT)gfx->width;
    sd.BufferDesc.Height                  = (UINT)gfx->height;
    sd.BufferDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator   = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow                       = gfx->hwnd;
    sd.SampleDesc.Count                   = 1;
    sd.Windowed                           = TRUE;
    sd.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL fl_out;
    const D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, fls, 3,
        D3D11_SDK_VERSION, &sd, &st->swap, &st->dev, &fl_out, &st->ctx
    );
    if (FAILED(hr)) {
        free(st);
        return false;
    }

    /* Query GPU Adapter Description */
    IDXGIDevice *dxgi_dev = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(st->dev, &IID_IDXGIDevice, (void **)&dxgi_dev))) {
        IDXGIAdapter *adp = NULL;
        if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi_dev, &adp))) {
            DXGI_ADAPTER_DESC adesc;
            if (SUCCEEDED(IDXGIAdapter_GetDesc(adp, &adesc))) {
                char gpu_utf8[96] = {0};
                WideCharToMultiByte(CP_UTF8, 0, adesc.Description, -1, gpu_utf8, sizeof(gpu_utf8) - 1, NULL, NULL);
                snprintf(gfx->adapter_name, sizeof(gfx->adapter_name), "Direct3D 11 (%s)", gpu_utf8);
            }
            IDXGIAdapter_Release(adp);
        }
        IDXGIDevice_Release(dxgi_dev);
    }
    if (!gfx->adapter_name[0]) snprintf(gfx->adapter_name, sizeof(gfx->adapter_name), "Direct3D 11 Hardware");

    if (!d3d_create_targets(st, gfx->width, gfx->height)) {
        free(st);
        return false;
    }

    /* Compile HLSL Shaders */
    ID3DBlob *vs_blob = NULL, *ps_blob = NULL, *err_blob = NULL;
    if (FAILED(D3DCompile(g_hlsl_src, sizeof(g_hlsl_src) - 1, "hm2.hlsl", NULL, NULL, "VSMain", "vs_4_0", 0, 0, &vs_blob, &err_blob))) {
        if (err_blob) ID3D10Blob_Release(err_blob);
        free(st);
        return false;
    }
    if (FAILED(D3DCompile(g_hlsl_src, sizeof(g_hlsl_src) - 1, "hm2.hlsl", NULL, NULL, "PSMain", "ps_4_0", 0, 0, &ps_blob, &err_blob))) {
        if (err_blob) ID3D10Blob_Release(err_blob);
        ID3D10Blob_Release(vs_blob);
        free(st);
        return false;
    }

    ID3D11Device_CreateVertexShader(st->dev, ID3D10Blob_GetBufferPointer(vs_blob), ID3D10Blob_GetBufferSize(vs_blob), NULL, &st->vs);
    ID3D11Device_CreatePixelShader(st->dev,  ID3D10Blob_GetBufferPointer(ps_blob), ID3D10Blob_GetBufferSize(ps_blob), NULL, &st->ps);

    D3D11_INPUT_ELEMENT_DESC ied[3] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ID3D11Device_CreateInputLayout(st->dev, ied, 3, ID3D10Blob_GetBufferPointer(vs_blob), ID3D10Blob_GetBufferSize(vs_blob), &st->il);
    ID3D10Blob_Release(vs_blob);
    ID3D10Blob_Release(ps_blob);

    /* Constant Buffer & Dynamic Vertex Buffer */
    D3D11_BUFFER_DESC cbd = { sizeof(Hm2Mat4), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
    ID3D11Device_CreateBuffer(st->dev, &cbd, NULL, &st->cb_mvp);

    D3D11_BUFFER_DESC vbd = { D3D_DYN_VMAX * sizeof(D3DVert), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
    ID3D11Device_CreateBuffer(st->dev, &vbd, NULL, &st->vb_dyn);

    /* Pipeline States */
    D3D11_RASTERIZER_DESC rd;
    memset(&rd, 0, sizeof(rd));
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(st->dev, &rd, &st->rs_solid);
    rd.FillMode = D3D11_FILL_WIREFRAME;
    ID3D11Device_CreateRasterizerState(st->dev, &rd, &st->rs_wire);

    D3D11_DEPTH_STENCIL_DESC dsd;
    memset(&dsd, 0, sizeof(dsd));
    dsd.DepthEnable    = TRUE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dsd.DepthFunc      = D3D11_COMPARISON_LESS_EQUAL;
    ID3D11Device_CreateDepthStencilState(st->dev, &dsd, &st->dss_3d);
    dsd.DepthEnable    = FALSE;
    dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ID3D11Device_CreateDepthStencilState(st->dev, &dsd, &st->dss_2d);

    D3D11_BLEND_DESC bd;
    memset(&bd, 0, sizeof(bd));
    bd.RenderTarget[0].BlendEnable           = TRUE;
    bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(st->dev, &bd, &st->bs_alpha);

    D3D11_SAMPLER_DESC smpd;
    memset(&smpd, 0, sizeof(smpd));
    smpd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smpd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    smpd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    smpd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smpd.MaxLOD   = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(st->dev, &smpd, &st->smp);

    gfx->backend_data = st;
    return true;
}

static void d3d_shutdown(Hm2Gfx *gfx) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    if (!st) return;
    for (int i = 1; i < D3D_MAX_TEX; ++i) {
        if (st->srvs[i]) ID3D11ShaderResourceView_Release(st->srvs[i]);
        if (st->texs[i]) ID3D11Texture2D_Release(st->texs[i]);
    }
    if (st->smp)      ID3D11SamplerState_Release(st->smp);
    if (st->bs_alpha) ID3D11BlendState_Release(st->bs_alpha);
    if (st->dss_2d)   ID3D11DepthStencilState_Release(st->dss_2d);
    if (st->dss_3d)   ID3D11DepthStencilState_Release(st->dss_3d);
    if (st->rs_wire)  ID3D11RasterizerState_Release(st->rs_wire);
    if (st->rs_solid) ID3D11RasterizerState_Release(st->rs_solid);
    if (st->vb_dyn)   ID3D11Buffer_Release(st->vb_dyn);
    if (st->cb_mvp)   ID3D11Buffer_Release(st->cb_mvp);
    if (st->il)       ID3D11InputLayout_Release(st->il);
    if (st->ps)       ID3D11PixelShader_Release(st->ps);
    if (st->vs)       ID3D11VertexShader_Release(st->vs);
    if (st->dsv)      ID3D11DepthStencilView_Release(st->dsv);
    if (st->rtv)      ID3D11RenderTargetView_Release(st->rtv);
    if (st->swap)     IDXGISwapChain_Release(st->swap);
    if (st->ctx)      ID3D11DeviceContext_Release(st->ctx);
    if (st->dev)      ID3D11Device_Release(st->dev);
    free(st);
    gfx->backend_data = NULL;
}

static void d3d_resize(Hm2Gfx *gfx, int w, int h) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    ID3D11DeviceContext_OMSetRenderTargets(st->ctx, 0, NULL, NULL);
    if (st->rtv) { ID3D11RenderTargetView_Release(st->rtv); st->rtv = NULL; }
    if (st->dsv) { ID3D11DepthStencilView_Release(st->dsv); st->dsv = NULL; }
    IDXGISwapChain_ResizeBuffers(st->swap, 0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0);
    d3d_create_targets(st, w, h);
}

static uint32_t d3d_upload_rgba(Hm2Gfx *gfx, int w, int h, const uint8_t *rgba) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    int slot = 0;
    for (int i = 1; i < D3D_MAX_TEX; ++i) {
        if (!st->srvs[i]) { slot = i; break; }
    }
    if (!slot) return 0;

    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width            = (UINT)w;
    td.Height           = (UINT)h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DYNAMIC;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags   = D3D11_CPU_ACCESS_WRITE;

    D3D11_SUBRESOURCE_DATA init_data = { rgba, (UINT)(w * 4), 0 };
    ID3D11Texture2D *tex = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(st->dev, &td, &init_data, &tex))) return 0;
    HRESULT hr = ID3D11Device_CreateShaderResourceView(st->dev, (ID3D11Resource *)tex, NULL, &st->srvs[slot]);
    if (FAILED(hr)) {
        ID3D11Texture2D_Release(tex);
        return 0;
    }
    st->texs[slot] = tex;
    return (uint32_t)slot;
}

static bool d3d_update_rgba(Hm2Gfx *gfx, uint32_t tex_id, int w, int h, const uint8_t *rgba) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    if (tex_id == 0 || tex_id >= D3D_MAX_TEX || !st->texs[tex_id]) return false;
    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ID3D11DeviceContext_Map(st->ctx, (ID3D11Resource *)st->texs[tex_id], 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        return false;
    }
    size_t row_bytes = (size_t)w * 4;
    if (ms.RowPitch == (UINT)row_bytes) {
        memcpy(ms.pData, rgba, row_bytes * (size_t)h);
    } else {
        uint8_t *dst = (uint8_t *)ms.pData;
        for (int y = 0; y < h; ++y) {
            memcpy(dst + (size_t)y * ms.RowPitch, rgba + (size_t)y * row_bytes, row_bytes);
        }
    }
    ID3D11DeviceContext_Unmap(st->ctx, (ID3D11Resource *)st->texs[tex_id], 0);
    return true;
}

static void d3d_free_tex(Hm2Gfx *gfx, uint32_t tex_id) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    if (tex_id > 0 && tex_id < D3D_MAX_TEX) {
        if (st->srvs[tex_id]) { ID3D11ShaderResourceView_Release(st->srvs[tex_id]); st->srvs[tex_id] = NULL; }
        if (st->texs[tex_id]) { ID3D11Texture2D_Release(st->texs[tex_id]); st->texs[tex_id] = NULL; }
    }
}

static void d3d_set_mvp(D3D11State *st, const Hm2Mat4 *m) {
    D3D11_MAPPED_SUBRESOURCE ms;
    if (SUCCEEDED(ID3D11DeviceContext_Map(st->ctx, (ID3D11Resource *)st->cb_mvp, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, m, sizeof(Hm2Mat4));
        ID3D11DeviceContext_Unmap(st->ctx, (ID3D11Resource *)st->cb_mvp, 0);
    }
}

static void d3d_begin_frame(Hm2Gfx *gfx, float r, float g, float b) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    float clear_col[4] = { r, g, b, 1.0f };
    ID3D11DeviceContext_OMSetRenderTargets(st->ctx, 1, &st->rtv, st->dsv);
    ID3D11DeviceContext_ClearRenderTargetView(st->ctx, st->rtv, clear_col);
    ID3D11DeviceContext_ClearDepthStencilView(st->ctx, st->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

    D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)gfx->width, (float)gfx->height, 0.0f, 1.0f };
    ID3D11DeviceContext_RSSetViewports(st->ctx, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(st->ctx, st->il);
    ID3D11DeviceContext_VSSetShader(st->ctx, st->vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(st->ctx, st->ps, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(st->ctx, 0, 1, &st->cb_mvp);
    ID3D11DeviceContext_PSSetSamplers(st->ctx, 0, 1, &st->smp);
    float bf[4] = {0,0,0,0};
    ID3D11DeviceContext_OMSetBlendState(st->ctx, st->bs_alpha, bf, 0xFFFFFFFFu);
}

static void d3d_draw_mesh(Hm2Gfx *gfx, const Hm2Mesh *mesh, const Hm2Mat4 *mvp,
                          uint32_t tex_id, bool wireframe, uint32_t tint_rgba) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    /* Adjust OpenGL NDC Z [-1..1] projection to D3D NDC Z [0..1] */
    Hm2Mat4 d3d_mvp = *mvp;
    for (int col = 0; col < 4; ++col) {
        d3d_mvp.m[col * 4 + 2] = 0.5f * (mvp->m[col * 4 + 2] + mvp->m[col * 4 + 3]);
    }
    d3d_set_mvp(st, &d3d_mvp);

    ID3D11DeviceContext_OMSetDepthStencilState(st->ctx, st->dss_3d, 0);
    ID3D11DeviceContext_RSSetState(st->ctx, wireframe ? st->rs_wire : st->rs_solid);
    uint32_t srv_slot = (tex_id > 0 && tex_id < D3D_MAX_TEX && st->srvs[tex_id]) ? tex_id : gfx->white_tex;
    if (wireframe || mesh->is_lines) srv_slot = gfx->white_tex;
    ID3D11DeviceContext_PSSetShaderResources(st->ctx, 0, 1, &st->srvs[srv_slot]);

    float tr = (float)(tint_rgba & 0xFFu) / 255.0f;
    float tg = (float)((tint_rgba >> 8) & 0xFFu) / 255.0f;
    float tb = (float)((tint_rgba >> 16) & 0xFFu) / 255.0f;
    float ta = (float)((tint_rgba >> 24) & 0xFFu) / 255.0f;

    uint32_t total = mesh->index_count;
    uint32_t step = mesh->is_lines ? (D3D_DYN_VMAX & ~1u) : ((D3D_DYN_VMAX / 3u) * 3u);
    UINT stride = sizeof(D3DVert), offset = 0;
    ID3D11DeviceContext_IASetVertexBuffers(st->ctx, 0, 1, &st->vb_dyn, &stride, &offset);
    ID3D11DeviceContext_IASetPrimitiveTopology(st->ctx,
        mesh->is_lines ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    for (uint32_t base = 0; base < total; base += step) {
        uint32_t cnt = (total - base < step) ? (total - base) : step;
        D3D11_MAPPED_SUBRESOURCE ms;
        if (FAILED(ID3D11DeviceContext_Map(st->ctx, (ID3D11Resource *)st->vb_dyn, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) break;
        D3DVert *dst = (D3DVert *)ms.pData;
        for (uint32_t i = 0; i < cnt; ++i) {
            const Hm2Vertex *v = &mesh->vertices[mesh->indices[base + i]];
            float ndotl = v->nx * 0.45f + v->ny * 0.75f + v->nz * 0.48f;
            float shade = (wireframe || mesh->is_lines) ? 1.0f : (0.58f + 0.42f * (ndotl > 0.0f ? ndotl : -ndotl * 0.35f));
            dst[i] = (D3DVert){ v->px, v->py, v->pz, v->u, v->v, tr * shade, tg * shade, tb * shade, ta };
        }
        ID3D11DeviceContext_Unmap(st->ctx, (ID3D11Resource *)st->vb_dyn, 0);
        ID3D11DeviceContext_Draw(st->ctx, cnt, 0);
    }
}

static void d3d_draw_quad(Hm2Gfx *gfx, const Hm2Quad2D *q) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    Hm2Mat4 ortho = hm2_mat4_identity();
    ortho.m[0]  =  2.0f / (float)gfx->width;
    ortho.m[5]  = -2.0f / (float)gfx->height;
    ortho.m[12] = -1.0f;
    ortho.m[13] =  1.0f;
    d3d_set_mvp(st, &ortho);

    ID3D11DeviceContext_OMSetDepthStencilState(st->ctx, st->dss_2d, 0);
    ID3D11DeviceContext_RSSetState(st->ctx, st->rs_solid);
    uint32_t srv_slot = (q->tex_id > 0 && q->tex_id < D3D_MAX_TEX && st->srvs[q->tex_id]) ? q->tex_id : gfx->white_tex;
    ID3D11DeviceContext_PSSetShaderResources(st->ctx, 0, 1, &st->srvs[srv_slot]);

    float r = (float)(q->color_rgba & 0xFFu) / 255.0f;
    float g = (float)((q->color_rgba >> 8) & 0xFFu) / 255.0f;
    float b = (float)((q->color_rgba >> 16) & 0xFFu) / 255.0f;
    float a = (float)((q->color_rgba >> 24) & 0xFFu) / 255.0f;

    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(ID3D11DeviceContext_Map(st->ctx, (ID3D11Resource *)st->vb_dyn, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    D3DVert *v = (D3DVert *)ms.pData;
    float x0 = q->x, y0 = q->y, x1 = q->x + q->w, y1 = q->y + q->h;
    v[0] = (D3DVert){ x0, y0, 0.0f, q->u0, q->v0, r, g, b, a };
    v[1] = (D3DVert){ x1, y0, 0.0f, q->u1, q->v0, r, g, b, a };
    v[2] = (D3DVert){ x1, y1, 0.0f, q->u1, q->v1, r, g, b, a };
    v[3] = (D3DVert){ x0, y0, 0.0f, q->u0, q->v0, r, g, b, a };
    v[4] = (D3DVert){ x1, y1, 0.0f, q->u1, q->v1, r, g, b, a };
    v[5] = (D3DVert){ x0, y1, 0.0f, q->u0, q->v1, r, g, b, a };
    ID3D11DeviceContext_Unmap(st->ctx, (ID3D11Resource *)st->vb_dyn, 0);

    UINT stride = sizeof(D3DVert), offset = 0;
    ID3D11DeviceContext_IASetVertexBuffers(st->ctx, 0, 1, &st->vb_dyn, &stride, &offset);
    ID3D11DeviceContext_IASetPrimitiveTopology(st->ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_Draw(st->ctx, 6, 0);
}

static void d3d_end_frame(Hm2Gfx *gfx, bool vsync) {
    D3D11State *st = (D3D11State *)gfx->backend_data;
    ID3D11ShaderResourceView *null_srv = NULL;
    ID3D11DeviceContext_PSSetShaderResources(st->ctx, 0, 1, &null_srv);
    IDXGISwapChain_Present(st->swap, vsync ? 1u : 0u, 0);
}

bool hm2_gfx_d3d11_create_interop_tex(Hm2Gfx *gfx, int w, int h, uint32_t *out_tex_id,
                                      void **out_d3d_dev, void **out_d3d_tex) {
    if (!gfx || hm2_gfx_active_api(gfx) != HM2_RENDER_D3D11) return false;
    D3D11State *st = (D3D11State *)gfx->backend_data;
    if (!st || !st->dev) return false;
    int slot = 0;
    for (int i = 1; i < D3D_MAX_TEX; ++i) {
        if (!st->srvs[i]) { slot = i; break; }
    }
    if (!slot) return false;

    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof(td));
    td.Width            = (UINT)w;
    td.Height           = (UINT)h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

    ID3D11Texture2D *tex = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(st->dev, &td, NULL, &tex))) return false;
    if (FAILED(ID3D11Device_CreateShaderResourceView(st->dev, (ID3D11Resource *)tex, NULL, &st->srvs[slot]))) {
        ID3D11Texture2D_Release(tex);
        return false;
    }
    st->texs[slot] = tex;
    *out_tex_id  = (uint32_t)slot;
    *out_d3d_dev = (void *)st->dev;
    *out_d3d_tex = (void *)tex;
    return true;
}

bool hm2_backend_d3d11_setup(Hm2Gfx *gfx) {
    gfx->ops.init        = d3d_init;
    gfx->ops.shutdown    = d3d_shutdown;
    gfx->ops.resize      = d3d_resize;
    gfx->ops.upload_rgba = d3d_upload_rgba;
    gfx->ops.update_rgba = d3d_update_rgba;
    gfx->ops.free_tex    = d3d_free_tex;
    gfx->ops.begin_frame = d3d_begin_frame;
    gfx->ops.draw_mesh   = d3d_draw_mesh;
    gfx->ops.draw_quad   = d3d_draw_quad;
    gfx->ops.end_frame   = d3d_end_frame;
    return true;
}
