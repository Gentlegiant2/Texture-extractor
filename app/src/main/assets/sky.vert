#version 300 es
precision highp float;
uniform vec2 uSpread;    // Half the view's width and height, one unit ahead
out vec3 vDir;

void main() {
    // One triangle that covers the whole screen.
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    vDir = vec3(p * uSpread, -1.0);
    gl_Position = vec4(p, 0.0, 1.0);
}
