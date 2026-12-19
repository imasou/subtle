layout(push_constant, scalar) uniform Push {
    mat4 model;
    vec4 color;
    Globals globals;
    Vertices vertices;
    uint tex;
};
