#version 300 es
precision highp float;
in vec3 vDir;
uniform highp sampler2D uEnv;
uniform mat3 uEnvTurn;
uniform float uSoft;     // 0 as sharp as the picture is, 1 fully out of focus
uniform float uDim;      // Darkened together with the light from all around
out vec4 oColor;

// One level of the picture, smoothed over 4 x 4 pixels, so that enlarging it shows no grid.
vec3 smoothed(vec2 t, int level) {
    vec2 size = vec2(textureSize(uEnv, level));
    vec2 p = t * size - 0.5;
    vec2 i = floor(p), f = p - i;
    vec2 f2 = f * f, f3 = f2 * f;
    vec2 w0 = (1.0 - 3.0 * f + 3.0 * f2 - f3) / 6.0;
    vec2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    vec2 w3 = f3 / 6.0;
    vec2 g0 = w0 + w1, g1 = 1.0 - g0;
    vec2 a = (i - 0.5 + w1 / g0) / size;
    vec2 b = (i + 1.5 + w3 / g1) / size;
    float l = float(level);
    return mix(mix(textureLod(uEnv, vec2(b.x, b.y), l).rgb, textureLod(uEnv, vec2(a.x, b.y), l).rgb, g0.x),
               mix(textureLod(uEnv, vec2(b.x, a.y), l).rgb, textureLod(uEnv, vec2(a.x, a.y), l).rgb, g0.x), g0.y);
}

// The surrounding behind the shape.
void main() {
    vec3 d = uEnvTurn * normalize(vDir);
    vec2 t = vec2(atan(d.x, -d.z) / 6.2831853 + 0.5, acos(clamp(d.y, -1.0, 1.0)) / 3.14159265);
    float level = uSoft * 5.0;
    int sharper = int(floor(level));
    vec3 c = mix(smoothed(t, sharper), smoothed(t, min(sharper + 1, 5)), level - float(sharper)) * 0.8 * uDim;
    c = c * (2.51 * c + 0.03) / (c * (2.43 * c + 0.59) + 0.14);
    // A trace of noise hides the steps in smooth gradients.
    float noise = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
    oColor = vec4(pow(clamp(c, 0.0, 1.0), vec3(1.0 / 2.2)) + noise / 255.0, 1.0);
}
