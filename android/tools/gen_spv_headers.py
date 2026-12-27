#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
gen_spv_headers.py — Khronos SPIR-V 1.0 Binary Emitter & Structural Validator
for Hitman 2: Silent Assassin Android Vulkan 1.1+ Backend (ARM Mali-G57 MC2 Tuned).

Generates 3 spec-compliant SPIR-V 1.0 modules directly into include/hm2/hm2_vk_shaders_spv.h:
  1. g_hm2_vk_spv_vert           (Vertex shader: MVP*pos, MV*pos -> abs(z), TexMat*uv, vCol)
  2. g_hm2_vk_spv_frag_opaque    (Fragment shader: NO OpKill -> full Mali Early-Z / HSR + RelaxedPrecision!)
  3. g_hm2_vk_spv_frag_alphatest (Fragment shader: RelaxedPrecision + alpha-test OpKill + linear fog!)
"""
import os
import struct
import sys

# SPIR-V 1.0 Constants
SPV_MAGIC = 0x07230203
SPV_VERSION_1_0 = 0x00010000

# Opcodes
OpExtInstImport       = 11
OpExtInst             = 12
OpMemoryModel         = 14
OpEntryPoint          = 15
OpExecutionMode       = 16
OpCapability          = 17
OpTypeVoid            = 19
OpTypeBool            = 20
OpTypeInt             = 21
OpTypeFloat           = 22
OpTypeVector          = 23
OpTypeMatrix          = 24
OpTypeImage           = 25
OpTypeSampledImage    = 27
OpTypeStruct          = 30
OpTypePointer         = 32
OpTypeFunction        = 33
OpConstant            = 43
OpConstantComposite   = 44
OpFunction            = 54
OpFunctionEnd         = 56
OpVariable            = 59
OpLoad                = 61
OpStore               = 62
OpAccessChain         = 65
OpDecorate            = 71
OpMemberDecorate      = 72
OpVectorShuffle       = 79
OpCompositeConstruct  = 80
OpCompositeExtract    = 81
OpFMul                = 133
OpFSub                = 131
OpMatrixTimesVector   = 145
OpImageSampleImplicitLod = 87
OpFOrdLessThanEqual   = 186
OpFOrdGreaterThan     = 188
OpSelectionMerge      = 247
OpLabel               = 248
OpBranch              = 249
OpBranchConditional   = 250
OpKill                = 252
OpReturn              = 253

# Capabilities & Models
CapShader             = 1
AddrLogical           = 0
MemGLSL450            = 1
ExecVertex            = 0
ExecFragment          = 4
ModeOriginUpperLeft   = 7

# Storage Classes
SCUniformConstant     = 0
SCInput               = 1
SCUniform             = 2
SCOutput              = 3

# Decorations
DecRelaxedPrecision   = 0
DecBlock              = 2
DecColMajor           = 5
DecMatrixStride       = 7
DecBuiltIn            = 11
DecLocation           = 30
DecBinding            = 33
DecDescriptorSet      = 34
DecOffset             = 35

BuiltInPosition       = 0
Dim2D                 = 1

# GLSL.std.450 Extended Instruction IDs
GLSL_FAbs             = 4
GLSL_FClamp           = 43
GLSL_FMix             = 46


def encode_str(s: str):
    b = s.encode("utf-8") + b"\x00"
    while len(b) % 4 != 0:
        b += b"\x00"
    return list(struct.unpack(f"<{len(b)//4}I", b))


def f32_word(val: float) -> int:
    return struct.unpack("<I", struct.pack("<f", float(val)))[0]


class SpvBuilder:
    def __init__(self):
        self.next_id = 1
        self.caps = []
        self.ext_imports = []
        self.mem_model = []
        self.entry_points = []
        self.exec_modes = []
        self.decorations = []
        self.types_globals = []
        self.functions = []

    def alloc(self) -> int:
        i = self.next_id
        self.next_id += 1
        return i

    @staticmethod
    def insn(op: int, *words) -> list:
        wc = 1 + len(words)
        return [(wc << 16) | op, *words]

    def build(self) -> list:
        header = [SPV_MAGIC, SPV_VERSION_1_0, 0x00484D32, self.next_id, 0]
        body = (
            self.caps
            + self.ext_imports
            + self.mem_model
            + self.entry_points
            + self.exec_modes
            + self.decorations
            + self.types_globals
            + self.functions
        )
        words = header + body
        validate_spv(words)
        return words


def validate_spv(words: list):
    """Lightweight structural & section-order SPIR-V 1.0 validator."""
    assert len(words) >= 5, "SPIR-V too short"
    assert words[0] == SPV_MAGIC, "Bad SPIR-V magic"
    assert words[1] == SPV_VERSION_1_0, "Bad SPIR-V version"
    bound = words[3]
    assert bound > 1, "Bad SPIR-V ID bound"
    pos = 5
    in_fn = False
    has_cap = False
    has_mm = False
    has_ep = False
    defined_ids = set()
    while pos < len(words):
        hdr = words[pos]
        wc = hdr >> 16
        op = hdr & 0xFFFF
        assert wc >= 1 and pos + wc <= len(words), f"Corrupt instruction at word {pos}"
        ops = words[pos + 1 : pos + wc]
        if op == OpCapability:
            has_cap = True
        elif op == OpMemoryModel:
            has_mm = True
        elif op == OpEntryPoint:
            has_ep = True
        elif op == OpFunction:
            assert not in_fn, "Nested OpFunction"
            in_fn = True
            defined_ids.add(ops[1])
        elif op == OpFunctionEnd:
            assert in_fn, "OpFunctionEnd outside function"
            in_fn = False
        elif op in (
            OpExtInstImport, OpTypeVoid, OpTypeBool, OpTypeInt, OpTypeFloat,
            OpTypeVector, OpTypeMatrix, OpTypeImage, OpTypeSampledImage,
            OpTypeStruct, OpTypePointer, OpTypeFunction, OpConstant,
            OpConstantComposite, OpVariable, OpLabel,
        ):
            res_id = ops[0] if op in (
                OpExtInstImport, OpTypeVoid, OpTypeBool, OpTypeInt, OpTypeFloat,
                OpTypeVector, OpTypeMatrix, OpTypeImage, OpTypeSampledImage,
                OpTypeStruct, OpTypePointer, OpTypeFunction, OpLabel,
            ) else ops[1]
            assert 0 < res_id < bound, f"ID {res_id} out of bound {bound}"
            assert res_id not in defined_ids, f"Duplicate result ID {res_id}"
            defined_ids.add(res_id)
        pos += wc
    assert not in_fn, "Unterminated OpFunction"
    assert has_cap and has_mm and has_ep, "Missing required SPIR-V header opcodes"


def build_vert_spv() -> list:
    b = SpvBuilder()
    b.caps += b.insn(OpCapability, CapShader)
    ext_glsl = b.alloc()
    b.ext_imports += b.insn(OpExtInstImport, ext_glsl, *encode_str("GLSL.std.450"))
    b.mem_model += b.insn(OpMemoryModel, AddrLogical, MemGLSL450)

    # Types
    t_void = b.alloc()
    t_fn = b.alloc()
    t_f32 = b.alloc()
    t_i32 = b.alloc()
    t_vec2 = b.alloc()
    t_vec3 = b.alloc()
    t_vec4 = b.alloc()
    t_mat4 = b.alloc()
    t_ubo = b.alloc()

    b.types_globals += b.insn(OpTypeVoid, t_void)
    b.types_globals += b.insn(OpTypeFunction, t_fn, t_void)
    b.types_globals += b.insn(OpTypeFloat, t_f32, 32)
    b.types_globals += b.insn(OpTypeInt, t_i32, 32, 1)
    b.types_globals += b.insn(OpTypeVector, t_vec2, t_f32, 2)
    b.types_globals += b.insn(OpTypeVector, t_vec3, t_f32, 3)
    b.types_globals += b.insn(OpTypeVector, t_vec4, t_f32, 4)
    b.types_globals += b.insn(OpTypeMatrix, t_mat4, t_vec4, 4)
    # struct Hm2VkUbo { mat4 mvp; mat4 mv; mat4 texMat; vec4 p0; vec4 p1; vec4 fogCol; }
    b.types_globals += b.insn(OpTypeStruct, t_ubo, t_mat4, t_mat4, t_mat4, t_vec4, t_vec4, t_vec4)

    p_ubo = b.alloc()
    p_u_mat4 = b.alloc()
    p_in_vec3 = b.alloc()
    p_in_vec2 = b.alloc()
    p_in_vec4 = b.alloc()
    p_out_vec4 = b.alloc()
    p_out_vec2 = b.alloc()
    p_out_f32 = b.alloc()

    b.types_globals += b.insn(OpTypePointer, p_ubo, SCUniform, t_ubo)
    b.types_globals += b.insn(OpTypePointer, p_u_mat4, SCUniform, t_mat4)
    b.types_globals += b.insn(OpTypePointer, p_in_vec3, SCInput, t_vec3)
    b.types_globals += b.insn(OpTypePointer, p_in_vec2, SCInput, t_vec2)
    b.types_globals += b.insn(OpTypePointer, p_in_vec4, SCInput, t_vec4)
    b.types_globals += b.insn(OpTypePointer, p_out_vec4, SCOutput, t_vec4)
    b.types_globals += b.insn(OpTypePointer, p_out_vec2, SCOutput, t_vec2)
    b.types_globals += b.insn(OpTypePointer, p_out_f32, SCOutput, t_f32)

    # Constants
    c_i0 = b.alloc()
    c_i1 = b.alloc()
    c_i2 = b.alloc()
    c_f0 = b.alloc()
    c_f1 = b.alloc()
    b.types_globals += b.insn(OpConstant, t_i32, c_i0, 0)
    b.types_globals += b.insn(OpConstant, t_i32, c_i1, 1)
    b.types_globals += b.insn(OpConstant, t_i32, c_i2, 2)
    b.types_globals += b.insn(OpConstant, t_f32, c_f0, f32_word(0.0))
    b.types_globals += b.insn(OpConstant, t_f32, c_f1, f32_word(1.0))

    # Global interface variables
    v_ubo = b.alloc()
    v_pos = b.alloc()
    v_uv = b.alloc()
    v_col = b.alloc()
    v_glpos = b.alloc()
    v_out_uv = b.alloc()
    v_out_col = b.alloc()
    v_out_ez = b.alloc()

    b.types_globals += b.insn(OpVariable, p_ubo, v_ubo, SCUniform)
    b.types_globals += b.insn(OpVariable, p_in_vec3, v_pos, SCInput)
    b.types_globals += b.insn(OpVariable, p_in_vec2, v_uv, SCInput)
    b.types_globals += b.insn(OpVariable, p_in_vec4, v_col, SCInput)
    b.types_globals += b.insn(OpVariable, p_out_vec4, v_glpos, SCOutput)
    b.types_globals += b.insn(OpVariable, p_out_vec2, v_out_uv, SCOutput)
    b.types_globals += b.insn(OpVariable, p_out_vec4, v_out_col, SCOutput)
    b.types_globals += b.insn(OpVariable, p_out_f32, v_out_ez, SCOutput)

    # Decorations (std140 layout + Mali RelaxedPrecision on color/uv outputs)
    b.decorations += b.insn(OpDecorate, t_ubo, DecBlock)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 0, DecColMajor)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 0, DecOffset, 0)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 0, DecMatrixStride, 16)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 1, DecColMajor)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 1, DecOffset, 64)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 1, DecMatrixStride, 16)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 2, DecColMajor)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 2, DecOffset, 128)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 2, DecMatrixStride, 16)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 3, DecOffset, 192)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 4, DecOffset, 208)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 5, DecOffset, 224)

    b.decorations += b.insn(OpDecorate, v_ubo, DecDescriptorSet, 0)
    b.decorations += b.insn(OpDecorate, v_ubo, DecBinding, 0)
    b.decorations += b.insn(OpDecorate, v_pos, DecLocation, 0)
    b.decorations += b.insn(OpDecorate, v_uv, DecLocation, 2)
    b.decorations += b.insn(OpDecorate, v_col, DecLocation, 3)
    b.decorations += b.insn(OpDecorate, v_glpos, DecBuiltIn, BuiltInPosition)
    b.decorations += b.insn(OpDecorate, v_out_uv, DecLocation, 0)
    b.decorations += b.insn(OpDecorate, v_out_col, DecLocation, 1)
    b.decorations += b.insn(OpDecorate, v_out_col, DecRelaxedPrecision)
    b.decorations += b.insn(OpDecorate, v_out_ez, DecLocation, 2)

    # main()
    fn_main = b.alloc()
    b.entry_points += b.insn(
        OpEntryPoint, ExecVertex, fn_main, *encode_str("main"),
        v_pos, v_uv, v_col, v_glpos, v_out_uv, v_out_col, v_out_ez,
    )

    lbl = b.alloc()
    b.functions += b.insn(OpFunction, t_void, fn_main, 0, t_fn)
    b.functions += b.insn(OpLabel, lbl)

    # pos4 = vec4(aPos.x, aPos.y, aPos.z, 1.0)
    r_pos = b.alloc()
    r_px = b.alloc()
    r_py = b.alloc()
    r_pz = b.alloc()
    r_pos4 = b.alloc()
    b.functions += b.insn(OpLoad, t_vec3, r_pos, v_pos)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_px, r_pos, 0)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_py, r_pos, 1)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_pz, r_pos, 2)
    b.functions += b.insn(OpCompositeConstruct, t_vec4, r_pos4, r_px, r_py, r_pz, c_f1)

    # gl_Position = uMvp * pos4
    ac_mvp = b.alloc()
    r_mvp = b.alloc()
    r_clip = b.alloc()
    b.functions += b.insn(OpAccessChain, p_u_mat4, ac_mvp, v_ubo, c_i0)
    b.functions += b.insn(OpLoad, t_mat4, r_mvp, ac_mvp)
    b.functions += b.insn(OpMatrixTimesVector, t_vec4, r_clip, r_mvp, r_pos4)
    b.functions += b.insn(OpStore, v_glpos, r_clip)

    # vEyeZ = abs((uMv * pos4).z)
    ac_mv = b.alloc()
    r_mv = b.alloc()
    r_eye = b.alloc()
    r_ez = b.alloc()
    r_abez = b.alloc()
    b.functions += b.insn(OpAccessChain, p_u_mat4, ac_mv, v_ubo, c_i1)
    b.functions += b.insn(OpLoad, t_mat4, r_mv, ac_mv)
    b.functions += b.insn(OpMatrixTimesVector, t_vec4, r_eye, r_mv, r_pos4)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_ez, r_eye, 2)
    b.functions += b.insn(OpExtInst, t_f32, r_abez, ext_glsl, GLSL_FAbs, r_ez)
    b.functions += b.insn(OpStore, v_out_ez, r_abez)

    # vUv = (uTexMat * vec4(aUv.x, aUv.y, 0.0, 1.0)).xy
    r_uv = b.alloc()
    r_ux = b.alloc()
    r_uy = b.alloc()
    r_uv4 = b.alloc()
    ac_tm = b.alloc()
    r_tm = b.alloc()
    r_tuv4 = b.alloc()
    r_tuv2 = b.alloc()
    b.functions += b.insn(OpLoad, t_vec2, r_uv, v_uv)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_ux, r_uv, 0)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_uy, r_uv, 1)
    b.functions += b.insn(OpCompositeConstruct, t_vec4, r_uv4, r_ux, r_uy, c_f0, c_f1)
    b.functions += b.insn(OpAccessChain, p_u_mat4, ac_tm, v_ubo, c_i2)
    b.functions += b.insn(OpLoad, t_mat4, r_tm, ac_tm)
    b.functions += b.insn(OpMatrixTimesVector, t_vec4, r_tuv4, r_tm, r_uv4)
    b.functions += b.insn(OpVectorShuffle, t_vec2, r_tuv2, r_tuv4, r_tuv4, 0, 1)
    b.functions += b.insn(OpStore, v_out_uv, r_tuv2)

    # vCol = aCol
    r_col = b.alloc()
    b.functions += b.insn(OpLoad, t_vec4, r_col, v_col)
    b.functions += b.insn(OpStore, v_out_col, r_col)

    b.functions += b.insn(OpReturn)
    b.functions += b.insn(OpFunctionEnd)
    return b.build()


def build_frag_spv(alpha_test: bool) -> list:
    b = SpvBuilder()
    b.caps += b.insn(OpCapability, CapShader)
    ext_glsl = b.alloc()
    b.ext_imports += b.insn(OpExtInstImport, ext_glsl, *encode_str("GLSL.std.450"))
    b.mem_model += b.insn(OpMemoryModel, AddrLogical, MemGLSL450)

    # Types
    t_void = b.alloc()
    t_fn = b.alloc()
    t_bool = b.alloc()
    t_f32 = b.alloc()
    t_i32 = b.alloc()
    t_vec2 = b.alloc()
    t_vec3 = b.alloc()
    t_vec4 = b.alloc()
    t_mat4 = b.alloc()
    t_img = b.alloc()
    t_simg = b.alloc()
    t_ubo = b.alloc()

    b.types_globals += b.insn(OpTypeVoid, t_void)
    b.types_globals += b.insn(OpTypeFunction, t_fn, t_void)
    b.types_globals += b.insn(OpTypeBool, t_bool)
    b.types_globals += b.insn(OpTypeFloat, t_f32, 32)
    b.types_globals += b.insn(OpTypeInt, t_i32, 32, 1)
    b.types_globals += b.insn(OpTypeVector, t_vec2, t_f32, 2)
    b.types_globals += b.insn(OpTypeVector, t_vec3, t_f32, 3)
    b.types_globals += b.insn(OpTypeVector, t_vec4, t_f32, 4)
    b.types_globals += b.insn(OpTypeMatrix, t_mat4, t_vec4, 4)
    b.types_globals += b.insn(OpTypeImage, t_img, t_f32, Dim2D, 0, 0, 0, 1, 0)
    b.types_globals += b.insn(OpTypeSampledImage, t_simg, t_img)
    b.types_globals += b.insn(OpTypeStruct, t_ubo, t_mat4, t_mat4, t_mat4, t_vec4, t_vec4, t_vec4)

    p_ubo = b.alloc()
    p_u_vec4 = b.alloc()
    p_simg = b.alloc()
    p_in_vec2 = b.alloc()
    p_in_vec4 = b.alloc()
    p_in_f32 = b.alloc()
    p_out_vec4 = b.alloc()

    b.types_globals += b.insn(OpTypePointer, p_ubo, SCUniform, t_ubo)
    b.types_globals += b.insn(OpTypePointer, p_u_vec4, SCUniform, t_vec4)
    b.types_globals += b.insn(OpTypePointer, p_simg, SCUniformConstant, t_simg)
    b.types_globals += b.insn(OpTypePointer, p_in_vec2, SCInput, t_vec2)
    b.types_globals += b.insn(OpTypePointer, p_in_vec4, SCInput, t_vec4)
    b.types_globals += b.insn(OpTypePointer, p_in_f32, SCInput, t_f32)
    b.types_globals += b.insn(OpTypePointer, p_out_vec4, SCOutput, t_vec4)

    # Constants
    c_i3 = b.alloc()
    c_i4 = b.alloc()
    c_i5 = b.alloc()
    c_f0 = b.alloc()
    c_f05 = b.alloc()
    c_f1 = b.alloc()
    b.types_globals += b.insn(OpConstant, t_i32, c_i3, 3)
    b.types_globals += b.insn(OpConstant, t_i32, c_i4, 4)
    b.types_globals += b.insn(OpConstant, t_i32, c_i5, 5)
    b.types_globals += b.insn(OpConstant, t_f32, c_f0, f32_word(0.0))
    b.types_globals += b.insn(OpConstant, t_f32, c_f05, f32_word(0.5))
    b.types_globals += b.insn(OpConstant, t_f32, c_f1, f32_word(1.0))

    # Global variables
    v_ubo = b.alloc()
    v_tex = b.alloc()
    v_in_uv = b.alloc()
    v_in_col = b.alloc()
    v_in_ez = b.alloc()
    v_out_col = b.alloc()

    b.types_globals += b.insn(OpVariable, p_ubo, v_ubo, SCUniform)
    b.types_globals += b.insn(OpVariable, p_simg, v_tex, SCUniformConstant)
    b.types_globals += b.insn(OpVariable, p_in_vec2, v_in_uv, SCInput)
    b.types_globals += b.insn(OpVariable, p_in_vec4, v_in_col, SCInput)
    b.types_globals += b.insn(OpVariable, p_in_f32, v_in_ez, SCInput)
    b.types_globals += b.insn(OpVariable, p_out_vec4, v_out_col, SCOutput)

    # Decorations (ARM Mali Valhall RelaxedPrecision / FP16 on fragment pipeline!)
    b.decorations += b.insn(OpDecorate, t_ubo, DecBlock)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 0, DecColMajor)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 0, DecOffset, 0)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 0, DecMatrixStride, 16)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 1, DecColMajor)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 1, DecOffset, 64)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 1, DecMatrixStride, 16)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 2, DecColMajor)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 2, DecOffset, 128)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 2, DecMatrixStride, 16)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 3, DecOffset, 192)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 4, DecOffset, 208)
    b.decorations += b.insn(OpMemberDecorate, t_ubo, 5, DecOffset, 224)

    b.decorations += b.insn(OpDecorate, v_ubo, DecDescriptorSet, 0)
    b.decorations += b.insn(OpDecorate, v_ubo, DecBinding, 0)
    b.decorations += b.insn(OpDecorate, v_tex, DecDescriptorSet, 0)
    b.decorations += b.insn(OpDecorate, v_tex, DecBinding, 1)
    b.decorations += b.insn(OpDecorate, v_tex, DecRelaxedPrecision)
    b.decorations += b.insn(OpDecorate, v_in_uv, DecLocation, 0)
    b.decorations += b.insn(OpDecorate, v_in_col, DecLocation, 1)
    b.decorations += b.insn(OpDecorate, v_in_col, DecRelaxedPrecision)
    b.decorations += b.insn(OpDecorate, v_in_ez, DecLocation, 2)
    b.decorations += b.insn(OpDecorate, v_out_col, DecLocation, 0)
    b.decorations += b.insn(OpDecorate, v_out_col, DecRelaxedPrecision)

    fn_main = b.alloc()
    b.entry_points += b.insn(
        OpEntryPoint, ExecFragment, fn_main, *encode_str("main"),
        v_in_uv, v_in_col, v_in_ez, v_out_col,
    )
    b.exec_modes += b.insn(OpExecutionMode, fn_main, ModeOriginUpperLeft)

    lbl_entry = b.alloc()
    b.functions += b.insn(OpFunction, t_void, fn_main, 0, t_fn)
    b.functions += b.insn(OpLabel, lbl_entry)

    # texCol = texture(uTex, vUv); col = texCol * vCol;
    r_simg = b.alloc()
    r_uv = b.alloc()
    r_tcol = b.alloc()
    r_vcol = b.alloc()
    r_col = b.alloc()
    b.decorations += b.insn(OpDecorate, r_tcol, DecRelaxedPrecision)
    b.decorations += b.insn(OpDecorate, r_vcol, DecRelaxedPrecision)
    b.decorations += b.insn(OpDecorate, r_col, DecRelaxedPrecision)

    b.functions += b.insn(OpLoad, t_simg, r_simg, v_tex)
    b.functions += b.insn(OpLoad, t_vec2, r_uv, v_in_uv)
    b.functions += b.insn(OpImageSampleImplicitLod, t_vec4, r_tcol, r_simg, r_uv)
    b.functions += b.insn(OpLoad, t_vec4, r_vcol, v_in_col)
    b.functions += b.insn(OpFMul, t_vec4, r_col, r_tcol, r_vcol)

    if alpha_test:
        # if (col.a <= uParams0.w) discard;
        ac_p0 = b.alloc()
        r_p0 = b.alloc()
        r_aref = b.alloc()
        r_ca = b.alloc()
        r_cmp_a = b.alloc()
        lbl_kill = b.alloc()
        lbl_keep = b.alloc()
        b.functions += b.insn(OpAccessChain, p_u_vec4, ac_p0, v_ubo, c_i3)
        b.functions += b.insn(OpLoad, t_vec4, r_p0, ac_p0)
        b.functions += b.insn(OpCompositeExtract, t_f32, r_aref, r_p0, 3)
        b.functions += b.insn(OpCompositeExtract, t_f32, r_ca, r_col, 3)
        b.functions += b.insn(OpFOrdLessThanEqual, t_bool, r_cmp_a, r_ca, r_aref)
        b.functions += b.insn(OpSelectionMerge, lbl_keep, 0)
        b.functions += b.insn(OpBranchConditional, r_cmp_a, lbl_kill, lbl_keep)
        b.functions += b.insn(OpLabel, lbl_kill)
        b.functions += b.insn(OpKill)
        b.functions += b.insn(OpLabel, lbl_keep)

    # Branchless Linear Fog (zero warp divergence on Mali Valhall!):
    # f = clamp((fogEnd - vEyeZ) * fogInvRange, 0.0, 1.0)
    # eff = mix(1.0, f, fogEnabled)  (fogEnabled is 0.0 or 1.0 in uParams1.x!)
    # finalRgb = mix(fogColor.rgb, col.rgb, eff)
    ac_p1 = b.alloc()
    r_p1 = b.alloc()
    r_fogen = b.alloc()
    r_fend = b.alloc()
    r_finv = b.alloc()
    r_ez = b.alloc()
    r_sub = b.alloc()
    r_rawf = b.alloc()
    r_clf = b.alloc()
    r_eff = b.alloc()
    r_eff3 = b.alloc()
    ac_fcol = b.alloc()
    r_fcol = b.alloc()
    r_fcol3 = b.alloc()
    r_col3 = b.alloc()
    r_mix3 = b.alloc()
    r_col_a = b.alloc()
    r_mr = b.alloc()
    r_mg = b.alloc()
    r_mb = b.alloc()
    r_out = b.alloc()

    b.functions += b.insn(OpAccessChain, p_u_vec4, ac_p1, v_ubo, c_i4)
    b.functions += b.insn(OpLoad, t_vec4, r_p1, ac_p1)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_fogen, r_p1, 0)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_fend, r_p1, 1)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_finv, r_p1, 2)
    b.functions += b.insn(OpLoad, t_f32, r_ez, v_in_ez)
    b.functions += b.insn(OpFSub, t_f32, r_sub, r_fend, r_ez)
    b.functions += b.insn(OpFMul, t_f32, r_rawf, r_sub, r_finv)
    b.functions += b.insn(OpExtInst, t_f32, r_clf, ext_glsl, GLSL_FClamp, r_rawf, c_f0, c_f1)
    b.functions += b.insn(OpExtInst, t_f32, r_eff, ext_glsl, GLSL_FMix, c_f1, r_clf, r_fogen)
    b.functions += b.insn(OpCompositeConstruct, t_vec3, r_eff3, r_eff, r_eff, r_eff)

    b.functions += b.insn(OpAccessChain, p_u_vec4, ac_fcol, v_ubo, c_i5)
    b.functions += b.insn(OpLoad, t_vec4, r_fcol, ac_fcol)
    b.functions += b.insn(OpVectorShuffle, t_vec3, r_fcol3, r_fcol, r_fcol, 0, 1, 2)
    b.functions += b.insn(OpVectorShuffle, t_vec3, r_col3, r_col, r_col, 0, 1, 2)
    b.functions += b.insn(OpExtInst, t_vec3, r_mix3, ext_glsl, GLSL_FMix, r_fcol3, r_col3, r_eff3)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_mr, r_mix3, 0)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_mg, r_mix3, 1)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_mb, r_mix3, 2)
    b.functions += b.insn(OpCompositeExtract, t_f32, r_col_a, r_col, 3)
    b.functions += b.insn(OpCompositeConstruct, t_vec4, r_out, r_mr, r_mg, r_mb, r_col_a)
    b.functions += b.insn(OpStore, v_out_col, r_out)

    b.functions += b.insn(OpReturn)
    b.functions += b.insn(OpFunctionEnd)
    return b.build()


def format_c_array(name: str, words: list) -> str:
    lines = [f"static const uint32_t {name}[{len(words)}] = {{"]
    for i in range(0, len(words), 8):
        chunk = ", ".join(f"0x{w:08X}u" for w in words[i : i + 8])
        lines.append(f"    {chunk},")
    lines.append("};")
    return "\n".join(lines)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        os.path.dirname(__file__), "..", "include", "hm2", "hm2_vk_shaders_spv.h"
    )
    v_spv = build_vert_spv()
    fo_spv = build_frag_spv(alpha_test=False)
    fa_spv = build_frag_spv(alpha_test=True)

    header = f"""/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * AUTO-GENERATED by tools/gen_spv_headers.py — DO NOT EDIT MANUALLY.
 * Validated Khronos SPIR-V 1.0 modules for Hitman 2 Android Vulkan 1.1+ (ARM Mali-G57 MC2).
 */
#ifndef HM2_VK_SHADERS_SPV_H
#define HM2_VK_SHADERS_SPV_H

#include <stdint.h>

{format_c_array("g_hm2_vk_spv_vert", v_spv)}

{format_c_array("g_hm2_vk_spv_frag_opaque", fo_spv)}

{format_c_array("g_hm2_vk_spv_frag_alphatest", fa_spv)}

#endif /* HM2_VK_SHADERS_SPV_H */
"""
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "w", encoding="utf-8") as f:
        f.write(header)
    print(f"[SPV] Generated & validated {out_path}: vert={len(v_spv)*4}B, frag_opaque={len(fo_spv)*4}B, frag_alpha={len(fa_spv)*4}B")


if __name__ == "__main__":
    main()
