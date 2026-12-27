#version 450
/* Hitman 2: Silent Assassin Mobile Vulkan Vertex Shader (ARM Mali-G57 MC2 Tuned)
 * Reference GLSL 450 matching tools/gen_spv_headers.py embedded SPIR-V. */

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNrm;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aCol;

layout(set = 0, binding = 0) uniform Hm2VkUbo {
    mat4 uMvp;      /* Pre-multiplied with Android DPU pre-rotation transform! */
    mat4 uMv;
    mat4 uTexMat;
    vec4 uParams0;  /* x=useTex, y=texEnv (0=mod,1=rep,2=add), z=alphaTest, w=alphaRef */
    vec4 uParams1;  /* x=fogEnabled, y=fogStart, z=fogInvRange, w=fogDensity */
    vec4 uFogColor;
} ubo;

layout(location = 0) out vec2 vUv;
layout(location = 1) out vec4 vCol;
layout(location = 2) out float vEyeZ;

void main() {
    vec4 pos4 = vec4(aPos, 1.0);
    gl_Position = ubo.uMvp * pos4;
    vec4 eye = ubo.uMv * pos4;
    vEyeZ = abs(eye.z);
    vUv = (ubo.uTexMat * vec4(aUv, 0.0, 1.0)).xy;
    vCol = aCol;
}
