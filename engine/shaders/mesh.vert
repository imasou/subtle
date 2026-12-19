#version 460
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"
#include "mesh.glsl"

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec2 outUv;

void main() {
    Vertex v = vertices.v[gl_VertexIndex];
    gl_Position = globals.viewProj * model * vec4(v.position, 1);
    outNormal = transpose(inverse(mat3(model))) * v.normal;
    outUv = v.uv;
}
