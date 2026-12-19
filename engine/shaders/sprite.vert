#version 460
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"

layout(push_constant, scalar) uniform Push { Globals globals; Sprites sprites; };
layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColor;
layout(location = 2) flat out uint outTex;

const vec2 corners[6] = vec2[](vec2(0,0), vec2(1,0), vec2(1,1), vec2(0,0), vec2(1,1), vec2(0,1));

void main() {
    Sprite s = sprites.s[gl_InstanceIndex];
    vec2 corner = corners[gl_VertexIndex];
    vec2 offset = (corner - 0.5) * s.size;
    float c = cos(s.rotation), n = sin(s.rotation);
    vec2 pixel = s.position + s.size * 0.5 + mat2(c, n, -n, c) * offset;
    vec2 ndc = pixel / globals.screen * 2 - 1;
    gl_Position = vec4(ndc.x, -ndc.y, 0, 1); // the viewport is flipped to y-up
    outUv = mix(s.uv.xy, s.uv.zw, corner);
    outColor = s.color;
    outTex = s.tex;
}
