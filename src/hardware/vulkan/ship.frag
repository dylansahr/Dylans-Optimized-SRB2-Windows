#version 450
layout(set=0,binding=0) uniform texture2D image;
layout(set=1,binding=0) uniform sampler filterMode;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 color;
layout(location=0) out vec4 outputColor;
layout(push_constant) uniform Draw {
    mat4 transform;
    uint rgba;
    float cutoff;
} draw;
void main()
{
    vec4 pixel = texture(sampler2D(image, filterMode), uv) * color;
    if (pixel.a <= draw.cutoff)
        discard;
    outputColor = pixel;
}

