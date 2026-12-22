layout(push_constant, scalar) uniform Push {
    mat4 model;
    vec4 color;
    Globals globals;
    Vertices vertices;
    Bones bones; // 0 for meshes that do not bend
    uint tex;
};
