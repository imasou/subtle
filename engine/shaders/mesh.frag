#version 460
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"
#include "mesh.glsl"

layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(location = 0) in vec3 inNormal;
layout(location = 1) in vec2 inUv;
layout(location = 0) out vec4 outColor;

void main() {
    vec4 texel = texture(textures[tex], inUv);
    if (texel.a < 0.5) discard;
    float sun = max(dot(normalize(inNormal), -globals.sunDirection), 0);
    outColor = vec4(texel.rgb * color.rgb * (globals.ambient + sun), 1);
}
