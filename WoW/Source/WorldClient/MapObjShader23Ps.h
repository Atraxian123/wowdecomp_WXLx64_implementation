// WXL: shader 23 single pass layer blend, pixel shader (D3D9 ps_2_0 bytecode). See MapObjShader23.cpp.
// Copyright (C) 2026 WarcraftXL (GPLv3, see Event.h)
//
// The assembled bytecode of the program below (84 tokens); the pixel shader is built straight from this array through the
// device's CGxShader path, so no .bls file is involved. Its decoding was cross-checked with MojoShader's D3D bytecode parser.
//
//     ps_2_0
//     dcl t0.xy        // UV set 0..3: layer textures 0..3
//     dcl t1.xy
//     dcl t2.xy
//     dcl t3.xy
//     dcl t4.xy        // (w0, w1): normalised layer weights, carried as UV sets 4 and 5
//     dcl t5.xy        // (w2, w3)
//     dcl v0           // lit vertex colour, alpha 1
//     dcl_2d s0..s3    // layer textures
//     texld r0, t0, s0
//     texld r1, t1, s1
//     texld r2, t2, s2
//     texld r3, t3, s3
//     mul r0, r0, t4.x
//     mad r0, r1, t4.y, r0
//     mad r0, r2, t5.x, r0
//     mad r0, r3, t5.y, r0
//     mul r0.xyz, r0, v0
//     add r0.xyz, r0, r0     // x2: the baked colours are centred on 0x7F (same as the stock Mod2x stage)
//     mov r0.w, v0.w
//     mov oC0, r0
//
// ps_2_0 on purpose: the device then still applies the fixed-function (vertex) fog after the shader, which ps_3_0 would not.
#ifndef WXL_MAPOBJSHADER23PS_H
#define WXL_MAPOBJSHADER23PS_H

#include <cstdint>

namespace wxl::shader23
{
    static const uint32_t kBlendPs20[] = {
    0xFFFF0200, 0x0200001F, 0x80000000, 0xB0030000, 0x0200001F, 0x80000000,
    0xB0030001, 0x0200001F, 0x80000000, 0xB0030002, 0x0200001F, 0x80000000,
    0xB0030003, 0x0200001F, 0x80000000, 0xB0030004, 0x0200001F, 0x80000000,
    0xB0030005, 0x0200001F, 0x80000000, 0x900F0000, 0x0200001F, 0x90000000,
    0xA00F0800, 0x0200001F, 0x90000000, 0xA00F0801, 0x0200001F, 0x90000000,
    0xA00F0802, 0x0200001F, 0x90000000, 0xA00F0803, 0x03000042, 0x800F0000,
    0xB0E40000, 0xA0E40800, 0x03000042, 0x800F0001, 0xB0E40001, 0xA0E40801,
    0x03000042, 0x800F0002, 0xB0E40002, 0xA0E40802, 0x03000042, 0x800F0003,
    0xB0E40003, 0xA0E40803, 0x03000005, 0x800F0000, 0x80E40000, 0xB0000004,
    0x04000004, 0x800F0000, 0x80E40001, 0xB0550004, 0x80E40000, 0x04000004,
    0x800F0000, 0x80E40002, 0xB0000005, 0x80E40000, 0x04000004, 0x800F0000,
    0x80E40003, 0xB0550005, 0x80E40000, 0x03000005, 0x80070000, 0x80E40000,
    0x90E40000, 0x03000002, 0x80070000, 0x80E40000, 0x80E40000, 0x02000001,
    0x80080000, 0x90FF0000, 0x02000001, 0x800F0800, 0x80E40000, 0x0000FFFF,
    };
}

#endif
