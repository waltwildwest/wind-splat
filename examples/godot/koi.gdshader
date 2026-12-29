// SPDX-License-Identifier: MIT
// Isotropic sample viewer. The CPU sample also sorts for alpha blending.
shader_type spatial;
render_mode unshaded, cull_disabled, depth_test_disabled, shadows_disabled, fog_disabled;
uniform sampler2D records : filter_nearest, repeat_disable;
uniform vec2 orbit;
uniform float radius = 1.0;
varying flat vec4 pigment;

float read_word(ivec2 address) {
    uvec4 b = uvec4(round(texelFetch(records, address, 0) * 255.0));
    return uintBitsToFloat(b.x | (b.y << 8u) | (b.z << 16u) | (b.w << 24u));
}

void vertex() {
    ivec2 at = ivec2((INSTANCE_ID % 128) * 8, INSTANCE_ID / 128);
    vec3 p = vec3(read_word(at), -read_word(at + ivec2(1, 0)), read_word(at + ivec2(2, 0)));
    float sigma = read_word(at + ivec2(3, 0));
    pigment = texelFetch(records, at + ivec2(6, 0), 0);
    vec2 s = sin(orbit);
    vec2 c = cos(orbit);
    p.xz = mat2(vec2(c.x, s.x), vec2(-s.x, c.x)) * p.xz;
    p.yz = mat2(vec2(c.y, s.y), vec2(-s.y, c.y)) * p.yz;
    vec2 scale = 1.14 * min(VIEWPORT_SIZE.y, VIEWPORT_SIZE.x / 1.777778) / VIEWPORT_SIZE;
    POSITION = vec4((p.xy + VERTEX.xy * sigma * 6.0 * radius) * scale, 0.5, 1.0);
}

void fragment() {
    vec2 offset = (UV - 0.5) * 6.0;
    ALBEDO = pigment.rgb;
    ALPHA = pigment.a * exp(-0.5 * dot(offset, offset));
}
