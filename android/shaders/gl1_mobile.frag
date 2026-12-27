#version 450
/* Hitman 2: Silent Assassin Mobile Vulkan Fragment Shader (ARM Mali-G57 MC2 Tuned)
 * Reference GLSL 450 matching tools/gen_spv_headers.py (Opaque & AlphaTest variants). */

layout(location = 0) in mediump vec2 vUv;
layout(location = 1) in mediump vec4 vCol;
layout(location = 2) in mediump float vEyeZ;

layout(set = 0, binding = 0) uniform Hm2VkUbo {
    mat4 uMvp;
    mat4 uMv;
    mat4 uTexMat;
    vec4 uParams0;  /* x=useTex, y=texEnv, z=alphaTest, w=alphaRef */
    vec4 uParams1;  /* x=fogEnabled, y=fogStart, z=fogInvRange, w=fogDensity */
    vec4 uFogColor;
} ubo;

layout(set = 0, binding = 1) uniform mediump sampler2D uTex;

layout(location = 0) out mediump vec4 outColor;

void main() {
    mediump vec4 texCol = texture(uTex, vUv);
    /* uParams0.x = 1.0 uses texture, 0.0 uses white (bound white texture also guarantees safety) */
    mediump vec4 col = texCol * vCol;
#ifdef HM2_ALPHA_TEST
    if (col.a <= ubo.uParams0.w) {
        discard;
    }
#endif
    if (ubo.uParams1.x > 0.5) {
        mediump float f = clamp((ubo.uParams1.y - vEyeZ) * ubo.uParams1.z, 0.0, 1.0);
        col.rgb = mix(ubo.uFogColor.rgb, col.rgb, f);
    }
    outColor = col;
}
