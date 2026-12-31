#include "bit_renderer.h"
#include "board_pins.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

// Q12 fixed-point helpers (1.0 == 4096)
#define FP_SHIFT 12
#define FP_ONE   (1 << FP_SHIFT)

typedef struct {
    int16_t x;
    int16_t y;
    int16_t z;
} vec3_q12_t;

typedef struct {
    uint8_t a;
    uint8_t b;
    uint8_t c;
} tri_t;

typedef struct {
    uint8_t tri_idx;
    uint8_t is_front;
    int32_t avg_z;
    uint16_t face_col;
} draw_tri_t;

typedef struct {
    int32_t x, y, z;       // Q12 position
    int32_t vx, vy, vz;    // Q12 velocity per frame
    uint16_t life;
    uint16_t max_life;
} particle_t;

#define MAX_PARTICLES     96
#define ICO_VERT_COUNT    12
#define ICO_FACE_COUNT    20
#define MESH_VERT_COUNT   (ICO_VERT_COUNT + ICO_FACE_COUNT) // 32 vertices
#define MESH_TRI_COUNT    (ICO_FACE_COUNT * 3)              // 60 triangles
#define MORPH_DURATION_MS 320

// 256-entry sine table in Q12 (sin(2*pi*i/256) * 4096)
static const int16_t SIN_LUT[256] = {
       0,  101,  201,  301,  401,  501,  601,  700,  799,  897,  995, 1092, 1189, 1285, 1380, 1474,
    1567, 1660, 1751, 1842, 1931, 2019, 2106, 2191, 2276, 2359, 2440, 2520, 2598, 2675, 2751, 2824,
    2896, 2967, 3035, 3102, 3166, 3229, 3290, 3349, 3406, 3461, 3513, 3564, 3612, 3659, 3703, 3745,
    3784, 3822, 3857, 3889, 3920, 3948, 3973, 3996, 4017, 4036, 4052, 4065, 4076, 4085, 4091, 4095,
    4096, 4095, 4091, 4085, 4076, 4065, 4052, 4036, 4017, 3996, 3973, 3948, 3920, 3889, 3857, 3822,
    3784, 3745, 3703, 3659, 3612, 3564, 3513, 3461, 3406, 3349, 3290, 3229, 3166, 3102, 3035, 2967,
    2896, 2824, 2751, 2675, 2598, 2520, 2440, 2359, 2276, 2191, 2106, 2019, 1931, 1842, 1751, 1660,
    1567, 1474, 1380, 1285, 1189, 1092,  995,  897,  799,  700,  601,  501,  401,  301,  201,  101,
       0, -101, -201, -301, -401, -501, -601, -700, -799, -897, -995,-1092,-1189,-1285,-1380,-1474,
   -1567,-1660,-1751,-1842,-1931,-2019,-2106,-2191,-2276,-2359,-2440,-2520,-2598,-2675,-2751,-2824,
   -2896,-2967,-3035,-3102,-3166,-3229,-3290,-3349,-3406,-3461,-3513,-3564,-3612,-3659,-3703,-3745,
   -3784,-3822,-3857,-3889,-3920,-3948,-3973,-3996,-4017,-4036,-4052,-4065,-4076,-4085,-4091,-4095,
   -4096,-4095,-4091,-4085,-4076,-4065,-4052,-4036,-4017,-3996,-3973,-3948,-3920,-3889,-3857,-3822,
   -3784,-3745,-3703,-3659,-3612,-3564,-3513,-3461,-3406,-3349,-3290,-3229,-3166,-3102,-3035,-2967,
   -2896,-2824,-2751,-2675,-2598,-2520,-2440,-2359,-2276,-2191,-2106,-2019,-1931,-1842,-1751,-1660,
   -1567,-1474,-1380,-1285,-1189,-1092, -995, -897, -799, -700, -601, -501, -401, -301, -201, -101,
};

static inline int16_t fp_sin(uint8_t angle) { return SIN_LUT[angle]; }
static inline int16_t fp_cos(uint8_t angle) { return SIN_LUT[(uint8_t)(angle + 64)]; }

// Base unit icosahedron (Q12: a = 2153, b = 3484, sqrt(a^2+b^2) == 4096)
static const vec3_q12_t BASE_ICO_VERTS[ICO_VERT_COUNT] = {
    { -2153,  3484,     0 }, {  2153,  3484,     0 }, { -2153, -3484,     0 }, {  2153, -3484,     0 },
    {     0, -2153,  3484 }, {     0,  2153,  3484 }, {     0, -2153, -3484 }, {     0,  2153, -3484 },
    {  3484,     0, -2153 }, {  3484,     0,  2153 }, { -3484,     0, -2153 }, { -3484,     0,  2153 },
};

// 20 outward-wound triangular faces of the icosahedron
static const tri_t BASE_ICO_FACES[ICO_FACE_COUNT] = {
    { 0, 11,  5}, { 0,  5,  1}, { 0,  1,  7}, { 0,  7, 10}, { 0, 10, 11},
    { 1,  5,  9}, { 5, 11,  4}, {11, 10,  2}, {10,  7,  6}, { 7,  1,  8},
    { 3,  9,  4}, { 3,  4,  2}, { 3,  2,  6}, { 3,  6,  8}, { 3,  8,  9},
    { 4,  9,  5}, { 2,  4, 11}, { 6,  2, 10}, { 8,  6,  7}, { 9,  8,  1},
};

// Unified 32-vertex morph targets for IDLE, YES, and NO + 60 triangles
static vec3_q12_t s_targets[BIT_STATE_COUNT][MESH_VERT_COUNT];
static tri_t s_tris[MESH_TRI_COUNT];

static volatile bit_state_t s_prev_state = BIT_STATE_IDLE;
static volatile bit_state_t s_state = BIT_STATE_IDLE;
static volatile bit_activity_t s_activity = BIT_ACT_NONE;
static volatile uint8_t s_audio_level_target = 0;
static int32_t s_audio_level_smooth = 0; // Q8 (0..65280)
static volatile uint32_t s_morph_ms = MORPH_DURATION_MS;
static uint32_t s_time_ms = 0;
static uint32_t s_angle_y_acc = 0;
static uint32_t s_angle_x_acc = 0;
static uint32_t s_rng = 0x13579BDFu;
static particle_t s_particles[MAX_PARTICLES];

static inline uint32_t fast_rand(void)
{
    uint32_t x = s_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_rng = x;
    return x;
}

static uint32_t isqrt32(uint32_t n)
{
    uint32_t res = 0;
    uint32_t bit = 1u << 30;
    while (bit > n) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static void build_morph_targets(void)
{
    // 0..11: icosahedron vertices; 12..31: dual dodecahedron vertices (face centers)
    vec3_q12_t unit[MESH_VERT_COUNT];

    for (int i = 0; i < ICO_VERT_COUNT; i++) {
        unit[i] = BASE_ICO_VERTS[i];
    }

    for (int f = 0; f < ICO_FACE_COUNT; f++) {
        uint8_t a = BASE_ICO_FACES[f].a;
        uint8_t b = BASE_ICO_FACES[f].b;
        uint8_t c = BASE_ICO_FACES[f].c;
        uint8_t center_idx = (uint8_t)(ICO_VERT_COUNT + f);

        int32_t cx = (int32_t)BASE_ICO_VERTS[a].x + BASE_ICO_VERTS[b].x + BASE_ICO_VERTS[c].x;
        int32_t cy = (int32_t)BASE_ICO_VERTS[a].y + BASE_ICO_VERTS[b].y + BASE_ICO_VERTS[c].y;
        int32_t cz = (int32_t)BASE_ICO_VERTS[a].z + BASE_ICO_VERTS[b].z + BASE_ICO_VERTS[c].z;

        uint32_t len = isqrt32((uint32_t)(cx * cx + cy * cy + cz * cz));
        if (len == 0) len = 1;

        unit[center_idx].x = (int16_t)((cx * FP_ONE) / (int32_t)len);
        unit[center_idx].y = (int16_t)((cy * FP_ONE) / (int32_t)len);
        unit[center_idx].z = (int16_t)((cz * FP_ONE) / (int32_t)len);

        s_tris[f * 3 + 0] = (tri_t){ a, b, center_idx };
        s_tris[f * 3 + 1] = (tri_t){ b, c, center_idx };
        s_tris[f * 3 + 2] = (tri_t){ c, a, center_idx };
    }

    for (int i = 0; i < MESH_VERT_COUNT; i++) {
        int32_t ux = unit[i].x;
        int32_t uy = unit[i].y;
        int32_t uz = unit[i].z;
        bool is_ico = (i < ICO_VERT_COUNT);

        // IDLE: Compound of icosahedron + dodecahedron (Bit's neutral form)
        int32_t r_idle = is_ico ? 4200 : 3950;
        s_targets[BIT_STATE_IDLE][i] = (vec3_q12_t){
            (int16_t)((ux * r_idle) >> FP_SHIFT),
            (int16_t)((uy * r_idle) >> FP_SHIFT),
            (int16_t)((uz * r_idle) >> FP_SHIFT),
        };

        // YES: Smoothly deformed octahedron (L1-norm projection: |x|+|y|+|z| == r_oct)
        int32_t l1 = abs(ux) + abs(uy) + abs(uz);
        if (l1 < 1) l1 = 1;
        const int32_t r_oct = 5200;
        s_targets[BIT_STATE_YES][i] = (vec3_q12_t){
            (int16_t)((ux * r_oct) / l1),
            (int16_t)((uy * r_oct) / l1),
            (int16_t)((uz * r_oct) / l1),
        };

        // NO: Spiky stellated icosahedron (12 sharp spikes out, 20 deep valleys in)
        int32_t r_no = is_ico ? 5900 : 2150;
        s_targets[BIT_STATE_NO][i] = (vec3_q12_t){
            (int16_t)((ux * r_no) >> FP_SHIFT),
            (int16_t)((uy * r_no) >> FP_SHIFT),
            (int16_t)((uz * r_no) >> FP_SHIFT),
        };
    }
}

static inline uint16_t rgb565_from_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// Saturating additive RGB565 blend for glowing hologram look
static inline void put_pixel_add(uint16_t *fb, int x, int y, uint16_t color)
{
    if ((unsigned)x >= HOLO_SIZE || (unsigned)y >= HOLO_SIZE) {
        return;
    }
    uint16_t dst = fb[y * HOLO_SIZE + x];
    uint32_t r = ((dst >> 11) & 0x1F) + ((color >> 11) & 0x1F);
    uint32_t g = ((dst >> 5)  & 0x3F) + ((color >> 5)  & 0x3F);
    uint32_t b = ( dst        & 0x1F) + ( color        & 0x1F);
    if (r > 0x1F) r = 0x1F;
    if (g > 0x3F) g = 0x3F;
    if (b > 0x1F) b = 0x1F;
    fb[y * HOLO_SIZE + x] = (uint16_t)((r << 11) | (g << 5) | b);
}

static void draw_glow_dot(uint16_t *fb, int cx, int cy, uint16_t core, uint16_t halo)
{
    put_pixel_add(fb, cx, cy, core);
    put_pixel_add(fb, cx - 1, cy, halo);
    put_pixel_add(fb, cx + 1, cy, halo);
    put_pixel_add(fb, cx, cy - 1, halo);
    put_pixel_add(fb, cx, cy + 1, halo);
}

static void draw_line_add(uint16_t *fb, int x0, int y0, int x1, int y1, uint16_t color)
{
    int dx = abs(x1 - x0);
    int sx = (x0 < x1) ? 1 : -1;
    int dy = -abs(y1 - y0);
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;

    while (1) {
        put_pixel_add(fb, x0, y0, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = err << 1;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

// Fast 50/50 RGB565 alpha blend (3 bitwise ops, zero multiplies)
static inline uint16_t rgb565_blend50(uint16_t dst, uint16_t src)
{
    return (uint16_t)(((dst & 0xF7DEu) >> 1) + ((src & 0xF7DEu) >> 1));
}

// Saturating additive RGB565 blend for two pixels
static inline uint16_t rgb565_add(uint16_t dst, uint16_t color)
{
    uint32_t r = ((dst >> 11) & 0x1F) + ((color >> 11) & 0x1F);
    uint32_t g = ((dst >> 5)  & 0x3F) + ((color >> 5)  & 0x3F);
    uint32_t b = ( dst        & 0x1F) + ( color        & 0x1F);
    if (r > 0x1F) r = 0x1F;
    if (g > 0x3F) g = 0x3F;
    if (b > 0x1F) b = 0x1F;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void draw_hline_blend(uint16_t *fb, int x0, int x1, int y, uint16_t color, bool additive)
{
    if ((unsigned)y >= HOLO_SIZE) {
        return;
    }
    if (x0 > x1) {
        int tmp = x0; x0 = x1; x1 = tmp;
    }
    if (x1 < 0 || x0 >= HOLO_SIZE) {
        return;
    }
    if (x0 < 0) x0 = 0;
    if (x1 >= HOLO_SIZE) x1 = HOLO_SIZE - 1;

    uint16_t *row = &fb[y * HOLO_SIZE];
    if (additive) {
        for (int x = x0; x <= x1; x++) {
            row[x] = rgb565_add(row[x], color);
        }
    } else {
        for (int x = x0; x <= x1; x++) {
            row[x] = rgb565_blend50(row[x], color);
        }
    }
}

static void fill_triangle_blend(uint16_t *fb, int x0, int y0, int x1, int y1, int x2, int y2,
                                uint16_t color, bool additive)
{
    if (y0 > y1) { int tx = x0, ty = y0; x0 = x1; y0 = y1; x1 = tx; y1 = ty; }
    if (y1 > y2) { int tx = x1, ty = y1; x1 = x2; y1 = y2; x2 = tx; y2 = ty; }
    if (y0 > y1) { int tx = x0, ty = y0; x0 = x1; y0 = y1; x1 = tx; y1 = ty; }

    int total_h = y2 - y0;
    if (total_h == 0) {
        return;
    }

    for (int y = y0; y <= y2; y++) {
        bool second_half = (y > y1) || (y1 == y0);
        int seg_h = second_half ? (y2 - y1) : (y1 - y0);
        if (seg_h == 0) {
            continue;
        }
        int xa = x0 + ((x2 - x0) * (y - y0)) / total_h;
        int xb = second_half
            ? (x1 + ((x2 - x1) * (y - y1)) / seg_h)
            : (x0 + ((x1 - x0) * (y - y0)) / seg_h);
        draw_hline_blend(fb, xa, xb, y, color, additive);
    }
}

static void respawn_particle(particle_t *p)
{
    int32_t rx = (int32_t)(fast_rand() % 4096) - 2048;
    int32_t ry = (int32_t)(fast_rand() % 4096) - 2048;
    int32_t rz = (int32_t)(fast_rand() % 4096) - 2048;

    p->x = rx;
    p->y = ry;
    p->z = rz;

    if (s_state == BIT_STATE_YES) {
        p->vx = rx / 13;
        p->vy = ry / 13 - 120;
        p->vz = rz / 13;
        p->max_life = (uint16_t)(24 + (fast_rand() % 28));
    } else if (s_state == BIT_STATE_NO) {
        p->vx = rx / 8;
        p->vy = ry / 8;
        p->vz = rz / 8;
        p->max_life = (uint16_t)(16 + (fast_rand() % 22));
    } else {
        p->vx = -rz / 24;
        p->vy = ((int32_t)(fast_rand() % 120) - 60);
        p->vz = rx / 24;
        p->max_life = (uint16_t)(35 + (fast_rand() % 40));
    }
    p->life = p->max_life;
}

static void get_state_palette(bit_state_t state, uint8_t *r, uint8_t *g, uint8_t *b)
{
    switch (state) {
    case BIT_STATE_YES:
        *r = 255; *g = 215; *b = 20;   // Bright Tron gold/yellow
        break;
    case BIT_STATE_NO:
        *r = 255; *g = 35;  *b = 25;   // Intense crimson red
        break;
    case BIT_STATE_IDLE:
    default:
        *r = 30;  *g = 205; *b = 255;  // Electric Tron cyan
        break;
    }
}

// Ease-out-back curve in Q12 for snappy Tron elastic morph overshoot
static int32_t ease_out_back_q12(int32_t t_q12)
{
    if (t_q12 <= 0) return 0;
    if (t_q12 >= FP_ONE) return FP_ONE;

    int32_t u = t_q12 - FP_ONE;
    int32_t u2 = (u * u) >> FP_SHIFT;
    int32_t u3 = (u2 * u) >> FP_SHIFT;
    const int32_t c1 = 6970;   // 1.70158 in Q12
    const int32_t c3 = 11066;  // 2.70158 in Q12
    return FP_ONE + ((c3 * u3) >> FP_SHIFT) + ((c1 * u2) >> FP_SHIFT);
}

void bit_renderer_init(void)
{
    build_morph_targets();
    s_prev_state = BIT_STATE_IDLE;
    s_state = BIT_STATE_IDLE;
    s_activity = BIT_ACT_NONE;
    s_audio_level_target = 0;
    s_audio_level_smooth = 0;
    s_morph_ms = MORPH_DURATION_MS;
    s_time_ms = 0;
    s_angle_y_acc = 0;
    s_angle_x_acc = 0;
    for (int i = 0; i < MAX_PARTICLES; i++) {
        respawn_particle(&s_particles[i]);
        s_particles[i].life = (uint16_t)(1 + (fast_rand() % s_particles[i].max_life));
    }
}

void bit_renderer_set_state(bit_state_t state)
{
    if (state < BIT_STATE_COUNT && state != s_state) {
        s_prev_state = s_state;
        s_state = state;
        s_morph_ms = 0;
        for (int i = 0; i < MAX_PARTICLES; i++) {
            respawn_particle(&s_particles[i]);
        }
    }
}

bit_state_t bit_renderer_get_state(void)
{
    return s_state;
}

void bit_renderer_set_activity(bit_activity_t activity)
{
    s_activity = activity;
}

void bit_renderer_set_audio_level(uint8_t level_0_255)
{
    s_audio_level_target = level_0_255;
}

static inline void rotate_point(
    int32_t x, int32_t y, int32_t z,
    int16_t sy, int16_t cy, int16_t sx, int16_t cx,
    int32_t scale_q12,
    int32_t *out_x, int32_t *out_y, int32_t *out_z)
{
    x = (x * scale_q12) >> FP_SHIFT;
    y = (y * scale_q12) >> FP_SHIFT;
    z = (z * scale_q12) >> FP_SHIFT;

    int32_t x1 = (x * cy + z * sy) >> FP_SHIFT;
    int32_t z1 = (-x * sy + z * cy) >> FP_SHIFT;

    int32_t y2 = (y * cx - z1 * sx) >> FP_SHIFT;
    int32_t z2 = (y * sx + z1 * cx) >> FP_SHIFT;

    *out_x = x1;
    *out_y = y2;
    *out_z = z2;
}

static inline void project_rotated(int32_t rx, int32_t ry, int32_t rz, int *out_x, int *out_y)
{
    const int32_t cam_dist = 15500;
    int32_t denom = cam_dist - rz;
    if (denom < 2048) {
        denom = 2048;
    }
    const int32_t fov = 148;
    *out_x = (HOLO_SIZE / 2) + (int)((rx * fov) / denom);
    *out_y = (HOLO_SIZE / 2) + (int)((ry * fov) / denom);
}

void bit_renderer_render_frame(uint16_t *fb_rgb565, uint32_t dt_ms)
{
    s_time_ms += dt_ms;
    if (s_morph_ms < MORPH_DURATION_MS) {
        s_morph_ms += dt_ms;
        if (s_morph_ms > MORPH_DURATION_MS) {
            s_morph_ms = MORPH_DURATION_MS;
        }
    }

    // Pure black background so only bright pixels float inside the beamsplitter cube
    memset(fb_rgb565, 0, HOLO_SIZE * HOLO_SIZE * sizeof(uint16_t));

    bit_state_t cur_state = s_state;
    bit_state_t prev_state = s_prev_state;
    bit_activity_t act = s_activity;

    // Smooth audio energy envelope (fast attack, gentle decay)
    int32_t target_q8 = (int32_t)s_audio_level_target << 8;
    if (target_q8 > s_audio_level_smooth) {
        s_audio_level_smooth += (target_q8 - s_audio_level_smooth) >> 1;
    } else {
        s_audio_level_smooth += (target_q8 - s_audio_level_smooth) >> 3;
    }
    int32_t audio_lvl = s_audio_level_smooth >> 8; // 0..255

    // Smoothly accumulate rotation so state changes never jump angles
    uint32_t spin_mul = (cur_state == BIT_STATE_NO) ? 3 : (cur_state == BIT_STATE_YES ? 2 : 1);
    if (act == BIT_ACT_THINK) {
        spin_mul += 2;
    } else if (act == BIT_ACT_LISTEN) {
        spin_mul += 1;
    }
    s_angle_y_acc += dt_ms * spin_mul;
    s_angle_x_acc += dt_ms * spin_mul;

    uint8_t ay = (uint8_t)(s_angle_y_acc / 14);
    uint8_t ax = (uint8_t)(s_angle_x_acc / 23);

    int16_t sy = fp_sin(ay), cy = fp_cos(ay);
    int16_t sx = fp_sin(ax), cx = fp_cos(ax);

    // Morph interpolation: linear for color, elastic ease-out-back for geometry
    int32_t t_lin = (int32_t)((s_morph_ms * FP_ONE) / MORPH_DURATION_MS);
    int32_t t_geo = ease_out_back_q12(t_lin);

    uint8_t r0, g0, b0, r1, g1, b1;
    get_state_palette(prev_state, &r0, &g0, &b0);
    get_state_palette(cur_state,  &r1, &g1, &b1);

    uint8_t pr = (uint8_t)(r0 + (((int32_t)(r1 - r0) * t_lin) >> FP_SHIFT));
    uint8_t pg = (uint8_t)(g0 + (((int32_t)(g1 - g0) * t_lin) >> FP_SHIFT));
    uint8_t pb = (uint8_t)(b0 + (((int32_t)(b1 - b0) * t_lin) >> FP_SHIFT));

    int32_t pulse = fp_sin((uint8_t)(s_time_ms / (act == BIT_ACT_LISTEN ? 6 : 10)));
    int32_t scale_q12 = FP_ONE + (pulse >> 4);
    if (cur_state == BIT_STATE_YES || cur_state == BIT_STATE_NO) {
        scale_q12 = FP_ONE + (pulse >> 3);
    }
    // Live audio-reactive breathing (up to +28% scale on speech peaks)
    if (audio_lvl > 0) {
        scale_q12 += (audio_lvl * 1150) >> 8;
    }

    // 1) Update & draw background particles (behind Bit)
    int part_px[MAX_PARTICLES];
    int part_py[MAX_PARTICLES];
    int32_t part_pz[MAX_PARTICLES];
    uint16_t part_core[MAX_PARTICLES];
    uint16_t part_halo[MAX_PARTICLES];

    for (int i = 0; i < MAX_PARTICLES; i++) {
        particle_t *p = &s_particles[i];
        p->x += p->vx;
        p->y += p->vy;
        p->z += p->vz;
        if (p->life <= 1) {
            respawn_particle(p);
        } else {
            p->life--;
        }

        int32_t rx, ry, rz;
        rotate_point(p->x, p->y, p->z, sy, cy, sx, cx, FP_ONE, &rx, &ry, &rz);
        project_rotated(rx, ry, rz, &part_px[i], &part_py[i]);
        part_pz[i] = rz;

        uint32_t lum = ((uint32_t)p->life * 255U) / p->max_life;
        part_core[i] = rgb565_from_rgb(
            (uint8_t)((pr * lum) >> 8),
            (uint8_t)((pg * lum) >> 8),
            (uint8_t)((pb * lum) >> 8)
        );
        part_halo[i] = rgb565_from_rgb(
            (uint8_t)((pr * lum) >> 10),
            (uint8_t)((pg * lum) >> 10),
            (uint8_t)((pb * lum) >> 10)
        );

        if (rz <= 0) {
            put_pixel_add(fb_rgb565, part_px[i], part_py[i], part_core[i]);
        }
    }

    // 2) Morph, rotate, and project all 32 unified mesh vertices
    int32_t rot_x[MESH_VERT_COUNT];
    int32_t rot_y[MESH_VERT_COUNT];
    int32_t rot_z[MESH_VERT_COUNT];
    int proj_x[MESH_VERT_COUNT];
    int proj_y[MESH_VERT_COUNT];

    const vec3_q12_t *from_v = s_targets[prev_state];
    const vec3_q12_t *to_v   = s_targets[cur_state];

    for (int i = 0; i < MESH_VERT_COUNT; i++) {
        int32_t mx = from_v[i].x + (((int32_t)(to_v[i].x - from_v[i].x) * t_geo) >> FP_SHIFT);
        int32_t my = from_v[i].y + (((int32_t)(to_v[i].y - from_v[i].y) * t_geo) >> FP_SHIFT);
        int32_t mz = from_v[i].z + (((int32_t)(to_v[i].z - from_v[i].z) * t_geo) >> FP_SHIFT);

        rotate_point(mx, my, mz, sy, cy, sx, cx, scale_q12, &rot_x[i], &rot_y[i], &rot_z[i]);
        project_rotated(rot_x[i], rot_y[i], rot_z[i], &proj_x[i], &proj_y[i]);
    }

    // 3) Keep ALL triangles (back + front) for translucent see-through hologram, Z-sorted back to front
    draw_tri_t visible[MESH_TRI_COUNT];
    int vis_count = 0;

    for (int f = 0; f < MESH_TRI_COUNT; f++) {
        uint8_t a = s_tris[f].a;
        uint8_t b = s_tris[f].b;
        uint8_t c = s_tris[f].c;

        int ax_s = proj_x[a], ay_s = proj_y[a];
        int bx_s = proj_x[b], by_s = proj_y[b];
        int cx_s = proj_x[c], cy_s = proj_y[c];

        // Outward front faces have positive 2D cross product (+Y down, +Z toward camera)
        int32_t cross2d = (int32_t)(bx_s - ax_s) * (cy_s - ay_s)
                        - (int32_t)(by_s - ay_s) * (cx_s - ax_s);
        if (cross2d == 0) {
            continue;
        }
        bool is_front = (cross2d > 0);

        // View-space face normal for directional Tron facet lighting
        int32_t ux = (rot_x[b] - rot_x[a]) >> 4;
        int32_t uy = (rot_y[b] - rot_y[a]) >> 4;
        int32_t uz = (rot_z[b] - rot_z[a]) >> 4;
        int32_t vx = (rot_x[c] - rot_x[a]) >> 4;
        int32_t vy = (rot_y[c] - rot_y[a]) >> 4;
        int32_t vz = (rot_z[c] - rot_z[a]) >> 4;

        int32_t nx = (uy * vz - uz * vy) >> 6;
        int32_t ny = (uz * vx - ux * vz) >> 6;
        int32_t nz = (ux * vy - uy * vx) >> 6;

        if (nz < 0) {
            nx = -nx; ny = -ny; nz = -nz;
        }

        uint32_t nlen = isqrt32((uint32_t)(nx * nx + ny * ny + nz * nz));
        if (nlen == 0) nlen = 1;

        // Light from upper-left-front (-0.35, -0.45, +0.82)
        int32_t dot_num = (-nx * 35 - ny * 45 + nz * 82) * 200;
        int32_t dot = dot_num / ((int32_t)nlen * 100);
        int32_t shade;
        if (is_front) {
            shade = 64 + (dot > 0 ? dot : 0);
            if (shade > 235) shade = 235;
        } else {
            // Back faces: softer translucent inner glass glow visible through front facets
            shade = 22 + (dot > 0 ? (dot >> 2) : 0);
            if (shade > 75) shade = 75;
        }

        visible[vis_count++] = (draw_tri_t){
            .tri_idx = (uint8_t)f,
            .is_front = is_front ? 1u : 0u,
            .avg_z = (rot_z[a] + rot_z[b] + rot_z[c]) / 3,
            .face_col = rgb565_from_rgb(
                (uint8_t)((pr * shade) >> 8),
                (uint8_t)((pg * shade) >> 8),
                (uint8_t)((pb * shade) >> 8)
            ),
        };
    }

    // Insertion sort ascending by avg_z (farthest first so back facets render behind front)
    for (int i = 1; i < vis_count; i++) {
        draw_tri_t key = visible[i];
        int j = i - 1;
        while (j >= 0 && visible[j].avg_z > key.avg_z) {
            visible[j + 1] = visible[j];
            j--;
        }
        visible[j + 1] = key;
    }

    // 4) Rasterize translucent back facets, then semi-transparent front facets + glowing edges
    uint16_t back_edge_col = rgb565_from_rgb(
        (uint8_t)(pr >> 2),
        (uint8_t)(pg >> 2),
        (uint8_t)(pb >> 2)
    );
    uint16_t front_edge_col = rgb565_from_rgb(
        (uint8_t)(pr / 2 + 40),
        (uint8_t)(pg / 2 + 40),
        (uint8_t)(pb / 2 + 40)
    );

    for (int i = 0; i < vis_count; i++) {
        const tri_t *t = &s_tris[visible[i].tri_idx];
        int ax_s = proj_x[t->a], ay_s = proj_y[t->a];
        int bx_s = proj_x[t->b], by_s = proj_y[t->b];
        int cx_s = proj_x[t->c], cy_s = proj_y[t->c];

        if (visible[i].is_front) {
            // 50% translucent glass blend lets back facets & inner edges shine through
            fill_triangle_blend(fb_rgb565, ax_s, ay_s, bx_s, by_s, cx_s, cy_s,
                                visible[i].face_col, false);
            draw_line_add(fb_rgb565, ax_s, ay_s, bx_s, by_s, front_edge_col);
            draw_line_add(fb_rgb565, bx_s, by_s, cx_s, cy_s, front_edge_col);
            draw_line_add(fb_rgb565, cx_s, cy_s, ax_s, ay_s, front_edge_col);
        } else {
            // Soft additive inner rear shell + subtle see-through back edges
            fill_triangle_blend(fb_rgb565, ax_s, ay_s, bx_s, by_s, cx_s, cy_s,
                                visible[i].face_col, true);
            draw_line_add(fb_rgb565, ax_s, ay_s, bx_s, by_s, back_edge_col);
            draw_line_add(fb_rgb565, bx_s, by_s, cx_s, cy_s, back_edge_col);
            draw_line_add(fb_rgb565, cx_s, cy_s, ax_s, ay_s, back_edge_col);
        }
    }

    // 5) Draw foreground glowing particles in front of Bit
    for (int i = 0; i < MAX_PARTICLES; i++) {
        if (part_pz[i] > 0) {
            draw_glow_dot(fb_rgb565, part_px[i], part_py[i], part_core[i], part_halo[i]);
        }
    }
}
