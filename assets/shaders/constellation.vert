#version 330 core
layout(location = 0) in vec3 aDirection;
uniform mat4 uViewProj;
uniform vec3 uCameraPos;
uniform float uGmst;
void main() {
    float c = cos(uGmst), s = sin(uGmst);
    vec3 dir = vec3(c * aDirection.x + s * aDirection.y,
                    -s * aDirection.x + c * aDirection.y,
                    aDirection.z);
    gl_Position = uViewProj * vec4(uCameraPos + dir * 2.0e6, 1.0);
}
