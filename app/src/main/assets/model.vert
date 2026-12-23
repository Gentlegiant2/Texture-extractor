#version 300 es
precision highp float;
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aTangent;   // w: sign is the bitangent's direction, size how far relief may lift
layout(location = 3) in vec2 aUv;        // In model units along the surface, so textures keep their proportions
uniform mat4 uViewProjection;
uniform mat3 uTurn;
uniform mat3 uPlace;      // From texture positions to the maps: size, place and turn (UvMap.kt)
uniform vec2 uCross;      // What dragged corners add to that: uCross * aUv.x * aUv.y
uniform float uAcross;    // Repeats per model unit along an untouched part
uniform float uAspect;    // The maps' width over their height
uniform float uLift;      // Model units between height 0 and 1
uniform float uBlur;      // Which level of the height map the mesh follows
uniform highp sampler2D uHeight;
uniform bool uTiled;
out vec3 vPosition;
out vec3 vNormal;
out vec4 vTangent;
out vec2 vUv;
out mat2 vLean;           // Turns and stretches the normal map's lean along with the texture
out float vBare;          // 1 on the back and sides of the plane, which carry no scan

vec2 fold(vec2 t) { return 1.0 - abs(mod(t, 2.0) - 1.0); }

void main() {
    vBare = aUv.x < -5.0 ? 1.0 : 0.0;
    vUv = (uPlace * vec3(aUv, 1.0)).xy + uCross * aUv.x * aUv.y;
    // How the texture moves along the surface here, compared with an untouched part, in square texture units.
    vec2 along = uPlace[0].xy + uCross * aUv.y;
    vec2 upward = uPlace[1].xy + uCross * aUv.x;
    mat2 stretch = mat2(along.x, along.y / uAspect, upward.x, upward.y / uAspect) / uAcross;
    // Relief keeps the texture's proportions: what is shown smaller is shown that much lower.
    float shrink = sqrt(abs(determinant(stretch)));
    vLean = transpose(stretch) / max(shrink, 0.05);
    // A blurrier level suits the mesh, which is coarser than the texture. The normal map adds the rest.
    float h = textureLod(uHeight, uTiled ? vUv : fold(vUv), uBlur).r - 0.5;
    vec3 p = uTurn * (aPosition + aNormal * h * (uLift / max(shrink, 0.1)) * abs(aTangent.w));
    vPosition = p;
    vNormal = uTurn * aNormal;
    vTangent = vec4(uTurn * aTangent.xyz, sign(aTangent.w));
    gl_Position = uViewProjection * vec4(p, 1.0);
}
