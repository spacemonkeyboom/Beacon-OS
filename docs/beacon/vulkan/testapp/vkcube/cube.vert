#version 450
// SPDX-License-Identifier: MIT
layout(push_constant) uniform PC { mat4 mvp; } pc;
layout(location = 0) out vec3 color;
// 36 vertices of a unit cube, generated from gl_VertexIndex
const vec3 p[8] = vec3[](vec3(-1,-1,-1), vec3(1,-1,-1), vec3(1,1,-1), vec3(-1,1,-1),
                         vec3(-1,-1,1), vec3(1,-1,1), vec3(1,1,1), vec3(-1,1,1));
const int idx[36] = int[](0,2,1, 0,3,2,  4,5,6, 4,6,7,  0,1,5, 0,5,4,
                          3,6,2, 3,7,6,  0,4,7, 0,7,3,  1,2,6, 1,6,5);
const vec3 face[6] = vec3[](vec3(1,0.2,0.2), vec3(0.2,1,0.2), vec3(0.2,0.2,1),
                            vec3(1,1,0.2), vec3(1,0.2,1), vec3(0.2,1,1));
void main() {
    vec3 v = p[idx[gl_VertexIndex]];
    color = face[gl_VertexIndex / 6] * (0.6 + 0.4 * (v.z * 0.5 + 0.5));
    gl_Position = pc.mvp * vec4(v, 1.0);
}
