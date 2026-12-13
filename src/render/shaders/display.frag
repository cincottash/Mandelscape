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
    return clamp(r, 0.0, 1.0);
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
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0) {
        if (uOver != 0) discard;
        fragColor = vec4(uBackground, 1.0);
        return;
    }
    fragColor = vec4(uSharp != 0 ? catmullRom(ip) : texture(uImage, uv).rgb, 1.0);
}
