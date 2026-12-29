// Draws a finished picture on the screen, moved, zoomed and turned to the current view, so the picture follows
// every movement at once while the next render is computed. Row 0 of the picture is its top.
// Several pictures are drawn in turn, the best one for the current view last (uOver: nothing outside the picture).
// A magnified picture is filtered with a Catmull-Rom spline, which keeps edges far sharper than plain bilinear.

out vec4 fragColor;

uniform sampler2D uImage;
uniform vec2 uImageSize;     // pixels of the picture
uniform vec2 uScreen;        // pixels of the screen area
uniform mat2 uM;             // current view units -> picture view units
uniform vec2 uT;
uniform vec3 uBackground;
uniform int uOver;           // 1: drawn over what is there already
uniform int uSharp;          // 1: the picture is magnified
uniform float uFeather;      // drawn over another picture without covering the screen: its rim fades out (share of its height)
uniform float uOpacity;      // drawn over another picture: how much of it shows (a new picture fading in)
// The vignette and the grain belong to the screen, not to a picture: a picture shown moved or zoomed would carry
// its darkened corners and its grain along (a dim frame growing across the screen during a zoom). The same formulas
// as colorize.frag, which puts them into saved pictures.
uniform float uVignette;
uniform float uGrain;
// The color adjustments are the screen's too: the window's pictures keep every anti-aliasing sample as a pixel, and
// a saved picture adjusts the average of a pixel's samples, not each sample (the two differ along edges).
uniform float uHue;          // radians
uniform float uSat;
uniform float uBright;
uniform float uContrast;
uniform float uGamma;
// Over 1: the picture is drawn exactly uBox times smaller, pixel on pixel (a picture at rest, kept at its samples'
// resolution): each screen pixel is the plain average of its uBox x uBox samples, as colorize.frag averages them.
uniform int uBox;
// A magnified picture sharpened: each pixel pushed away from the average of its four neighbors, and held within
// their range so no halos appear. No detail is added; edges only read as crisper until the real picture arrives.
uniform float uSharpen;      // 0 off; grows with the magnification
// Over 0: the picture doesn't reach the screen's rim (a zoom out faster than pictures can be made). What lies past its
// edge is filled with its own colors nearby, far out of focus (from the smaller copy of this level), instead of a dark
// frame, and its edge fades into them.
uniform float uAround;

float hash(vec2 p)
{
    p = fract(p * vec2(443.897, 441.423));
    p += dot(p, p.yx + 19.19);
    return fract((p.x + p.y) * p.x);
}

// Catmull-Rom in 9 bilinear lookups (the 16 texels around `ip`, in picture pixels).
vec3 catmullRom(vec2 ip)
{
    vec2 c = floor(ip - 0.5) + 0.5;
    vec2 f = ip - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = (c - 1.0) / uImageSize;
    vec2 t3 = (c + 2.0) / uImageSize;
    vec2 t12 = (c + w2 / w12) / uImageSize;
    vec3 r = vec3(0.0);
    r += textureLod(uImage, vec2(t0.x, t0.y), 0.0).rgb * (w0.x * w0.y);
    r += textureLod(uImage, vec2(t12.x, t0.y), 0.0).rgb * (w12.x * w0.y);
    r += textureLod(uImage, vec2(t3.x, t0.y), 0.0).rgb * (w3.x * w0.y);
    r += textureLod(uImage, vec2(t0.x, t12.y), 0.0).rgb * (w0.x * w12.y);
    r += textureLod(uImage, vec2(t12.x, t12.y), 0.0).rgb * (w12.x * w12.y);
    r += textureLod(uImage, vec2(t3.x, t12.y), 0.0).rgb * (w3.x * w12.y);
    r += textureLod(uImage, vec2(t0.x, t3.y), 0.0).rgb * (w0.x * w3.y);
    r += textureLod(uImage, vec2(t12.x, t3.y), 0.0).rgb * (w12.x * w3.y);
    r += textureLod(uImage, vec2(t3.x, t3.y), 0.0).rgb * (w3.x * w3.y);
    return max(r, vec3(0.0));   // (the pictures aren't cut off at white: the adjustments below come first)
}

vec3 around(vec2 uv)
{
    float away = length((uv - clamp(uv, 0.0, 1.0)) * vec2(uImageSize.x / uImageSize.y, 1.0));   // in picture heights
    float level = uAround + min(2.0, away);
    vec2 at = 1.0 - abs(mod(uv, 2.0) - 1.0);   // mirrored at the edges: they go on without a step
    vec2 d = vec2(0.09 * uImageSize.y / uImageSize.x, 0.09);
    return 0.25 * (textureLod(uImage, at + d, level).rgb + textureLod(uImage, at - d, level).rgb
                   + textureLod(uImage, at + vec2(d.x, -d.y), level).rgb + textureLod(uImage, at + vec2(-d.x, d.y), level).rgb);
}

void main()
{
    vec2 px = vec2(gl_FragCoord.x, uScreen.y - gl_FragCoord.y);   // from the top-left
    float half_h = 0.5 * uScreen.y;
    vec2 q = vec2((px.x - 0.5 * uScreen.x) / half_h, -(px.y - half_h) / half_h);
    vec2 qo = uM * q + uT;
    float ih = 0.5 * uImageSize.y;
    vec2 ip = vec2(qo.x * ih + 0.5 * uImageSize.x, -qo.y * ih + ih);
    vec2 uv = ip / uImageSize;
    bool outside = uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0;
    if (outside && uAround <= 0.0) {
        if (uOver != 0) discard;
        fragColor = vec4(uBackground, 1.0);
        return;
    }
    vec3 col;
    if (outside) {
        col = around(uv);
    } else if (uBox > 1) {
        ivec2 first = ivec2(floor(ip / float(uBox))) * uBox;
        ivec2 last = ivec2(uImageSize) - 1;
        col = vec3(0.0);
        for (int j = 0; j < uBox; ++j)
            for (int i = 0; i < uBox; ++i) col += texelFetch(uImage, min(first + ivec2(i, j), last), 0).rgb;
        col /= float(uBox * uBox);
    } else {
        col = uSharp != 0 ? catmullRom(ip) : texture(uImage, uv).rgb;
        if (uSharp != 0 && uSharpen > 0.0) {
            vec2 px1 = 1.0 / uImageSize;
            vec3 a = textureLod(uImage, uv + vec2(px1.x, 0.0), 0.0).rgb, b = textureLod(uImage, uv - vec2(px1.x, 0.0), 0.0).rgb;
            vec3 c = textureLod(uImage, uv + vec2(0.0, px1.y), 0.0).rgb, d = textureLod(uImage, uv - vec2(0.0, px1.y), 0.0).rgb;
            vec3 lo = min(min(min(a, b), min(c, d)), col), hi = max(max(max(a, b), max(c, d)), col);
            col = clamp(col + uSharpen * (col - 0.25 * (a + b + c + d)), lo, hi);
        }
    }
    if (uAround > 0.0 && !outside) {
        vec2 rim = min(uv, 1.0 - uv) * vec2(uImageSize.x / uImageSize.y, 1.0);
        float inside = smoothstep(0.0, 0.08, min(rim.x, rim.y));
        if (inside < 1.0) col = mix(around(uv), col, inside);
    }
    // Hue, saturation, contrast and brightness, gamma: colorize.frag's steps, in its order.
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
        float aspect = uScreen.x / uScreen.y;
        vec2 c = px / uScreen - 0.5;
        float r = length(c * vec2(aspect, 1.0)) / length(vec2(aspect, 1.0) * 0.5);
        col *= 1.0 - uVignette * smoothstep(0.35, 1.05, r);
    }
    if (uGrain > 0.0) col += (hash(floor(px)) - 0.5) * 0.35 * uGrain;
    float alpha = 1.0;
    if (uOver != 0 && uFeather > 0.0) {
        vec2 rim = min(uv, 1.0 - uv) * vec2(uImageSize.x / uImageSize.y, 1.0);
        alpha = smoothstep(0.0, uFeather, min(rim.x, rim.y));
    }
    if (uOver != 0) alpha *= uOpacity;
    fragColor = vec4(clamp(col, 0.0, 1.0), alpha);
}
