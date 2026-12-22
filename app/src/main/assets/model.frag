#version 300 es
precision highp float;
in vec3 vPosition;
in vec3 vNormal;
in vec4 vTangent;
in vec2 vUv;
uniform sampler2D uColor;
uniform sampler2D uNormal;
uniform vec3 uEye;
uniform vec3 uLight;       // Direction towards the light
uniform float uDepth;      // Strength of the relief
uniform sampler2D uRough;
uniform float uShine;      // -1 all matte, 0 as measured, 1 much shinier
uniform int uLook;         // 0 full, 1 clay, 2 normals
out vec4 oColor;

const float PI = 3.14159265;

// Every second repeat is mirrored, so the texture's edges always meet.
vec2 fold(vec2 t) { return 1.0 - abs(mod(t, 2.0) - 1.0); }

vec3 sky(vec3 d, float rough) {
    float up = d.y * 0.5 + 0.5;
    vec3 c = mix(vec3(0.10, 0.09, 0.08), vec3(0.42, 0.47, 0.55), smoothstep(0.5 - 0.5 * rough - 0.05, 0.5 + 0.5 * rough + 0.05, up));
    // A soft window, visible on shiny surfaces.
    float w = smoothstep(0.80 - 0.4 * rough, 0.96, dot(d, normalize(vec3(-0.5, 0.6, 0.6))));
    return c + w * vec3(1.6, 1.5, 1.4) * (1.0 - 0.8 * rough);
}

void main() {
    bool bare = vUv.x < -5.0;    // The back and sides of the plane carry no scan.
    vec2 uv = fold(vUv);
    vec2 dx = dFdx(vUv), dy = dFdy(vUv);
    vec3 map = textureGrad(uNormal, uv, dx, dy).xyz * 2.0 - 1.0;
    // Mirrored repeats lean the other way.
    map.xy *= 1.0 - 2.0 * step(1.0, mod(vUv, 2.0));
    map.xy *= uDepth;
    if (bare) map = vec3(0.0, 0.0, 1.0);
    float measured = bare ? 0.8 : textureGrad(uRough, uv, dx, dy).r;
    float rough = clamp(uShine > 0.0 ? measured * (1.0 - 0.75 * uShine) : mix(measured, 1.0, -uShine), 0.06, 1.0);
    vec3 N = normalize(vNormal);
    vec3 T = normalize(vTangent.xyz - N * dot(N, vTangent.xyz));
    vec3 B = cross(N, T) * vTangent.w;
    vec3 n = normalize(T * map.x + B * map.y + N * max(map.z, 0.05));

    if (uLook == 2) { oColor = vec4(normalize(map) * 0.5 + 0.5, 1.0); return; }
    vec3 albedo = uLook == 1 || bare ? vec3(0.3) : pow(textureGrad(uColor, uv, dx, dy).rgb, vec3(2.2));

    vec3 V = normalize(uEye - vPosition), L = normalize(uLight), H = normalize(V + L);
    float nl = max(dot(n, L), 0.0) * smoothstep(-0.05, 0.15, dot(N, L));
    float nv = max(dot(n, V), 0.02), nh = max(dot(n, H), 0.0), vh = max(dot(V, H), 0.0);
    float a = rough * rough, a2 = a * a;
    float d = nh * nh * (a2 - 1.0) + 1.0;
    float D = a2 / (PI * d * d);
    float k = (rough + 1.0) * (rough + 1.0) / 8.0;
    float G = 1.0 / ((nl * (1.0 - k) + k) * (nv * (1.0 - k) + k));
    float F = 0.04 + 0.96 * pow(1.0 - vh, 5.0);
    vec3 color = (albedo * (1.0 - F) / PI + D * G * F / 4.0) * nl * vec3(2.7, 2.6, 2.45);

    float Fv = 0.04 + (max(1.0 - rough, 0.04) - 0.04) * pow(1.0 - nv, 5.0);
    color += albedo * sky(n, 1.0) * 0.6 + sky(reflect(-V, n), rough) * Fv;
    color = color * (2.51 * color + 0.03) / (color * (2.43 * color + 0.59) + 0.14);
    oColor = vec4(pow(clamp(color, 0.0, 1.0), vec3(1.0 / 2.2)), 1.0);
}
