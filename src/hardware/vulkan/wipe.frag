#version 450
layout(set=0,binding=0) uniform texture2D startImage;
layout(set=1,binding=0) uniform sampler nearestSampler;
layout(set=2,binding=0) uniform texture2D endImage;
layout(set=3,binding=0) uniform texture2D fadeMask;
layout(location=0) in vec2 uv;
layout(location=1) in vec4 color;
layout(location=0) out vec4 outputColor;
layout(push_constant) uniform Wipe {
    layout(offset=72) uint mode;
} wipe;

void main()
{
    float mask = texture(sampler2D(fadeMask, nearestSampler), uv).a;
    vec3 start = texture(sampler2D(startImage, nearestSampler), uv).rgb;
    vec3 end = texture(sampler2D(endImage, nearestSampler), uv).rgb;
    if (wipe.mode == 0)
    {
        outputColor = vec4(mix(start, end, mask), 1.0);
        return;
    }

    bool fadeIn = color.a >= 0.5;
    vec3 base = fadeIn ? end : start;
    // Blend in the same RGB space as the captured screen. The old
    // subtractive fade clipped most of the image before the mask finished.
    vec3 target = wipe.mode == 2 ? vec3(1.0) : vec3(0.0);
    float strength = fadeIn ? 1.0 - mask : mask;
    outputColor = vec4(mix(base, target, strength), 1.0);
}
