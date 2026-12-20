// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
#version 450
#if defined(STORE_IMAGE)
layout(set=0,binding=0,rgba8) uniform writeonly image2D dest;
#elif defined(CAPTURE)
layout(location=0,xfb_buffer=0,xfb_offset=0,xfb_stride=16) out vec4 cap;
#elif defined(UBO)
layout(set=0, binding=0) uniform Data { uvec4 args; };
#elif defined(TEX)
#extension GL_EXT_samplerless_texture_functions : require
layout(set=0, binding=0) uniform texture2D src;
#else
layout(location=0) in uint arg;
#endif
void main() {
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
#if defined(STORE_IMAGE)
    if (gl_VertexIndex == 0) imageStore(dest, ivec2(0), vec4(1,0,0,1));
#elif defined(CAPTURE)
    cap = vec4(float(gl_VertexIndex),7,0,1);
#elif defined(UBO)
    if (args != uvec4(3, 1, 0, 0)) gl_Position.x += 8.0;
#elif defined(TEX)
    if (texelFetch(src, ivec2(0), 0).g != 1.0) gl_Position.x += 8.0;
#else
    if (arg != uvec3(3, 1, 0)[gl_VertexIndex]) gl_Position.x += 8.0;
#endif
}
