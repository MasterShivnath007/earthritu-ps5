#version 330 core
layout(location = 0) in vec2 aPos;
uniform vec4 uRect;       // panel rect, pixels, top-left origin
uniform vec2 uResolution; // screen size, pixels
uniform float uPad;       // extra quad around the panel for the soft shadow
out vec2 vPanelPx;        // pixel offset from the panel's top-left corner
void main() {
    vec2 unit = aPos * 0.5 + 0.5;
    vec2 total = uRect.zw + vec2(uPad * 2.0);
    vec2 px = (uRect.xy - vec2(uPad)) + unit * total;
    vPanelPx = unit * total - vec2(uPad);
    vec2 ndc = vec2(px.x / uResolution.x * 2.0 - 1.0,
                    1.0 - px.y / uResolution.y * 2.0);
    gl_Position = vec4(ndc, 0.0, 1.0);
}
