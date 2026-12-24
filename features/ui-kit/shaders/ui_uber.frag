precision highp float;
precision highp int;

// Mode 0 is sprite.frag. Mode 1 is a rounded panel, mode 2 a disc, ring or arc;
// both are signed distances in layout units, antialiased over one screen pixel
// through screen derivatives, so they stay crisp at any UI scale and under
// rotation. main() takes every derivative before its first branch, and nothing
// after it does: Direct3D runs both sides of a branch that holds one, and a plain
// panel would pay for every ornament and for the discs.
// Packing and field meaning: features/ui-kit/include/features/ui_kit/ui_shape_pack.h.

uniform sampler2D u_texture;

in vec2 v_texcoord;
in vec4 v_color;
in vec2 v_uv;
flat in vec4 v_layout;
flat in vec4 v_shape;
flat in vec4 v_paint;
flat in vec4 v_fx;

out vec4 frag_color;

const float TAU = 6.28318530717958647692;
const float QUARTER = 0.25;

// Every packed field is an integer below 2^24, exact in float32: split it with
// floor, never with bit casts (some ANGLE paths canonicalise NaN patterns).
vec2 split12(float v) {
    float hi = floor(v / 4096.0);
    return vec2(v - hi * 4096.0, hi);
}

vec3 split8(float v) {
    float hi = floor(v / 65536.0);
    float rest = v - hi * 65536.0;
    float mid = floor(rest / 256.0);
    return vec3(rest - mid * 256.0, mid, hi);
}

// A box's signed distance and, in yz, its gradient. r = tl, tr, br, bl; p is
// centred, y down.
vec3 sd_rbox(vec2 p, vec2 half_sz, vec4 r) {
    float rr = p.x < 0.0 ? (p.y < 0.0 ? r.x : r.w) : (p.y < 0.0 ? r.y : r.z);
    rr = min(rr, max(min(half_sz.x, half_sz.y), 0.0));
    vec2 q = abs(p) - half_sz + rr;
    vec2 to = vec2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
    if (q.x > 0.0 && q.y > 0.0) {
        float len = length(q);
        return vec3(len - rr, to * q / len);
    }
    return q.x > q.y ? vec3(q.x - rr, to.x, 0.0) : vec3(q.y - rr, 0.0, to.y);
}

// How far a distance with this gradient goes over one screen pixel, as fwidth
// would tell; px_dx and px_dy are the derivatives of the panel's own units.
float pixel_of(vec2 gradient, vec2 px_dx, vec2 px_dy) {
    return abs(dot(gradient, px_dx)) + abs(dot(gradient, px_dy));
}

float cov(float d, float pixel) {
    return clamp(0.5 - d / max(pixel, 1e-4), 0.0, 1.0);
}

vec4 over(vec4 below, vec3 rgb, float a) {
    return vec4(rgb * a, a) + below * (1.0 - a);
}

// Coverage of the ellipse of half axes rad round the point p counts from, as
// radial.frag computes it for the unit disc.
float disc_cov(vec2 p, vec2 rad, vec2 px_dx, vec2 px_dy) {
    vec2 n = p / rad;
    float r = length(n);
    float pixel = max(pixel_of(n / (rad * max(r, 1e-6)), px_dx, px_dy), 1e-6);
    return clamp((1.0 - r) / pixel + 0.5, 0.0, 1.0);
}

float box_cov(vec2 p, vec2 half_sz, vec4 r, vec2 px_dx, vec2 px_dy) {
    vec3 d = sd_rbox(p, half_sz, r);
    return cov(d.x, pixel_of(d.yz, px_dx, px_dy));
}

vec4 panel(vec2 size, vec2 px, vec2 px_dx, vec2 px_dy) {
    vec2 mode_outline = split12(v_shape.x);
    float outline = mode_outline.x * QUARTER;
    vec2 r01 = split12(v_shape.y) * QUARTER;
    vec2 r23 = split12(v_shape.z) * QUARTER;
    vec4 radius = vec4(r01.x, r01.y, r23.x, r23.y);
    vec2 face_lip = split12(v_shape.w) * QUARTER;
    vec3 bottom = split8(v_paint.x) / 255.0;
    vec3 outline_rgb = split8(v_paint.y) / 255.0;
    vec3 lip_rgb = split8(v_paint.z) / 255.0;
    vec3 alphas = split8(v_paint.w) / 255.0;
    vec2 gloss_at = split12(v_fx.x) * QUARTER;
    vec2 gloss_size = split12(v_fx.y) * QUARTER;
    vec2 checker_hl = split12(v_fx.z) * QUARTER;
    vec2 press_flags = split12(v_fx.w);
    float lip = face_lip.y;
    float press = press_flags.x / 255.0 * lip;
    bool overlay = mod(press_flags.y, 2.0) >= 1.0;
    bool lip_inside = mod(floor(press_flags.y * 0.5), 2.0) >= 1.0;
    vec4 inner_r = face_lip.x > 0.0 ? vec4(face_lip.x) : max(radius - outline, 0.0);

    // The kit's button art: the contour rims the whole box, the lip fills its
    // inside, and the face covers that inside but for lip units at the bottom.
    if (lip_inside && !overlay) {
        vec2 box_c = size * 0.5;
        vec2 top_half = vec2(size.x * 0.5 - outline, (size.y - 2.0 * outline - lip) * 0.5);
        float t_in = clamp((px.y - outline) / max(2.0 * top_half.y, 1e-3), 0.0, 1.0);
        float face = box_cov(px - vec2(box_c.x, outline + top_half.y), top_half, inner_r, px_dx, px_dy);
        vec4 acc_in = vec4(0.0);
        // What the face covers whole need not be known.
        if (face < 1.0) {
            if (outline > 0.0) {
                acc_in = over(acc_in, outline_rgb, box_cov(px - box_c, box_c, radius, px_dx, px_dy));
            }
            acc_in = over(acc_in, lip_rgb, box_cov(px - box_c, box_c - outline, inner_r, px_dx, px_dy));
        }
        return over(acc_in, mix(v_color.rgb, bottom, t_in), face);
    }

    // The face stands on the lip: the element's box is the face plus the lip
    // under it, and a press sinks the face onto the lip.
    float face_h = size.y - lip;
    vec2 face_c = vec2(size.x * 0.5, press + face_h * 0.5);
    vec2 face_half = vec2(size.x, face_h) * 0.5;

    vec4 acc = vec4(0.0);
    if (!overlay) {
        float face = box_cov(px - face_c, face_half - outline, inner_r, px_dx, px_dy);
        if (face < 1.0) {
            if (lip > 0.0) {
                acc = over(acc, lip_rgb, box_cov(px - size * 0.5, size * 0.5, radius, px_dx, px_dy));
            }
            if (outline > 0.0) {
                acc = over(acc, outline_rgb, box_cov(px - face_c, face_half, radius, px_dx, px_dy));
            }
        }
        float t = clamp((px.y - press - outline) / max(face_h - 2.0 * outline, 1e-3), 0.0, 1.0);
        acc = over(acc, mix(v_color.rgb, bottom, t), face);
    }

    // White cells over the inside, kept out of its rounded corners and cut at
    // its edges; hard-edged, as rectangles on the pixel grid would be.
    float cell = checker_hl.x;
    if (alphas.y > 0.0 && cell > 0.0) {
        vec2 inner = vec2(size.x, face_h) - 2.0 * outline;
        vec2 q = px - vec2(outline, press + outline);
        vec2 c = floor(q / cell);
        vec2 lo = c * cell;
        vec2 hi = min(lo + cell, inner);
        float keep_out = max(max(inner_r.x, inner_r.y), max(inner_r.z, inner_r.w));
        bool side = lo.x < keep_out || hi.x > inner.x - keep_out;
        bool end = lo.y < keep_out || hi.y > inner.y - keep_out;
        bool inside = all(greaterThanEqual(q, vec2(0.0))) && all(lessThan(q, inner));
        bool on = mod(c.x + c.y, 2.0) < 0.5;
        if (inside && on && !(side && end)) {
            acc = over(acc, vec3(1.0), alphas.y);
        }
    }

    // The gloss: a white band whose ends are half-ellipses gloss_size.y wide.
    if (alphas.x > 0.0 && gloss_size.x > 0.0) {
        float left = outline + gloss_at.x;
        float half_w = max((size.x - 2.0 * left) * 0.5, 0.0);
        float half_h = gloss_size.x * 0.5;
        float cap = gloss_size.y > 0.0 ? min(gloss_size.y, half_w) : half_h;
        float squash = half_h / max(cap, 1e-3);
        vec2 g = px - vec2(size.x * 0.5, press + outline + gloss_at.y + half_h);
        g.x *= squash;
        vec3 d = sd_rbox(g, vec2(half_w * squash, half_h), vec4(half_h));
        acc = over(acc, vec3(1.0), alphas.x * cov(d.x, pixel_of(d.yz * vec2(squash, 1.0), px_dx, px_dy)));
    }

    // Inner highlight: a band just inside the outline.
    if (alphas.z > 0.0 && checker_hl.y > 0.0) {
        vec3 d = sd_rbox(px - face_c, face_half, radius);
        float pixel = pixel_of(d.yz, px_dx, px_dy);
        float band = cov(d.x + outline, pixel) * (1.0 - cov(d.x + outline + checker_hl.y, pixel));
        acc = over(acc, vec3(1.0), alphas.z * band);
    }
    return acc;
}

vec4 radial(vec2 size, vec2 px, vec2 px_dx, vec2 px_dy) {
    float outline = split12(v_shape.x).x * QUARTER;
    float angle_start = v_shape.y;
    float angle_end = v_shape.z;
    float inner_norm = v_shape.w;
    vec3 bottom = split8(v_paint.x) / 255.0;
    vec3 outline_rgb = split8(v_paint.y) / 255.0;
    vec3 lip_rgb = split8(v_paint.z) / 255.0;
    float gloss_a = split8(v_paint.w).x / 255.0;
    float lip = split12(v_fx.x).x * QUARTER;
    bool overlay = mod(split12(v_fx.w).y, 2.0) >= 1.0;

    // The face ellipse fills the box above the lip; the lip is the ellipse of
    // the whole box, so under the face it shows as a crescent.
    float face_h = size.y - lip;
    vec2 c = vec2(size.x, face_h) * 0.5;
    vec2 rad = vec2(size.x, face_h) * 0.5;
    vec2 p = (px - c) / rad;
    float r = length(p);
    float ppu = 1.0 / max(pixel_of(p / (rad * max(r, 1e-6)), px_dx, px_dy), 1e-6);
    float outer = clamp((1.0 - r) * ppu + 0.5, 0.0, 1.0);
    float ring = inner_norm > 0.0 ? clamp((r - inner_norm) * ppu + 0.5, 0.0, 1.0) : 1.0;

    // y-up angles, 0 = +X, counter-clockwise; the wrap-aware wedge of radial.frag.
    float ang = atan(-p.y, p.x);
    float sweep = mod(ang - angle_start, TAU);
    float total = mod(angle_end - angle_start, TAU);
    bool full_turn = abs(angle_end - angle_start) >= TAU - 1e-4;
    float lead = clamp(r * sweep * ppu + 0.5, 0.0, 1.0);
    float trail = clamp(r * (total - sweep) * ppu + 0.5, 0.0, 1.0);
    float wedge = full_turn ? 1.0 : lead * trail;

    vec2 rad_in = max(rad - outline, vec2(1e-3));
    vec4 acc = vec4(0.0);
    if (!overlay) {
        if (lip > 0.0) {
            acc = over(acc, lip_rgb, disc_cov(px - size * 0.5, size * 0.5, px_dx, px_dy));
        }
        float fill_cov = outer;
        if (outline > 0.0) {
            acc = over(acc, outline_rgb, outer);
            fill_cov = disc_cov(px - c, rad_in, px_dx, px_dy);
        }
        float t = clamp((px.y - (c.y - rad_in.y)) / (2.0 * rad_in.y), 0.0, 1.0);
        acc = over(acc, mix(v_color.rgb, bottom, t), fill_cov);
    }
    if (gloss_a > 0.0) {
        // 72% across, 30% tall, 6% below the top of the inside.
        float d = 2.0 * rad_in.y;
        vec2 gc = vec2(c.x, c.y - rad_in.y + d * 0.21);
        acc = over(acc, vec3(1.0), gloss_a * disc_cov(px - gc, vec2(0.36, 0.15) * d, px_dx, px_dy));
    }
    return acc * ring * wedge;
}

void main() {
    vec2 size = v_layout.yz;
    vec2 px = v_uv * size;
    vec2 px_dx = dFdx(px), px_dy = dFdy(px);
    vec4 tex = texture(u_texture, v_texcoord);
    float mode = split12(v_shape.x).y;
    if (mode < 0.5) {
        frag_color = tex * vec4(v_color.rgb * v_color.a, v_color.a);
        return;
    }
    vec4 acc = mode < 1.5 ? panel(size, px, px_dx, px_dy) : radial(size, px, px_dx, px_dy);
    float a = acc.a * v_color.a;
    if (a <= 0.0) {
        discard;
    }
    frag_color = acc * v_color.a;
}
