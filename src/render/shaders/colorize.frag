// Turns the raw numbers of one render into colors: one output pixel averages uSS x uSS raw samples.
// Row 0 of every texture here is the top of the picture.

out vec4 fragColor;

uniform sampler2D uRaw0;      // mu (-1 inside), distance (raw px), normal.xy
uniform sampler2D uRaw1;      // |z| when it first passed 2, angle, stripes, inside value
uniform sampler2D uPalette;   // 1024 x 1, repeating, with its smaller (averaged) copies
uniform int uSS;
// Over 1: the target keeps every sample as a pixel of its own (uSS is 1 then), uDown of them per side to a pixel of
// the picture they were made for. The window keeps its pictures that way: zoomed in up to uDown times they still
// show a computed sample per screen pixel, and the screen averages them where they are drawn smaller.
uniform int uDown;
// The colors as they are, before the adjustments and the effects, and not cut off at white (a float target): the
// screen adds those to the averaged samples (display.frag), as this shader does for a saved picture.
uniform bool uPlain;
uniform ivec2 uRawSize;       // the raw frame's size (its texture may be larger)
uniform bool uFilter;         // average the palette over each pixel's width (off only in tests, for comparison)
uniform ivec2 uOutSize;       // the whole picture's size in pixels
uniform ivec2 uOrigin;        // where this part starts in the whole picture

uniform int uStyle;           // 0 gradient, 1 sine waves, 2 moire, 3 distance, 4 stripes, 5 angle, 6 orbit trap
uniform int uScale;           // 0 linear, 1 square root, 2 log
uniform float uDensity;
uniform float uOffset;
uniform vec3 uSineFreq;
uniform vec3 uSinePhase;
uniform float uSineBase;
uniform float uSineHeight;
uniform float uMoireScale;
uniform vec3 uMoireTint;
uniform float uLightStrength;
uniform vec3 uLightDir;
uniform float uRelief;
uniform float uSpecular;
uniform float uEdgeGlow;
uniform float uEdgeWidth;
uniform vec3 uEdgeColor;
uniform int uInterior;        // 0 solid, 1 diagonal gradient, 2 depth
uniform vec3 uIn1;
uniform vec3 uIn2;
uniform float uHue;           // radians
uniform float uSat;
uniform float uBright;
uniform float uContrast;
uniform float uGamma;
uniform float uVignette;
uniform float uGrain;
uniform float uSeed;

// Detail finer than a pixel, for the styles that follow the iteration count (gradient and sine waves): there the bands
// are narrower than the pixels and average to one flat color.
uniform int uDetail;          // 0 that average, 1 and 2 slower bands, 3 those with dark lines
uniform float uBandWidth;     // how much of the palette a pixel may cover before the bands slow down, in turns
uniform float uBandOrigin;    // where the slower bands count from, in turns
uniform int uStage;           // 0 the colors, 1 the map of the bands' widths, 2 and 3 its smoothing (across, then down)
uniform sampler2D uWidths;    // the map: log2 of the width in palette turns per pixel, times its weight, and the weight
uniform ivec2 uMapSize;
uniform float uCoarse;        // how many pixels of the full picture one pixel of this one stands for (a preview's)
uniform int uStride;          // how many pixels apart the map is smoothed: more in a picture larger than the usual
uniform float uLogPower;     // log of the fractal's power: how the slope of the escape time follows from the distance

const float TAU = 6.28318530717958647692;

const float PI = 3.14159265358979323846;

// A palette color averaged over `width` (in turns of the palette) around t. Where the colors change faster than the
// pixels, a single sample lands anywhere in the palette and the picture turns to static that shimmers as the view
// moves; the average over the pixel's width is what the eye expects there, so fine bands fade to their mean color.
vec3 palette(float t, float width)
{
    float lod = log2(max(width * 1024.0, 1.0e-6));
    return textureLod(uPalette, vec2(fract(t), 0.5), clamp(lod, 0.0, 10.0)).rgb;
}

float bandValue(float mu)
{
    float s;
    if (uScale == 1) s = sqrt(max(mu, 0.0)) * 0.6;
    else if (uScale == 2) s = log2(max(mu, 0.0) + 1.0) * 0.5;
    else s = mu / 24.0;
    return s * uDensity + uOffset;
}

// The pixel counted the way the original Python renders count it: from the left and from the bottom.
ivec2 fromBottomLeft(ivec2 px) { return ivec2(px.x, uOutSize.y - 1 - px.y); }

// The original Python version's exterior: brightness from where |z| first passed 2, times |cos(x * y)| of the
// pixel's own row and column. At this size cos(x * y) changes faster than the pixels, which draws the folds.
vec3 moire(float firstR, ivec2 px)
{
    float v = clamp(1.5 - firstR / 4.0, 0.0, 1.0);
    ivec2 q = fromBottomLeft(px);
    double arg = double(uMoireScale) * double(q.x) * double(q.y);
    const double TAU_D = 6.283185307179586476925LF;
    float r = float(arg - floor(arg / TAU_D) * TAU_D);
    return v * abs(cos(r)) * uMoireTint;
}

vec3 shade(vec3 col, vec2 nrm, bool inside, float strength)
{
    if (inside || strength <= 0.0) return col;
    vec3 N = normalize(vec3(nrm, 1.0 / max(uRelief, 0.01)));
    float diffuse = max(dot(N, uLightDir), 0.0) / max(uLightDir.z, 0.05);
    vec3 R = reflect(-uLightDir, N);
    float spec = pow(max(R.z, 0.0), 24.0) * uSpecular;
    vec3 lit = col * clamp(diffuse, 0.0, 2.2) + vec3(spec);
    return mix(col, lit, strength);
}

// Where in the palette a sample's color is taken (styles other than moire), before fract().
float paletteCoord(vec4 r0, vec4 r1)
{
    if (uStyle == 3) return log2(max(r0.y / float(uSS * uDown), 1.0e-6)) * 0.25 * uDensity + uOffset;
    if (uStyle == 4) return r1.z * uDensity + uOffset;
    if (uStyle == 5) return r1.y / TAU * uDensity + uOffset;
    if (uStyle == 6) return -log2(max(r1.z, 1.0e-12)) * 0.25 * uDensity + uOffset;
    return bandValue(r0.x);
}

// How far the palette coordinate moves from this sample to the next one across and down: the width the color is
// averaged over. Neighbors inside the set, or outside the frame, are left out (the other side is used instead).
vec3 surfaceNormal(vec2 nrm) { return normalize(vec3(nrm, 1.0 / max(uRelief, 0.01))); }

// `bend`: how far the lighting's surface turns from this sample to the next ones (0 = not at all, 2 = opposite).
// Where it turns completely within a pixel, each pixel would catch a random highlight: speckle again.
float coordWidth(ivec2 rawPx, float t, vec2 nrm, out float bend)
{
    float w = 0.0;
    bend = 0.0;
    if (!uFilter) return w;
    vec3 N = surfaceNormal(nrm);
    for (int axis = 0; axis < 2; ++axis) {
        ivec2 d = axis == 0 ? ivec2(1, 0) : ivec2(0, 1);
        ivec2 q = rawPx + d;
        if (q.x >= uRawSize.x || q.y >= uRawSize.y) q = rawPx - d;
        if (q.x < 0 || q.y < 0) continue;
        vec4 n0 = texelFetch(uRaw0, q, 0);
        if (n0.x < 0.0) {
            q = rawPx - d;
            if (q.x < 0 || q.y < 0) continue;
            n0 = texelFetch(uRaw0, q, 0);
            if (n0.x < 0.0) continue;
        }
        float dt = paletteCoord(n0, texelFetch(uRaw1, q, 0)) - t;
        if (uStyle == 5) dt -= round(dt);   // the angle wraps around: the jump where it does is no real change
        w = max(w, abs(dt));
        bend = max(bend, 1.0 - dot(N, surfaceNormal(n0.zw)));
    }
    return w;
}

// log2 of the bands' width at one sample, in palette turns per pixel of the full picture. The slope of the escape time
// follows from the distance to the set; right beside a filament it grows without end, so the width is at most twelve
// times the change over a whole pixel. Neither depends on the samples per pixel, so the bands don't either.
float widthAt(ivec2 rawPx, vec2 muDe)
{
    float side = float(uSS * uDown), t = bandValue(muDe.x);
    float slope = side / (uCoarse * max(muDe.y, 1.0e-12) * uLogPower);   // iterations per pixel of the full picture
    float perIteration = uScale == 1 ? 0.3 / sqrt(max(muDe.x, 1.0))       // (how fast bandValue changes there)
                       : uScale == 2 ? 0.5 / (0.6931472 * (max(muDe.x, 0.0) + 1.0)) : 1.0 / 24.0;
    int pixel = max(1, int(round(side / uCoarse)));
    float change = 0.0;
    for (int axis = 0; axis < 2; ++axis) {
        ivec2 d = axis == 0 ? ivec2(pixel, 0) : ivec2(0, pixel);
        float sum = 0.0, found = 0.0;
        for (int s = -1; s <= 1; s += 2) {
            ivec2 q = rawPx + s * d;
            if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, uRawSize))) continue;
            float mu = texelFetch(uRaw0, q, 0).x;
            if (mu < 0.0) continue;
            sum += abs(bandValue(mu) - t);
            found += 1.0;
        }
        change = max(change, sum / max(found, 1.0));
    }
    return max(log2(max(min(slope * perIteration * uDensity, change * 12.0), 1.0e-6)), -8.0);
}

// The map's value for one pixel: how wide the bands are there, from all of its samples.
vec4 bandWidths(ivec2 px)
{
    int n = uFilter ? uSS * uDown : 0;
    vec2 sum = vec2(0.0);
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            ivec2 q = px * n + ivec2(i, j);
            vec2 muDe = texelFetch(uRaw0, q, 0).xy;
            if (muDe.x >= 0.0) sum += vec2(widthAt(q, muDe), 1.0);
        }
    return vec4(sum / float(max(n * n, 1)), 0.0, 0.0);
}

vec4 smoothed(ivec2 px, ivec2 dir)
{
    // As far as 1.4 pixels of the full picture: less than a pixel of a coarse preview, every few pixels of a large one.
    float narrow = max(uCoarse, 1.0), weights = 1.0;
    vec4 sum = texelFetch(uWidths, px, 0);
    for (int i = 1; i <= 4; ++i) {
        float weight = exp(-0.25 * float(i * i) * narrow * narrow);
        sum += (texelFetch(uWidths, clamp(px + dir * (i * uStride), ivec2(0), uMapSize - 1), 0)
              + texelFetch(uWidths, clamp(px - dir * (i * uStride), ivec2(0), uMapSize - 1), 0)) * weight;
        weights += 2.0 * weight;
    }
    return sum / weights;
}

// log2 of the bands' width around a sample, in palette turns per pixel of the full picture.
float widthAround(ivec2 rawPx)
{
    vec2 p = clamp((vec2(rawPx) + 0.5) / float(uSS * uDown), vec2(0.5), vec2(uMapSize) - 0.5);
    vec2 m = textureLod(uWidths, p / vec2(textureSize(uWidths, 0)), 0.0).rg;
    return m.y > 1.0e-3 ? m.x / m.y : -8.0;
}

vec3 bandColor(float t, float width)
{
    if (uStyle != 1) return palette(t, width);
    // Each wave averaged over the width: a box filter turns cos into cos times sinc.
    vec3 x = PI * uSineFreq * width;
    vec3 damp = mix(vec3(1.0), clamp(sin(x) / max(x, vec3(1.0e-4)), 0.0, 1.0), step(vec3(1.0e-3), x));
    return clamp(vec3(uSineBase) + uSineHeight * damp * cos(TAU * (uSineFreq * t + uSinePhase)), 0.0, 1.0);
}

vec3 sampleColor(ivec2 rawPx, ivec2 outPx)
{
    vec4 r0 = texelFetch(uRaw0, rawPx, 0);
    vec4 r1 = texelFetch(uRaw1, rawPx, 0);
    bool inside = r0.x < 0.0;
    vec3 col;
    if (inside) {
        if (uInterior == 1) {
            ivec2 q = fromBottomLeft(outPx);
            float t = (float(q.x) * float(q.y)) / (float(uOutSize.x) * float(uOutSize.y));
            col = mix(uIn1, uIn2, clamp(t, 0.0, 1.0));
        } else if (uInterior == 2) {
            float t = clamp(sqrt(r1.w) / 2.0, 0.0, 1.0);
            col = mix(uIn1, uIn2, pow(t, 0.6));
        } else {
            col = uIn1;
        }
        return col;
    }
    float bend = 0.0, fine = 0.0;   // fine: 1 where the detail is finer than the pixels
    if (uStyle == 2) {
        col = moire(r1.x, outPx);
    } else {
        // Distance: log2 of the distance estimate; orbit trap: how close the orbit came to the trap, on a log scale
        // (each halving moves 1/4 of a turn). Both move 1/4 turn per halving; the others follow their own value.
        float t = paletteCoord(r0, r1);
        float width = coordWidth(rawPx, t, r0.zw, bend);
        if (uDetail > 0) {
            // Where the bands are too fine for the pixels they slow down, by powers of two so that they stay where
            // they are: each halving of the view on the way in brings them back by one step, faded over.
            float around = widthAround(rawPx);
            float k = max(around - log2(uBandWidth), 0.0);
            float slow = exp2(floor(k));
            float from = uOffset + uBandOrigin;
            col = mix(bandColor((t - from) / slow + from, width / slow),
                      bandColor((t - from) / (slow * 2.0) + from, width / (slow * 2.0)), smoothstep(0.0, 1.0, fract(k)));
            fine = smoothstep(-1.5, 0.7, around);
        } else {
            col = bandColor(t, width);
        }
    }
    // The light fades out where the surface turns too fast for the pixels (its average there is about no light).
    col = shade(col, r0.zw, false, uLightStrength * (1.0 - smoothstep(0.08, 0.6, bend)));
    float de = r0.y / float(uSS * uDown);
    if (uDetail == 3) {
        // Darker the closer to a filament, a little lighter between them.
        float v = smoothstep(-3.5, 0.5, log2(max(de * uCoarse, 1.0e-6)));
        col *= mix(1.0, 0.45 + 0.8 * v, fine);
    }
    if (uEdgeGlow > 0.0) {
        // (Among filaments finer than the pixels everything is close to one: the glow would paint it all one color.)
        float g = uEdgeGlow * exp(-de / max(uEdgeWidth, 0.05)) * (1.0 - 0.8 * fine);
        col = mix(col, uEdgeColor, clamp(g, 0.0, 1.0));
    }
    return col;
}

float hash(vec2 p)
{
    p = fract(p * vec2(443.897, 441.423));
    p += dot(p, p.yx + 19.19);
    return fract((p.x + p.y) * p.x);
}

void main()
{
    ivec2 localPx = ivec2(gl_FragCoord.xy);
    if (uStage > 0) {
        fragColor = uStage == 1 ? bandWidths(localPx) : smoothed(localPx, uStage == 2 ? ivec2(1, 0) : ivec2(0, 1));
        return;
    }
    ivec2 outPx = localPx / uDown + uOrigin;   // the pixel within the whole picture (exports are drawn in pieces)
    vec3 acc = vec3(0.0);
    for (int j = 0; j < uSS; ++j)
        for (int i = 0; i < uSS; ++i) acc += sampleColor(localPx * uSS + ivec2(i, j), outPx);
    vec3 col = acc / float(uSS * uSS);
    if (uPlain) {
        fragColor = vec4(col, 1.0);
        return;
    }

    // Effects, in order: hue, saturation, contrast and brightness, gamma, vignette, grain.
    if (uHue != 0.0) {
        const mat3 toYiq = mat3(0.299, 0.596, 0.211, 0.587, -0.274, -0.523, 0.114, -0.322, 0.312);
        const mat3 toRgb = mat3(1.0, 1.0, 1.0, 0.956, -0.272, -1.106, 0.621, -0.647, 1.703);
        vec3 yiq = toYiq * col;
        float c = cos(uHue), s = sin(uHue);
        yiq.yz = vec2(yiq.y * c - yiq.z * s, yiq.y * s + yiq.z * c);
        col = toRgb * yiq;
    }
    float luma = dot(col, vec3(0.299, 0.587, 0.114));
    col = mix(vec3(luma), col, uSat);
    col = (col - 0.5) * uContrast + 0.5 + uBright;
    col = pow(clamp(col, 0.0, 1.0), vec3(uGamma));
    if (uVignette > 0.0) {
        vec2 c = (vec2(outPx) + 0.5) / vec2(uOutSize) - 0.5;
        float r = length(c * vec2(float(uOutSize.x) / float(uOutSize.y), 1.0)) / length(vec2(float(uOutSize.x) / float(uOutSize.y), 1.0) * 0.5);
        col *= 1.0 - uVignette * smoothstep(0.35, 1.05, r);
    }
    if (uGrain > 0.0) col += (hash(vec2(outPx) + uSeed) - 0.5) * 0.35 * uGrain;
    fragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}
