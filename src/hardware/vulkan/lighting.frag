#version 450
layout(set=0,binding=0) uniform texture2D image;
layout(set=1,binding=0) uniform sampler filterMode;
#ifdef PALETTE
layout(set=2,binding=0) uniform texture2D paletteLookup;
layout(set=3,binding=0) uniform texture2D paletteColors;
#endif
layout(location=0) in vec2 uv;
layout(location=1) in vec4 color;
layout(location=0) out vec4 outputColor;

layout(push_constant) uniform Draw {
    mat4 transform;
    uint rgba;
    float cutoff;
    uint wipeMode;
    uint tint;
    uint fade;
    uint light;
    uint effect;
    float time;
} draw;

void main()
{
    const uint wallEffect = 2u, waterEffect = 3u, fogEffect = 4u;
    const uint paletteEffect = 5u, colormapEffect = 6u;
    float distance = gl_FragCoord.z / gl_FragCoord.w;
    vec2 texcoord = uv;
    if (draw.effect == waterEffect) {
        float phase = -3.14159265 * distance * 0.0125 + draw.time * 2.0;
        texcoord -= vec2(sin(phase), cos(phase)) * 0.025;
    }
    vec4 texel = draw.effect == fogEffect ? vec4(1.0) : texture(sampler2D(image, filterMode), texcoord);
    vec4 base = texel * color;
    if (base.a <= draw.cutoff)
        discard;

    float lightLevel = float(draw.light & 255u);
    float startmap = (15.0 - clamp(lightLevel / 17.0, 0.0, 15.0)) * 4.0;
    float lightz = clamp(distance / 16.0, 0.0, 127.0);
    float scale = 80.0 / (lightz + 1.0);
    bool walls = draw.effect == wallEffect;
    float colormap = max(startmap * (walls ? 1.05 : 1.06) - scale * (walls ? 2.2 : 1.15),
                         (155.0 - lightLevel) * 0.26);
#ifdef PALETTE
    vec3 rgb = draw.effect == wallEffect ? base.rgb : texel.rgb;
    ivec3 entry = ivec3(floor(clamp(rgb, 0.0, 1.0) * 63.0 + 0.5));
    float index = texelFetch(sampler2D(paletteLookup, filterMode), ivec2(entry.x + 64 * entry.y, entry.z), 0).r;
    int row = draw.effect == paletteEffect ? 0 : int(clamp(floor(colormap), 0.0, 31.0));
    if (draw.effect == colormapEffect)
        row = int(clamp(lightLevel, 0.0, 31.0));
    outputColor = texelFetch(sampler2D(paletteColors, filterMode), ivec2(int(round(index * 255.0)), row), 0);
    outputColor.a = base.a;
#else
    float darkness = clamp(floor(colormap) + 0.5, 0.0, 31.0) / 32.0;
    float first = float((draw.light >> 8) & 255u);
    float last = float((draw.light >> 16) & 255u);
    if (first != 0.0 || last != 31.0)
        darkness = first == last ? step(first, darkness * 31.0)
                                : clamp((darkness * 31.0 - first) / (last - first), 0.0, 1.0);

    vec4 tint = unpackUnorm4x8(draw.tint);
    vec3 lit = clamp(mix(base.rgb, length(base.rgb) * tint.rgb, sqrt(tint.a)), 0.0, 1.0);
    outputColor = vec4(mix(lit, unpackUnorm4x8(draw.fade).rgb, darkness), base.a);
#endif
}
