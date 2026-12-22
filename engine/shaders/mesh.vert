#version 460
#extension GL_GOOGLE_include_directive : require
#include "common.glsl"
#include "mesh.glsl"

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec2 outUv;

void main() {
    Vertex v = vertices.v[gl_VertexIndex];
    mat4 world = model;
    if (uvec2(bones) != uvec2(0)) {
        vec4 weights = unpackUnorm4x8(v.weights);
        mat4 skin = mat4(0);
        for (int i = 0; i < 4; i++) skin += weights[i] * bones.m[(v.joints >> (8 * i)) & 0xff];
        world = model * skin;
    }
    gl_Position = globals.viewProj * world * vec4(v.position, 1);
    outNormal = transpose(inverse(mat3(world))) * v.normal;
    outUv = v.uv;
}
