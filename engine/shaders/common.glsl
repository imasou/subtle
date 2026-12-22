#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_nonuniform_qualifier : require

// These layouts mirror the structs in renderer.h.
struct Vertex { vec3 position; vec3 normal; vec2 uv; uint joints; uint weights; };
struct Sprite { vec2 position; vec2 size; vec4 uv; vec4 color; uint tex; float rotation; };

layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Vertices { Vertex v[]; };
layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Sprites { Sprite s[]; };
layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer Bones { mat4 m[]; };
layout(buffer_reference, scalar) readonly buffer Globals {
    mat4 viewProj;
    vec3 sunDirection;
    float ambient;
    vec2 screen;
};
