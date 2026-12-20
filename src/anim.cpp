// Theme animations of the home screen: how its icons move while a page scrolls, Motion Depth
// (the icons follow the Vita's tilt), Icon Placement (the icons laid out as a book or a sphere,
// on the home pages and in open folders) and App Page Animation (the LiveArea pages turning as
// you swipe between them).
//
// The effects, layouts and the way they're applied (track each widget, take what SceShell sets
// as its own, put back only what we changed, leave SceShell's own animations alone) are ported
// from engram-vita (MIT License, Copyright (c) 2026 badmanwazzy37;
// https://github.com/alanpoulain/engram-vita, retail-3.60 branch: effects.cpp, shell.cpp).
// Here they're driven by the theme instead of Settings: theme.xml's <m_customAnimations>
// (a theme-wide default) and each background's m_scrollAnimation. Nothing set = stock: the
// widgets are never touched.
//
// Runs on SceShell's main thread, every frame, from fx.c's frame callback.

#include <psp2/kernel/processmgr.h>
#include <psp2/motion.h>
#include <psp2/ctrl.h>

#include "paf_widgets.h"
#include "vmath.h"

extern "C" {
#include "vta.h"
}

#define ICON_CONTAINER   0xC6063E76 // one page's icon bubbles
#define BUBBLE_SIZE      138
#define PAGE_H           512.0f
#define PAGE_W           960.0f
#define PERSPECTIVE      1000.0f
#define MAX_PAGE_WIDGETS 512
#define MAX_CHILDREN     64
#define MAX_TRACKS       128
#define EVICT_FRAMES     30
#define MIN_ALPHA        0.01f
#define REST_EPSILON     0.5f
#define SAME_EPSILON     0.01f
#define EDIT_ZOOM        0.98f // a page scaled below this: edit mode (pages zoomed out)

extern "C" int vta_fx_sprite_tex(void *sp, void *tex);
extern "C" void *vta_fx_layer(void *inner, int make);

// ---------------------------------------------------------------- the effects (engram's maths)

enum {
	FX_STAY_PUT, FX_STAIRS, FX_CASCADE, FX_WAVE, FX_CHOMP, FX_VORTEX, FX_SCATTER, FX_CUBE_OUT,
	FX_CUBE_IN, FX_HINGE, FX_CARD, FX_BLINDS, FX_SPIN, FX_SHRINK, FX_FADE, FX_COUNT
};
static const char *const FX_KEYS[FX_COUNT] = {
	"stay_put", "stairs", "cascade", "wave", "chomp", "vortex", "scatter", "cube_out",
	"cube_in",  "hinge",  "card",    "blinds", "spin", "shrink", "fade",
};

extern "C" int vta_anim_effect(const char *name, int len) {
	for (int i = 0; i < FX_COUNT; i++)
		if ((int)sceClibStrnlen(FX_KEYS[i], 16) == len && sceClibStrncmp(FX_KEYS[i], name, len) == 0)
			return i;
	return -1;
}

#define PI      3.14159265f
#define HALF_PI 1.57079633f
#define TWO_PI  6.28318531f
#define GRID_LEFT   -336.0f
#define GRID_RIGHT  336.0f
#define GRID_TOP    158.0f
#define GRID_BOTTOM -150.0f

struct Xform {
	float x, y, sx, sy, rx, ry, rz, alpha;
};
struct IconCtx {
	float bx, by, p, d, span, across, eye, spread;
	float dir;     // which way the pages move: +1 up, -1 down, 0 not known yet (0.18e)
	bool incoming; // this page is coming onto the screen (else leaving it)
	uint32_t seed;
	bool tilt;
};

static inline float signf(float x) { return x > 0 ? 1.0f : (x < 0 ? -1.0f : 0.0f); }
static inline float smooth(float x) { return x * x * (3.0f - 2.0f * x); }


static uint32_t mix_hash(uint32_t x) {
	x ^= x >> 16;
	x *= 0x7FEB352D;
	x ^= x >> 15;
	x *= 0x846CA68B;
	x ^= x >> 16;
	return x;
}
static float unit(uint32_t h) { return (h & 0xFFFF) / 65535.0f; }

static void xform_identity(Xform *t, const IconCtx *c) {
	t->x = c->bx;
	t->y = c->by + c->d;
	t->sx = t->sy = 1.0f;
	t->rx = t->ry = t->rz = 0.0f;
	t->alpha = 1.0f;
}

static void stagger(Xform *t, const IconCtx *c, float k) {
	const float spread = c->spread; // engram: 0.5
	float q = smooth(clampf((absf(c->p) - k * spread) / (1.0f - spread), 0.0f, 1.0f));
	t->y += signf(c->p) * q * c->span - c->d;
}

static void turn_page(Xform *t, const IconCtx *c, float pivot_y, float pivot_z, float phi) {
	float s = vta_sinf(phi), co = vta_cosf(phi);
	float yr = (t->y - c->d) - pivot_y;
	float zr = -pivot_z;
	float y2 = yr * co - zr * s;
	float z2 = yr * s + zr * co;
	float depth = pivot_z + z2;
	float eye = c->eye > 0.0f ? c->eye : PERSPECTIVE;
	float view = eye - depth;
	if (view < 200.0f)
		view = 200.0f;
	float scale = eye / view;
	t->x *= scale;
	t->y = (pivot_y + y2) * scale;
	t->sx *= scale;
	t->sy *= scale;
	if (c->tilt)
		t->rx += phi;
	else
		t->sy *= absf(co);
	if (co < 0.0f)
		t->alpha = 0.0f;
}

static void effect_apply(int effect, Xform *t, const IconCtx *c) {
	float p = c->p, ap = absf(p);
	float xfrac = clampf((c->bx - GRID_LEFT) / (GRID_RIGHT - GRID_LEFT), 0.0f, 1.0f);
	switch (effect) {
	case FX_STAY_PUT:
		t->y -= c->d;
		t->alpha *= 1.0f - ap;
		break;
	case FX_STAIRS:
		stagger(t, c, xfrac);
		break;
	case FX_CASCADE: {
		/* Ours (0.18g). A waterfall, row by row in the swipe's direction, that never meets the other
		 * page: the leaving page's icons run AHEAD of their page and pour off the screen edge (the
		 * leading row first), and the arriving page's icons come in BEHIND theirs, pouring in one row
		 * after another. Each is always at least as far from the other page as its page is, so the
		 * two pages' icons can't cross (engram's lagged behind, into the other page). */
		float s = c->dir;
		if (s == 0.0f)
			break; // which way isn't known yet (the first few px)
		float lead = clampf((s > 0.0f ? GRID_TOP - c->by : c->by - GRID_BOTTOM) / (GRID_TOP - GRID_BOTTOM), 0.0f, 1.0f);
		float k = clampf(0.85f * lead + 0.15f * xfrac, 0.0f, 1.0f);
		float st = clampf(c->spread * 0.8f, 0.0f, 0.72f); // the last row starts this late (spread 0.5 -> 0.4)
		float dur = 0.9f - st;
		float when = c->incoming ? 1.0f - ap : ap;     // how far through the swipe
		float h = smooth(clampf((when - k * st) / dur, 0.0f, 1.0f));
		float off = c->incoming ? (1.0f - h > ap ? 1.0f - h : ap) : (h > ap ? h : ap);
		t->y = c->by + (c->incoming ? -s : s) * off * c->span;
		float extra = clampf((off - ap) * 3.0f, 0.0f, 1.0f); // away from its page: a little smaller
		float sc = 1.0f - 0.2f * extra;
		t->sx *= sc;
		t->sy *= sc;
		break;
	}
	case FX_WAVE:
		t->y += 70.0f * vta_sinf(PI * ap) * vta_sinf(TWO_PI * 1.25f * xfrac + 7.0f * ap);
		break;
	case FX_CHOMP:
		t->x += signf(c->bx) * ap * c->across * 0.5f;
		break;
	case FX_VORTEX: {
		float angle = p * PI * 1.25f;
		float r = 1.0f - ap;
		float lx = t->x, ly = t->y - c->d;
		float s = vta_sinf(angle), co = vta_cosf(angle);
		t->x = (lx * co - ly * s) * r;
		t->y = (lx * s + ly * co) * r;
		t->sx *= r;
		t->sy *= r;
		t->rz += angle;
		break;
	}
	case FX_SCATTER: {
		uint32_t h = mix_hash(c->seed);
		float dir = unit(h) * TWO_PI;
		float reach = (0.6f + 0.6f * unit(h >> 16)) * c->across * ap;
		t->x += vta_cosf(dir) * reach;
		t->y += vta_sinf(dir) * reach - c->d;
		t->rz += (unit(mix_hash(h)) - 0.5f) * 2.0f * PI * p;
		t->alpha *= 1.0f - ap;
		break;
	}
	case FX_CUBE_OUT:
		turn_page(t, c, 0.0f, -c->span * 0.5f, -p * HALF_PI);
		break;
	case FX_CUBE_IN:
		turn_page(t, c, 0.0f, c->span * 0.5f, p * HALF_PI);
		break;
	case FX_HINGE:
		turn_page(t, c, signf(p) * c->span * 0.5f, 0.0f, p * HALF_PI);
		break;
	case FX_CARD:
		turn_page(t, c, 0.0f, 0.0f, p * PI);
		break;
	case FX_BLINDS: {
		float phi = p * PI;
		t->y -= c->d;
		if (c->tilt)
			t->rx += phi;
		else
			t->sy *= absf(vta_cosf(phi));
		if (ap > 0.5f)
			t->alpha = 0.0f;
		break;
	}
	case FX_SPIN:
		t->rz += p * TWO_PI;
		break;
	case FX_SHRINK:
		t->sx *= 1.0f - ap;
		t->sy *= 1.0f - ap;
		break;
	case FX_FADE:
		t->alpha *= 1.0f - ap;
		break;
	}
}

#define FADE_SPLIT 0.6f
// The page you swipe to (engram's App Page fade-in, here for home pages too): ap runs 1 -> 0.
static float fade_in_alpha(float ap, int mode) {
	if (mode == 1)
		return 1.0f - smooth(clampf((ap - (1.0f - FADE_SPLIT)) / FADE_SPLIT, 0.0f, 1.0f));
	if (mode == 2)
		return 1.0f - smooth(clampf(ap / FADE_SPLIT, 0.0f, 1.0f));
	return 1.0f;
}

// The swipe's progress, shaped (0.18c): every effect is a function of it, so one curve changes
// how all of them feel. 0 is linear, as engram.
static float ease_p(float p, int ease) {
	float s = p < 0 ? -1.0f : 1.0f, a = clampf(p * s, 0.0f, 1.0f);
	switch (ease) {
	case 1: a = a * a; break;
	case 2: a = 1.0f - (1.0f - a) * (1.0f - a); break;
	case 3: a = smooth(a); break;
	case 4: { // overshoots a little and settles
		const float k = 1.70158f;
		float u = a - 1.0f;
		a = 1.0f + (k + 1.0f) * u * u * u + k * u * u;
		break;
	}
	}
	return a * s;
}
static float fade_out_alpha(float ap, int mode) {
	if (mode == 1)
		return 1.0f - smooth(clampf(ap / FADE_SPLIT, 0.0f, 1.0f));
	if (mode == 2)
		return 1.0f - smooth(clampf((ap - FADE_SPLIT) / (1.0f - FADE_SPLIT), 0.0f, 1.0f));
	return 1.0f;
}

// Every change from rest scaled by k (the animation's intensity).
static void effect_intensity(Xform *t, const IconCtx *c, float k) {
	if (k == 1.0f)
		return;
	float rest_y = c->by + c->d;
	t->x = c->bx + (t->x - c->bx) * k;
	t->y = rest_y + (t->y - rest_y) * k;
	t->sx = 1.0f + (t->sx - 1.0f) * k;
	t->sy = 1.0f + (t->sy - 1.0f) * k;
	if (t->sx < 0.0f)
		t->sx = 0.0f;
	if (t->sy < 0.0f)
		t->sy = 0.0f;
	t->rx *= k;
	t->ry *= k;
	t->rz *= k;
	t->alpha = clampf(1.0f + (t->alpha - 1.0f) * k, 0.0f, 1.0f);
}

// ---------------------------------------------------------------- the home screen

static float *pos_of(ui::Widget *w) { return (float *)&w->m_pos; }
static float *scale_of(ui::Widget *w) { return (float *)&w->m_scale; }
static float *rot_of(ui::Widget *w) { return (float *)&w->m_rot; }
static float *size_of(ui::Widget *w) { return (float *)&w->m_size; }

static ui::Widget *icon_container(ui::Widget *page) {
	if (page->GetChildrenNum() < 1)
		return NULL;
	return vta_child_id(page->GetChild(0), ICON_CONTAINER);
}

static bool is_bubble(ui::Widget *w) {
	if (!widget(w))
		return false;
	const float *size = size_of(w);
	return (int)size[0] == BUBBLE_SIZE && (int)size[1] == BUBBLE_SIZE;
}

// ---------------------------------------------------------------- remembering bubbles

struct Track {
	ui::Widget *w; // compared; touched only while found in the tree this frame
	uint32_t seen;
	bool modified, scale_touched, rot_touched, color_touched;
	bool card;         // a page layer: where it was before the swipe (rest_*) is where it always goes back to
	bool bubble;       // a home icon: a turn or size outside SceShell's own range may be a layout's (clean_base)
	bool meta_touched; // an app page faded by its meta alpha
	float rest_pos[4], rest_scale[4], rest_rot[4];
	float base_pos[4], base_scale[4], base_rot[4];
	float last_pos[4], last_scale[4], last_rot[4];
	float alpha;
	float place; // how far into Icon Placement's layout, 0 .. 1
	float base_meta, meta;
};
static Track tracks[MAX_TRACKS];
static int track_count;
static uint32_t frame;
static float swipe_dir; // +1 the pages move up, -1 down, 0 not yet known (from the page left)
static const vta_anim *swipe_anim; // this swipe's animation: the page you swipe to's, for both pages
static bool edit_mode; // the home screen zoomed out to move icons: placement and depth stand aside

static bool exact3(const float *a, const float *b) {
	return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

static bool same3(const float *a, const float *b) {
	return absf(a[0] - b[0]) < SAME_EPSILON && absf(a[1] - b[1]) < SAME_EPSILON && absf(a[2] - b[2]) < SAME_EPSILON;
}
static void copy4(float *d, const float *s) {
	d[0] = s[0];
	d[1] = s[1];
	d[2] = s[2];
	d[3] = s[3];
}
static void set_pos(ui::Widget *w, const float *v) { w->SetPos(math::v4(v[0], v[1], v[2], v[3])); }
static void set_scale(ui::Widget *w, const float *v) { w->SetScale(math::v4(v[0], v[1], v[2], v[3])); }
static void set_rot(ui::Widget *w, const float *v) { w->SetRot(math::v4(v[0], v[1], v[2], v[3])); }
static void set_alpha(ui::Widget *w, float a) { w->SetColor(math::v4(1.0f, 1.0f, 1.0f, a)); }

static Track *find_track(ui::Widget *w) {
	for (int i = 0; i < track_count; i++)
		if (tracks[i].w == w)
			return &tracks[i];
	return NULL;
}
static Track *add_track(ui::Widget *w) {
	if (track_count >= MAX_TRACKS)
		return NULL;
	Track *t = &tracks[track_count++];
	sceClibMemset(t, 0, sizeof(*t));
	t->w = w;
	return t;
}

// ---------------------------------------------------------------- Icon Placement (engram's maths)
// The grids the icons rest on and the layouts they're moved into (engram-vita effects.cpp). A
// layout is designed on the home grid and scaled to a folder's.

enum { GRID_HOME, GRID_FOLDER, GRID_COUNT };
struct Placement {
	float x, y, s, rx, ry;
};
struct Grid {
	const float (*slots)[2];
	int count;
	float cx, cy, reach;
};
static const float HOME_SLOTS[10][2] = {
	{-229.0f, 158.0f},  {0.0f, 158.0f},    {229.0f, 158.0f},
	{-336.0f, 4.0f},    {-112.0f, 4.0f},   {112.0f, 4.0f},   {336.0f, 4.0f},
	{-229.0f, -150.0f}, {0.0f, -150.0f},   {229.0f, -150.0f},
};
static const float FOLDER_SLOTS[10][2] = {
	{-200.0f, 124.0f},  {0.0f, 124.0f},    {200.0f, 124.0f},
	{-300.0f, -16.0f},  {-100.0f, -16.0f}, {100.0f, -16.0f}, {300.0f, -16.0f},
	{-200.0f, -156.0f}, {0.0f, -156.0f},   {200.0f, -156.0f},
};
static const Grid GRIDS[GRID_COUNT] = {
	{HOME_SLOTS, 10, 0.0f, 4.0f, 336.0f},
	{FOLDER_SLOTS, 10, 0.0f, -16.0f, 300.0f},
};
#define HOME_REACH     336.0f
#define SLOT_TOLERANCE 20.0f
#define STRENGTHS      4

static int grid_slot(int grid, float bx, float by) {
	const Grid *g = &GRIDS[grid];
	for (int i = 0; i < g->count; i++) {
		float dx = bx - g->slots[i][0], dy = by - g->slots[i][1];
		if (dx * dx + dy * dy <= SLOT_TOLERANCE * SLOT_TOLERANCE)
			return i;
	}
	return -1;
}

static float fsqrt(float x) {
	if (x <= 0.0f)
		return 0.0f;
	float r = x > 1.0f ? x : 1.0f;
	for (int i = 0; i < 12; i++)
		r = 0.5f * (r + x / r);
	return r;
}

// Open Book: two pages of five either side of a spine, which is furthest away.
#define BOOK_EYE    700.0f
#define BOOK_INNER  130.0f
#define BOOK_MIDDLE 235.0f
#define BOOK_OUTER  340.0f
static const float BOOK_ROWS[3] = {154.0f, 0.0f, -154.0f};
static const float BOOK_ANGLE[STRENGTHS] = {0.30f, 0.45f, 0.60f, 0.80f};
static const int BOOK_PLACES[5][2] = {{0, 0}, {0, 2}, {1, 1}, {2, 0}, {2, 2}};

static void place_book(int strength, int slot, Placement *out) {
	float angle = BOOK_ANGLE[strength];
	float side = slot < 5 ? -1.0f : 1.0f;
	int row = BOOK_PLACES[slot % 5][0], col = BOOK_PLACES[slot % 5][1];
	bool outer = side < 0.0f ? col == 0 : col == 2;
	float u = col == 1 ? BOOK_MIDDLE : (outer ? BOOK_OUTER : BOOK_INNER);
	float s = vta_sinf(angle), co = vta_cosf(angle);
	float z = (u - BOOK_OUTER) * s;
	float scale = BOOK_EYE / (BOOK_EYE - z);
	out->x = side * u * co * scale;
	out->y = BOOK_ROWS[row] * scale;
	out->s = scale;
	out->rx = 0.0f;
	out->ry = -side * angle;
}

// Sphere: the page is the near side of a big ball; inside, the inside of one.
static const float BALL_RADIUS[STRENGTHS] = {900.0f, 620.0f, 460.0f, 360.0f};
static const float BALL_ZOOM[STRENGTHS] = {1.04f, 1.08f, 1.11f, 1.14f};
#define BALL_EYE  0.6f
#define BOWL_BACK 0.75f

static float ball_project(int strength, bool inside, float r, float *scale_out) {
	float radius = BALL_RADIUS[strength];
	float eye = BALL_EYE * radius;
	float theta = r / radius;
	float rho = radius * vta_sinf(theta);
	float depth = radius * (1.0f - vta_cosf(theta));
	float scale;
	if (!inside) {
		scale = BALL_ZOOM[strength] * eye / (eye + depth);
	} else {
		float back = BOWL_BACK * radius * (1.0f - vta_cosf(HOME_REACH / radius));
		scale = eye / (eye + back - depth);
	}
	*scale_out = scale;
	return rho * scale;
}

static void place_ball(int strength, bool inside, float dx, float dy, Placement *out) {
	float r = fsqrt(dx * dx + dy * dy);
	float scale;
	float drawn = ball_project(strength, inside, r, &scale);
	float k = r > 0.5f ? drawn / r : scale;
	float wide = 1.0f;
	if (!inside) {
		float s_in, s_out;
		float stretch = ball_project(strength, true, HOME_REACH, &s_in) / ball_project(strength, false, HOME_REACH, &s_out);
		float f = dx / HOME_REACH;
		wide = 1.0f + (stretch - 1.0f) * f * f;
	}
	out->x = dx * k * wide;
	out->y = dy * k;
	out->s = scale;
	float theta = r / BALL_RADIUS[strength];
	float tx = r > 0.5f ? theta * dx / r : 0.0f;
	float ty = r > 0.5f ? theta * dy / r : 0.0f;
	float sign = inside ? -1.0f : 1.0f;
	out->rx = -sign * ty;
	out->ry = sign * tx;
}

static bool place_icon(int grid, int layout, int strength, float bx, float by, Placement *out) {
	const Grid *g = &GRIDS[grid];
	if (strength < 0 || strength >= STRENGTHS)
		strength = 1;
	float unit = g->reach / HOME_REACH;
	float dx = (bx - g->cx) / unit, dy = (by - g->cy) / unit;
	Placement p;
	switch (layout) {
	case VTA_LAYOUT_BOOK: {
		int slot = grid_slot(grid, bx, by);
		if (slot < 0)
			return false;
		place_book(strength, slot, &p);
		break;
	}
	case VTA_LAYOUT_SPHERE:
		place_ball(strength, false, dx, dy, &p);
		break;
	case VTA_LAYOUT_SPHERE_INSIDE:
		place_ball(strength, true, dx, dy, &p);
		break;
	default:
		return false;
	}
	out->x = g->cx + p.x * unit;
	out->y = g->cy + p.y * unit;
	out->s = p.s;
	out->rx = p.rx;
	out->ry = p.ry;
	return true;
}

// The home icons' layout and an open folder's, each eased in and out as a whole (a new layout
// waits for the old one to ease out).
struct PlaceView {
	int layout, strength;
	float master;
	const char *what;
};
static PlaceView home_view = {VTA_LAYOUT_GRID, 1, 0.0f, "home"}, folder_view = {VTA_LAYOUT_GRID, 1, 0.0f, "folder"};
#define PLACE_STEP (1.0f / 15.0f)
enum { PLACE_NONE, PLACE_EASE, PLACE_INSTANT };
static bool ever_placed; // a layout has been shown: SceShell may write one of its turns back (clean_base)

static bool view_update(PlaceView *v, int layout, int strength) {
	bool want = layout != VTA_LAYOUT_GRID;
	if (v->master <= 0.0f && want && (v->layout != layout || v->strength != strength)) {
		v->layout = layout;
		v->strength = strength;
	}
	float target = want && v->layout == layout && v->strength == strength ? 1.0f : 0.0f;
	if (v->master < target)
		v->master = v->master + PLACE_STEP > target ? target : v->master + PLACE_STEP;
	else if (v->master > target)
		v->master = v->master - PLACE_STEP < target ? target : v->master - PLACE_STEP;
	if (v->master > 0.0f)
		ever_placed = true;
	return want || v->master > 0.0f;
}

// SceShell gives each home icon a small turn and size of its own, but can write one back that
// includes a layout's (closing a folder). Outside its own range, the layout's is taken off.
#define NATURAL_TURN_X    0.06f
#define NATURAL_TURN_YZ   0.02f
#define NATURAL_SCALE_MIN 0.95f
#define NATURAL_SCALE_MAX 1.03f
static bool natural_scale(float v) { return v >= NATURAL_SCALE_MIN && v <= NATURAL_SCALE_MAX; }

static void clean_base(Track *t) {
	float *r = t->base_rot, *sc = t->base_scale;
	bool turned = absf(r[0]) > NATURAL_TURN_X || absf(r[1]) > NATURAL_TURN_YZ || absf(r[2]) > NATURAL_TURN_YZ;
	bool sized = !natural_scale(sc[0]) || !natural_scale(sc[1]);
	if (!turned && !sized)
		return;
	Placement pl;
	if (turned && home_view.layout != VTA_LAYOUT_GRID &&
	    place_icon(GRID_HOME, home_view.layout, home_view.strength, t->base_pos[0], t->base_pos[1], &pl)) {
		float len2 = pl.rx * pl.rx + pl.ry * pl.ry;
		if (len2 > 0.0001f) {
			float k = (r[0] * pl.rx + r[1] * pl.ry) / len2; // how many times the layout's turn is in there
			float ex = r[0] - k * pl.rx, ey = r[1] - k * pl.ry;
			if (k > 0.05f && k < 2.5f && absf(ex) <= NATURAL_TURN_X && absf(ey) <= NATURAL_TURN_YZ) {
				r[0] = ex;
				r[1] = ey;
				float ps = 1.0f + (pl.s - 1.0f) * k;
				if (sized && ps > 0.1f) {
					sc[0] /= ps;
					sc[1] /= ps;
				}
			}
		}
	}
	if (absf(r[0]) > NATURAL_TURN_X)
		r[0] = 0.0f;
	if (absf(r[1]) > NATURAL_TURN_YZ)
		r[1] = 0.0f;
	if (absf(r[2]) > NATURAL_TURN_YZ)
		r[2] = 0.0f;
	if (!natural_scale(sc[0]) || !natural_scale(sc[1]))
		sc[0] = sc[1] = 1.0f;
}

// What SceShell (or the music pulse) set since our last change becomes the widget's own.
static void adopt_changes(Track *t) {
	ui::Widget *w = t->w;
	bool first = !t->modified;
	bool adopted = false;
	if (first)
		t->scale_touched = t->rot_touched = t->color_touched = t->meta_touched = false;
	if (first || !same3(pos_of(w), t->last_pos))
		copy4(t->base_pos, pos_of(w));
	if (first || !same3(scale_of(w), t->last_scale)) {
		copy4(t->base_scale, scale_of(w));
		adopted = true;
	}
	if (first || !same3(rot_of(w), t->last_rot)) {
		copy4(t->base_rot, rot_of(w));
		adopted = true;
	}
	if (adopted && t->bubble && ever_placed)
		clean_base(t);
}

static void remember_applied(Track *t) {
	copy4(t->last_pos, pos_of(t->w));
	copy4(t->last_scale, scale_of(t->w));
	copy4(t->last_rot, rot_of(t->w));
	t->modified = true;
}

// Sets what differs from what the widget has (each set restarts nothing it doesn't change).
static void apply_transform(Track *t, const float *pos, const float *scale, const float *rot) {
	ui::Widget *w = t->w;
	if (!same3(pos_of(w), pos))
		set_pos(w, pos);
	if (!same3(scale_of(w), scale)) {
		set_scale(w, scale);
		t->scale_touched = true;
	}
	if (!same3(rot_of(w), rot)) {
		set_rot(w, rot);
		t->rot_touched = true;
	}
}

// Fades the widget by its colour; only once it's below full, so SceShell's own fade-in of a new
// page is left alone.
static void apply_colour_alpha(Track *t, float alpha) {
	if (alpha < 0.999f || t->color_touched) {
		float al = clampf(alpha, MIN_ALPHA, 1.0f);
		if (!t->color_touched || absf(al - t->alpha) > 0.002f) {
			set_alpha(t->w, al);
			t->alpha = al;
		}
		t->color_touched = true;
	}
}

// Which of SceShell's own animations run on a widget. Setting a property replaces its animation
// (engram 1.1: Motion Depth during the icons' boot fly-in left them stranded), so those are left.
enum { BUSY_POS = 1, BUSY_SCALE = 2, BUSY_ROT = 4, BUSY_COLOR = 8 };
static uint32_t busy_mask(ui::Widget *w) {
	uint32_t mask = 0;
	if (w->FindAnim(ui::Widget::ANIM_MOVE))
		mask |= BUSY_POS;
	if (w->FindAnim(ui::Widget::ANIM_SCALE))
		mask |= BUSY_SCALE;
	if (w->FindAnim(ui::Widget::ANIM_ROT) || w->FindAnim(ui::Widget::ANIM_QUAT))
		mask |= BUSY_ROT;
	if (w->FindAnim(ui::Widget::ANIM_COLOR) || w->FindAnim(ui::Widget::ANIM_SHOW_ALPHA) ||
	    w->FindAnim(ui::Widget::ANIM_META_ALPHA))
		mask |= BUSY_COLOR;
	return mask;
}

// Back how SceShell had it: only what we changed and SceShell hasn't changed since, and nothing
// SceShell is animating (busy); alpha unless SceShell is fading it itself.
static void restore(Track *t, uint32_t busy = 0) {
	ui::Widget *w = t->w;
	if (t->card) {
		/* A page's container: back exactly where it was before the swipe (0.18i: what we set
		 * could read back a frame late, be taken for SceShell's and become the "own" place) */
		/* exactly (0.18l): the 0.01 tolerance left a cube's last frame on and it built up */
		if (!exact3(pos_of(w), t->rest_pos))
			set_pos(w, t->rest_pos);
		if (!exact3(scale_of(w), t->rest_scale))
			set_scale(w, t->rest_scale);
		if (!exact3(rot_of(w), t->rest_rot))
			set_rot(w, t->rest_rot);
		if (t->color_touched)
			set_alpha(w, 1.0f);
		t->modified = t->scale_touched = t->rot_touched = t->color_touched = false;
		return;
	}
	/* What SceShell is animating right now is left to it, but stays owed (0.20s, user: with an app
	 * page animation on, touch was dead in every app: restore() skipped a busy part and still called
	 * the page restored, so a LiveArea page could stay as we left it under the app for good). */
	bool owed = false, pos_owed = false;
	if (same3(pos_of(w), t->last_pos) && !same3(pos_of(w), t->base_pos)) {
		if (busy & BUSY_POS)
			pos_owed = true;
		else
			set_pos(w, t->base_pos);
	}
	bool scale_owed = false, rot_owed = false, meta_owed = false;
	if (t->scale_touched && same3(scale_of(w), t->last_scale) && !same3(scale_of(w), t->base_scale)) {
		if (busy & BUSY_SCALE)
			scale_owed = true;
		else
			set_scale(w, t->base_scale);
	}
	if (t->rot_touched && same3(rot_of(w), t->last_rot) && !same3(rot_of(w), t->base_rot)) {
		if (busy & BUSY_ROT)
			rot_owed = true;
		else
			set_rot(w, t->base_rot);
	}
	if (t->color_touched && !w->FindAnim(ui::Widget::ANIM_COLOR))
		set_alpha(w, 1.0f);
	/* always back (engram: skipping it for any fade left an app page at 1% for good, invisible
	 * and still taking taps), unless SceShell fades that very property itself */
	if (t->meta_touched) {
		if (w->FindAnim(ui::Widget::ANIM_META_ALPHA))
			meta_owed = true;
		else
			w->SetMetaAlpha(t->base_meta);
	}
	owed = pos_owed || scale_owed || rot_owed || meta_owed;
	t->modified = owed;
	t->scale_touched = scale_owed;
	t->rot_touched = rot_owed;
	t->meta_touched = meta_owed;
	t->color_touched = false;
	t->place = 0.0f;
}

static void settle(ui::Widget *w, uint32_t busy = 0) {
	Track *t = find_track(w);
	if (!t)
		return;
	t->seen = frame;
	if (t->modified)
		restore(t, busy);
}

static void evict_tracks(void) {
	int kept = 0;
	for (int i = 0; i < track_count; i++) {
		if (frame - tracks[i].seen > EVICT_FRAMES)
			continue; // gone from the tree (maybe freed): never touched again
		if (kept != i)
			tracks[kept] = tracks[i];
		kept++;
	}
	track_count = kept;
}

// Where SceShell has the widget: its base while we have it moved.
static const float *resting_pos(ui::Widget *w) {
	Track *t = find_track(w);
	if (t && t->modified && same3(pos_of(w), t->last_pos))
		return t->base_pos;
	return pos_of(w);
}

static float inverse_smooth(float y) {
	float lo = 0.0f, hi = 1.0f;
	for (int i = 0; i < 16; i++) {
		float mid = 0.5f * (lo + hi);
		if (smooth(mid) < y)
			lo = mid;
		else
			hi = mid;
	}
	return 0.5f * (lo + hi);
}

// An icon SceShell left where the layout had it, or partway (closing a folder it can put back
// a place it saw while the layout eased in): if it sits on the way from a slot to that slot's
// place in the layout, the track is set up to say so and the layout carries on from there.
static bool recover_placed(ui::Widget *w, const PlaceView *view, int grid) {
	if (view->layout == VTA_LAYOUT_GRID || edit_mode || view->master <= 0.0f)
		return false;
	const float *pos = pos_of(w), *scale = scale_of(w), *rot = rot_of(w);
	for (int slot = 0; slot < GRIDS[grid].count; slot++) {
		float gx = GRIDS[grid].slots[slot][0], gy = GRIDS[grid].slots[slot][1];
		Placement pl;
		if (!place_icon(grid, view->layout, view->strength, gx, gy, &pl))
			continue;
		float dx = pl.x - gx, dy = pl.y - gy, len2 = dx * dx + dy * dy;
		if (len2 < 4.0f)
			continue; // the layout hardly moves this slot
		float k = ((pos[0] - gx) * dx + (pos[1] - gy) * dy) / len2;
		float ex = pos[0] - (gx + k * dx), ey = pos[1] - (gy + k * dy);
		if (k < 0.02f || k > 1.05f || ex * ex + ey * ey > 1.5f * 1.5f)
			continue;
		Track *t = find_track(w);
		if (!t)
			t = add_track(w);
		if (!t)
			return false;
		t->seen = frame;
		t->bubble = grid == GRID_HOME;
		t->base_pos[0] = gx;
		t->base_pos[1] = gy;
		t->base_pos[2] = pos[2];
		t->base_pos[3] = pos[3];
		float ps = 1.0f + (pl.s - 1.0f) * k;
		copy4(t->base_scale, scale);
		copy4(t->base_rot, rot);
		t->base_scale[0] /= ps;
		t->base_scale[1] /= ps;
		t->base_rot[0] -= pl.rx * k;
		t->base_rot[1] -= pl.ry * k;
		if (grid == GRID_HOME)
			clean_base(t);
		copy4(t->last_pos, pos);
		copy4(t->last_scale, scale);
		copy4(t->last_rot, rot);
		t->modified = true;
		t->scale_touched = t->rot_touched = true;
		t->color_touched = false;
		float m = smooth(view->master);
		float want = m > 0.01f ? k / m : 1.0f;
		t->place = inverse_smooth(want > 1.0f ? 1.0f : want);
		return true;
	}
	return false;
}

// ---------------------------------------------------------------- Motion Depth (engram's)
// The Vita's turn, from the gyroscope: integrated with a slow leak back to level, so holding it
// tilted drifts home and only turning it moves the icons. Re-centred (0.20b, user: there should
// be a way to reset it): pressing L and R together, at the start of every page swipe, and
// faster once the Vita has been held still for a moment.

#define GYRO_DEADBAND     0.02f // rad/s
#define MOTION_TAU        1.5f  // s: how fast a held tilt drifts back to level
#define MAX_TILT          0.45f // rad
#define MOTION_SMOOTH     10.0f
#define DEPTH_REST        0.003f
#define DEPTH_HOLD_FRAMES 90 // SceShell brings the icons in after boot / an app: left alone
#define DEPTH_PX          40.0f // 0.20b, user: too heavy at engram's 80
#define DEPTH_TURN_K      0.5f  // the turn halved with it
#define DEPTH_MAX_TURN    0.3f
#define STILL_SECONDS     0.4f  // held still this long: drifts back level quicker
#define STILL_TAU         0.35f

static bool motion_sampling, motion_we_started;
static int motion_deadband_was = -1;
static uint32_t motion_retry_at, depth_hold_until;
static SceUInt64 motion_last_us;
static float tilt_x, tilt_y, shown_x, shown_y;
static float still_s;
static bool lr_was_down;

static void motion_recentre(void) {
	tilt_x = tilt_y = 0.0f; // what's shown eases back to the middle (MOTION_SMOOTH)
	still_s = 0.0f;
}

// L + R together, pressed (not held): re-centre. Peeked, so SceShell still gets the buttons.
static void motion_buttons(void) {
	SceCtrlData pad;
	sceClibMemset(&pad, 0, sizeof(pad));
	if (sceCtrlPeekBufferPositive(0, &pad, 1) < 0)
		return;
	bool down = (pad.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER)) == (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER);
	if (down && !lr_was_down) {
		motion_recentre();
	}
	lr_was_down = down;
}

static void motion_off(void) {
	if (motion_sampling && motion_we_started) {
		if (motion_deadband_was >= 0)
			sceMotionSetDeadband(motion_deadband_was);
		sceMotionStopSampling();
	}
	motion_deadband_was = -1;
	motion_sampling = motion_we_started = false;
	motion_last_us = 0;
	tilt_x = tilt_y = shown_x = shown_y = 0.0f;
}

// SceShell may already be sampling (Paf imports SceMotion); if not, we start it and stop it
// again when depth goes off. Started by us, the deadband is turned off: with it on, gentle
// tilts read as none (engram issue #1).
static bool motion_update(void) {
	if (!motion_sampling) {
		if (frame < motion_retry_at)
			return false;
		int ret = sceMotionStartSampling();
		if (ret != 0 && ret != (int)SCE_MOTION_ERROR_ALREADY_SAMPLING) {
			motion_retry_at = frame + 600;
			return false;
		}
		motion_sampling = true;
		motion_we_started = ret == 0;
		int deadband = sceMotionGetDeadband();
		if (motion_we_started && deadband == 1) {
			motion_deadband_was = deadband;
			sceMotionSetDeadband(0);
		}
	}
	SceMotionState state;
	sceClibMemset(&state, 0, sizeof(state));
	int ret = sceMotionGetState(&state);
	if (ret < 0) {
		if (ret == (int)SCE_MOTION_ERROR_NOT_SAMPLING)
			motion_sampling = motion_we_started = false;
		motion_retry_at = frame + 60;
		motion_last_us = 0;
		return false;
	}
	SceUInt64 now = sceKernelGetProcessTimeWide();
	float dt = motion_last_us ? (float)(now - motion_last_us) / 1000000.0f : 0.0f;
	motion_last_us = now;
	if (dt > 0.1f)
		dt = 0.1f;
	float gx = state.angularVelocity.x, gy = state.angularVelocity.y;
	if (absf(gx) < GYRO_DEADBAND)
		gx = 0.0f;
	if (absf(gy) < GYRO_DEADBAND)
		gy = 0.0f;
	still_s = gx == 0.0f && gy == 0.0f ? still_s + dt : 0.0f;
	float leak = clampf(dt / (still_s > STILL_SECONDS ? STILL_TAU : MOTION_TAU), 0.0f, 1.0f);
	tilt_x = clampf(tilt_x + gx * dt - tilt_x * leak, -MAX_TILT, MAX_TILT);
	tilt_y = clampf(tilt_y + gy * dt - tilt_y * leak, -MAX_TILT, MAX_TILT);
	float follow = clampf(dt * MOTION_SMOOTH, 0.0f, 1.0f);
	shown_x += (tilt_x - shown_x) * follow;
	shown_y += (tilt_y - shown_y) * follow;
	return true;
}

static int depth_style, depth_strength; // this frame's, from the theme

static float depth_factor(int strength) {
	static const float F[STRENGTHS] = {0.5f, 1.0f, 1.6f, 2.4f};
	return strength >= 0 && strength < STRENGTHS ? F[strength] : 1.0f;
}

// Icons as a layer raised above the wallpaper: seen from a fixed eye it shifts by height *
// tan(angle) (float), and/or each icon turns back against the Vita's turn (turn).
static void depth_apply(Xform *x) {
	float k = depth_factor(depth_strength);
	if (depth_style != VTA_DEPTH_TURN) {
		x->x += DEPTH_PX * k * vta_sinf(shown_y) / vta_cosf(shown_y);
		x->y -= DEPTH_PX * k * vta_sinf(shown_x) / vta_cosf(shown_x); // Paf's y points up
	}
	if (depth_style != VTA_DEPTH_FLOAT) {
		x->rx -= clampf(shown_x * k * DEPTH_TURN_K, -DEPTH_MAX_TURN, DEPTH_MAX_TURN);
		x->ry -= clampf(shown_y * k * DEPTH_TURN_K, -DEPTH_MAX_TURN, DEPTH_MAX_TURN);
	}
}

// ---------------------------------------------------------------- animating one icon

// An icon passing into the other page's half fades (0.18c, user: cascade's icons piled up over
// the next page's): by how far its edge is past the line between the two pages. Icons that stay
// on their own page (stock scrolling) never fade.
static float overlap_alpha(float rel_y, float d) {
	if (absf(d) < REST_EPSILON)
		return 1.0f;
	float u = rel_y * (d > 0 ? -1.0f : 1.0f); // towards the other page
	float edge = PAGE_H / 2 - BUBBLE_SIZE / 2.0f;
	return 1.0f - smooth(clampf((u - edge) / (float)BUBBLE_SIZE, 0.0f, 1.0f));
}

// A page with no scroll animation of its own (tilting or placed only): the plain settings.
static const vta_anim PLAIN_ANIM = {0, 0, {0, 0, 0, 0}, 0, 1.0f, 0, 1, 0, 0, 0.5f, PERSPECTIVE, 0};

// a: the page's scroll animation (NULL: none), its icon effects fx; tilting: Motion Depth;
// place_mode/view/grid: Icon Placement; upright: a folder's icons, which rest upright at full size.
// MusicUI screenShake (fx.c): every home icon moved by the same (x, y) screen pixels (y down), so
// they shake as one group; the icon container (the page's clip, its edges) stays still.
static float shake_dx, shake_dy;
extern "C" void vta_anim_shake(float dx, float dy) {
	shake_dx = dx, shake_dy = dy;
}

static void animate(ui::Widget *w, float d, const vta_anim *a, const int *fx, int nfx, bool tilting, int place_mode,
                    PlaceView *view, int grid, bool upright) {
	Track *t = find_track(w);
	if (!t)
		t = add_track(w);
	if (!t)
		return;
	t->seen = frame;
	t->bubble = grid == GRID_HOME && !upright;
	// only tilting or the shake: wait for SceShell's own animations on it (setting a position ends
	// them: the boot fly-in cut short left page 1's icons off the grid, out of Icon Placement);
	// scrolling has always moved them
	if (nfx == 0 && place_mode == PLACE_NONE) {
		uint32_t busy = busy_mask(w);
		if (busy) {
			if (t->modified)
				restore(t, busy & ~BUSY_COLOR);
			return;
		}
	}
	adopt_changes(t);
	if (upright) {
		/* a folder's icons vanish as it closes before we can put them back, and come back still
		 * turned: taking that as their own added the layout again every time (engram) */
		for (int i = 0; i < 3; i++) {
			t->base_rot[i] = 0.0f;
			t->base_scale[i] = 1.0f;
		}
	}
	const vta_anim *A = a ? a : &PLAIN_ANIM;

	IconCtx c;
	c.bx = t->base_pos[0];
	c.by = t->base_pos[1];
	c.d = d;
	c.p = ease_p(d / PAGE_H, A->ease);
	c.span = PAGE_H;
	c.across = PAGE_W;
	c.eye = A->eye;
	c.spread = A->spread;
	c.seed = (uint32_t)((int)c.bx * 7919 + (int)c.by * 104729);
	c.tilt = A->tilt != 0;
	c.dir = swipe_dir;
	c.incoming = swipe_dir != 0.0f && d * swipe_dir < 0.0f;

	// Icon Placement first: the effects and Motion Depth work from where it puts the icon.
	Placement pl = {c.bx, c.by, 1.0f, 0.0f, 0.0f};
	float k = 0.0f;
	if (place_mode != PLACE_NONE && view) {
		if (!t->modified)
			t->place = place_mode == PLACE_INSTANT ? 1.0f : 0.0f;
		else if (t->place < 1.0f)
			t->place = t->place + PLACE_STEP > 1.0f ? 1.0f : t->place + PLACE_STEP;
		if (place_icon(grid, view->layout, view->strength, c.bx, c.by, &pl))
			k = smooth(t->place) * smooth(view->master);
	} else {
		t->place = 0.0f;
	}
	c.bx += (pl.x - c.bx) * k;
	c.by += (pl.y - c.by) * k;
	float place_scale = 1.0f + (pl.s - 1.0f) * k;

	Xform x;
	xform_identity(&x, &c);
	for (int i = 0; i < nfx; i++)
		effect_apply(fx[i], &x, &c);
	effect_intensity(&x, &c, A->intensity);
	if (a && a->overlap_fade && nfx)
		x.alpha *= overlap_alpha(x.y - d, d);
	if (tilting) // after the intensity: it has its own strength
		depth_apply(&x);

	float pos[4] = {x.x, x.y - d, t->base_pos[2], t->base_pos[3]};
	if (grid == GRID_HOME)
		pos[0] += shake_dx, pos[1] -= shake_dy; /* the shake (Paf's y is up) */
	float scale[4] = {t->base_scale[0] * x.sx * place_scale, t->base_scale[1] * x.sy * place_scale, t->base_scale[2],
	                  t->base_scale[3]};
	float rot[4] = {t->base_rot[0] + x.rx + pl.rx * k, t->base_rot[1] + x.ry + pl.ry * k, t->base_rot[2] + x.rz,
	                t->base_rot[3]};
	apply_transform(t, pos, scale, rot);
	apply_colour_alpha(t, x.alpha);
	remember_applied(t);
}

// Whether a page's icons can take the layout this frame: none being moved, scaled or turned by
// SceShell (a folder, the boot fly-in) and all on the grid (not dragged in edit mode). Else the
// page goes back to the grid until it has settled.
static bool page_placeable(ui::Widget *container, int children) {
	for (int b = 0; b < children; b++) {
		ui::Widget *w = container->GetChild(b);
		if (!is_bubble(w))
			continue;
		uint32_t busy = busy_mask(w) & (BUSY_POS | BUSY_SCALE | BUSY_ROT);
		const float *rest = resting_pos(w);
		bool on_grid = grid_slot(GRID_HOME, rest[0], rest[1]) >= 0;
		if (!busy && !on_grid && recover_placed(w, &home_view, GRID_HOME))
			on_grid = true;
		if (!busy && on_grid)
			continue;
		return false;
	}
	return true;
}

// ---------------------------------------------------------------- folders (engram's)

#define FOLDER_ICON_MIN      96.0f
#define FOLDER_ICON_MAX      160.0f
#define FOLDER_SEARCH_DEPTH  8
#define MAX_FOLDER_CONTAINERS 4
#define STRAIGHTENED_MAX     32
static ui::Widget *folder_containers[MAX_FOLDER_CONTAINERS];
static int folder_container_count;
static ui::Widget *straightened[STRAIGHTENED_MAX]; // compared only
static int straightened_n;

static bool is_folder_icon(ui::Widget *w) {
	if (!widget(w))
		return false;
	const float *size = size_of(w);
	return (int)size[0] == (int)size[1] && size[0] >= FOLDER_ICON_MIN && size[0] <= FOLDER_ICON_MAX;
}

// The grid an open folder's icons are all on while SceShell isn't moving any: GRID_FOLDER or
// GRID_HOME; -1 if not, or none showing.
static int folder_grid(ui::Widget *container, int children) {
	int shown = 0;
	bool on[GRID_COUNT] = {true, true};
	bool busy = false;
	for (int b = 0; b < children; b++) {
		ui::Widget *w = container->GetChild(b);
		if (!is_folder_icon(w) || !w->IsVisible())
			continue;
		shown++;
		if (busy_mask(w) & (BUSY_POS | BUSY_SCALE | BUSY_ROT))
			busy = true;
		const float *rest = resting_pos(w);
		for (int g = 0; g < GRID_COUNT; g++)
			if (on[g] && grid_slot(g, rest[0], rest[1]) < 0 && !(!find_track(w) && recover_placed(w, &folder_view, g)))
				on[g] = false;
	}
	if (shown == 0 || busy)
		return -1;
	return on[GRID_FOLDER] ? GRID_FOLDER : (on[GRID_HOME] ? GRID_HOME : -1);
}

// A folder's icons are made afresh as it opens, taking the turn and size of the folder's own
// icon, which a layout may have turned: set upright when they aren't in the folders' layout.
static void straighten(ui::Widget *w, uint32_t busy) {
	if (busy & (BUSY_POS | BUSY_SCALE | BUSY_ROT))
		return; // still opening
	for (int i = 0; i < straightened_n; i++)
		if (straightened[i] == w)
			return;
	if (straightened_n < STRAIGHTENED_MAX)
		straightened[straightened_n++] = w;
	const float *rot = rot_of(w), *scale = scale_of(w);
	if (absf(rot[0]) > 0.001f || absf(rot[1]) > 0.001f || absf(rot[2]) > 0.001f) {
		float r[4] = {0.0f, 0.0f, 0.0f, rot[3]};
		set_rot(w, r);
	}
	if (absf(scale[0] - 1.0f) > 0.001f || absf(scale[1] - 1.0f) > 0.001f) {
		float v[4] = {1.0f, 1.0f, scale[2], scale[3]};
		set_scale(w, v);
	}
}

static void sync_folder_container(ui::Widget *container, bool run) {
	int children = container->GetChildrenNum();
	if (children < 0 || children > MAX_CHILDREN)
		return;
	int grid = run ? folder_grid(container, children) : -1;
	for (int b = 0; b < children; b++) {
		ui::Widget *w = container->GetChild(b);
		if (!is_folder_icon(w))
			continue;
		if (grid >= 0 && w->IsVisible()) {
			animate(w, 0.0f, NULL, NULL, 0, false, PLACE_EASE, &folder_view, grid, true);
		} else {
			uint32_t busy = busy_mask(w);
			if (find_track(w))
				settle(w, busy);
			if (w->IsVisible())
				straighten(w, busy);
		}
	}
}

// Hidden widgets are skipped with everything in them (a closed folder's icons may still read
// as visible themselves).
static void find_folder_containers(ui::Widget *w, ui::Widget *skip, int depth) {
	if (!widget(w) || depth > FOLDER_SEARCH_DEPTH || w == skip || !w->IsVisible() ||
	    folder_container_count >= MAX_FOLDER_CONTAINERS)
		return;
	if (id_of(w) == ICON_CONTAINER) {
		folder_containers[folder_container_count++] = w;
		return;
	}
	int children = w->GetChildrenNum();
	if (children < 0 || children > MAX_CHILDREN)
		return;
	for (int i = 0; i < children; i++)
		find_folder_containers(w->GetChild(i), skip, depth + 1);
}

// ---------------------------------------------------------------- the page itself (0.18b)
// Effects of the whole page move the page's own container (icons and effects as one card,
// 0.18f), not icon by icon. The others move each icon and the page scrolls as it is (scatter
// also fades it).
static bool page_follows(int fx) {
	return fx == FX_STAY_PUT || fx == FX_VORTEX || fx == FX_CUBE_OUT || fx == FX_CUBE_IN || fx == FX_HINGE ||
	       fx == FX_CARD || fx == FX_FADE;
}

static void page_xform(const vta_anim *a, const int *fx, int nfx, bool fading, bool arriving, float d, Xform *x) {
	IconCtx c;
	sceClibMemset(&c, 0, sizeof(c));
	c.d = d;
	c.p = a ? ease_p(d / PAGE_H, a->ease) : d / PAGE_H;
	c.span = PAGE_H;
	c.across = PAGE_W;
	c.eye = a ? a->eye : PERSPECTIVE;
	c.spread = a ? a->spread : 0.5f;
	c.tilt = !a || a->tilt;
	xform_identity(x, &c);
	if (!a) {
		x->y = 0.0f;
		x->alpha = 1.0f - absf(c.p);
		return;
	}
	for (int i = 0; i < nfx; i++) {
		if (page_follows(fx[i]))
			effect_apply(fx[i], x, &c);
		else if (fx[i] == FX_SCATTER)
			x->alpha *= 1.0f - absf(c.p);
	}
	effect_intensity(x, &c, a->intensity);
	if (fading)
		x->alpha *= fade_out_alpha(absf(d / PAGE_H), a->fade_out);
	if (arriving)
		x->alpha *= fade_in_alpha(absf(d / PAGE_H), a->fade_in);
}

// Moves a page layer (the page's container) by x; alpha too if asked.
static void move_layer(ui::Widget *w, const Xform *x, float d, bool alpha = false) {
	Track *t = find_track(w);
	if (!t)
		t = add_track(w);
	if (!t)
		return;
	t->seen = frame;
	t->card = true;
	bool first = !t->modified;
	adopt_changes(t); // follow SceShell during the swipe (no fight: 0.18i shook)
	if (first) {     // and remember where it was before it, to go back to exactly (0.18j)
		copy4(t->rest_pos, t->base_pos);
		copy4(t->rest_scale, t->base_scale);
		copy4(t->rest_rot, t->base_rot);
		/* SceShell's page container sits at 0, scale 1, unturned (probe 0.18k): a leftover
		 * within a hair of that is ours, snap it */
		for (int k = 0; k < 3; k++) {
			if (absf(t->rest_pos[k]) < 1.0f)
				t->rest_pos[k] = 0.0f;
			if (absf(t->rest_scale[k] - 1.0f) < 0.02f)
				t->rest_scale[k] = 1.0f;
			if (absf(t->rest_rot[k]) < 0.05f)
				t->rest_rot[k] = 0.0f;
		}
		copy4(t->base_pos, t->rest_pos);
		copy4(t->base_scale, t->rest_scale);
		copy4(t->base_rot, t->rest_rot);
	}
	float pos[4] = {t->base_pos[0] + x->x, t->base_pos[1] + x->y - d, t->base_pos[2], t->base_pos[3]};
	float scale[4] = {t->base_scale[0] * x->sx, t->base_scale[1] * x->sy, t->base_scale[2], t->base_scale[3]};
	float rot[4] = {t->base_rot[0] + x->rx, t->base_rot[1] + x->ry, t->base_rot[2] + x->rz, t->base_rot[3]};
	apply_transform(t, pos, scale, rot);
	if (alpha)
		apply_colour_alpha(t, x->alpha);
	remember_applied(t);
}

// ---------------------------------------------------------------- App Page Animation (engram's)
// The home screen and the opened apps' LiveArea pages are one strip that slides sideways inside
// page_top: 0x9CC405A3 holds it, its children are the screens 960 px apart (the home screen at
// x = 0, then one 840-wide page per app). Each page turns, moves and fades as one card, by the
// scroll effects run along the swipe and turned on their side. Only cube in and shrink
// work on whole pages (engram: the others were glitchy, and the peelable background never fades;
// 0.20b, user: spin was over the top, swiping to an app page most of all).

#define APP_STRIP_HOLDER 0x9CC405A3
#define APP_PAGE_STEP    960.0f
#define APP_PAGE_MIN_W   800.0f

static bool app_was_moving;
static int app_random_effect = -1;
static ui::Widget *app_origin; // compared only

// SceShell lays the strip's pages on whole pixels (x a multiple of the page step).
static float whole(float v) { return (float)(int)(v + (v < 0.0f ? -0.5f : 0.5f)); }

static ui::Widget *app_strip(ui::Scene *scene) {
	ui::Widget *holder = vta_child_id(scene, APP_STRIP_HOLDER);
	ui::Widget *strip = holder && holder->GetChildrenNum() > 0 ? holder->GetChild(0) : NULL;
	return widget(strip) ? strip : NULL;
}

// The page's record, up to date; NULL when SceShell is moving it itself (opening or peeling a
// page off): then it's left to it.
static Track *app_page_track(ui::Widget *w) {
	Track *t = find_track(w);
	if (!t)
		t = add_track(w);
	if (!t)
		return NULL;
	t->seen = frame;
	uint32_t busy = busy_mask(w) & (BUSY_POS | BUSY_SCALE | BUSY_ROT);
	if (busy) {
		if (t->modified)
			restore(t, busy);
		return NULL;
	}
	adopt_changes(t);
	for (int i = 0; i < 3; i++) { // the strip's pages rest upright at full size, on whole pixels
		t->base_rot[i] = 0.0f;
		t->base_scale[i] = 1.0f;
		t->base_pos[i] = whole(t->base_pos[i]);
	}
	return t;
}

static void app_page_apply(Track *t, const float *pos, const float *scale, const float *rot, float alpha) {
	ui::Widget *w = t->w;
	apply_transform(t, pos, scale, rot);
	// faded by its meta alpha, which reaches what's on the page (its colour doesn't)
	if (alpha < 0.999f || t->meta_touched) {
		if (!t->meta_touched) {
			float own = w->GetMetaAlpha();
			t->base_meta = own > 0.05f && own <= 1.0f ? own : 1.0f;
		}
		float al = clampf(alpha, MIN_ALPHA, 1.0f) * t->base_meta;
		if (!t->meta_touched || absf(al - t->meta) > 0.002f) {
			w->SetMetaAlpha(al);
			t->meta = al;
		}
		t->meta_touched = true;
	}
	remember_applied(t);
}

static void animate_app_page(ui::Widget *w, float d, const vta_anim *a, int effect, float fade) {
	Track *t = app_page_track(w);
	if (!t)
		return;
	// in the effects' own terms the page scrolls up and down: run them so, then turn it sideways
	IconCtx c;
	sceClibMemset(&c, 0, sizeof(c));
	c.d = d;
	c.span = APP_PAGE_STEP;
	c.across = PAGE_H;
	c.eye = PERSPECTIVE;
	c.spread = 0.5f;
	c.p = ease_p(d / APP_PAGE_STEP, a->ease);
	c.seed = id_of(w);
	c.tilt = true;
	Xform x;
	xform_identity(&x, &c);
	if (effect >= 0)
		effect_apply(effect, &x, &c);
	effect_intensity(&x, &c, a->intensity);
	x.alpha *= fade;
	float pos[4] = {t->base_pos[0] + (x.y - d), t->base_pos[1] + x.x, t->base_pos[2], t->base_pos[3]};
	float scale[4] = {t->base_scale[0] * x.sy, t->base_scale[1] * x.sx, t->base_scale[2], t->base_scale[3]};
	float rot[4] = {t->base_rot[0], t->base_rot[1] - x.rx, t->base_rot[2] - x.rz, t->base_rot[3]};
	app_page_apply(t, pos, scale, rot, x.alpha);
}

// ---- a swipe made by hand (theme.xml keys, 0.20c, so a theme can shape it fully)

// The track's values at progress s (0 the swipe starts, 1 it has landed).
static void key_eval(const vta_page_track *tr, float s, vta_page_key *out) {
	const vta_page_key *k = tr->k;
	int n = tr->count;
	if (s <= k[0].at || n == 1) {
		*out = k[0];
		return;
	}
	if (s >= k[n - 1].at) {
		*out = k[n - 1];
		return;
	}
	int i = 0;
	while (i < n - 2 && s >= k[i + 1].at)
		i++;
	const vta_page_key *a = &k[i], *b = &k[i + 1];
	float span = b->at - a->at;
	float u = span > 0.0001f ? (s - a->at) / span : 1.0f;
	u = b->ease == 5 ? (u < 1.0f ? 0.0f : 1.0f) : ease_p(u, b->ease);
	*out = *b;
	out->x = a->x + (b->x - a->x) * u;
	out->y = a->y + (b->y - a->y) * u;
	out->scale = a->scale + (b->scale - a->scale) * u;
	out->rx = a->rx + (b->rx - a->rx) * u;
	out->ry = a->ry + (b->ry - a->ry) * u;
	out->rz = a->rz + (b->rz - a->rz) * u;
	out->alpha = a->alpha + (b->alpha - a->alpha) * u;
	out->slide = a->slide + (b->slide - a->slide) * u;
}

// d: where the page is on the screen (0 in front); s: the swipe's progress for this page.
static void animate_app_page_keys(ui::Widget *w, float d, const vta_page_track *tr, float s) {
	Track *t = app_page_track(w);
	if (!t)
		return;
	vta_page_key v;
	key_eval(tr, clampf(s, 0.0f, 1.0f), &v);
	// slide 1: where the strip has it; 0: held in front (offset back by how far it has gone)
	float pos[4] = {t->base_pos[0] + (v.slide - 1.0f) * d + v.x, t->base_pos[1] + v.y, t->base_pos[2],
	                t->base_pos[3]};
	float scale[4] = {v.scale, v.scale, t->base_scale[2], t->base_scale[3]};
	float rot[4] = {v.rx, v.ry, v.rz, t->base_rot[3]};
	app_page_apply(t, pos, scale, rot, v.alpha);
}

// A strip page we have touched, back to EXACTLY how a page rests: on whole pixels, full size,
// upright. Returns true while it still isn't (SceShell animating it).
// Touch dead in every app (user, 2026-12-12; 0.20y log): restore() counts a position within 0.01 as
// back, so the arriving page kept the last hair of the swipe keys (960.004), the next swipe took that
// as its resting place and it grew. SceShell's scroll view lands the strip on the page (-960.004),
// and SceShell hands the touch panels to an app only when the strip is exactly on a page (its
// LiveArea update, 3.60 0x812A7300: x / 960 whole), so it kept them and apps got no touch.
static bool app_page_rest(ui::Widget *page) {
	Track *t = find_track(page);
	if (!t)
		return false; // never ours
	uint32_t busy = busy_mask(page);
	settle(page, busy);
	bool owed = t->modified;
	const float *p = pos_of(page);
	if (p[0] != whole(p[0]) || p[1] != whole(p[1]) || p[2] != whole(p[2])) {
		if (busy & BUSY_POS)
			owed = true;
		else {
			float at[4] = {whole(p[0]), whole(p[1]), whole(p[2]), p[3]};
			set_pos(page, at);
		}
	}
	const float *s = scale_of(page), *r = rot_of(page);
	if (s[0] != 1.0f || s[1] != 1.0f || s[2] != 1.0f) {
		if (busy & BUSY_SCALE)
			owed = true;
		else {
			float one[4] = {1.0f, 1.0f, 1.0f, s[3]};
			set_scale(page, one);
		}
	}
	if (r[0] != 0.0f || r[1] != 0.0f || r[2] != 0.0f) {
		if (busy & BUSY_ROT)
			owed = true;
		else {
			float zero[4] = {0.0f, 0.0f, 0.0f, r[3]};
			set_rot(page, zero);
		}
	}
	return owed;
}

// Every page of the strip back (an app opening hides the home screen: a page left mid-effect
// would stay so).
static void app_pages_settle(ui::Scene *scene) {
	ui::Widget *strip = app_strip(scene);
	int children = strip ? strip->GetChildrenNum() : 0;
	for (int i = 0; i < children && i < MAX_CHILDREN; i++) {
		ui::Widget *page = strip->GetChild(i);
		if (widget(page))
			app_page_rest(page);
	}
	app_was_moving = false;
	app_origin = NULL;
}

// A strip page we changed that still isn't all back.
static bool app_pages_owed(ui::Scene *scene) {
	ui::Widget *strip = app_strip(scene);
	int children = strip ? strip->GetChildrenNum() : 0;
	for (int i = 0; i < children && i < MAX_CHILDREN; i++) {
		ui::Widget *page = strip->GetChild(i);
		Track *t = widget(page) ? find_track(page) : NULL;
		if (!t)
			continue;
		const float *sc = scale_of(page), *r = rot_of(page), *ps = pos_of(page);
		if (t->modified || ps[0] != whole(ps[0]) || ps[1] != whole(ps[1]) || sc[0] != 1.0f || sc[1] != 1.0f || sc[2] != 1.0f || r[0] != 0.0f || r[1] != 0.0f ||
		    r[2] != 0.0f)
			return true;
	}
	return false;
}

static int index_of(ui::Widget *parent, ui::Widget *w);
static int app_dir; // this swipe: +1 forward (towards the apps), -1 back, 0 not known yet

// a: the effects to run; keys: the hand-made swipe instead (APP_TRACKS of them), or NULL.
static void animate_app_pages(ui::Scene *scene, const vta_anim *a, const vta_page_track *keys) {
	ui::Widget *strip = app_strip(scene);
	if (!strip)
		return;
	int children = strip->GetChildrenNum();
	if (children < 0 || children > MAX_CHILDREN)
		return;
	float sx = pos_of(strip)[0];
	float nearest = (float)(int)(sx / APP_PAGE_STEP + (sx < 0 ? -0.5f : 0.5f)) * APP_PAGE_STEP;
	bool moving = absf(sx - nearest) > REST_EPSILON;
	bool started = moving && !app_was_moving;
	app_was_moving = moving;
	bool active = (a || keys) && !edit_mode && moving;
	int effect = -1;
	if (keys)
		a = NULL; // the keys instead of the effects
	if (active && a && a->fx_count) {
		if (!a->random)
			effect = a->fx[0];
		else {
			if (started || app_random_effect < 0)
				app_random_effect = a->fx[(sceKernelGetProcessTimeLow() >> 4) % (unsigned)a->fx_count];
			effect = app_random_effect;
		}
	}
	bool fade_on = active && a && a->fade_out;
	bool fade_in_on = active && a && a->fade_in;
	if (!moving) {
		app_origin = NULL;
		app_dir = 0;
	} else if (started) {
		app_dir = 0;
		float best = APP_PAGE_STEP;
		for (int i = 0; i < children; i++) {
			ui::Widget *page = strip->GetChild(i);
			if (!widget(page) || size_of(page)[0] < APP_PAGE_MIN_W)
				continue;
			float d = absf(sx + resting_pos(page)[0]);
			if (d < best) {
				best = d;
				app_origin = page;
			}
		}
	}
	// which way: the page you swipe from goes left (forward, the next app comes in from the
	// right) or right (back towards the home screen)
	if (moving && !app_dir && app_origin && index_of(strip, app_origin) >= 0) {
		float od = sx + resting_pos(app_origin)[0];
		app_dir = od < -8.0f ? 1 : od > 8.0f ? -1 : 0;
	}
	int animated = 0;
	for (int i = 0; i < children; i++) {
		ui::Widget *page = strip->GetChild(i);
		if (!widget(page) || size_of(page)[0] < APP_PAGE_MIN_W)
			continue;
		float d = sx + resting_pos(page)[0]; // 0 in front
		bool on_screen = absf(d) > REST_EPSILON && absf(d) < APP_PAGE_STEP - REST_EPSILON;
		if (keys && active) {
			bool leaving = page == app_origin;
			const vta_page_track *tr =
				app_dir ? &keys[(app_dir > 0 ? APP_FWD_LEAVING : APP_BACK_LEAVING) + (leaving ? 0 : 1)] : NULL;
			if (on_screen && tr && tr->count) {
				float gone = absf(d) / APP_PAGE_STEP; // 0 in front, 1 off the screen
				animate_app_page_keys(page, d, tr, leaving ? gone : 1.0f - gone);
				animated++;
			} else
				app_page_rest(page);
			continue;
		}
		float fade = 1.0f;
		bool fading = false;
		if (fade_on && page == app_origin) {
			fade = fade_out_alpha(absf(d) / APP_PAGE_STEP, a->fade_out);
			fading = true;
		} else if (fade_in_on && page != app_origin) {
			fade = fade_in_alpha(absf(d) / APP_PAGE_STEP, a->fade_in);
			fading = true;
		}
		if ((effect >= 0 || fading) && on_screen) {
			animate_app_page(page, d, a, effect, fade);
			animated++;
		} else
			app_page_rest(page);
	}
}

// ---------------------------------------------------------------- each frame

static int index_of(ui::Widget *parent, ui::Widget *w) {
	int n = parent->GetChildrenNum();
	for (int i = 0; i < n && i < MAX_PAGE_WIDGETS; i++)
		if (parent->GetChild(i) == w)
			return i;
	return -1;
}

static const vta_anim *anim_for_page(const vta_theme *t, int page) {
	const vta_entry *en = vta_page_entry(page);
	int id = en && en->scroll_anim >= 0 ? en->scroll_anim : t->anim_default;
	if (id <= 0)
		return NULL;
	for (int i = 0; i < t->anim_count; i++)
		if (t->anims[i].id == id)
			return &t->anims[i];
	return NULL;
}

// Edit mode zooms the home screen out: in it for 6 frames zoomed out, out of it after 20 not.
static void update_edit_mode(ui::Scene *scene, ui::Widget *sv, ui::Widget *plane, ui::Widget *front) {
	static int on_frames, off_frames;
	ui::Widget *ws[4] = {scene, sv, plane, front};
	bool zoomed = false;
	for (int i = 0; i < 4; i++)
		zoomed = zoomed || (widget(ws[i]) && scale_of(ws[i])[0] < EDIT_ZOOM);
	if (zoomed) {
		off_frames = 0;
		if (!edit_mode && ++on_frames >= 6) {
			edit_mode = true;
		}
	} else {
		on_frames = 0;
		if (edit_mode && ++off_frames >= 20) {
			edit_mode = false;
		}
	}
}

static uint32_t rng = 0x12345678u;
static bool was_moving, was_visible;
static ui::Widget *origin_page; // the page you swipe away from (compared only)
static int random_pick[MAX_ANIMS];

extern "C" void vta_anim_frame(const vta_theme *t) {
	frame++;
	ui::Scene *scene = vta_home_scene();
	if (!scene || !t) {
		track_count = 0; // the widgets may be gone
		motion_off();
		was_visible = false;
		return;
	}
	if (!scene->IsVisible()) { // an app in front: nothing moves, the gyro rests; the record is kept
		if (was_visible) {
			motion_off();
			app_pages_settle(scene);
		} else if (app_pages_owed(scene))
			app_pages_settle(scene); // what SceShell was still animating, once it's done
		was_visible = false;
		return;
	}
	if (!was_visible) {
		depth_hold_until = frame + DEPTH_HOLD_FRAMES; // SceShell brings the icons back in
		for (int i = 0; i < track_count; i++)
			tracks[i].seen = frame - 1; // not forgotten for having been out of sight
		was_visible = true;
	}

	depth_style = t->depth_style;
	depth_strength = t->depth_strength;
	int layout = t->layout, layout_strength = t->layout_strength;
	int folder_layout = t->folder_layout, folder_strength = t->folder_strength;

	animate_app_pages(scene, t->app_on ? &t->app_anim : NULL, t->app_custom ? t->app_tracks : NULL);

	ui::Widget *sv = vta_find_id(scene, SCROLL_VIEW, 0);
	ui::Widget *plane = sv && sv->GetChildrenNum() > 0 ? sv->GetChild(0) : NULL;
	if (!widget(plane))
		return;
	int pages = plane->GetChildrenNum();
	if (pages < 0 || pages > MAX_PAGE_WIDGETS)
		return;
	float plane_y = pos_of(plane)[1];

	ui::Widget *front = NULL;
	{
		float best = PAGE_H;
		for (int i = 0; i < pages; i++) {
			ui::Widget *pg = plane->GetChild(i);
			if (!widget(pg))
				continue;
			float dd = absf(plane_y + pos_of(pg)[1]);
			if (dd < best) {
				best = dd;
				front = pg;
			}
		}
	}
	update_edit_mode(scene, sv, plane, front);

	bool depth_moving = false;
	if (depth_style != VTA_DEPTH_OFF && !edit_mode) {
		motion_buttons();
		if (motion_update() && frame >= depth_hold_until)
			depth_moving = absf(shown_x) > DEPTH_REST || absf(shown_y) > DEPTH_REST;
	} else {
		motion_off();
	}
	bool place_run = view_update(&home_view, edit_mode ? (int)VTA_LAYOUT_GRID : layout, layout_strength);
	bool folder_run = view_update(&folder_view, edit_mode ? (int)VTA_LAYOUT_GRID : folder_layout, folder_strength);
	if (folder_run || ever_placed) { // an open folder: its layout, or its icons put upright
		folder_container_count = 0;
		find_folder_containers(scene, sv, 0);
		if (folder_container_count == 0)
			straightened_n = 0; // no folder open: the next one's icons are new
		for (int i = 0; i < folder_container_count; i++)
			sync_folder_container(folder_containers[i], folder_run);
	}

	if (!t->anim_count && !track_count && !depth_moving && !place_run)
		return; // nothing moves, nothing to put back

	float nearest = (float)(int)(plane_y / PAGE_H + (plane_y < 0 ? -0.5f : 0.5f)) * PAGE_H;
	bool moving = absf(plane_y - nearest) > REST_EPSILON;
	bool started = moving && !was_moving;
	was_moving = moving;
	if (started) {
		rng = rng * 1664525u + 1013904223u;
		for (int i = 0; i < t->anim_count; i++)
			random_pick[i] = t->anims[i].fx_count ? (int)((rng >> 8) % (unsigned)t->anims[i].fx_count) : 0;
		origin_page = front;
		motion_recentre(); // a new page comes in level
	}
	if (!moving) {
		origin_page = NULL;
		swipe_dir = 0.0f;
	} else if (origin_page && index_of(plane, origin_page) >= 0) { // still in the tree
		float od = plane_y + pos_of(origin_page)[1];
		if (od > 8.0f)
			swipe_dir = 1.0f;
		else if (od < -8.0f)
			swipe_dir = -1.0f;
	}

	/* One animation per swipe (0.18g): both pages use the animation of the page you swipe TO,
	 * as the Vita picks the destination's look. Swipe back and it's the other page's. */
	swipe_anim = NULL;
	if (moving && swipe_dir != 0.0f) {
		for (int i = 0; i < pages; i++) {
			ui::Widget *pg = plane->GetChild(i);
			if (!widget(pg) || pg == origin_page)
				continue;
			float page_y = pos_of(pg)[1], d = plane_y + page_y;
			int page = page_y <= PAGE_H / 2 ? (int)((-page_y + PAGE_H / 2) / PAGE_H) + 1 : 0;
			if (page > 0 && absf(d) < PAGE_H - REST_EPSILON && d * swipe_dir < 0.0f) {
				swipe_anim = anim_for_page(t, page);
				break;
			}
		}
	}

	int animated = 0;
	for (int i = 0; i < pages; i++) {
		ui::Widget *pg = plane->GetChild(i);
		if (!widget(pg))
			continue;
		float page_y = pos_of(pg)[1];
		float d = plane_y + page_y;
		bool on_screen = absf(d) > REST_EPSILON && absf(d) < PAGE_H - REST_EPSILON;
		bool near = absf(d) < PAGE_H - REST_EPSILON;
		// edit mode zooms the pages out: animations stand aside
		bool edit = edit_mode || scale_of(pg)[0] < EDIT_ZOOM || scale_of(plane)[0] < EDIT_ZOOM ||
		            scale_of(sv)[0] < EDIT_ZOOM;
		int page = page_y <= PAGE_H / 2 ? (int)((-page_y + PAGE_H / 2) / PAGE_H) + 1 : 0;
		const vta_anim *a = moving && on_screen && !edit && page > 0 ? swipe_anim : NULL;
		int fx[ANIM_FX_MAX], nfx = 0;
		if (a) {
			if (a->random && a->fx_count)
				fx[nfx++] = a->fx[random_pick[a - t->anims] % a->fx_count];
			else
				for (int k = 0; k < a->fx_count; k++)
					fx[nfx++] = a->fx[k];
		}
		bool fading = a && a->fade_out && pg == origin_page;
		bool arriving = a && a->fade_in && origin_page && pg != origin_page;

		// the page itself (0.18f): whole-page effects and fades move its own container as one card
		int ifx[ANIM_FX_MAX], nifx = 0;
		bool page_mode = fading || arriving;
		for (int k = 0; k < nfx; k++) {
			if (page_follows(fx[k]) || fx[k] == FX_SCATTER)
				page_mode = true;
			if (!page_follows(fx[k]))
				ifx[nifx++] = fx[k];
		}
		page_mode = page_mode && a;
		ui::Widget *inner = pg->GetChildrenNum() > 0 ? pg->GetChild(0) : NULL;
		if (widget(inner)) {
			if (page_mode && near && page > 0) {
				Xform px;
				page_xform(a, fx, nfx, fading, arriving, d, &px);
				move_layer(inner, &px, d, true);
			} else {
				settle(inner);
			}
		}

		ui::Widget *icons = icon_container(pg);
		if (!icons)
			continue;
		int n = icons->GetChildrenNum();
		if (n < 0 || n > MAX_CHILDREN)
			continue;
		bool scrolling = a && nifx;
		bool tilting = depth_moving && near && !edit; // the page at rest too
		bool placing = place_run && near && page_placeable(icons, n);
		bool shaking = near && !edit && (shake_dx != 0.0f || shake_dy != 0.0f);
		// eased in in front of you; already in place coming onto the screen
		int place_mode = !placing ? PLACE_NONE : (absf(d) > REST_EPSILON ? PLACE_INSTANT : PLACE_EASE);
		for (int b = 0; b < n; b++) {
			ui::Widget *bubble = icons->GetChild(b);
			if (!is_bubble(bubble))
				continue;
			if (scrolling || tilting || placing || shaking) {
				animate(bubble, d, scrolling ? a : NULL, ifx, scrolling ? nifx : 0, tilting, place_mode, &home_view,
				        GRID_HOME, false); // fades are the card's
				animated++;
			} else {
				settle(bubble, place_run ? busy_mask(bubble) : 0); // stock: put back what we changed
			}
		}
	}
	evict_tracks();
}
