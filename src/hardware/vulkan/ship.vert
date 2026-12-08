#version 450
layout(location=0) in vec3 position;
layout(location=1) in vec2 texcoord;
#ifdef SKY
layout(location=2) in vec4 vertexColor;
#endif
layout(location=0) out vec2 uv;
layout(location=1) out vec4 color;
layout(push_constant) uniform Draw {
    mat4 transform;
    uint rgba;
    float cutoff;
} draw;
void main()
{
    vec4 p = draw.transform * vec4(position, 1.0);
    gl_Position = vec4(p.x, -p.y, 0.5 * (p.z + p.w), p.w);
    uv = texcoord;
#ifdef SKY
    color = vertexColor;
#else
    color = unpackUnorm4x8(draw.rgba);
#endif
}

