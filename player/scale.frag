#version 450
// The frame fitted to its rectangle on screen. Enlarging: Catmull-Rom bicubic (sharp, barely any ringing), as nine
// bilinear taps. Shrinking: the average over each screen pixel's footprint, so detail doesn't shimmer.
layout(binding = 0) uniform sampler2D src;  // linear filtering, clamped to the edge
layout(push_constant) uniform Params {
    vec2 src_size;  // the frame, in pixels
    vec2 dst_size;  // its rectangle on screen, in pixels
    vec2 origin;    // that rectangle's top-left corner on screen
    vec2 tex_size;  // the image the frame sits in (its top-left corner; the rest may hold an older, bigger frame)
} p;
layout(location = 0) out vec4 color;

vec2 uv(vec2 px) {  // a position in source pixels to the image's coordinates, never outside the frame
    return clamp(px, vec2(0.5), p.src_size - 0.5) / p.tex_size;
}

vec3 catmull_rom(vec2 pos) {  // pos: in source pixels
    vec2 t1 = floor(pos - 0.5) + 0.5, f = pos - t1;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = uv(t1 - 1.0), t3 = uv(t1 + 2.0), t12 = uv(t1 + w2 / w12);
    vec3 c = texture(src, vec2(t0.x, t0.y)).rgb * w0.x * w0.y + texture(src, vec2(t12.x, t0.y)).rgb * w12.x * w0.y +
             texture(src, vec2(t3.x, t0.y)).rgb * w3.x * w0.y + texture(src, vec2(t0.x, t12.y)).rgb * w0.x * w12.y +
             texture(src, vec2(t12.x, t12.y)).rgb * w12.x * w12.y + texture(src, vec2(t3.x, t12.y)).rgb * w3.x * w12.y +
             texture(src, vec2(t0.x, t3.y)).rgb * w0.x * w3.y + texture(src, vec2(t12.x, t3.y)).rgb * w12.x * w3.y +
             texture(src, vec2(t3.x, t3.y)).rgb * w3.x * w3.y;
    return clamp(c, 0.0, 1.0);
}

vec3 area(vec2 pos, vec2 footprint) {  // footprint: source pixels per screen pixel (> 1)
    ivec2 n = min(ivec2(ceil(footprint - 0.01)), ivec2(4));  // a hair over 1: one tap, not a 2x2 blur
    vec3 sum = vec3(0.0);
    for (int y = 0; y < n.y; y++)
        for (int x = 0; x < n.x; x++) {
            vec2 off = ((vec2(x, y) + 0.5) / vec2(n) - 0.5) * footprint;
            sum += texture(src, uv(pos + off)).rgb;
        }
    return sum / float(n.x * n.y);
}

void main() {
    vec2 footprint = p.src_size / p.dst_size;
    vec2 pos = (gl_FragCoord.xy - p.origin) * footprint;  // this screen pixel's centre, in source pixels
    color = vec4(max(footprint.x, footprint.y) <= 1.0 ? catmull_rom(pos) : area(pos, footprint), 1.0);
}
