#version 300 es
precision highp float;
in vec3 vPosition;
in vec3 vNormal;
in vec4 vTangent;
in vec2 vUv;
in mat2 vLean;
in float vBare;
uniform sampler2D uColor;
uniform sampler2D uNormal;
uniform vec3 uEye;
uniform vec3 uLight;       // Direction towards the light
uniform float uDepth;      // Strength of the relief
uniform sampler2D uRough;
uniform float uShine;      // -1 all matte, 0 as measured, 1 much shinier
uniform int uLook;         // 0 full, 1 clay, 2 normals
uniform vec3 uLightColor;
uniform bool uSpot;        // The light is a spotlight, not a far away sun
uniform vec3 uSpotPos;     // Where it hangs. It points at the middle of the shape.
uniform vec2 uCone;        // Cosines of the angles where its light ends and where it is at full strength
uniform float uSpotFall;   // The squared distance at which the spotlight is as strong as uLightColor
uniform float uSoftLight;  // 0 a hard light, 0.5 a very soft one
uniform float uAmbient;    // Strength of the light from all around
uniform bool uRoom;        // False: the plain light. True: a photographed surrounding (tools/make_env.cpp).
uniform highp sampler2D uEnv;
uniform mat3 uEnvTurn;     // From the world's directions to the picture's
uniform vec3 uSH[9];       // Matte light from all around
uniform bool uTiled;       // The maps repeat as they are
uniform mat3 uTune;        // The color settings picked by hand (ColorLook.kt): uTune * color + uTuneAdd
uniform vec3 uTuneAdd;
uniform float uSharp;
out vec4 oColor;

const float PI = 3.14159265;

// Unless the texture tiles by itself, every second repeat is mirrored, so its edges always meet.
vec2 fold(vec2 t) { return 1.0 - abs(mod(t, 2.0) - 1.0); }

vec3 sky(vec3 d, float rough) {
    float up = d.y * 0.5 + 0.5;
    vec3 c = mix(vec3(0.10, 0.09, 0.08), vec3(0.42, 0.47, 0.55), smoothstep(0.5 - 0.5 * rough - 0.05, 0.5 + 0.5 * rough + 0.05, up));
    // A soft window, visible on shiny surfaces.
    float w = smoothstep(0.80 - 0.4 * rough, 0.96, dot(d, normalize(vec3(-0.5, 0.6, 0.6))));
    return c + w * vec3(1.6, 1.5, 1.4) * (1.0 - 0.8 * rough);
}

// The surrounding in a direction, blurred as a surface of this roughness would reflect it.
vec3 around(vec3 d, float rough) {
    d = uEnvTurn * d;
    vec2 t = vec2(atan(d.x, -d.z) / (2.0 * PI) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / PI);
    return textureLod(uEnv, t, rough * 6.0).rgb;
}

vec3 matte(vec3 d) {
    d = uEnvTurn * d;
    return max(uSH[0] + uSH[1] * d.y + uSH[2] * d.z + uSH[3] * d.x + uSH[4] * d.x * d.y + uSH[5] * d.y * d.z
        + uSH[6] * (3.0 * d.z * d.z - 1.0) + uSH[7] * d.x * d.z + uSH[8] * (d.x * d.x - d.y * d.y), 0.0);
}

// How much of the surrounding a surface mirrors back at this angle (Karis' fit).
float mirrored(float nv, float rough) {
    vec4 r = rough * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float a = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    vec2 ab = vec2(-1.04, 1.04) * a + r.zw;
    return 0.04 * ab.x + ab.y;
}

// The scan's color with the settings picked by hand.
vec3 tuned(vec2 uv, vec2 dx, vec2 dy) {
    vec3 c = textureGrad(uColor, uv, dx, dy).rgb;
    if (uSharp > 0.0) {
        // One texel apart, or one screen pixel when that is more, so it shows at any zoom.
        vec2 apart = max(1.0 / vec2(textureSize(uColor, 0)), vec2(min(length(dx), length(dy))));
        vec3 near = textureGrad(uColor, uv + vec2(apart.x, 0.0), dx, dy).rgb + textureGrad(uColor, uv - vec2(apart.x, 0.0), dx, dy).rgb
            + textureGrad(uColor, uv + vec2(0.0, apart.y), dx, dy).rgb + textureGrad(uColor, uv - vec2(0.0, apart.y), dx, dy).rgb;
        c = clamp(c + uSharp * dot(c - near / 4.0, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    }
    return clamp(uTune * c + uTuneAdd, 0.0, 1.0);
}

void main() {
    bool bare = vBare > 0.5;
    vec2 uv = uTiled ? vUv : fold(vUv);
    vec2 dx = dFdx(vUv), dy = dFdy(vUv);
    vec3 map = textureGrad(uNormal, uv, dx, dy).xyz * 2.0 - 1.0;
    // Mirrored repeats lean the other way.
    if (!uTiled) map.xy *= 1.0 - 2.0 * step(1.0, mod(vUv, 2.0));
    map.xy = clamp(vLean * map.xy, -3.0, 3.0) * uDepth;
    if (bare) map = vec3(0.0, 0.0, 1.0);
    float measured = bare ? 0.8 : textureGrad(uRough, uv, dx, dy).r;
    float rough = clamp(uShine > 0.0 ? measured * (1.0 - 0.75 * uShine) : mix(measured, 1.0, -uShine), 0.06, 1.0);
    vec3 N = normalize(vNormal);
    vec3 T = normalize(vTangent.xyz - N * dot(N, vTangent.xyz));
    vec3 B = cross(N, T) * vTangent.w;
    vec3 n = normalize(T * map.x + B * map.y + N * max(map.z, 0.05));

    if (uLook == 2) { oColor = vec4(normalize(map) * 0.5 + 0.5, 1.0); return; }
    vec3 albedo = uLook == 1 || bare ? vec3(0.3) : pow(tuned(uv, dx, dy), vec3(2.2));

    vec3 V = normalize(uEye - vPosition), L, power = uLightColor;
    if (uSpot) {
        vec3 to = uSpotPos - vPosition;
        L = normalize(to);
        power *= smoothstep(uCone.x, uCone.y, dot(L, normalize(uSpotPos))) * uSpotFall / dot(to, to);
    } else L = normalize(uLight);
    vec3 H = normalize(V + L);
    // A soft light is a big one: it reaches past where the surface turns away, and its highlight spreads.
    float facing = dot(n, L), above = smoothstep(-0.05 - uSoftLight, 0.15, dot(N, L));
    float nl = max(facing, 0.0) * above;
    float wrapped = max((facing + uSoftLight) / (1.0 + uSoftLight), 0.0) * above;
    float nv = max(dot(n, V), 0.02), nh = max(dot(n, H), 0.0), vh = max(dot(V, H), 0.0);
    float a = min(rough * rough + uSoftLight * 0.5, 1.0), a2 = a * a;
    float d = nh * nh * (a2 - 1.0) + 1.0;
    float D = a2 / (PI * d * d);
    float k = (rough + 1.0) * (rough + 1.0) / 8.0;
    float G = 1.0 / ((nl * (1.0 - k) + k) * (nv * (1.0 - k) + k));
    float F = 0.04 + 0.96 * pow(1.0 - vh, 5.0);
    vec3 color = (albedo * (1.0 - F) / PI * wrapped + D * G * F / 4.0 * nl) * power;

    if (uRoom) {
        color += (albedo * matte(n) + around(reflect(-V, n), rough) * mirrored(nv, rough)) * uAmbient;
    } else {
        float Fv = 0.04 + (max(1.0 - rough, 0.04) - 0.04) * pow(1.0 - nv, 5.0);
        color += (albedo * sky(n, 1.0) * 0.6 + sky(reflect(-V, n), rough) * Fv) * uAmbient;
    }
    color = color * (2.51 * color + 0.03) / (color * (2.43 * color + 0.59) + 0.14);
    oColor = vec4(pow(clamp(color, 0.0, 1.0), vec3(1.0 / 2.2)), 1.0);
}
