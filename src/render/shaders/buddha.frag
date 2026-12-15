// Colors the Buddhabrot counts: as the Nebulabrot (red, green and blue from the three iteration limits) or through
// the palette (the three counts together). Row 0 of the output is the top of the picture, as everywhere here.

out vec4 fragColor;

layout(std430, binding = 7) readonly buffer Hist { uint hist[]; };
layout(std430, binding = 8) readonly buffer HistMax { uint histMax[]; };
uniform sampler2D uPalette;
uniform ivec2 uSize;
uniform bool uNebula;
uniform float uExposure;
uniform float uGamma;
uniform float uDensity;
uniform float uOffset;
uniform vec3 uBg;
uniform vec3 uNorm;           // the count each channel shows at full brightness
uniform float uVignette;     // 0 in the window's pictures: the screen adds it (display.frag)
uniform float uGrain;

float hash(vec2 p)
{
    p = fract(p * vec2(443.897, 441.423));
    p += dot(p, p.yx + 19.19);
    return fract((p.x + p.y) * p.x);
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    uint base = uint(p.y * uSize.x + p.x) * 3u;
    vec3 n = vec3(float(hist[base]), float(hist[base + 1u]), float(hist[base + 2u]));
    // Each channel against its own brightest pixels (a high percentile of the counts, GpuEngine::buddhaColorize), on a
    // square-root scale before the gamma, so faint orbits show.
    vec3 m = max(uNorm, vec3(1.0));
    vec3 v = clamp(pow(sqrt(n / m) * uExposure, vec3(uGamma * 2.0)), 0.0, 1.0);
    vec3 col;
    if (uNebula) {
        col = uBg + (1.0 - uBg) * v;
    } else {
        float b = clamp(dot(v, vec3(0.5, 0.3, 0.2)), 0.0, 1.0);
        col = mix(uBg, textureLod(uPalette, vec2(fract(b * uDensity + uOffset), 0.5), 0.0).rgb, clamp(b * 4.0, 0.0, 1.0));
    }
    // The same vignette and grain as colorize.frag's, so saved pictures and the screen agree.
    if (uVignette > 0.0) {
        vec2 c = (vec2(p) + 0.5) / vec2(uSize) - 0.5;
        float r = length(c * vec2(float(uSize.x) / float(uSize.y), 1.0)) / length(vec2(float(uSize.x) / float(uSize.y), 1.0) * 0.5);
        col *= 1.0 - uVignette * smoothstep(0.35, 1.05, r);
    }
    if (uGrain > 0.0) col += (hash(vec2(p)) - 0.5) * 0.35 * uGrain;
    fragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}
