// SPDX-License-Identifier: MIT
// The scales, slopes and depth here are specific to examples/relief.cpp and examples/matte.cpp.
// One instance per record, including the separate contour splats.
shader_type spatial;
render_mode unshaded, cull_disabled, depth_test_disabled, shadows_disabled, fog_disabled;

uniform sampler2D records : filter_nearest, repeat_disable;
uniform vec2 tilt;
uniform bool dots;
uniform bool shadow_pass;
uniform bool light_enabled = true;
uniform bool showa = false;
varying flat vec4 pigment;

float word(uvec2 bytes) { return float(bytes.x + (bytes.y << 8u)); }

void vertex() {
    ivec2 origin = ivec2((INSTANCE_ID % 512) * 4, INSTANCE_ID / 512);
    uvec4 p = uvec4(round(texelFetch(records, origin, 0) * 255.0));
    uvec4 depth = uvec4(round(texelFetch(records, origin + ivec2(1,0), 0) * 255.0));
    vec4 shape = round(texelFetch(records, origin + ivec2(2,0), 0) * 255.0);
    pigment = texelFetch(records, origin + ivec2(3,0), 0);

    vec2 center = showa ? vec2(640., 384.) : vec2(384., 240.);
    vec2 xy = vec2(word(p.xy), word(p.zw)) / 16.0 - center;
    float z = (32000. - word(depth.xy)) / 16000.;
    vec2 slope = (vec2(depth.zw) - 128.) * (302. / 1024.);
    if (showa) {
        slope = -(vec2(depth.zw) - 128.) * .037;
    }
    vec3 n = normalize(vec3(-slope, 1.));
    vec3 sun = normalize(vec3(-.37, -.5, 1.) + vec3(tilt * 2., 0.));
    if (light_enabled && !dots) {
        if (showa) {
            sun = normalize(vec3(vec2(-.54, -.68) + tilt * 2.2, 1.));
            float key = max(dot(n, sun), 0.);
            pigment.rgb *= vec3(.91, .945, .973) + vec3(.142, .105, .065) * key;
            float gloss = max(dot(n, normalize(sun + vec3(0., 0., 1.))), 0.);
            pigment.rgb += vec3(.056, .035, .009) * pow(gloss, 12.) * clamp(z*16000./2350.,0.,1.);
        } else {
            pigment.rgb *= .92 + .15 * max(dot(n, sun), 0.);
        }
    }
    // A shallow parallax cue. The input only describes the visible surface.
    if (showa) {
        xy -= .49 * dot(xy, tilt) * tilt;
        xy += tilt * (94. * z * 16000. / 2350. - 25.);
    } else {
        xy += tilt * z * 302.;
    }
    float angle = (shape.z - 127.5) / 40.58;
    vec2 sigma = dots ? vec2(.168) : shape.xy / 30.;
    if (shadow_pass) {
        xy += showa ? vec2(15.,27.) + tilt*46. : vec2(6., 11.) + tilt * 13.;
        sigma *= 2.3;
    }
    vec2 offset = VERTEX.xy * 6. * sigma;
    vec2 dir = vec2(cos(angle), sin(angle));
    xy += mat2(dir, vec2(-dir.y, dir.x)) * offset;
    vec2 extent = showa ? vec2(1250., 930.) : vec2(768., 480.);
    float scale = min(VIEWPORT_SIZE.x / extent.x, VIEWPORT_SIZE.y / extent.y);
    // The Compatibility viewport treats increasing Y as down here.
    POSITION = vec4(xy * 2. * scale / VIEWPORT_SIZE, .5, 1.);
}

void fragment() {
    vec2 d = (UV - .5) * 6.;
    ALBEDO = shadow_pass ? vec3(.015,.072,.095) : pigment.rgb;
    float a = pigment.a * exp(-.5 * dot(d, d));
    ALPHA = shadow_pass ? a * .027 : (dots ? step(dot(d, d), 6.25) : min(a * 1.62, 1.));
}
