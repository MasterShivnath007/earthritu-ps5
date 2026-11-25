#version 330 core
layout(location = 0) in vec3 aDirection;
layout(location = 1) in float aSize;
layout(location = 2) in vec3 aColor;

uniform mat4 uViewProj;
uniform vec3 uCameraPos;
uniform float uPixelScale;
uniform float uAlpha;
uniform float uGmst;

out vec3 vColor;

void main() {
    // The catalogue is fixed in inertial space; the camera lives in the
    // Earth-fixed frame, so the sky turns by GMST.
    float c = cos(uGmst), s = sin(uGmst);
    vec3 dir = vec3(c * aDirection.x + s * aDirection.y,
                    -s * aDirection.x + c * aDirection.y,
                    aDirection.z);
    vec4 clip = uViewProj * vec4(uCameraPos + dir * 2.0e6, 1.0);
    gl_Position = clip;
    gl_PointSize = max(1.0, aSize * uPixelScale);
    vColor = aColor * uAlpha;
}
