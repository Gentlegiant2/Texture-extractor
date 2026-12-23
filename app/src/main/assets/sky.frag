#version 300 es
precision highp float;
in vec3 vDir;
uniform highp sampler2D uEnv;
uniform mat3 uEnvTurn;
out vec4 oColor;

// The surrounding behind the shape, out of focus.
void main() {
    vec3 d = uEnvTurn * normalize(vDir);
    vec2 t = vec2(atan(d.x, -d.z) / 6.2831853 + 0.5, acos(clamp(d.y, -1.0, 1.0)) / 3.14159265);
    vec3 c = textureLod(uEnv, t, 1.8).rgb * 0.8;
    c = c * (2.51 * c + 0.03) / (c * (2.43 * c + 0.59) + 0.14);
    // A trace of noise hides the steps in smooth gradients.
    float noise = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
    oColor = vec4(pow(clamp(c, 0.0, 1.0), vec3(1.0 / 2.2)) + noise / 255.0, 1.0);
}
