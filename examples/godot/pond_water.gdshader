// SPDX-License-Identifier: MIT
// The background is generated at display time. No water is in the stream.
shader_type spatial;
render_mode unshaded, cull_disabled, depth_test_disabled, shadows_disabled, fog_disabled;
uniform float phase;

float hash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * vec3(.1031, .1030, .0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
float field(vec2 p) {
    vec2 i = floor(p);
    vec2 f = smoothstep(vec2(0.), vec2(1.), fract(p));
    return mix(mix(hash(i),hash(i+vec2(1.,0.)),f.x),
               mix(hash(i+vec2(0.,1.)),hash(i+1.),f.x), f.y);
}
void vertex() {
    POSITION = vec4(VERTEX.xy * 2., .9, 1.);
}
void fragment() {
    vec2 uv = UV - .5;
    vec2 p = uv * vec2(4.4, 4.9);
    vec2 drift = vec2(cos(phase),sin(phase))*.14;
    p += 1.56 * vec2(field(p+drift),field(p.yx-drift));
    float v = mix(field(p),field(p*2.2-drift),.25);
    float sun = clamp(.65 - uv.y*.5 - uv.x*.43 + .65*(v-.5),0.,1.);
    vec3 base = mix(vec3(.01,.096,.16),vec3(.10,.43,.45),sun);
    float wave = 1. / (1. + 4200. * (v-.54) * (v-.54));
    ALBEDO = (base + vec3(.026,.081,.073)*wave) * (1.-.88*dot(uv,uv));
}
