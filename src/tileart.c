/*
 * Picker tile pictures, drawn by the plugin into RAM (never stored).
 *
 * A background kind gets its own draw function; custom waves are the first kind. A later kind
 * (another shape instead of a wave) adds a TILE_ART_* value and a draw function here; the
 * picker code only calls tileart_draw().
 *
 * The wave picture is a sketch of what the custom wave does, from its own values:
 *   - sky: Sky zenith -> horizon colour (or the wave's darkened colour0 if the sky is black),
 *   - wave body: Selector color1 at the crest -> color0 lower down (the stock tiles' pair),
 *     crest line in the WaveInstance edge colour,
 *   - height from WaveInstance translation.y, tilt from rotation.z, waviness from
 *     distortion_scale, wave length from FFTWave wind_speed,
 *   - motion blur from FFTWave time_step (its speed), trailing away from wind_dir,
 *   - a thin light frame, so a custom tile reads as custom next to the stock ones.
 * Value ranges are scaled against the 32 stock waves (psp2wpp's lists): time_step 0.0024 to
 * 0.033 (mean 0.0062), translation.y -0.49 to 0.22, rotation.z 0 to 0.044, distortion_scale
 * 0.054 to 1, wind_speed 10.25 to 15.4.
 *
 * Pixels are R, G, B, A bytes (Paf ImageMode_RGBA8888, linear), every pixel opaque.
 */

#include "tileart.h"
#include "vmath.h"

/* Param offsets (the theme.xml sections, as xml.c lays them out). */
#define P_COLOR0    0x010
#define P_COLOR1    0x020
#define P_MATERIAL  0x030
#define P_ZENITH    0x160
#define P_HORIZON   0x170
#define P_WIND      0x1D0
#define P_WIND_DIR  0x1D4
#define P_TIME_STEP 0x1D8
#define P_TRANS     0x1E0
#define P_ROT       0x1F0
#define P_EDGE      0x220
#define P_DISTORT   0x250

#define PI 3.14159265f

/* Off after the first hardware look (user, 2026-12-08: "too far from stock"): the speed blur
 * (with the ripple dashes it smears) and the light frame. Kept switchable. */
#define TILE_ART_BLUR  0
#define TILE_ART_FRAME 0
/* Stock tiles (seen on hardware, 2026-12-08) are flat: the whole tile in Selector color0, one
 * smooth curve rising from the bottom towards the right with color1 below it; no sky, glow or
 * shading. Flat style = the same, with the custom wave's own crest line (height, tilt,
 * waviness, wave length) as the curve. 0 = the shaded sky/water picture. */
#define TILE_ART_FLAT  1

typedef struct {
	float r, g, b;
} rgb;

/* log2 from the float's exponent plus a small fit for the mantissa (enough for a scale). */
static float log2f_(float x) {
	if (x <= 0)
		return -20.0f;
	union {
		float f;
		unsigned int u;
	} v = {x};
	int e = (int)((v.u >> 23) & 0xFF) - 127;
	v.u = (v.u & 0x007FFFFF) | 0x3F800000; /* mantissa in [1, 2) */
	float m = v.f;
	return e + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f;
}

static float pow07(float t) { /* t^0.7 on [0, 1], close enough for a gradient */
	return t <= 0 ? 0 : t * (1.25f - 0.25f * t) * (0.75f + 0.25f / (0.35f + t));
}

static rgb col_at(const unsigned char *param, int off) {
	const float *f = (const float *)(param + off);
	rgb c = {clampf(f[0], 0, 1), clampf(f[1], 0, 1), clampf(f[2], 0, 1)};
	return c;
}

static float bright(rgb c) {
	return c.r + c.g + c.b;
}

static rgb mix(rgb a, rgb b, float t) {
	rgb c = {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
	return c;
}

static rgb scale_rgb(rgb a, float s) {
	rgb c = {clampf(a.r * s, 0, 1), clampf(a.g * s, 0, 1), clampf(a.b * s, 0, 1)};
	return c;
}

static float fval(const unsigned char *param, int off) {
	float v = *(const float *)(param + off);
	return v == v ? v : 0.0f; /* NaN -> 0 */
}

/* Rows are drawn into this, blurred, then packed into the caller's pixels. */
static float row_r[TILE_ART_W], row_g[TILE_ART_W], row_b[TILE_ART_W];
static float sum_r[TILE_ART_W + 1], sum_g[TILE_ART_W + 1], sum_b[TILE_ART_W + 1];

static void draw_wave(const unsigned char *param, unsigned int *px) {
	const int W = TILE_ART_W, H = TILE_ART_H;

	rgb c0 = col_at(param, P_COLOR0), c1 = col_at(param, P_COLOR1);
	if (bright(c0) < 0.05f)
		c0 = col_at(param, P_MATERIAL); /* no picker colours: the wave's own colour */
	if (bright(c0) < 0.05f)
		c0 = (rgb){0.45f, 0.45f, 0.55f};
	if (bright(c1) < 0.05f)
		c1 = scale_rgb(mix(c0, (rgb){1, 1, 1}, 0.5f), 1.0f);
	rgb zen = col_at(param, P_ZENITH), hor = col_at(param, P_HORIZON);
	if (bright(zen) + bright(hor) < 0.15f) {
		zen = scale_rgb(c0, 0.22f);
		hor = scale_rgb(c0, 0.5f);
	}
	rgb edge = col_at(param, P_EDGE);
	if (bright(edge) < 0.3f)
		edge = mix(c1, (rgb){1, 1, 1}, 0.6f);

	/* Placement. */
	float ty = fval(param, P_TRANS + 4);
	float cy = clampf(0.58f - (ty + 0.07f) * 0.9f, 0.28f, 0.80f);
	float rz = fval(param, P_ROT + 8);
	float slope = clampf(2.0f * rz * 6.0f, -0.35f, 0.35f);
	float ds = fval(param, P_DISTORT);
	float amp = 0.035f + 0.10f * clampf((ds - 0.05f) / 0.95f, 0, 1);
	float ws = fval(param, P_WIND);
	float cycles = 1.2f + clampf((15.4f - ws) / 5.1f, 0, 1);

	/* Speed -> blur length in pixels (log scale: the stock mean is about half way). */
	float ts = fval(param, P_TIME_STEP);
	if (ts <= 0)
		ts = 0.0062f;
	float sp = clampf(log2f_(ts / 0.0062f) / 2.5f + 0.5f, 0, 1);
	int blur = TILE_ART_BLUR ? 1 + (int)(sp * sp * 26.0f + 0.5f) : 1; /* slow stays crisp, fast streaks */
	int trail = vta_cosf(fval(param, P_WIND_DIR)) < 0 ? 1 : -1; /* trail behind the motion */

	for (int y = 0; y < H; y++) {
		float t = (float)y / (H - 1);
		rgb sky = mix(zen, hor, pow07(t));
		for (int x = 0; x < W; x++) {
			float u = (x + 0.5f) / W;
			float yc = H * (cy + slope * (u - 0.5f) +
			                amp * (vta_sinf(2 * PI * cycles * u + 0.6f) + (TILE_ART_FLAT ? 0.2f : 0.35f) * vta_sinf(2 * PI * 2.3f * cycles * u + 1.7f)));
			float d = y + 0.5f - yc; /* > 0: below the crest (in the wave) */
			rgb c;
			if (TILE_ART_FLAT) {
				/* Stock tile style: flat color0, flat color1 below the line, a 1 px soft edge. */
				c = mix(c0, c1, clampf(d + 0.5f, 0, 1));
			} else if (d < 0) {
				float glow = clampf(1.0f + d / 3.0f, 0, 1) * 0.45f;
				c = mix(sky, edge, glow);
			} else {
				float depth = clampf(d / (H - yc + 1.0f), 0, 1);
				rgb body = mix(c1, c0, pow07(depth));
				float crest = clampf(1.0f - d / 1.6f, 0, 1) * 0.75f;
				c = mix(body, edge, crest);
				/* Ripple dashes following the crest, fading with depth: the detail the motion
				 * blur turns into streaks (crisp dashes = slow, long streaks = fast). */
				for (int j = 1; TILE_ART_BLUR && j <= 4; j++) {
					float off = d - (1.5f + j * 4.2f + 1.2f * vta_sinf(x * 0.21f + j));
					float line = clampf(1.0f - absf(off) / 0.9f, 0, 1);
					if (line <= 0)
						continue;
					float dash = vta_sinf(x * (0.55f - j * 0.06f) + j * 2.3f + 2.0f * vta_sinf(x * 0.07f * j));
					if (dash > 0.35f)
						c = mix(c, mix(edge, (rgb){1, 1, 1}, 0.45f), line * (0.9f - j * 0.15f));
				}
				if (d < 1.0f) /* soft edge against the sky */
					c = mix(mix(sky, edge, 0.45f), c, d);
			}
			row_r[x] = c.r;
			row_g[x] = c.g;
			row_b[x] = c.b;
		}
		/* Motion blur: each pixel averages itself and the `blur` pixels behind it. */
		sum_r[0] = sum_g[0] = sum_b[0] = 0;
		for (int x = 0; x < W; x++) {
			sum_r[x + 1] = sum_r[x] + row_r[x];
			sum_g[x + 1] = sum_g[x] + row_g[x];
			sum_b[x + 1] = sum_b[x] + row_b[x];
		}
		for (int x = 0; x < W; x++) {
			int a = trail > 0 ? x : x - blur + 1, b = trail > 0 ? x + blur : x + 1;
			if (a < 0)
				a = 0;
			if (b > W)
				b = W;
			float n = (float)(b - a);
			rgb c = {(sum_r[b] - sum_r[a]) / n, (sum_g[b] - sum_g[a]) / n, (sum_b[b] - sum_b[a]) / n};
			/* The custom mark: a thin light frame. */
			if (TILE_ART_FRAME && (x == 0 || y == 0 || x == W - 1 || y == H - 1))
				c = mix(c, mix(edge, (rgb){1, 1, 1}, 0.5f), 0.6f);
			unsigned int r = (unsigned int)(clampf(c.r, 0, 1) * 255.0f + 0.5f);
			unsigned int g = (unsigned int)(clampf(c.g, 0, 1) * 255.0f + 0.5f);
			unsigned int bl = (unsigned int)(clampf(c.b, 0, 1) * 255.0f + 0.5f);
			px[y * W + x] = r | (g << 8) | (bl << 16) | 0xFF000000u; /* bytes R, G, B, A */
		}
	}
	(void)absf;
}

int tileart_draw(int kind, const unsigned char *param, unsigned int *px) {
	switch (kind) {
	case TILE_ART_WAVE:
		draw_wave(param, px);
		return 0;
	default:
		return -1;
	}
}

