/*
 * Reads the active theme's theme.xml (read-only, never written):
 *   - HomeProperty/m_bgParam/BackgroundParam: m_imageFilePath, m_waveType, m_customWave
 *   - HomeProperty/m_vtaExtensions (themeId) / m_customWaves / CustomWave
 * A CustomWave starts from a stock wave read from the Vita itself (basedOn="stock:<n>",
 * default stock:0) and holds only the values that differ, in the Vita's own section and
 * field names (SceWaveParam layout after psp2wpp's wave.h, MIT).
 * A small, forgiving scanner: comments are ignored, unknown elements are skipped, and an
 * invalid value only drops that value.
 */

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>

#include "vta.h"
#include "vmath.h"

#define MAX_XML (512 * 1024)

/* ------------------------------------------------------------ fields */

enum { SEL = 0x10, MAT = 0x30, PLS = 0x70, FOG0 = 0xC0, SKY = 0x140, FFT = 0x1C0, INST = 0x1E0, REND = 0x270 };

typedef struct {
	unsigned short section;
	const char *name;
	unsigned short off;
	unsigned char plane; /* a/b/c/d components instead of r/g/b/a */
} field;

static const field FIELDS[] = {
	{SEL, "color0", 0x00, 0}, {SEL, "color1", 0x10, 0},
	{MAT, "color", 0x00, 0}, {MAT, "diffuse_coeff", 0x10, 0}, {MAT, "specular_coeff", 0x14, 0},
	{MAT, "specular_power", 0x18, 0}, {MAT, "fresnel_front", 0x1C, 0}, {MAT, "fresnel_control", 0x20, 0},
	{MAT, "fresnel_coeff", 0x24, 0}, {MAT, "refraction_coeff", 0x28, 0}, {MAT, "refraction_amount", 0x2C, 0},
	{MAT, "second_reflection", 0x30, 0},
	{PLS, "theta_phi", 0x00, 0}, {PLS, "attn", 0x10, 1}, {PLS, "ambient_color", 0x20, 0},
	{PLS, "diffuse_color", 0x30, 0}, {PLS, "distance", 0x40, 0}, {PLS, "fade", 0x44, 0},
	{FOG0, "color", 0x00, 0}, {FOG0, "density", 0x10, 1}, {FOG0, "light_color", 0x20, 0},
	{FOG0, "d_scale", 0x30, 0}, {FOG0, "d_offset", 0x34, 0},
	{SKY, "theta_phi", 0x00, 0}, {SKY, "sun_color", 0x10, 0}, {SKY, "zenith_color", 0x20, 0},
	{SKY, "horizon_color", 0x30, 0}, {SKY, "distance", 0x40, 0}, {SKY, "sun_power", 0x44, 0},
	{SKY, "sun_control", 0x48, 0}, {SKY, "wave_fog_alpha", 0x4C, 0}, {SKY, "radius", 0x50, 0},
	{SKY, "xscale", 0x54, 0}, {SKY, "side_angle", 0x58, 0}, {SKY, "horizon_angle", 0x5C, 0},
	{SKY, "horizon_blend_range", 0x60, 0}, {SKY, "horizon_curvature", 0x64, 0},
	{SKY, "sky_blend_start", 0x68, 0}, {SKY, "sky_blend_range", 0x6C, 0},
	{SKY, "pos_distortion_scale", 0x70, 0}, {SKY, "grad_distortion_scale", 0x74, 0},
	{SKY, "horizon_distortion_scale", 0x78, 0},
	{FFT, "gravity", 0x00, 0}, {FFT, "A", 0x04, 0}, {FFT, "logA", 0x08, 0}, {FFT, "patch_size", 0x0C, 0},
	{FFT, "wind_speed", 0x10, 0}, {FFT, "wind_dir", 0x14, 0}, {FFT, "time_step", 0x18, 0},
	{INST, "translation", 0x00, 0}, {INST, "rotation", 0x10, 0}, {INST, "scale", 0x20, 0},
	{INST, "center_color", 0x30, 0}, {INST, "edge_color", 0x40, 0}, {INST, "cross_section", 0x50, 0},
	{INST, "cross_section_flat", 0x60, 0}, {INST, "distortion_scale", 0x70, 0},
	{INST, "global_scale", 0x74, 0}, {INST, "uv_scale", 0x78, 0}, {INST, "uv_rotate", 0x7C, 0},
	{INST, "center_power", 0x80, 0}, {INST, "edge_power", 0x84, 0}, {INST, "decay", 0x88, 0},
	{INST, "shadow_nor_blend", 0x8C, 0},
	{REND, "edge_fog", 0x00, 0}, {REND, "pitch_max", 0x10, 0}, {REND, "pitch_rest", 0x14, 0},
	{REND, "pitch_min", 0x18, 0}, {REND, "pitch_debug", 0x1C, 0}, {REND, "roll_max", 0x20, 0},
	{REND, "roll_max_zone", 0x24, 0}, {REND, "zoom", 0x28, 0}, {REND, "camera_chase", 0x2C, 0},
};
#define FIELD_COUNT (int)(sizeof(FIELDS) / sizeof(FIELDS[0]))

static const struct {
	const char *name;
	unsigned short section;
} SECTIONS[] = {
	{"Selector", SEL}, {"Material", MAT}, {"PointLightSphere", PLS}, {"Fog", FOG0},
	{"Sky", SKY}, {"FFTWave", FFT}, {"WaveInstance", INST}, {"WaveRenderer", REND},
};
#define SECTION_COUNT (int)(sizeof(SECTIONS) / sizeof(SECTIONS[0]))

/* ------------------------------------------------------------ scanner */

typedef struct {
	const char *p, *end;
} span;

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int is_name_char(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
	       c == '-' || c == ':' || c == '.';
}

static int name_is(const char *p, const char *end, const char *name) {
	int n = sceClibStrnlen(name, 64);
	if (end - p < n || sceClibMemcmp(p, name, n) != 0)
		return 0;
	return p + n == end || !is_name_char(p[n]);
}

/* An element: the whole tag, its attributes, its body (empty when self-closing). */
typedef struct {
	const char *name, *name_end;
	span attrs;
	span body;
	const char *after;
} element;

/* Next element starting at or after p (skipping text, closing tags, <?...?>). */
static int next_element(const char *p, const char *end, element *e) {
	while (p < end) {
		const char *lt = vta_memchr(p, '<', end - p);
		if (!lt || lt + 1 >= end)
			return 0;
		if (lt[1] == '/' || lt[1] == '?' || lt[1] == '!') {
			const char *gt = vta_memchr(lt, '>', end - lt);
			if (!gt)
				return 0;
			p = gt + 1;
			continue;
		}
		e->name = lt + 1;
		const char *q = e->name;
		while (q < end && is_name_char(*q))
			q++;
		e->name_end = q;
		const char *gt = vta_memchr(q, '>', end - q);
		if (!gt)
			return 0;
		e->attrs.p = q;
		int self_closing = gt > q && gt[-1] == '/';
		e->attrs.end = self_closing ? gt - 1 : gt;
		if (self_closing) {
			e->body.p = e->body.end = gt + 1;
			e->after = gt + 1;
			return 1;
		}
		/* Find the matching close tag, counting nested elements of the same name. */
		int depth = 1, n = e->name_end - e->name;
		const char *s = gt + 1;
		while (s < end) {
			const char *t = vta_memchr(s, '<', end - s);
			if (!t || t + n + 2 >= end)
				return 0;
			if (t[1] == '/' && sceClibMemcmp(t + 2, e->name, n) == 0 && !is_name_char(t[2 + n])) {
				if (--depth == 0) {
					e->body.p = gt + 1;
					e->body.end = t;
					const char *c = vta_memchr(t, '>', end - t);
					e->after = c ? c + 1 : end;
					return 1;
				}
			} else if (sceClibMemcmp(t + 1, e->name, n) == 0 && !is_name_char(t[1 + n])) {
				const char *c = vta_memchr(t, '>', end - t);
				if (c && c[-1] != '/')
					depth++;
			}
			s = t + 1;
		}
		return 0;
	}
	return 0;
}

/* Finds a child element by name among p..end (not nested deeper). */
static int find_child(span in, const char *name, element *out) {
	element e;
	const char *p = in.p;
	while (next_element(p, in.end, &e)) {
		if (name_is(e.name, e.name_end, name)) {
			*out = e;
			return 1;
		}
		p = e.after;
	}
	return 0;
}

/* Attribute value (without quotes). */
static int attr(span a, const char *name, span *out) {
	int n = sceClibStrnlen(name, 64);
	const char *p = a.p;
	while (p < a.end) {
		while (p < a.end && is_space(*p))
			p++;
		const char *k = p;
		while (p < a.end && is_name_char(*p))
			p++;
		const char *k_end = p;
		while (p < a.end && is_space(*p))
			p++;
		if (p >= a.end || *p != '=')
			return 0;
		p++;
		while (p < a.end && is_space(*p))
			p++;
		if (p >= a.end || (*p != '"' && *p != '\''))
			return 0;
		char quote = *p++;
		const char *v = p;
		while (p < a.end && *p != quote)
			p++;
		if (k_end - k == n && sceClibMemcmp(k, name, n) == 0) {
			out->p = v;
			out->end = p;
			return 1;
		}
		p++;
	}
	return 0;
}

static span trim(span s) {
	while (s.p < s.end && is_space(*s.p))
		s.p++;
	while (s.end > s.p && is_space(s.end[-1]))
		s.end--;
	return s;
}

/* Parses one number; returns the end, or NULL if there isn't a valid one. */
static const char *parse_float(const char *p, const char *end, float *out) {
	while (p < end && is_space(*p))
		p++;
	int neg = 0, digits = 0;
	if (p < end && (*p == '-' || *p == '+'))
		neg = *p++ == '-';
	double v = 0;
	while (p < end && *p >= '0' && *p <= '9') {
		v = v * 10 + (*p++ - '0');
		digits++;
	}
	if (p < end && *p == '.') {
		p++;
		double scale = 0.1;
		while (p < end && *p >= '0' && *p <= '9') {
			v += (*p++ - '0') * scale;
			scale *= 0.1;
			digits++;
		}
	}
	if (!digits)
		return NULL;
	if (p < end && (*p == 'e' || *p == 'E')) {
		p++;
		int eneg = 0, e = 0, edigits = 0;
		if (p < end && (*p == '-' || *p == '+'))
			eneg = *p++ == '-';
		while (p < end && *p >= '0' && *p <= '9' && e < 100) {
			e = e * 10 + (*p++ - '0');
			edigits++;
		}
		if (!edigits)
			return NULL;
		while (e-- > 0)
			v = eneg ? v / 10 : v * 10;
	}
	if (neg)
		v = -v;
	if (!(v > -1e7 && v < 1e7)) /* also rejects NaN */
		return NULL;
	*out = (float)v;
	return p;
}

static int parse_int(span s, int *out) {
	s = trim(s);
	int neg = 0, v = 0, digits = 0;
	const char *p = s.p;
	if (p < s.end && *p == '-')
		neg = 1, p++;
	while (p < s.end && *p >= '0' && *p <= '9' && digits < 9)
		v = v * 10 + (*p++ - '0'), digits++;
	if (!digits || p != s.end)
		return 0;
	*out = neg ? -v : v;
	return 1;
}

static void copy_text(span s, char *out, int size) {
	s = trim(s);
	int n = s.end - s.p;
	if (n > size - 1)
		n = size - 1;
	sceClibMemcpy(out, s.p, n);
	out[n] = 0;
}

/* ------------------------------------------------------------ parts */

static void put(unsigned char *param, int off, float v) {
	if (off >= 0x10 && off + 4 <= WAVE_SIZE)
		sceClibMemcpy(param + off, &v, 4);
}

/* One field element: <name>v</name>, <name r= g= b= a=/>, <name values="v0 v1"/>. */
static int apply_field(unsigned char *param, int base, const field *f, element *e) {
	int off = base + f->off, set = 0;
	float v;
	span s;
	if (attr(e->attrs, "values", &s)) {
		const char *p = s.p;
		for (int i = 0; i < 4 && p; i++) {
			p = parse_float(p, s.end, &v);
			if (p)
				put(param, off + 4 * i, v), set++;
		}
		return set;
	}
	static const char *const COLOR[4] = {"r", "g", "b", "a"};
	static const char *const VEC[4] = {"x", "y", "z", "w"};
	static const char *const PLANE[4] = {"a", "b", "c", "d"};
	const char *const *names[2] = {f->plane ? PLANE : COLOR, f->plane ? NULL : VEC};
	for (int k = 0; k < 2; k++) {
		if (!names[k])
			continue;
		for (int i = 0; i < 4; i++)
			if (attr(e->attrs, names[k][i], &s) && parse_float(s.p, s.end, &v))
				put(param, off + 4 * i, v), set++;
	}
	if (!set) {
		s = trim(e->body);
		if (s.p < s.end && parse_float(s.p, s.end, &v))
			put(param, off, v), set++;
	}
	return set;
}

static int apply_section(unsigned char *param, unsigned short section, int base, element *sec) {
	element e;
	const char *p = sec->body.p;
	int set = 0;
	while (next_element(p, sec->body.end, &e)) {
		for (int i = 0; i < FIELD_COUNT; i++)
			if (FIELDS[i].section == section && name_is(e.name, e.name_end, FIELDS[i].name)) {
				set += apply_field(param, base, &FIELDS[i], &e);
				break;
			}
		p = e.after;
	}
	return set;
}

static int band_attr(span a, const char *name, float *nums, int n);
static int parse_floats(span s, float *out, int n);

/* <Music section="WaveInstance" field="scale" band="bass" add="0 0.4 0"/>: that field follows the
 * music (add x the band's 0..1 value, per component). 1 when usable. */
static int parse_wave_music(element *e, vta_wave_bind *m) {
	span s;
	int base = -1;
	const field *f = NULL;
	if (attr(e->attrs, "section", &s)) {
		s = trim(s);
		for (int i = 0; i < SECTION_COUNT; i++)
			if (name_is(s.p, s.end, SECTIONS[i].name))
				base = SECTIONS[i].section;
	}
	if (base >= 0 && attr(e->attrs, "field", &s)) {
		s = trim(s);
		for (int i = 0; i < FIELD_COUNT; i++)
			if (FIELDS[i].section == base && name_is(s.p, s.end, FIELDS[i].name))
				f = &FIELDS[i];
	}
	float dummy;
	int band = band_attr(e->attrs, "band", &dummy, 0);
	if (!f || !band || !attr(e->attrs, "add", &s)) {
		return 0;
	}
	sceClibMemset(m, 0, sizeof(*m));
	m->n = (unsigned char)parse_floats(s, m->add, 4);
	for (int i = 0; i < m->n; i++)
		m->add[i] = m->add[i] < -100.0f ? -100.0f : m->add[i] > 100.0f ? 100.0f : m->add[i];
	m->off = (unsigned short)(base + f->off);
	m->band = (unsigned char)band;
	return m->n > 0 && m->off >= 0x10 && m->off + 4 * m->n <= WAVE_SIZE;
}

static int parse_wave(element *cw, vta_wave *w, int (*get_base)(int, void *)) {
	span s;
	int id = 0, base = 0;
	if (!attr(cw->attrs, "id", &s) || !parse_int(s, &id) || id <= 0)
		return 0;
	if (attr(cw->attrs, "basedOn", &s)) {
		s = trim(s);
		if (s.end - s.p > 6 && sceClibMemcmp(s.p, "stock:", 6) == 0) {
			span n = {s.p + 6, s.end};
			if (!parse_int(n, &base) || base < 0 || base > 30)
				base = 0;
		}
	}
	if (get_base(base, w->param) < 0) {
		return 0;
	}
	w->id = id;
	w->base = base;
	float base_ts;
	sceClibMemcpy(&base_ts, w->param + 0x1D8, 4);
	int set = 0;
	element sec;
	const char *p = cw->body.p;
	w->music_count = 0;
	while (next_element(p, cw->body.end, &sec)) {
		if (name_is(sec.name, sec.name_end, "Music") && w->music_count < WAVE_MUSIC &&
		    parse_wave_music(&sec, &w->music[w->music_count]))
			w->music_count++;
		for (int i = 0; i < SECTION_COUNT; i++)
			if (name_is(sec.name, sec.name_end, SECTIONS[i].name)) {
				int b = SECTIONS[i].section;
				if (b == FOG0 && attr(sec.attrs, "index", &s)) {
					int fi = 0;
					if (parse_int(s, &fi) && fi == 1)
						b = 0x100;
				}
				set += apply_section(w->param, SECTIONS[i].section, b, &sec);
				break;
			}
		p = sec.after;
	}
	/* Its own speed only when time_step differs from its stock wave's: a wave that keeps the
	 * stock value moves as the stock one does (the Vita never uses that value, see
	 * paf_wave_set_speed). */
	float ts;
	sceClibMemcpy(&ts, w->param + 0x1D8, 4);
	w->speed = ts != base_ts && ts >= 0.0f && ts <= 1.0f ? ts : -1.0f;
	return 1;
}

/* Replaces <!-- ... --> with spaces so the scanner never sees commented-out markup. */
static void blank_comments(char *p, char *end) {
	while (p + 4 <= end) {
		char *c = vta_memchr(p, '<', end - p);
		if (!c || c + 4 > end)
			return;
		if (sceClibMemcmp(c, "<!--", 4) != 0) {
			p = c + 1;
			continue;
		}
		char *q = c + 4;
		while (q + 3 <= end && sceClibMemcmp(q, "-->", 3) != 0)
			q++;
		char *stop = q + 3 <= end ? q + 3 : end;
		sceClibMemset(c, ' ', stop - c);
		p = stop;
	}
}

const vta_wave *vta_wave_by_id(const vta_theme *t, int id) {
	for (int i = 0; t && i < t->wave_count; i++)
		if (t->waves[i].id == id)
			return &t->waves[i];
	return NULL;
}

/* ------------------------------------------------------------ effects */

/* Up to n numbers from a space-separated list; returns how many were valid. */
static int parse_floats(span s, float *out, int n) {
	const char *p = s.p;
	int k = 0;
	while (k < n) {
		const char *q = parse_float(p, s.end, &out[k]);
		if (!q)
			break;
		k++;
		p = q;
	}
	return k;
}

/* A "min max" range (one number = both); the default is kept when missing or invalid. */
static void range_attr(span a, const char *name, float *r) {
	span s;
	float v[2];
	if (!attr(a, name, &s))
		return;
	int k = parse_floats(s, v, 2);
	if (k == 1)
		r[0] = r[1] = v[0];
	else if (k == 2)
		r[0] = v[0], r[1] = v[1];
}

static void float_attr(span a, const char *name, float *v, float lo, float hi) {
	span s;
	float x;
	if (attr(a, name, &s) && parse_floats(s, &x, 1) == 1 && x >= lo && x <= hi)
		*v = x;
}

static int word_attr(span a, const char *name, const char *word) {
	span s;
	if (!attr(a, name, &s))
		return 0;
	s = trim(s);
	int n = sceClibStrnlen(word, 32);
	return s.end - s.p == n && sceClibMemcmp(s.p, word, n) == 0;
}

/* A ScrollAnimation's (or AppPageAnimation's) settings. App pages only take whole-page effects
 * that work on them (engram: cube_in, shrink; the others were glitchy on LiveArea pages, and spin
 * was over the top, user 0.20b).
 * 1 when it does anything. */
static int anim_attrs(span attrs, vta_anim *a, int app) {
	int id = a->id;
	sceClibMemset(a, 0, sizeof(*a));
	a->id = id;
	a->intensity = 1.0f;
	a->tilt = 1;
	a->spread = 0.5f;
	a->eye = 1000.0f;
	a->overlap_fade = 1;
	span s;
	if (attr(attrs, "effects", &s)) {
		const char *q = s.p;
		while (q < s.end && a->fx_count < ANIM_FX_MAX) {
			while (q < s.end && is_space(*q))
				q++;
			const char *w = q;
			while (q < s.end && !is_space(*q))
				q++;
			if (q > w) {
				int fx = vta_anim_effect(w, (int)(q - w));
				int ok = fx >= 0 && (!app || fx == vta_anim_effect("cube_in", 7) || fx == vta_anim_effect("shrink", 6));
				if (ok)
					a->fx[a->fx_count++] = fx;
			}
		}
	}
	a->random = word_attr(attrs, "random", "1");
	float_attr(attrs, "intensity", &a->intensity, 0.0f, 2.0f);
	a->fade_out = word_attr(attrs, "fadeOut", "during") ? 1 : word_attr(attrs, "fadeOut", "landing") ? 2 : 0;
	if (word_attr(attrs, "tilt", "0"))
		a->tilt = 0;
	a->fade_in = word_attr(attrs, "fadeIn", "during") ? 1 : word_attr(attrs, "fadeIn", "landing") ? 2 : 0;
	static const char *const eases[] = {"linear", "in", "out", "inOut", "outBack"};
	for (int k = 0; k < 5; k++)
		if (word_attr(attrs, "ease", eases[k]))
			a->ease = k;
	float_attr(attrs, "spread", &a->spread, 0.0f, 0.9f);
	float_attr(attrs, "perspective", &a->eye, 300.0f, 5000.0f);
	if (word_attr(attrs, "overlapFade", "0"))
		a->overlap_fade = 0;
	return a->fx_count || a->fade_out || a->fade_in;
}

/* strength="subtle|normal|strong|max" (or 0..3); normal when not written */
static int strength_attr(span attrs, const char *name) {
	static const char *const words[] = {"subtle", "normal", "strong", "max"};
	static const char *const digits[] = {"0", "1", "2", "3"};
	for (int k = 0; k < 4; k++)
		if (word_attr(attrs, name, words[k]) || word_attr(attrs, name, digits[k]))
			return k;
	return 1;
}

/* layout="grid|book|sphere|sphereInside"; grid (stock) when not written */
static int layout_attr(span attrs, const char *name) {
	if (word_attr(attrs, name, "book"))
		return VTA_LAYOUT_BOOK;
	if (word_attr(attrs, name, "sphere"))
		return VTA_LAYOUT_SPHERE;
	if (word_attr(attrs, name, "sphereInside"))
		return VTA_LAYOUT_SPHERE_INSIDE;
	return VTA_LAYOUT_GRID;
}

static int clamp_key_val(float *v, float lo, float hi) {
	if (!(*v >= lo && *v <= hi)) /* also catches NaN */
		*v = *v < lo ? lo : *v > hi ? hi : lo;
	return 0;
}

/* <Leaving>/<Arriving> <Key at x y scale rotX rotY rotZ alpha slide ease/>: keys must go forward;
 * a key only sets what it lists, the rest carry over (first key: as stock). */
static void page_track(element *tr, vta_page_track *k) {
	sceClibMemset(k, 0, sizeof(*k));
	vta_page_key cur = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0};
	const float DEG = 3.14159265f / 180.0f;
	element e;
	span s;
	const char *p = tr->body.p;
	while (k->count < APP_KEYS && next_element(p, tr->body.end, &e)) {
		p = e.after;
		if (!name_is(e.name, e.name_end, "Key"))
			continue;
		span a = e.attrs;
		float at;
		if (!attr(a, "at", &s) || parse_floats(s, &at, 1) != 1 || !(at >= 0.0f && at <= 1.0f))
			continue;
		if (k->count && at < k->k[k->count - 1].at)
			continue;
		cur.at = at;
		float v;
		if (attr(a, "x", &s) && parse_floats(s, &v, 1) == 1)
			cur.x = v;
		if (attr(a, "y", &s) && parse_floats(s, &v, 1) == 1)
			cur.y = v;
		if (attr(a, "scale", &s) && parse_floats(s, &v, 1) == 1)
			cur.scale = v;
		if (attr(a, "rotX", &s) && parse_floats(s, &v, 1) == 1)
			cur.rx = v * DEG;
		if (attr(a, "rotY", &s) && parse_floats(s, &v, 1) == 1)
			cur.ry = v * DEG;
		if (attr(a, "rotZ", &s) && parse_floats(s, &v, 1) == 1)
			cur.rz = v * DEG;
		if (attr(a, "alpha", &s) && parse_floats(s, &v, 1) == 1)
			cur.alpha = v;
		if (attr(a, "slide", &s) && parse_floats(s, &v, 1) == 1)
			cur.slide = v;
		if (attr(a, "ease", &s)) {
			static const char *const eases[] = {"linear", "in", "out", "inOut", "outBack", "step"};
			cur.ease = 0;
			for (int i = 0; i < 6; i++)
				if (word_attr(a, "ease", eases[i]))
					cur.ease = i;
		}
		clamp_key_val(&cur.x, -2000.0f, 2000.0f);
		clamp_key_val(&cur.y, -2000.0f, 2000.0f);
		clamp_key_val(&cur.scale, 0.0f, 4.0f);
		clamp_key_val(&cur.rx, -6.2832f, 6.2832f);
		clamp_key_val(&cur.ry, -6.2832f, 6.2832f);
		clamp_key_val(&cur.rz, -6.2832f, 6.2832f);
		clamp_key_val(&cur.alpha, 0.0f, 1.0f);
		clamp_key_val(&cur.slide, -1.0f, 2.0f);
		k->k[k->count++] = cur;
	}
}

static void mirror_track(const vta_page_track *from, vta_page_track *to) {
	*to = *from;
	for (int i = 0; i < to->count; i++) {
		to->k[i].x = -to->k[i].x;
		to->k[i].ry = -to->k[i].ry;
		to->k[i].rz = -to->k[i].rz;
	}
}

/* <Forward> (towards the apps: the page on the right comes in) and <Back>, each with <Leaving>
 * and <Arriving>; a direction not written is the other one mirrored. 1 when there are keys. */
static int app_tracks(element *ap, vta_page_track *tr) {
	sceClibMemset(tr, 0, sizeof(*tr) * APP_TRACKS);
	int have[2] = {0, 0};
	static const char *const dirs[2] = {"Forward", "Back"};
	for (int d = 0; d < 2; d++) {
		element de, le;
		if (!find_child(ap->body, dirs[d], &de))
			continue;
		have[d] = 1;
		if (find_child(de.body, "Leaving", &le))
			page_track(&le, &tr[d * 2]);
		if (find_child(de.body, "Arriving", &le))
			page_track(&le, &tr[d * 2 + 1]);
	}
	if (have[0] && !have[1]) {
		mirror_track(&tr[APP_FWD_LEAVING], &tr[APP_BACK_LEAVING]);
		mirror_track(&tr[APP_FWD_ARRIVING], &tr[APP_BACK_ARRIVING]);
	} else if (have[1] && !have[0]) {
		mirror_track(&tr[APP_BACK_LEAVING], &tr[APP_FWD_LEAVING]);
		mirror_track(&tr[APP_BACK_ARRIVING], &tr[APP_FWD_ARRIVING]);
	}
	int keys = 0;
	for (int i = 0; i < APP_TRACKS; i++)
		keys += tr[i].count;
	return keys > 0;
}

/* <Track loop copies offset><Key t x y size rot alpha color ease/>...</Track>. Keys must have
 * rising t; a key only sets what it lists, the rest carry over (first key: centre, 32 px,
 * opaque, white). 1 when it has at least one key. */
static int parse_track(element *tr, vta_track *k) {
	sceClibMemset(k, 0, sizeof(*k));
	k->copies = 1;
	span s;
	if (word_attr(tr->attrs, "loop", "pingpong"))
		k->loop = LOOP_PINGPONG;
	else if (word_attr(tr->attrs, "loop", "once"))
		k->loop = LOOP_ONCE;
	float c = 1.0f;
	float_attr(tr->attrs, "copies", &c, 1.0f, (float)FX_TRACK_COPY);
	k->copies = (int)c;
	float_attr(tr->attrs, "offset", &k->offset, 0.0f, 600.0f);
	float_attr(tr->attrs, "z", &k->z, -100000.0f, 100000.0f);
	vta_key cur = {0.0f, 480.0f, 272.0f, 32.0f, 32.0f, 0.0f, 1.0f, {1.0f, 1.0f, 1.0f}, EASE_LINEAR};
	element e;
	const char *p = tr->body.p;
	while (k->key_count < FX_TRACK_KEYS && next_element(p, tr->body.end, &e)) {
		p = e.after;
		if (!name_is(e.name, e.name_end, "Key"))
			continue;
		span a = e.attrs;
		float t = cur.t;
		if (!attr(a, "t", &s) || parse_floats(s, &t, 1) != 1 || !(t >= 0.0f && t <= 3600.0f))
			continue;
		if (k->key_count && t < k->keys[k->key_count - 1].t)
			continue; /* keys must go forward in time */
		cur.t = t;
		float v[3];
		if (attr(a, "x", &s) && parse_floats(s, v, 1) == 1)
			cur.x = v[0];
		if (attr(a, "y", &s) && parse_floats(s, v, 1) == 1)
			cur.y = v[0];
		if (attr(a, "size", &s)) {
			int n = parse_floats(s, v, 2);
			if (n == 1)
				cur.w = cur.h = v[0];
			else if (n == 2)
				cur.w = v[0], cur.h = v[1];
		}
		if (attr(a, "rot", &s) && parse_floats(s, v, 1) == 1)
			cur.rot = v[0];
		if (attr(a, "alpha", &s) && parse_floats(s, v, 1) == 1)
			cur.alpha = v[0];
		if (attr(a, "color", &s) && parse_floats(s, v, 3) == 3)
			for (int i = 0; i < 3; i++)
				cur.color[i] = v[i];
		if (attr(a, "ease", &s))
			cur.ease = word_attr(a, "ease", "in") ? EASE_IN : word_attr(a, "ease", "out") ? EASE_OUT
			         : word_attr(a, "ease", "inOut") ? EASE_INOUT : word_attr(a, "ease", "step") ? EASE_STEP
			         : EASE_LINEAR;
		/* keep values sane: on-screen-ish positions, sizes the pool picture can stretch to */
		clamp_key_val(&cur.x, -2000.0f, 3000.0f);
		clamp_key_val(&cur.y, -2000.0f, 3000.0f);
		clamp_key_val(&cur.w, 0.0f, 2048.0f);
		clamp_key_val(&cur.h, 0.0f, 2048.0f);
		clamp_key_val(&cur.rot, -36000.0f, 36000.0f);
		clamp_key_val(&cur.alpha, 0.0f, 1.0f);
		for (int i = 0; i < 3; i++)
			clamp_key_val(&cur.color[i], 0.0f, 1.0f);
		k->keys[k->key_count++] = cur;
	}
	return k->key_count > 0;
}

/* "band n1 n2 ..." (music): the band (MB_* + 1, 0 if unknown) and up to n numbers after it.
 * Bands: level bass mid treble beat peak bar0..bar15. */
static int band_attr(span a, const char *name, float *nums, int n) {
	span s;
	if (!attr(a, name, &s))
		return 0;
	s = trim(s);
	const char *w = s.p;
	while (s.p < s.end && !is_space(*s.p))
		s.p++;
	int len = (int)(s.p - w), band = -1;
	static const char *names[] = {"level", "bass", "mid", "treble", "beat", "peak"};
	for (int i = 0; i < 6; i++)
		if (len == (int)sceClibStrnlen(names[i], 8) && sceClibMemcmp(w, names[i], len) == 0)
			band = i;
	if (band < 0 && len >= 4 && len <= 5 && sceClibMemcmp(w, "bar", 3) == 0) {
		int k = 0, ok = 1;
		for (int i = 3; i < len; i++)
			ok &= w[i] >= '0' && w[i] <= '9', k = k * 10 + (w[i] - '0');
		if (ok && k < MUSIC_BARS)
			band = MB_BAR0 + k;
	}
	if (band < 0)
		return 0;
	parse_floats(s, nums, n);
	for (int i = 0; i < n; i++)
		nums[i] = nums[i] < -1.0f ? -1.0f : nums[i] > 10.0f ? 10.0f : nums[i];
	return band + 1;
}

static void rgb_attr(span a, const char *name, float *rgb) {
	span s;
	float v[3];
	if (attr(a, name, &s) && parse_floats(s, v, 3) == 3)
		for (int i = 0; i < 3; i++)
			rgb[i] = clamp01(v[i]);
}

/* One layer's settings from a <WaveRender> or <Layer> element (what it doesn't set stays). */
static void parse_wlayer(span a, vta_wlayer *l) {
	span s;
	if (attr(a, "style", &s)) {
		if (word_attr(a, "style", "ribbon"))
			l->style = WR_RIBBON;
		else if (word_attr(a, "style", "line"))
			l->style = WR_LINE;
		else if (word_attr(a, "style", "fill"))
			l->style = WR_FILL;
		else if (word_attr(a, "style", "fillUp"))
			l->style = WR_FILL_UP;
		else if (word_attr(a, "style", "dots"))
			l->style = WR_DOTS;
		else if (word_attr(a, "style", "bars"))
			l->style = WR_BARS;
		else if (word_attr(a, "style", "sheet"))
			l->style = WR_SHEET;
		else if (word_attr(a, "style", "sparkle"))
			l->style = WR_SPARKLE;
		else if (word_attr(a, "style", "surface"))
			l->style = WR_SURFACE;
		else if (word_attr(a, "style", "crest"))
			l->style = WR_CREST;
		else if (word_attr(a, "style", "crestUp"))
			l->style = WR_CREST_UP;
	}
	static const char *const shapes[] = {"sine", "saw", "square", "triangle", "noise", "flat", "spectrum", "spectrumMid"};
	for (int i = 0; i < (int)(sizeof(shapes) / sizeof(shapes[0])); i++)
		if (word_attr(a, "shape", shapes[i]))
			l->shape = (unsigned char)i;
	float f = l->mirror;
	float_attr(a, "mirror", &f, 0.0f, 1.0f);
	l->mirror = f >= 0.5f;
	f = l->count;
	float_attr(a, "count", &f, 2.0f, 64.0f);
	l->count = (unsigned char)f;
	float_attr(a, "tilt", &l->tilt, -1.0f, 1.0f);
	float_attr(a, "twist", &l->twist, 0.0f, 8.0f);
	f = l->strands;
	float_attr(a, "strands", &f, 0.0f, 32.0f);
	l->strands = (unsigned char)f;
	float_attr(a, "rise", &l->rise, -1.0f, 1.0f);
	float_attr(a, "colorCycle", &l->cycle, 0.0f, 600.0f);
	rgb_attr(a, "color", l->color);
	rgb_attr(a, "edge", l->edge);
	/* the second colours start as the first (a layer setting only edge2 keeps its body colour) */
	if (attr(a, "color2", &s) || attr(a, "edge2", &s)) {
		if (!l->has2) {
			sceClibMemcpy(l->color2, l->color, sizeof(l->color2));
			sceClibMemcpy(l->edge2, l->edge, sizeof(l->edge2));
		}
		l->has2 = 1;
	}
	rgb_attr(a, "color2", l->color2);
	if (attr(a, "colorEnd", &s) || attr(a, "edgeEnd", &s)) {
		if (!l->along) {
			sceClibMemcpy(l->color_end, l->color, sizeof(l->color_end));
			sceClibMemcpy(l->edge_end, l->edge, sizeof(l->edge_end));
		}
		l->along = 1;
	}
	rgb_attr(a, "colorEnd", l->color_end);
	rgb_attr(a, "edgeEnd", l->edge_end);
	rgb_attr(a, "edge2", l->edge2);
	float_attr(a, "alpha", &l->alpha, 0.0f, 1.0f);
	float_attr(a, "glow", &l->glow, 0.0f, 1.0f);
	float_attr(a, "height", &l->height, 0.0f, 0.5f);
	float_attr(a, "thickness", &l->thick, 0.01f, 0.5f);
	float_attr(a, "speed", &l->speed, -10.0f, 10.0f);
	float_attr(a, "waves", &l->freq, 0.1f, 8.0f);
	float_attr(a, "phase", &l->phase, -100.0f, 100.0f);
	float_attr(a, "y", &l->y, 0.0f, 1.0f);
	float m = 0.0f;
	int b = band_attr(a, "music", &m, 1);
	if (b)
		l->amp_band = b, l->amp_music = m;
	m = 0.0f;
	b = band_attr(a, "glowMusic", &m, 1);
	if (b)
		l->glow_band = b, l->glow_music = m;
	m = 0.0f;
	b = band_attr(a, "colorMusic", &m, 1);
	if (b)
		l->col_band = (unsigned char)b, l->col_music = m;
	m = 0.0f;
	b = band_attr(a, "ripple", &m, 1);
	if (b)
		l->rip_band = (unsigned char)b, l->ripple = m;
	m = 0.0f;
	b = band_attr(a, "speedMusic", &m, 1);
	if (b)
		l->spd_band = (unsigned char)b, l->spd_music = m;
}

/* <WaveRender area layers + layer settings><Layer .../>...</WaveRender>: the WaveRender's own
 * settings are every layer's defaults; each <Layer> (up to WR_LAYERS, back to front) changes its
 * own. Without <Layer>s, `layers` copies of the defaults (each shifted a little). */
static void parse_wavefx(element *e, vta_wavefx *g) {
	span a = e->attrs, s;
	g->on = 1;
	g->area[0] = 0.0f, g->area[1] = 150.0f, g->area[2] = 960.0f, g->area[3] = 320.0f;
	float v[4];
	if (attr(a, "area", &s) && parse_floats(s, v, 4) == 4 && v[2] >= 64.0f && v[3] >= 32.0f && v[2] <= 960.0f && v[3] <= 544.0f)
		for (int i = 0; i < 4; i++)
			g->area[i] = v[i];
	/* half resolution (shown 2x, the soft look suits a glow); widths a multiple of 16 */
	g->pw = ((int)(g->area[2] / 2.0f) + 15) & ~15;
	g->pw = g->pw > 480 ? 480 : g->pw;
	g->ph = (int)(g->area[3] / 2.0f);
	g->ph = g->ph < 16 ? 16 : g->ph > 272 ? 272 : g->ph;
	vta_wlayer d;
	sceClibMemset(&d, 0, sizeof(d));
	d.style = WR_RIBBON;
	d.color[0] = 0.30f, d.color[1] = 0.50f, d.color[2] = 1.00f;
	d.edge[0] = 0.85f, d.edge[1] = 0.92f, d.edge[2] = 1.00f;
	d.alpha = 0.30f, d.glow = 0.90f, d.height = 0.22f, d.thick = 0.10f;
	d.speed = 1.0f, d.freq = 1.0f, d.phase = 0.0f, d.y = 0.5f;
	d.count = 24;
	d.twist = 1.0f;
	d.strand_k = 1.0f;
	parse_wlayer(a, &d);
	element le;
	const char *p = e->body.p;
	g->layers = 0;
	g->add = word_attr(a, "blend", "add");
	g->intro = word_attr(a, "intro", "psp") ? WI_PSP : WI_NONE;
	while (g->layers < WR_LAYERS && next_element(p, e->body.end, &le)) {
		p = le.after;
		if (!name_is(le.name, le.name_end, "Layer"))
			continue;
		vta_wlayer *l = &g->layer[g->layers];
		*l = d;
		l->phase += 1.7f * (float)g->layers;
		parse_wlayer(le.attrs, l);
		g->layers++;
	}
	if (!g->layers) {
		float n = 3.0f;
		float_attr(a, "layers", &n, 1.0f, (float)WR_LAYERS);
		g->layers = (int)n;
		for (int i = 0; i < g->layers; i++) {
			vta_wlayer *l = &g->layer[i];
			*l = d;
			/* copies differ a little: shape, speed and fade (the back ones fainter) */
			l->phase += 1.7f * (float)i;
			l->freq *= 1.0f + 0.3f * (float)i;
			l->speed *= 1.0f + 0.2f * (float)i;
			float fade = 1.0f - 0.22f * (float)(g->layers - 1 - i);
			l->alpha *= fade;
			l->glow *= fade;
		}
	}
}
/* <Effect id image attach depth hideWave><Emitter .../></Effect>. 1 when usable. */
static int parse_effect(element *ef, vta_effect *x) {
	sceClibMemset(x, 0, sizeof(*x));
	span s;
	if (!attr(ef->attrs, "id", &s) || !parse_int(s, &x->id) || x->id <= 0)
		return 0;
	element wre;
	int has_wr = find_child(ef->body, "WaveRender", &wre);
	if (!attr(ef->attrs, "image", &s)) {
		if (!has_wr)
			return 0;
		sceClibSnprintf(x->image, sizeof(x->image), "(wave render)");
	} else {
		copy_text(s, x->image, sizeof(x->image));
		if (!x->image[0] || sceClibStrstr(x->image, "..") || x->image[0] == '/' || sceClibStrchr(x->image, ':'))
			return 0; /* a file inside the theme folder only */
	}
	x->front = word_attr(ef->attrs, "depth", "front");
	x->hide_wave = word_attr(ef->attrs, "hideWave", "1");
	/* attach: page (default) or background; an effect that hides the wave takes the wave's place,
	 * so it defaults to background (user, 2026-12-08). */
	x->attach = attr(ef->attrs, "attach", &s) ? word_attr(ef->attrs, "attach", "background") : x->hide_wave;
	/* depth="behindImage" (background only): behind the page image, still in front of the wave
	 * and behind the LiveArea / app launch (user, 2026-12-09). */
	if (x->attach == 1 && word_attr(ef->attrs, "depth", "behindImage"))
		x->attach = 2;
	/* frames="8" fps="12" [frameLoop="pingpong"]: an animated picture. The image names frame 0;
	 * the number before its extension counts up for the rest (pulse_00.png, pulse_01.png ...). */
	x->frames = 1;
	x->fps = 10.0f;
	x->stream = word_attr(ef->attrs, "stream", "1");
	if (attr(ef->attrs, "frames", &s) && parse_int(s, &x->frames))
		x->frames = x->frames < 1 ? 1 : x->frames > (x->stream ? 9000 : FX_FRAMES) ? (x->stream ? 9000 : FX_FRAMES) : x->frames;
	if (attr(ef->attrs, "fps", &s)) {
		float v;
		if (parse_floats(s, &v, 1) == 1 && v >= 0.1f && v <= 60.0f)
			x->fps = v;
	}
	x->frame_pingpong = word_attr(ef->attrs, "frameLoop", "pingpong");
	x->start_after = word_attr(ef->attrs, "start", "afterFade");
	float pv[2] = {0.0f, 0.0f};
	x->pulse_band = band_attr(ef->attrs, "pulse", pv, 2);
	x->pulse_size = pv[0], x->pulse_alpha = pv[1] > 1.0f ? 1.0f : pv[1];
	float rv = 0.0f;
	x->rate_band = band_attr(ef->attrs, "musicRate", &rv, 1);
	x->rate_amt = rv;
	x->prewarm = !word_attr(ef->attrs, "prewarm", "0");
	x->song_clock = word_attr(ef->attrs, "clock", "song");
	x->song_from = 0.0f;
	x->song_to = -1.0f;
	float_attr(ef->attrs, "from", &x->song_from, 0.0f, 3600.0f);
	float_attr(ef->attrs, "to", &x->song_to, 0.0f, 3600.0f);
	{ /* <Section song="from to" clip="from to"/> */
		element se;
		const char *p = ef->body.p;
		x->section_count = 0;
		while (x->section_count < FX_SECTIONS && next_element(p, ef->body.end, &se)) {
			p = se.after;
			span a, b;
			float *v = x->sections[x->section_count];
			if (name_is(se.name, se.name_end, "Section") && attr(se.attrs, "song", &a) && attr(se.attrs, "clip", &b) &&
			    parse_floats(a, v, 2) == 2 && parse_floats(b, v + 2, 2) == 2 && v[0] >= 0.0f && v[1] > v[0] &&
			    v[1] <= 3600.0f && v[2] >= 0.0f && v[3] > v[2] && v[3] <= 3600.0f)
				x->section_count++;
		}
	}
	/* Emitter defaults: a gentle drift up from the bottom edge. */
	x->max = 16;
	x->rate = 4.0f;
	x->life[0] = 3.0f, x->life[1] = 5.0f;
	x->area[0] = 0.0f, x->area[1] = 544.0f, x->area[2] = 960.0f, x->area[3] = 0.0f;
	x->speed[0] = 30.0f, x->speed[1] = 60.0f;
	x->angle[0] = 80.0f, x->angle[1] = 100.0f;
	x->size[0] = 16.0f, x->size[1] = 24.0f;
	x->grow = 1.0f;
	x->alpha[0] = 1.0f, x->alpha[1] = 0.0f;
	x->fade_in = 0.3f;
	x->color[0] = x->color[1] = x->color[2] = 1.0f;
	element em;
	if (find_child(ef->body, "Emitter", &em)) {
		span a = em.attrs;
		float mx = (float)x->max;
		float_attr(a, "max", &mx, 1.0f, (float)FX_MAX_SPRITES);
		x->max = (int)mx;
		float_attr(a, "rate", &x->rate, 0.0f, 200.0f);
		range_attr(a, "life", x->life);
		if (attr(a, "area", &s)) {
			float v[4];
			if (parse_floats(s, v, 4) == 4)
				for (int i = 0; i < 4; i++)
					x->area[i] = v[i];
		}
		range_attr(a, "speed", x->speed);
		range_attr(a, "angle", x->angle);
		if (attr(a, "gravity", &s)) {
			float v[2];
			if (parse_floats(s, v, 2) == 2)
				x->gravity[0] = v[0], x->gravity[1] = v[1];
		}
		range_attr(a, "size", x->size);
		float_attr(a, "grow", &x->grow, 0.0f, 20.0f);
		range_attr(a, "spin", x->spin);
		range_attr(a, "alpha", x->alpha);
		float_attr(a, "fadeIn", &x->fade_in, 0.0f, 10.0f); /* seconds */
		rgb_attr(a, "color", x->color);
	}
	/* Bars: a music visualizer, one stretched picture per bar. */
	element bars;
	if (!find_child(ef->body, "Emitter", &em) && find_child(ef->body, "Bars", &bars)) {
		span a = bars.attrs;
		float cnt = 16.0f;
		float_attr(a, "count", &cnt, 1.0f, (float)FX_MAX_SPRITES);
		x->kind = 2;
		x->max = (int)cnt;
		x->bar_area[0] = 80.0f, x->bar_area[1] = 300.0f, x->bar_area[2] = 800.0f, x->bar_area[3] = 200.0f;
		if (attr(a, "area", &s)) {
			float v[4];
			if (parse_floats(s, v, 4) == 4 && v[2] > 0.0f && v[3] > 0.0f && v[2] <= 4000.0f && v[3] <= 2000.0f)
				for (int i = 0; i < 4; i++)
					x->bar_area[i] = v[i];
		}
		x->bar_gap = 0.25f;
		float_attr(a, "gap", &x->bar_gap, 0.0f, 0.9f);
		x->bar_mirror = word_attr(a, "mirror", "1");
		x->bar_alpha = 1.0f;
		float_attr(a, "alpha", &x->bar_alpha, 0.0f, 1.0f);
		rgb_attr(a, "color", x->color);
	}
	/* Tracks: an Effect with Track children (and no Emitter) moves pictures along keyframes. */
	if (x->kind == 0 && !find_child(ef->body, "Emitter", &em)) {
		element tr;
		const char *p = ef->body.p;
		while (x->track_count < FX_TRACKS && next_element(p, ef->body.end, &tr)) {
			p = tr.after;
			if (name_is(tr.name, tr.name_end, "Track") && parse_track(&tr, &x->tracks[x->track_count]))
				x->track_count++;
		}
		if (x->track_count) {
			x->kind = 1;
			x->tile = word_attr(ef->attrs, "tile", "1");
			if (attr(ef->attrs, "scroll", &s)) {
				float v[2];
				if (parse_floats(s, v, 2) == 2 && v[0] >= -2000.0f && v[0] <= 2000.0f && v[1] >= -2000.0f && v[1] <= 2000.0f)
					x->scroll[0] = v[0], x->scroll[1] = v[1];
			}
			int n = 0;
			for (int i = 0; i < x->track_count; i++) {
				if (n + x->tracks[i].copies > FX_MAX_SPRITES)
					x->tracks[i].copies = FX_MAX_SPRITES - n; /* one sprite per copy */
				n += x->tracks[i].copies;
			}
			x->max = n;
			if (x->tile) {
				/* a tiling picture uses a grid of sprites: as many as its smallest tile needs (the
				 * next effect's sprites come right after; sprites are made strictly in order) */
				const vta_track *tr = &x->tracks[0];
				int grid = 0;
				for (int k = 0; k < tr->key_count; k++) {
					const vta_key *v = &tr->keys[k];
					if (v->w < 8.0f || v->h < 8.0f)
						continue;
					int g = ((int)(960.0f / v->w) + 2) * ((int)(544.0f / v->h) + 2);
					grid = g > grid ? g : grid;
				}
				x->max = grid > FX_MAX_SPRITES ? FX_MAX_SPRITES : grid;
			}
		}
	}
	/* <WaveRender>: our own wave in the stock wave's place. One sprite showing the rendered picture.
	 * The stock wave is always off while it shows (user rule: never both, whatever theme.xml says);
	 * it is drawn where the stock wave is: the wave layer, behind the page image. */
	if (has_wr) {
		parse_wavefx(&wre, &x->wr);
		for (int l = 0; l < x->wr.layers; l++)
			if (x->wr.layer[l].style == WR_SPARKLE)
				x->stars = VTA_STARS;
		x->hide_wave = 1;
		x->attach = 2; /* the wave layer, behind the page image: where the stock wave is (user) */
		x->stream = 0;
		x->frames = 1;
		x->tile = 0;
		x->kind = 1;
		x->track_count = 1;
		vta_track *k = &x->tracks[0];
		sceClibMemset(k, 0, sizeof(*k));
		k->copies = 1;
		k->key_count = 1;
		vta_key *key = &k->keys[0];
		key->x = x->wr.area[0] + x->wr.area[2] / 2.0f;
		key->y = x->wr.area[1] + x->wr.area[3] / 2.0f;
		key->w = x->wr.area[2];
		key->h = x->wr.area[3];
		key->alpha = 1.0f;
		key->color[0] = key->color[1] = key->color[2] = 1.0f;
		x->max = 1;
		element sk;
		if (find_child(wre.body, "Sky", &sk)) {
			span a = sk.attrs;
			vta_skyfx *y = &x->sky;
			y->on = 1;
			y->top[0] = 0.02f, y->top[1] = 0.03f, y->top[2] = 0.12f;
			y->horizon[0] = 0.10f, y->horizon[1] = 0.18f, y->horizon[2] = 0.45f;
			y->bottom[0] = 0.03f, y->bottom[1] = 0.05f, y->bottom[2] = 0.18f;
			rgb_attr(a, "top", y->top);
			rgb_attr(a, "horizon", y->horizon);
			rgb_attr(a, "bottom", y->bottom);
			y->at = 0.6f;
			float_attr(a, "at", &y->at, 0.01f, 0.99f);
			for (int g = 0; g < 2; g++) {
				float *v = y->glow[g];
				v[0] = v[1] = v[2] = v[3] = v[4] = v[5] = 0.0f;
				span gs;
				if (attr(a, g ? "glow2" : "glow", &gs) && parse_floats(gs, v, 6) == 6) {
					v[2] = v[2] < 0.0f ? 0.0f : v[2] > 2.0f ? 2.0f : v[2];
					for (int n = 3; n < 6; n++)
						v[n] = v[n] < -1.0f ? -1.0f : v[n] > 1.0f ? 1.0f : v[n];
				} else {
					v[0] = v[1] = v[2] = v[3] = v[4] = v[5] = 0.0f;
				}
			}
			float m = 0.0f;
			y->band = band_attr(a, "music", &m, 1);
			y->amt = m;
			y->intro = x->wr.intro;
			x->sky_id = SKY_ID + x->id;
			/* the sky's area: the whole screen unless set (kept in tracks[1] for theme_load) */
			float v[4] = {0.0f, 0.0f, 960.0f, 544.0f};
			if (attr(a, "area", &s))
				parse_floats(s, v, 4);
			x->tracks[1].keys[0].x = v[0] + v[2] / 2.0f;
			x->tracks[1].keys[0].y = v[1] + v[3] / 2.0f;
			x->tracks[1].keys[0].w = v[2];
			x->tracks[1].keys[0].h = v[3];
		}
	}
	/* Clamp what would misbehave: no negative or zero life, sizes within 1..256 px. */
	for (int i = 0; i < 2; i++) {
		if (!(x->life[i] >= 0.05f && x->life[i] <= 120.0f))
			x->life[i] = 4.0f;
		if (!(x->size[i] >= 1.0f && x->size[i] <= 256.0f))
			x->size[i] = 16.0f;
		x->alpha[i] = clamp01(x->alpha[i]);
	}
	/* A wave-layer picture / video covering the whole screen at full alpha (e.g. a sky backdrop):
	 * the stock wave behind it can never be seen, so it goes off on that page, as for a
	 * WaveRender (user, 0.17k). Pictures are taken as solid; a see-through one would show black. */
	if (!x->hide_wave && x->attach >= 1 && x->kind == 1 && !x->tile && x->track_count >= 1 &&
	    x->tracks[0].key_count >= 1) {
		int covers = 1;
		for (int k = 0; k < x->tracks[0].key_count; k++) {
			const vta_key *q = &x->tracks[0].keys[k];
			if (q->x - q->w / 2 > 1.0f || q->x + q->w / 2 < 959.0f || q->y - q->h / 2 > 33.0f ||
			    q->y + q->h / 2 < 543.0f || q->alpha < 0.999f)
				covers = 0;
		}
		if (covers)
			x->hide_wave = 2; /* covers the screen: theme_load checks the file is solid (vta_file_solid) */
	}
	return 1;
}

const vta_effect *vta_effect_by_id(const vta_theme *t, int id) {
	for (int i = 0; t && i < t->effect_count; i++)
		if (t->effects[i].id == id)
			return &t->effects[i];
	return NULL;
}

/* ------------------------------------------------------------ load */

/* Does a background of the theme name this custom wave / list this effect? */
static int wave_used(const vta_theme *t, int id) {
	for (int i = 0; i < t->entry_count; i++)
		if (t->entries[i].custom == id)
			return 1;
	return 0;
}
static int effect_used(const vta_theme *t, int id) {
	for (int i = 0; i < t->entry_count; i++)
		for (int j = 0; j < t->entries[i].effect_count; j++)
			if (t->entries[i].effects[j] == id)
				return 1;
	return 0;
}

#define SOLID_CACHE "ur0:data/vtatheme/solid.bin"
#define SOLID_MAGIC 0x31444C53 /* SLD1 */
#define SOLID_MAX   32
typedef struct {
	int magic, size, n;
	SceDateTime mtime;
	char dir[PATH_LEN];
	int id[SOLID_MAX];
	signed char result[SOLID_MAX];
} solid_cache;

static unsigned le32(const unsigned char *b) {
	return b[0] | b[1] << 8 | b[2] << 16 | (unsigned)b[3] << 24;
}

/* The BGM's loop from its RIFF header (AT9): fmt rate, fact total + encoder delay, smpl loop
 * (start, end inclusive), as seconds of output; the app reads it the same way (anim.rs). */
static void read_bgm_loop(const char *dir, span name, vta_theme *t) {
	static unsigned char h[4096];
	char file[128], path[PATH_LEN + 160];
	copy_text(name, file, sizeof(file));
	if (!file[0])
		return;
	if (sceClibStrchr(file, ':'))
		sceClibStrncpy(path, file, sizeof(path) - 1); /* a full path (ux0:...) */
	else
		sceClibSnprintf(path, sizeof(path), "%s/%s", dir, file);
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return;
	int n = sceIoRead(fd, h, sizeof(h));
	sceIoClose(fd);
	if (n < 12 || sceClibMemcmp(h, "RIFF", 4) || sceClibMemcmp(h + 8, "WAVE", 4))
		return;
	unsigned rate = 0, total = 0, delay = 0, ls = 0, le = 0;
	int have_total = 0, have_loop = 0;
	for (int i = 12; i + 8 <= n;) {
		unsigned len = le32(h + i + 4);
		const unsigned char *b = h + i + 8;
		int room = n - (i + 8);
		if (!sceClibMemcmp(h + i, "fmt ", 4) && room >= 8)
			rate = le32(b + 4);
		else if (!sceClibMemcmp(h + i, "fact", 4) && room >= 8)
			total = le32(b), delay = le32(b + 4), have_total = 1;
		else if (!sceClibMemcmp(h + i, "smpl", 4) && room >= 52 && le32(b + 28) >= 1)
			ls = le32(b + 44), le = le32(b + 48), have_loop = 1;
		else if (!sceClibMemcmp(h + i, "data", 4))
			break;
		if (len > (unsigned)n)
			break;
		i += 8 + (int)len + (int)(len & 1);
	}
	if (!rate || !have_total)
		return;
	float start = 0.0f, end = (float)total;
	if (have_loop && le > ls) {
		start = ls > delay ? (float)(ls - delay) : 0.0f;
		end = le + 1 > delay ? (float)(le + 1 - delay) : 0.0f;
		end = end > (float)total ? (float)total : end;
	}
	t->bgm_loop[0] = start / (float)rate;
	t->bgm_loop[1] = end / (float)rate;
}

int theme_load(const char *dir, vta_theme *t, int (*get_base)(int, void *)) {
	char path[PATH_LEN + 16];
	sceClibSnprintf(path, sizeof(path), "%s/theme.xml", dir);
	char *buf;
	int size, got;
	SceUID blk = vta_read_file(path, MAX_XML, "vtatheme_xml", 0, (void **)&buf, &size, &got);
	if (blk < 0)
		return -1;
	int ret = got == size ? 0 : -1;
	if (ret < 0)
		goto out;

	char *end = buf + size;
	blank_comments(buf, end);
	sceClibMemset(t, 0, sizeof(*t));
	span all = {buf, end};
	element theme, home, ext;
	if (!find_child(all, "theme", &theme) || !find_child(theme.body, "HomeProperty", &home) ||
	    !find_child(home.body, "m_vtaExtensions", &ext)) {
		ret = 0; /* no plugin data: nothing to do */
		goto out;
	}
	span s;
	if (attr(ext.attrs, "themeId", &s))
		copy_text(s, t->theme_id, sizeof(t->theme_id));
	element bgm;
	if (find_child(home.body, "m_bgmFilePath", &bgm))
		read_bgm_loop(dir, bgm.body, t); /* song-timed effects go round with the music's loop */

	element bg, e;
	if (find_child(home.body, "m_bgParam", &bg)) {
		const char *p = bg.body.p;
		while (t->entry_count < MAX_ENTRIES && next_element(p, bg.body.end, &e)) {
			if (name_is(e.name, e.name_end, "BackgroundParam")) {
				vta_entry *en = &t->entries[t->entry_count++];
				element f;
				if (find_child(e.body, "m_imageFilePath", &f))
					copy_text(f.body, en->image, sizeof(en->image));
				if (!find_child(e.body, "m_waveType", &f) || !parse_int(f.body, &en->wave_type))
					en->wave_type = -1;
				if (!find_child(e.body, "m_customWave", &f) || !parse_int(f.body, &en->custom))
					en->custom = 0;
				/* m_hideImage 1: the image is the fallback without the plugin; with it, the
				 * page's wave, sky and effects are drawn over it on black */
				if (!find_child(e.body, "m_hideImage", &f) || !parse_int(f.body, &en->hide_image))
					en->hide_image = 0;
				/* m_scrollAnimation: this background's scroll animation (0 = stock); not there = the
				 * theme's default */
				if (!find_child(e.body, "m_scrollAnimation", &f) || !parse_int(f.body, &en->scroll_anim) ||
				    en->scroll_anim < 0)
					en->scroll_anim = -1;
				if (find_child(e.body, "m_effects", &f)) {
					float ids[FX_PER_ENTRY];
					int k = parse_floats(f.body, ids, FX_PER_ENTRY);
					for (int j = 0; j < k; j++)
						if (ids[j] >= 1.0f && ids[j] < 1000.0f)
							en->effects[en->effect_count++] = (int)ids[j];
				}
			}
			p = e.after;
		}
	}

	/* Every CustomWave is read; one no background uses is offered in the wave list's own
	 * "unused" section (user, 0.17r; 0.16b skipped them). An Effect no background lists is read
	 * only if it can stand in for a page's wave (a wave render, hideWave, a backdrop): plain
	 * effects can't be picked on their own, so they'd only take memory. */
	int unused_waves = 0, unused_fx = 0;
	element waves;
	if (find_child(ext.body, "m_customWaves", &waves)) {
		const char *p = waves.body.p;
		while (t->wave_count < MAX_WAVES && next_element(p, waves.body.end, &e)) {
			if (name_is(e.name, e.name_end, "CustomWave") && parse_wave(&e, &t->waves[t->wave_count], get_base)) {
				if (!wave_used(t, t->waves[t->wave_count].id))
					unused_waves++;
				t->wave_count++;
			}
			p = e.after;
		}
	}

	/* <m_customAnimations scroll="1"><ScrollAnimation id="1" effects="cascade" .../>: what isn't
	 * written stays stock (no animation, intensity 1, no fade, 3D tilt on). Beside them (engram's
	 * other home screen tweaks): <MotionDepth/>, <IconLayout/>, <AppPageAnimation/>. */
	element anims;
	if (find_child(ext.body, "m_customAnimations", &anims)) {
		span s;
		if (!attr(anims.attrs, "scroll", &s) || !parse_int(s, &t->anim_default) || t->anim_default < 0)
			t->anim_default = 0;
		const char *p = anims.body.p;
		while (next_element(p, anims.body.end, &e)) {
			if (name_is(e.name, e.name_end, "ScrollAnimation") && t->anim_count < MAX_ANIMS) {
				vta_anim *a = &t->anims[t->anim_count];
				if (attr(e.attrs, "id", &s) && parse_int(s, &a->id) && a->id > 0 && anim_attrs(e.attrs, a, 0)) {
					t->anim_count++;
				}
			} else if (name_is(e.name, e.name_end, "MotionDepth")) {
				static const char *const styles[] = {"off", "float", "turn", "both"};
				t->depth_style = VTA_DEPTH_FLOAT;
				for (int k = 0; k < 4; k++)
					if (word_attr(e.attrs, "style", styles[k]))
						t->depth_style = k;
				t->depth_strength = strength_attr(e.attrs, "strength");
			} else if (name_is(e.name, e.name_end, "IconLayout")) {
				t->layout = layout_attr(e.attrs, "layout");
				t->layout_strength = strength_attr(e.attrs, "strength");
				t->folder_layout = layout_attr(e.attrs, "folders");
				t->folder_strength = strength_attr(e.attrs, "folderStrength");
			} else if (name_is(e.name, e.name_end, "AppPageAnimation")) {
				t->app_on = anim_attrs(e.attrs, &t->app_anim, 1);
				t->app_custom = app_tracks(&e, t->app_tracks);
			}
			p = e.after;
		}
	}

	/* <m_systemIcons>: the stock icon scheme (<m_store><m_iconFilePath>..), no app ids (user) */
	element sys;
	if (find_child(ext.body, "m_systemIcons", &sys)) {
		static const char *const NAMES[SYSICONS] = {"m_store", "m_welcomePark", "m_panoramicCamera",
		                                            "m_packageInstaller"};
		for (int k = 0; k < SYSICONS; k++) {
			element app, path;
			if (!find_child(sys.body, NAMES[k], &app) || !find_child(app.body, "m_iconFilePath", &path))
				continue;
			span v = trim(path.body);
			int n = (int)(v.end - v.p);
			if (n > 0 && n < (int)sizeof(t->sysicon[k])) {
				sceClibMemcpy(t->sysicon[k], v.p, n);
				t->sysicon[k][n] = 0;
			}
		}
	}

	element mui;
	if (find_child(ext.body, "MusicUI", &mui)) {
		float v[4] = {0, 0, 0, 0};
		t->ui_pulse_band = band_attr(mui.attrs, "iconPulse", v, 1);
		t->ui_pulse = v[0] < -0.3f ? -0.3f : v[0] > 0.3f ? 0.3f : v[0];
		float c[4] = {0, 1, 1, 1};
		t->ui_tint_band = band_attr(mui.attrs, "iconTint", c, 4);
		t->ui_tint = clamp01(c[0]);
		for (int i = 0; i < 3; i++)
			t->ui_tint_rgb[i] = c[i + 1] < 0 ? 0 : c[i + 1] > 1 ? 1 : c[i + 1];
		float st[4] = {0, 1, 1, 1};
		t->ui_status_band = band_attr(mui.attrs, "statusTint", st, 4);
		t->ui_status = clamp01(st[0]);
		for (int i = 0; i < 3; i++)
			t->ui_status_rgb[i] = st[i + 1] < 0 ? 0 : st[i + 1] > 1 ? 1 : st[i + 1];
		float sh[1] = {0.5f};
		t->ui_shake_band = band_attr(mui.attrs, "screenShake", sh, 1);
		t->ui_shake = clamp01(sh[0]);
	}
	element fxs;
	if (find_child(ext.body, "m_effects", &fxs)) {
		const char *p = fxs.body.p;
		while (t->effect_count < MAX_EFFECTS && next_element(p, fxs.body.end, &e)) {
			if (name_is(e.name, e.name_end, "Effect")) {
				int ok = parse_effect(&e, &t->effects[t->effect_count]);
				int used_fx = ok && effect_used(t, t->effects[t->effect_count].id);
				const vta_effect *ne = &t->effects[t->effect_count];
				if (ok && !used_fx && !ne->wr.on && ne->hide_wave != 2) {
					unused_fx++; /* not a wave render / possible backdrop, no page uses it: not read */
				} else if (ok) {
					vta_effect *w = &t->effects[t->effect_count++];
					/* a WaveRender's sky: an effect of its own, right after it */
					if (w->sky.on && t->effect_count < MAX_EFFECTS) {
						vta_effect *s = &t->effects[t->effect_count++];
						sceClibMemset(s, 0, sizeof(*s));
						s->id = w->sky_id;
						sceClibSnprintf(s->image, sizeof(s->image), "(sky)");
						s->sky = w->sky;
						s->kind = 1;
						s->attach = 2;
						s->hide_wave = 1;
						s->frames = 1;
						s->prewarm = 1;
						s->max = 1;
						s->track_count = 1;
						s->tracks[0].copies = 1;
						s->tracks[0].key_count = 1;
						vta_key *k = &s->tracks[0].keys[0];
						*k = w->tracks[1].keys[0];
						k->alpha = 1.0f;
						k->color[0] = k->color[1] = k->color[2] = 1.0f;
						for (int i = 0; i < 2; i++)
							s->life[i] = 4.0f, s->size[i] = 16.0f, s->alpha[i] = 1.0f;
					} else if (w->sky.on) {
						w->sky_id = 0;
					}
					w->sky.on = 0; /* the sky effect draws it */
					sceClibMemset(&w->tracks[1], 0, sizeof(w->tracks[1]));
				} else {
				}
			}
			p = e.after;
		}
	}

	int used = 0, fx_used = 0;
	for (int i = 0; i < t->entry_count; i++) {
		vta_entry *en = &t->entries[i];
		if (en->custom && (!vta_wave_by_id(t, en->custom) || en->wave_type < 0 || en->wave_type > 30)) {
			en->custom = 0;
		}
		if (en->custom)
			used++;
		int k = 0;
		for (int j = 0; j < en->effect_count; j++)
			if (vta_effect_by_id(t, en->effects[j]))
				en->effects[k++] = en->effects[j];
		en->effect_count = k;
		if (k)
			fx_used++;
	}
	/* screen-covering pictures / videos: the stock wave goes off only if the file is solid
	 * (no see-through colour in its palette; 0.17l: was assumed, a see-through one showed black).
	 * The answers are kept in SOLID_CACHE for this theme.xml (dir + size + time): a boot's first
	 * read runs on SceShell's thread, and opening each file took ~80 ms there (0.17t). */
	static solid_cache c, old; /* not on SceShell's stack */
	sceClibMemset(&c, 0, sizeof c);
	c.magic = SOLID_MAGIC;
	sceClibSnprintf(c.dir, sizeof c.dir, "%s", dir);
	{
		char xp[PATH_LEN + 16];
		SceIoStat st;
		sceClibSnprintf(xp, sizeof xp, "%s/theme.xml", dir);
		if (sceIoGetstat(xp, &st) >= 0) {
			c.size = (int)st.st_size;
			c.mtime = st.st_mtime;
		}
	}
	int have_old = 0, solid_new = 0;
	SceUID cf = sceIoOpen(SOLID_CACHE, SCE_O_RDONLY, 0);
	if (cf >= 0) {
		have_old = sceIoRead(cf, &old, sizeof old) == (int)sizeof old && old.magic == SOLID_MAGIC && old.size == c.size &&
		           c.size > 0 && sceClibMemcmp(&old.mtime, &c.mtime, sizeof c.mtime) == 0 &&
		           sceClibStrncmp(old.dir, c.dir, sizeof c.dir) == 0;
		sceIoClose(cf);
	}
	for (int i = 0; i < t->effect_count; i++) {
		vta_effect *x = &t->effects[i];
		if (x->hide_wave != 2)
			continue;
		char path[PATH_LEN + 80];
		sceClibSnprintf(path, sizeof path, "%s/%s", dir, x->image);
		int r = -2;
		for (int k = 0; have_old && k < old.n && k < SOLID_MAX; k++)
			if (old.id[k] == x->id)
				r = old.result[k];
		if (r == -2) {
			r = vta_file_solid(path);
			solid_new = 1;
		}
		if (c.n < SOLID_MAX) {
			c.id[c.n] = x->id;
			c.result[c.n++] = (signed char)r;
		}
		x->hide_wave = r == 1;
		x->covers = r == 1;
	}
	if (solid_new && c.size > 0) {
		cf = sceIoOpen(SOLID_CACHE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
		if (cf >= 0) {
			sceIoWrite(cf, &c, sizeof c);
			sceIoClose(cf);
		}
	} else if (have_old) {
	}
	/* A background never shows a custom wave AND a wave render / backdrop (the rule): when it
	 * names both, the custom wave is dropped from it (never seen there); a custom wave that ends
	 * up named by no background is offered in the list's unused section (user, 0.17p/r). */
	for (int i = 0; i < t->entry_count; i++) {
		vta_entry *en = &t->entries[i];
		if (!en->custom)
			continue;
		int hides = 0;
		for (int j = 0; j < en->effect_count; j++)
			for (int q = 0; q < t->effect_count; q++)
				if (t->effects[q].id == en->effects[j] && t->effects[q].hide_wave && t->effects[q].attach >= 1)
					hides = 1;
		if (hides) {
			en->custom = 0;
		}
	}
	ret = used || fx_used || t->anim_count || t->depth_style || t->layout || t->folder_layout || t->app_on || t->app_custom ||
	      t->sysicon[0][0] || t->sysicon[1][0] || t->sysicon[2][0] || t->sysicon[3][0] ||
	      t->ui_pulse_band || t->ui_tint_band || t->ui_status_band || t->ui_shake_band ? 1 : 0; /* MusicUI on its own counts too */
out:
	sceKernelFreeMemBlock(blk);
	return ret;
}
