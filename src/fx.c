/*
 * The effects layer: particles from theme.xml's Effects, drawn by
 * Paf behind the home icons on the pages whose background lists them (m_effects).
 *
 * - Runs from a MainThreadCallList callback, registered only while the active theme has
 *   effects. Moves by the clock (the callback sometimes runs 2-3 times a frame).
 * - Follows page numbers, not page widgets: SceShell reuses 3 page widgets as you scroll; when a
 *   widget starts showing another page, its particles are reset for that page (pre-warmed, so
 *   the page never starts empty).
 * - Frozen while the wave picker is open (like the LiveArea).
 * - Pictures are PNGs from the theme folder, decoded once by Paf into topmenu's small surface
 *   pool (free space checked first); on a theme change the sprites get a tiny placeholder picture and
 *   the theme's pictures are freed.
 * Main thread only: the theme memory is only freed from the main thread, after
 * fx_theme_changed(NULL).
 */

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>

#include "vta.h"
#include "vmath.h"

void mtcl_register(void (*cb)(void *), void *arg) __asm__("_ZN3paf6common18MainThreadCallList8RegisterEPFvPvES2_");
void mtcl_unregister(void (*cb)(void *), void *arg) __asm__("_ZN3paf6common18MainThreadCallList10UnregisterEPFvPvES2_");
void *vta_tex_create(int width, int height, void *mem);
int vta_tex_copy(void *tex, const void *pixels, int width);
void vta_config_poll(void);
void *vta_fx_bg_layer(int kind, int sub, int make);
void vta_fx_bg_cover(int sub, float alpha);
void vta_fx_bg_next(void *tex, int w, int h, float alpha);
void vta_wave_music(const vta_music *m);
void *vta_fx_layer_front(void *inner, int make);
void vta_fx_z(float z);
void vta_status_music(const float rgb[3]);
void vta_icons_music(void *inner, float scale, const float rgb[3]);
void vta_wave_tick(void);
int vta_tex_release(void *tex);
void vta_tex_add_ref(void *tex);
void *vta_tex_load_own(const char *path, void **handle, int frames, int *w, int *h);
void vta_own_free(void *handle);
unsigned vta_png_pixels(const char *path);
int vta_own_take_short(void);
typedef struct vta_video vta_video;
vta_video *vta_video_open(const char *path, void **texs, void **own, int *w_out, int *h_out);
vta_video *vta_video_open_png(const char *first, int w, int h, int frames, float fps, void **texs, void **own, int *w_out, int *h_out);
vta_video *vta_video_open_wave(const vta_wavefx *g, void **texs, void **own, int *w_out, int *h_out);
int vta_video_stopping(vta_video *v);
int vta_video_dead(vta_video *v);
int vta_video_pictures(int w, int h, int count, void **handle, void **texs, void **pals);
unsigned char *vta_tex_pixels(void *tex);
int vta_loader_add(void *owner, int tag, const char *path, unsigned char *pix, int pitch, unsigned char *pal, int w, int h);
int vta_loader_thumb(void *owner, int tag, const char *path, unsigned char *pix, int pitch, unsigned char *pal, int tw, int th);
int vta_loader_header(void *owner, const char *path);
int vta_loader_header_result(int idx, void *owner, int *w, int *h);
int vta_loader_poll(void *owner, int *first_failed);
void vta_loader_forget(void *owner);
void vta_video_close(vta_video *v);
int vta_video_frame(vta_video *v, float t);
int vta_video_frame_in(vta_video *v, int sec, float t);
int vta_video_sections(const vta_video *v);
int vta_video_section_empty(const vta_video *v, int sec);
float vta_video_own_len(const vta_video *v);
float vta_video_section_start(const vta_video *v, int sec);
int vta_video_section_at(const vta_video *v, float song);
const vta_star *vta_video_stars(vta_video *v);
int vta_video_morph(vta_video *v, const vta_wavefx *g, float secs);
typedef struct vta_layered vta_layered;
vta_layered *vta_layered_open(const char *path, void **own);
void vta_layered_close(vta_layered *L, int free_memory);
void vta_layered_note(vta_layered *L);
void vta_vtl_log(const char *text);
int vta_layered_shown(const vta_layered *L);
void *vta_layered_first(const vta_layered *L);
void vta_layered_size(const vta_layered *L, int *w, int *h);
int vta_layered_layers(const vta_layered *L);
int vta_layered_sections(const vta_layered *L);
float vta_layered_own_len(const vta_layered *L);
int vta_layered_section_empty(const vta_layered *L, int sec);
int vta_layered_section_at(const vta_layered *L, float song);
float vta_layered_section_start(const vta_layered *L, int sec);
float vta_layered_step(const vta_layered *L, int sec, float t);
int vta_layered_at(const vta_layered *L, int l, float s, void **tex, float *x, float *y, float *w, float *h);
static vta_layered *lay[MAX_EFFECTS]; /* layered videos (.vtl): every picture held, layers as sprites */
int vta_fx_bg_order(int kind, int sub);
void vta_fx_bg_follow(void);
int vta_fx_bg_raise(int kind, int sub);
void vta_picture_tick(int (*hides)(int), void *ref);
/* m_hideImage: 1 = the old way (black cover + the wave layer in front of the picture, 0.16c-0.17f;
 * it covered the LiveArea), 0 = the picture made see-through (0.17g) */
#define HIDE_BY_COVER 0
#define VID_PICS 3
void vta_fx_sprite_set_wh(void *sp, float x, float y, float w, float h, float rot, const float rgb[3], float a);

#define FX_PNG_MAX       (64 * 1024) /* bytes, per picture file */
#define FX_MAKE_PER_FRAME 8          /* sprites made per frame at most */
#define FX_PREWARM_MAX   8.0f        /* seconds simulated when a page comes into view */

typedef struct {
	float x, y, vx, vy, age, life, size, rot, spin;
	unsigned char alive, shown;
} particle;

typedef struct slot_state {
	void *inner;   /* the page widget's inner (NULL = free); unused for wave-layer slots */
	int bg;        /* 1: a wave-layer slot (attach="background" effects) */
	int page;
	int seen;
	int nfx;
	int fx[FX_PER_ENTRY];                  /* indices into the theme's effects */
	float carry[FX_PER_ENTRY];             /* spawn accumulator */
	particle p[FX_PER_ENTRY][FX_MAX_SPRITES];
	int textured;                          /* sprites given this page's pictures */
	signed char cur_frame[FX_PER_ENTRY];   /* animated effects: the frame the sprites show */
	float fade;                            /* 0..1: the whole page's effects fade with the wave */
	int parked;                            /* faded out off its page: no particles, no pictures held */
	float tt[FX_PER_ENTRY];                /* track effects: time on their timeline (seconds) */
	int held;                              /* fading out off its page: its WaveRenders hold still */
	int full;                              /* effects (bits by j) shown at full strength, not faded:
	                                        * a WaveRender + sky taken over from the old page (morph) */
	int gone;                              /* effects handed to the new page's slot: not drawn here */
	int gone_hid;                          /* ...and their sprites already hidden */
	int gone_wait;                         /* frames before hiding them (the new slot's are up by then) */
	float load_wait;                       /* seconds waited for its pictures before fading in */
	int star_tex;                          /* WaveRender sharp specks (bits by j): their sprites have the dot */
	unsigned long long star_off[FX_PER_ENTRY]; /* ...and which are hidden already (bit m; no Paf calls) */
	struct slot_state *over;               /* held: the new page's slot fading in over it */
	int hold_full;                         /* wave layer, no dip: stays at full until the new page is in */
	float hold_t;                          /* at this clock time (one renderer at a time: no lag) */
	void *ltex[FX_PER_ENTRY][FX_MAX_SPRITES]; /* layered videos: the picture each sprite was given */
} slot_state;

static const vta_theme *T;
static float song_now = -1.0f; /* the theme music's position this frame (seconds; -1: none playing) */

/* A song-timed effect's strength: in its from..to window (fading SONG_FADE in and out), else 0;
 * 1 when it isn't song-timed or no music plays (then it runs on its own clock). */
static float song_alpha(const vta_effect *e) {
	if (!e->song_clock || song_now < 0.0f)
		return 1.0f;
	float k = clamp01((song_now - e->song_from) / SONG_FADE);
	if (e->song_to >= 0.0f) {
		float out = clamp01((e->song_to - song_now) / SONG_FADE);
		k = out < k ? out : k;
	}
	return k;
}

/* An effect's strength in its slot: the slot's fade, or full for one taken over by a morph
 * (times its song window, for song-timed ones). */
static int video_gap(const slot_state *s, int j);
static float jfade(const slot_state *s, int j) {
	if (video_gap(s, j))
		return 0.0f; /* a video in a gap of its timing: nothing shows */
	return ((s->full >> j) & 1 ? 1.0f : s->fade) * song_alpha(&T->effects[s->fx[j]]);
}
static void *tex[MAX_EFFECTS];
static int tex_state[MAX_EFFECTS]; /* 0 not tried, 1 loaded, -1 failed */
static void *tex_own[MAX_EFFECTS];  /* big pictures: their own memory (freed with the picture) */
static void *ftex[MAX_EFFECTS][FX_FRAMES]; /* animated effects: every frame (ftex[i][0] == tex[i]) */
static int tex_frames[MAX_EFFECTS];  /* frames loaded (animated effects; 0 otherwise) */
static vta_video *vid[MAX_EFFECTS];  /* video effects (.vtv): their stream; ftex holds its pictures */

static unsigned int tex_retry_us[MAX_EFFECTS]; /* a load that lacked memory: try again from then */
static unsigned char tex_tries[MAX_EFFECTS];    /* such tries in a row (a file that never loads stops) */
#define TEX_TRIES 50                            /* ~10 s of tries, 0.2 s apart */
static unsigned int room_until;      /* a page waits for memory: free old pages' pictures quickly */
#define ROOM_WAIT_US  1500000
#define RETRY_US      200000
#define TEX_FREE_FAST_US 100000
static int loads_this_frame;          /* picture loads run on SceShell's thread: one a frame */
/* 8-bit PNGs: the size is read and the pixels decoded by the background loader (video.c), so
 * SceShell's thread only makes empty pictures (0.11e: Paf decoding the sky took ~100 ms there) */
static int hdr_job[MAX_EFFECTS];      /* header read queued: job + 1 */
static int hdr_done[MAX_EFFECTS];     /* size known: hdr_w/h (w 0: not an 8-bit PNG, Paf loads it) */
static int hdr_w[MAX_EFFECTS], hdr_h[MAX_EFFECTS];
static int tex_loading[MAX_EFFECTS];  /* pictures still being decoded in the background */
static unsigned int tex_idle_us[MAX_EFFECTS]; /* when a loaded picture stopped being needed (0 = needed) */
#define TEX_FREE_AFTER_US 500000      /* frames in flight may still draw it: wait a little */
static void *placeholder;
static slot_state S[FX_SLOTS];
static slot_state B[2][2]; /* wave layers [kind-1]: 1 in front of the page image, 2 behind it;
                             * each the current page's effects + the old one fading out */
static int has_bg[2];   /* the theme has background effects of that kind */
static int registered;
static unsigned int last_us, rng = 0x9E3779B9u;

static int cur_page;             /* the page the wave was last switched for (0 = unknown) */
static const vta_music *MU;      /* the music this frame (music.c) */
static void icons_follow_music(const fx_slot *sl, int n, int reset);

/* Music value of a band (MB_* + 1; 0 = none -> 0). */
static float mval_for(int what, int band) {
	return band && MU && vta_music_on(what) ? music_band(MU, band - 1) : 0.0f;
}
static float mval(int band) { /* effects */
	return mval_for(VTA_MUSIC_EFFECTS, band);
}
/* What changes size with the music follows it smoothed: the raw values step unevenly from frame
 * to frame (the music thread's passes aren't in step with the frames) and rise at once, which on a
 * size shows as jitter (user, 2026-12-22). Smoothed: rises over ~55 ms, settles over ~140 ms, once
 * a frame (music_smooth); the same in the app's simulator. Colour and brightness stay sharp. */
#define SMOOTH_BANDS (MB_BAR0 + MUSIC_BARS)
static float smooth_v[SMOOTH_BANDS];
static void music_smooth(float dt) {
	for (int b = 0; b < SMOOTH_BANDS; b++) {
		float v = MU ? music_band(MU, b) : 0.0f, c = smooth_v[b];
		smooth_v[b] = c + (v - c) * clamp01(dt * (v > c ? 18.0f : 7.0f));
	}
}
static float mval_smooth(int what, int band) {
	return band && band <= SMOOTH_BANDS && MU && vta_music_on(what) ? smooth_v[band - 1] : 0.0f;
}
/* pulse="band size alpha": size and alpha multipliers for this frame. */
static float pulse_size(const vta_effect *e) {
	return e->pulse_band ? 1.0f + e->pulse_size * mval_smooth(VTA_MUSIC_EFFECTS, e->pulse_band) : 1.0f;
}
static float pulse_alpha(const vta_effect *e) {
	if (!e->pulse_band)
		return 1.0f;
	float a = 1.0f - e->pulse_alpha + e->pulse_alpha * mval_smooth(VTA_MUSIC_EFFECTS, e->pulse_band); /* smoothed: no flicker */
	return a < 0.0f ? 0.0f : a;
}
/* Our own wave (WaveRender) and the stock wave never show together (user rule): ours is only
 * drawn while the stock wave is confirmed off, fading in over WR_FADE once it is, and gone at once
 * when the stock wave comes back (or its state can't be read). */
#define WR_FADE 0.3f
static float wr_gate;
static void wr_gate_update(float dt) {
	if (paf_wave_enabled() != 0) {
		wr_gate = 0.0f;
		return;
	}
	wr_gate += dt / WR_FADE;
	wr_gate = wr_gate > 1.0f ? 1.0f : wr_gate;
}

static float clock_s;             /* the theme's clock: track effects with prewarm run on it */

/* The time a video's sections are on: the song's (-1: no music playing), or, timed on its own
 * clock, its own time round its length. */
static float video_time(const slot_state *s, int j, vta_video *v) {
	float len = vta_video_own_len(v);
	if (len <= 0.0f)
		return song_now;
	const vta_effect *e = &T->effects[s->fx[j]];
	float now = e->kind == 1 ? s->tt[j] : clock_s;
	if (now < 0.0f)
		now = 0.0f;
	return now - len * (float)(int)(now / len);
}

/* The same for a layered video (its own length, else the song's). */
static float layered_time(const slot_state *s, int j, const vta_layered *L) {
	float len = vta_layered_own_len(L);
	if (len <= 0.0f)
		return song_now;
	const vta_effect *e = &T->effects[s->fx[j]];
	float now = e->kind == 1 ? s->tt[j] : clock_s;
	if (now < 0.0f)
		now = 0.0f;
	return now - len * (float)(int)(now / len);
}

/* A video with its own sections, while its time is between them or in an empty one: nothing
 * shows, and no frame is read. */
static int video_gap(const slot_state *s, int j) {
	const vta_layered *L = lay[s->fx[j]];
	if (L) {
		if (!vta_layered_sections(L))
			return 0;
		float t = layered_time(s, j, L);
		if (t < 0.0f)
			return 0;
		int k = vta_layered_section_at(L, t);
		return k < 0 || vta_layered_section_empty(L, k);
	}
	vta_video *v = vid[s->fx[j]];
	if (!v || !vta_video_sections(v))
		return 0;
	float t = video_time(s, j, v);
	if (t < 0.0f)
		return 0;
	int k = vta_video_section_at(v, t);
	return k < 0 || vta_video_section_empty(v, k);
}
static int song_timed;            /* the theme has song-timed effects (clock="song") */
static float fade_secs = 1.0f;    /* that switch's fade time */

/* The page band on the screen (below the 32 px status bar); particles fade out near its edges so
 * nothing spills into the next page while scrolling. */
#define PAGE_TOP    32.0f
#define PAGE_BOTTOM 544.0f
#define EDGE_FADE   24.0f

/* ------------------------------------------------------------------ maths */

static float frand(void) {
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return (float)(rng >> 8) / 16777216.0f;
}

static float in_range(const float r[2]) {
	return r[0] + (r[1] - r[0]) * frand();
}

#define DEG 0.017453293f

/* ------------------------------------------------------------- pictures */

static void *placeholder_tex(void) {
	if (!placeholder) {
		static const unsigned int px[16] = {0}; /* 4x4, fully transparent */
		placeholder = vta_tex_create(4, 4, NULL);
		if (placeholder)
			vta_tex_copy(placeholder, px, 4);
	}
	return placeholder;
}

/* A sharp speck: 8x8 drawn 8 pixels wide on whole pixels (one texel each, nothing smeared): a solid
 * 2x2 core and a soft glow round it (the PS3's glare on its bright glints; faint while it's dim). */
static void *star_tex(void) {
	static void *dot;
	if (!dot) {
		static unsigned int px[64];
		for (int y = 0; y < 8; y++)
			for (int x = 0; x < 8; x++) {
				float dx = (float)x - 3.5f, dy = (float)y - 3.5f, d = __builtin_sqrtf(dx * dx + dy * dy);
				float h = d < 0.8f ? 1.0f : d > 4.0f ? 0.0f : 0.5f * (1.0f - (d - 0.7f) / 3.3f) * (1.0f - (d - 0.7f) / 3.3f);
				px[y * 8 + x] = 0x00FFFFFFu | ((unsigned)(h * 255.0f) << 24); /* R G B A bytes */
			}
		dot = vta_tex_create(8, 8, NULL);
		if (dot)
			vta_tex_copy(dot, px, 8);
	}
	return dot;
}

/* DDS / GXT pictures (stored GPU formats) are the big ones: backdrops, patterns. */
static int is_video(const char *name) {
	int n = sceClibStrnlen(name, 64);
	const char *e = name + n - 4;
	return n > 4 && e[0] == '.' && (e[1] | 32) == 'v' && (e[2] | 32) == 't' && (e[3] | 32) == 'v';
}

static int is_layered(const char *name) {
	int n = sceClibStrnlen(name, 64);
	const char *e = name + n - 4;
	return n > 4 && e[0] == '.' && (e[1] | 32) == 'v' && (e[2] | 32) == 't' && (e[3] | 32) == 'l';
}

static int is_big_format(const char *name) {
	int n = sceClibStrnlen(name, 64);
	if (n < 4)
		return 0;
	const char *e = name + n - 4;
	int dds = (e[1] | 32) == 'd' && (e[2] | 32) == 'd' && (e[3] | 32) == 's';
	int gxt = (e[1] | 32) == 'g' && (e[2] | 32) == 'x' && (e[3] | 32) == 't';
	return e[0] == '.' && (dds || gxt);
}

/* Drops effect i's hold on its picture. A big picture's own memory is freed only when nothing
 * else holds the picture (another effect sharing it, or a sprite still showing it): until then
 * this returns 0 and the picture stays (tried again later). 1 when dropped. */
static int drop_picture(int i, int force) {
	if (tex_state[i] != 1)
		return 1;
	if (lay[i]) { /* a layered video: all its pictures in one block, never shared */
		int shown = vta_layered_shown(lay[i]);
		if (shown && !force)
			return 0; /* a sprite still shows one of its pictures */
		tex_loading[i] = 0;
		vta_layered_close(lay[i], !shown); /* the loader stops before the pictures go */
		lay[i] = NULL;
		tex[i] = NULL;
		tex_own[i] = NULL;
		tex_frames[i] = 0;
		tex_state[i] = 0;
		return 1;
	}
	if (tex_frames[i] > 0) { /* an animation: never shared, all frames in one block */
		int shown = 0;
		for (int f = 0; f < tex_frames[i]; f++)
			shown |= vta_tex_refs(ftex[i][f]) != 1;
		if (shown && !force)
			return 0; /* a sprite still shows a frame */
		if (vid[i] && !force && !vta_video_stopping(vid[i]))
			return 0; /* its reader is finishing a frame: closed next time, no wait here */
		tex_loading[i] = 0;
		if (vid[i]) {
			vta_video_close(vid[i]); /* its reader stops before the pictures go */
			vid[i] = NULL;
		}
		for (int f = 0; f < tex_frames[i]; f++) {
			vta_tex_release(ftex[i][f]);
			ftex[i][f] = NULL;
		}
		if (!shown && tex_own[i])
			vta_own_free(tex_own[i]);
		tex[i] = NULL;
		tex_own[i] = NULL;
		tex_frames[i] = 0;
		tex_state[i] = 0;
		return 1;
	}
	int sharers = 0;
	for (int j = 0; j < T->effect_count; j++)
		sharers += j != i && tex_state[j] == 1 && tex[j] == tex[i];
	void *own = tex_own[i];
	if (own && !sharers && vta_tex_refs(tex[i]) != 1 && !force)
		return 0; /* a sprite still shows it: its memory can't go yet */
	tex_loading[i] = 0;
	int refs = vta_tex_release(tex[i]);
	if (own && !sharers && refs == 1)
		vta_own_free(own);
	for (int j = 0; j < T->effect_count; j++)
		if (j != i && tex[j] == tex[i])
			tex_own[j] = own; /* the remaining sharer frees the memory */
	tex[i] = NULL;
	tex_own[i] = NULL;
	tex_state[i] = 0;
	return 1;
}

/* The file name of frame k: the number just before the extension counts up, keeping its width
 * (pulse_00.png -> pulse_07.png). 0 if the name has no number there. */
int vta_frame_path(const char *first, int k, char *out, int size) {
	int n = sceClibStrnlen(first, size - 1);
	int dot = n;
	while (dot > 0 && first[dot - 1] != '.' && first[dot - 1] != '/')
		dot--;
	if (dot == 0 || first[dot - 1] != '.')
		dot = n + 1; /* no extension */
	dot--;
	int d = dot;
	while (d > 0 && first[d - 1] >= '0' && first[d - 1] <= '9')
		d--;
	int width = dot - d;
	if (width == 0 || width > 6)
		return 0;
	int num = 0;
	for (int c = d; c < dot; c++)
		num = num * 10 + (first[c] - '0');
	num += k;
	char digits[12];
	int dn = 0;
	do {
		digits[dn++] = (char)('0' + num % 10);
		num /= 10;
	} while (num && dn < 11);
	while (dn < width && dn < 11)
		digits[dn++] = '0';
	if (d + dn + (n - dot) >= size)
		return 0;
	sceClibMemcpy(out, first, d);
	for (int c = 0; c < dn; c++)
		out[d + c] = digits[dn - 1 - c];
	sceClibMemcpy(out + d + dn, first + dot, n - dot);
	out[d + dn + (n - dot)] = 0;
	return 1;
}

/* Loads an animated effect's frames into one block of the plugin's own memory. Stops at the
 * first missing frame (the frames before it still play). */
static void load_frames(int i, const char *first_path) {
	const vta_effect *e = &T->effects[i];
	int w = 0, h = 0, k = 0;
	for (; k < e->frames; k++) {
		char path[PATH_LEN + 80];
		if (k == 0)
			sceClibSnprintf(path, sizeof(path), "%s", first_path);
		else if (!vta_frame_path(first_path, k, path, sizeof(path))) {
			break;
		}
		int fw = 0, fh = 0;
		void *t = vta_tex_load_own(path, &tex_own[i], e->frames, &fw, &fh);
		if (!t)
			break;
		if (k && (fw != w || fh != h)) {
			vta_tex_release(t);
			break;
		}
		w = fw, h = fh;
		ftex[i][k] = t;
	}
	if (k == 0 && tex_own[i]) {
		vta_own_free(tex_own[i]);
		tex_own[i] = NULL;
	}
	tex_frames[i] = k;
	tex[i] = k ? ftex[i][0] : NULL;
}

/* The frame an animated effect shows at time t (seconds). */
static int frame_at(int i, float t) {
	int n = tex_frames[i];
	if (n <= 1)
		return 0;
	int f = (int)(t * T->effects[i].fps);
	if (f < 0)
		f = 0;
	if (T->effects[i].frame_pingpong) {
		int period = 2 * n - 2;
		f %= period;
		return f < n ? f : period - f;
	}
	return f % n;
}

/* After a load: loaded, or failed for good (a bad or missing file), or failed for lack of memory
 * (tried again shortly; meanwhile other pages' pictures are freed quickly). 2026-12-09: a page
 * reached while the last page's video still held its memory lost its stars and clouds for good. */
static void settle(int i) {
	unsigned int now = sceKernelGetProcessTimeLow();
	if (tex[i]) {
		tex_state[i] = 1;
		tex_retry_us[i] = 0;
		tex_tries[i] = 0;
		return;
	}
	if (vta_own_take_short() && tex_tries[i] < TEX_TRIES) {
		tex_tries[i]++;
		tex_state[i] = 0;
		tex_retry_us[i] = (now + RETRY_US) | 1;
		room_until = (now + ROOM_WAIT_US) | 1;
		return;
	}
	tex_state[i] = -1;
}

static int room_wanted(void) {
	return room_until && (int)(sceKernelGetProcessTimeLow() - room_until) < 0;
}

/* Empty 8-bit pictures (frames of them) in memory of the plugin's own, filled by the background
 * loader; they show once decoded (their palettes are clear until then). */
static void load_async(int i, const char *path) {
	const vta_effect *e = &T->effects[i];
	int w = hdr_w[i], h = hdr_h[i], frames = e->frames > 1 ? e->frames : 1;
	void *pals[FX_FRAMES];
	for (int k = 0; k < FX_FRAMES; k++)
		ftex[i][k] = NULL;
	if (vta_video_pictures(w, h, frames, &tex_own[i], ftex[i], pals) < 0) {
		tex[i] = NULL;
		tex_own[i] = NULL;
		return; /* short of memory: settle() tries again */
	}
	int k = 0;
	for (; k < frames; k++) {
		char pk[PATH_LEN + 80];
		if (k == 0)
			sceClibSnprintf(pk, sizeof(pk), "%s", path);
		else if (!vta_frame_path(path, k, pk, sizeof(pk))) {
			break;
		}
		unsigned char *pix = vta_tex_pixels(ftex[i][k]);
		if (!pix || vta_loader_add(tex_own[i], k, pk, pix, w, (unsigned char *)pals[k], w, h) < 0)
			break;
	}
	if (k == 0) {
		for (int f = 0; f < frames; f++)
			if (ftex[i][f])
				vta_tex_release(ftex[i][f]), ftex[i][f] = NULL;
		vta_own_free(tex_own[i]);
		tex_own[i] = NULL;
		tex[i] = NULL;
		return;
	}
	for (int f = k; f < frames; f++)
		vta_tex_release(ftex[i][f]), ftex[i][f] = NULL;
	tex_frames[i] = frames > 1 ? k : 0;
	tex[i] = ftex[i][0];
	tex_loading[i] = 1;
}

/* A WaveRender's sky (<Sky>): an 8x64 gradient (topmenu's pool: ~2 KB) stretched over its area;
 * brighter with its music band (the pixels copied in again only when that changes). */
#define SKY_W 16 /* wide enough for a round glow (stretched smoothly) */
#define SKY_H 64
static float sky_k[MAX_EFFECTS];
/* sky morph: the colours blend from another sky's (as last shown) over the switch */
static vta_skyfx sky_cur[MAX_EFFECTS];  /* what each sky last showed */
static int sky_cur_ok[MAX_EFFECTS];
static vta_skyfx sky_from[MAX_EFFECTS];
static float sky_t0[MAX_EFFECTS], sky_secs[MAX_EFFECTS];
static int sky_mo[MAX_EFFECTS];
static const vta_skyfx *sky_params(int i, vta_skyfx *tmp) {
	const vta_skyfx *to = &T->effects[i].sky;
	if (!sky_mo[i])
		return to;
	float u = (clock_s - sky_t0[i]) / sky_secs[i];
	if (u >= 1.0f || u < 0.0f) {
		sky_mo[i] = 0;
		return to;
	}
	u = u * u * (3.0f - 2.0f * u);
	*tmp = *to;
	for (int n = 0; n < 3; n++) {
		tmp->top[n] = sky_from[i].top[n] + (to->top[n] - sky_from[i].top[n]) * u;
		tmp->horizon[n] = sky_from[i].horizon[n] + (to->horizon[n] - sky_from[i].horizon[n]) * u;
		tmp->bottom[n] = sky_from[i].bottom[n] + (to->bottom[n] - sky_from[i].bottom[n]) * u;
	}
	tmp->at = sky_from[i].at + (to->at - sky_from[i].at) * u;
	for (int g = 0; g < 2; g++)
		for (int n = 0; n < 6; n++)
			tmp->glow[g][n] = sky_from[i].glow[g][n] + (to->glow[g][n] - sky_from[i].glow[g][n]) * u;
	return tmp;
}
static int sky_fill(int i, float k) {
	static unsigned int px[SKY_W * SKY_H];
	vta_skyfx tmp;
	const vta_skyfx *y = sky_params(i, &tmp);
	sky_cur[i] = *y;
	sky_cur_ok[i] = 1;
	for (int r = 0; r < SKY_H; r++) {
		float f = (float)r / (float)(SKY_H - 1);
		for (int q = 0; q < SKY_W; q++) {
			float c[3];
			vta_sky_at(y, ((float)q + 0.5f) / (float)SKY_W, f, c);
			unsigned int p = (unsigned int)(clamp01(c[0] * k) * 255.0f) | (unsigned int)(clamp01(c[1] * k) * 255.0f) << 8 |
			                 (unsigned int)(clamp01(c[2] * k) * 255.0f) << 16 | 0xFF000000u;
			px[r * SKY_W + q] = p;
		}
	}
	sky_k[i] = k;
	return vta_tex_copy(tex[i], px, SKY_W);
}
static void sky_music(int i) {
	const vta_skyfx *y = &T->effects[i].sky;
	if (sky_mo[i] && tex[i]) { /* morphing: new colours every frame */
		sky_fill(i, y->band ? 1.0f + y->amt * mval(y->band) : 1.0f);
		return;
	}
	if (!y->band || !tex[i])
		return;
	float k = 1.0f + y->amt * mval(y->band);
	if (k - sky_k[i] > 0.02f || sky_k[i] - k > 0.02f)
		sky_fill(i, k);
}

static void *effect_tex(int i) {
	if (tex_state[i] == 1 && vid[i] && vta_video_dead(vid[i]))
		drop_picture(i, 1); /* its reader stopped for good: open it again */
	if (tex_state[i] == 1 && tex_loading[i]) {
		int failed = -1;
		if (vta_loader_poll(tex_own[i], &failed) == 0)
			tex_loading[i] = 0;
		if (failed >= 0 && tex_frames[i] > 1 && failed < tex_frames[i])
			tex_frames[i] = failed > 1 ? failed : 1; /* the frames before the broken one play */
	}
	if (tex_state[i] == 0 && tex_retry_us[i] && (int)(sceKernelGetProcessTimeLow() - tex_retry_us[i]) < 0)
		return NULL; /* waiting for memory */
	if (tex_state[i] == 0)
		vta_own_take_short(); /* a fresh attempt */
	if (tex_state[i] == 0 && T->effects[i].sky.on) {
		tex_own[i] = NULL;
		tex_frames[i] = 0;
		tex[i] = vta_tex_create(SKY_W, SKY_H, NULL);
		if (tex[i] && sky_fill(i, 1.0f) < 0) {
			vta_tex_release(tex[i]);
			tex[i] = NULL;
		}
		settle(i);
		return tex_state[i] == 1 ? tex[i] : NULL;
	}
	if (tex_state[i] == 0) {
		/* another effect with the same picture file already loaded: share it (one more reference) */
		for (int j = 0; j < T->effect_count; j++)
			if (j != i && tex_state[j] == 1 && !T->effects[i].sky.on && !T->effects[j].sky.on && T->effects[i].frames <= 1 && T->effects[j].frames <= 1 && !vid[i] && !vid[j] &&
			    !lay[i] && !lay[j] && !is_layered(T->effects[i].image) &&
			    !T->effects[i].stream && !T->effects[j].stream &&
			    sceClibStrcmp(T->effects[j].image, T->effects[i].image) == 0) {
				vta_tex_add_ref(tex[j]);
				tex[i] = tex[j];
				tex_own[i] = tex_own[j];
				tex_state[i] = 1;
				return tex[i];
			}
		char path[PATH_LEN + 80];
		sceClibSnprintf(path, sizeof(path), "%s/%s", vta_theme_dir(), T->effects[i].image);
		/* a PNG's size first, read in the background (no file opened on SceShell's thread) */
		if (!hdr_done[i] && !T->effects[i].wr.on && !is_video(T->effects[i].image) && !is_layered(T->effects[i].image) &&
		    !is_big_format(T->effects[i].image)) {
			int hw = 0, hh = 0;
			if (!hdr_job[i]) {
				int k = vta_loader_header(&tex_state[i], path);
				if (k >= 0) {
					hdr_job[i] = k + 1;
					return NULL;
				}
				hdr_done[i] = 1; /* no loader: Paf loads it here as before */
			} else {
				int r = vta_loader_header_result(hdr_job[i] - 1, &tex_state[i], &hw, &hh);
				if (r == 0)
					return NULL;
				hdr_job[i] = 0;
				hdr_done[i] = 1;
				if (r > 0)
					hdr_w[i] = hw, hdr_h[i] = hh;
				else if (hw != -1) {
					tex_state[i] = -1;
					return NULL;
				}
			}
		}
		/* one load a frame: a page with several big pictures loads them over a few frames instead of
		 * stalling the home screen once for all of them (0.11d: 2 <-> 3 hitched) */
		if (loads_this_frame)
			return NULL;
		loads_this_frame++;
		int w = 0, h = 0;
		tex_own[i] = NULL;
		tex_frames[i] = 0;
		if (is_layered(T->effects[i].image)) {
			/* a layered video: its set-up read here, its pictures filled by the loader */
			lay[i] = vta_layered_open(path, &tex_own[i]);
			if (!lay[i] && tex_tries[i] == 0) {
				char note[100];
				sceClibSnprintf(note, sizeof(note), "effect %d: %s not opened (own memory short: %d)", T->effects[i].id,
				                T->effects[i].image, vta_own_take_short());
				vta_vtl_log(note);
				vta_own_note_short(); /* (put back: settle reads it) */
			}
			tex[i] = lay[i] ? vta_layered_first(lay[i]) : NULL;
			tex_loading[i] = lay[i] != NULL;
			settle(i);
			return tex[i];
		}
		if (T->effects[i].stream && hdr_w[i] <= 0) {
			tex_state[i] = -1;
			return NULL;
		}
		/* 8-bit PNGs over 96x96, and animations: decoded in the background (rows w bytes apart: widths
		 * a multiple of 16; others Paf loads here) */
		int frames = T->effects[i].frames > 1 ? T->effects[i].frames : 1;
		if (!T->effects[i].wr.on && !T->effects[i].stream && hdr_w[i] > 0 && hdr_w[i] % 16 == 0 && hdr_w[i] <= 1024 && frames <= FX_FRAMES &&
		    (frames > 1 || hdr_w[i] * hdr_h[i] > 96 * 96)) {
			load_async(i, path);
			settle(i);
			return tex_state[i] == 1 ? tex[i] : NULL;
		}
		if (is_video(T->effects[i].image) || T->effects[i].stream || T->effects[i].wr.on) {
			vid[i] = T->effects[i].wr.on   ? vta_video_open_wave(&T->effects[i].wr, ftex[i], &tex_own[i], &w, &h)
			         : T->effects[i].stream ? vta_video_open_png(path, hdr_w[i], hdr_h[i], T->effects[i].frames, T->effects[i].fps, ftex[i], &tex_own[i], &w, &h)
			                                : vta_video_open(path, ftex[i], &tex_own[i], &w, &h);
			if (vid[i]) {
				tex_frames[i] = VID_PICS;
				tex[i] = ftex[i][0];
			} else {
				for (int k = 0; k < VID_PICS; k++)
					if (ftex[i][k]) {
						vta_tex_release(ftex[i][k]);
						ftex[i][k] = NULL;
					}
				if (tex_own[i])
					vta_own_free(tex_own[i]);
				tex_own[i] = NULL;
				tex[i] = NULL;
			}
			settle(i);
			return tex[i];
		}
		if (T->effects[i].frames > 1) {
			load_frames(i, path);
			settle(i);
			return tex[i];
		}
		/* big: DDS/GXT, or a PNG over 96x96 (topmenu's pool has ~90 KB free) -> memory of its own */
		if (is_big_format(T->effects[i].image) || vta_png_pixels(path) > 96 * 96)
			tex[i] = vta_tex_load_own(path, &tex_own[i], 1, &w, &h); /* DDS/GXT: memory of its own */
		else
			tex[i] = vta_tex_load_png(path, FX_PNG_MAX, &w, &h); /* small: topmenu's picture pool */
		settle(i);
	}
	return tex_state[i] == 1 ? tex[i] : NULL;
}

/* -------------------------------------------------------------- particles */

static void spawn(const vta_effect *e, particle *q) {
	q->x = e->area[0] + e->area[2] * frand();
	q->y = e->area[1] + e->area[3] * frand();
	float a = in_range(e->angle) * DEG, s = in_range(e->speed);
	q->vx = vta_cosf(a) * s;
	q->vy = -vta_sinf(a) * s; /* screen y points down, 90 degrees = up */
	q->age = 0.0f;
	q->life = in_range(e->life);
	q->size = in_range(e->size);
	q->rot = frand() * 360.0f * DEG;
	q->spin = in_range(e->spin) * DEG;
	q->alive = 1;
}

/* fading_in: the page is fading in now (effects with start="afterFade" hold still). */
static void step(slot_state *s, float dt, int fading_in) {
	for (int j = 0; j < s->nfx; j++) {
		const vta_effect *e = &T->effects[s->fx[j]];
		int on_song = e->song_clock && song_now >= 0.0f;
		if (fading_in && e->start_after && !on_song)
			continue;
		if (e->kind >= 1) {
			/* tracks, bars: just their timeline (song-timed: the music's, so it goes back with
			 * the music at its loop point) */
			s->tt[j] = on_song ? song_now - e->song_from : s->tt[j] + dt;
			continue;
		}
		particle *p = s->p[j];
		for (int k = 0; k < e->max; k++) {
			particle *q = &p[k];
			if (!q->alive)
				continue;
			q->vx += e->gravity[0] * dt;
			q->vy += e->gravity[1] * dt;
			q->x += q->vx * dt;
			q->y += q->vy * dt;
			q->rot += q->spin * dt;
			q->age += dt;
			float m = q->size * 2.0f + 64.0f; /* well off the screen: free the sprite early */
			if (q->age >= q->life || q->y > 544.0f + m || q->y < -m - 256.0f || q->x < -m - 256.0f ||
			    q->x > 960.0f + m + 256.0f)
				q->alive = 0;
		}
		/* (song-timed: new ones only inside its window; those out finish their lives) */
		if (!on_song || song_alpha(e) > 0.0f)
			s->carry[j] += e->rate * (e->rate_band ? 1.0f + e->rate_amt * mval(e->rate_band) : 1.0f) * dt;
		for (int k = 0; k < e->max && s->carry[j] >= 1.0f; k++)
			if (!p[k].alive) {
				spawn(e, &p[k]);
				s->carry[j] -= 1.0f;
			}
		if (s->carry[j] > 1.0f)
			s->carry[j] = 1.0f; /* all particles alive: don't bank spawns */
	}
}

/* Leaving an m_hideImage page for one with a picture: the cover keeps the hidden picture black,
 * so the next page's picture is drawn by us on top (8-bit PNG into our own memory, decoded in the
 * background), fading in with the Vita's cross-fade under it. Once that is done it is hidden and
 * freed. Not 8-bit / no memory: the cover just lets go sooner (3x). */
enum { NP_IDLE, NP_HEADER, NP_DECODING, NP_FAILED };
static struct {
	int state, page, job, w, h;
	void *tex, *own;
	unsigned int free_at; /* hidden: free at this time (frames in flight may still draw it) */
	float a;
} np;
static int np_owner;

static void np_free(void) {
	if (np.state == NP_HEADER || np.state == NP_DECODING)
		vta_loader_forget(&np_owner);
	if (np.tex) {
		vta_fx_bg_next(placeholder_tex(), 0, 0, 0.0f);
		vta_tex_release(np.tex);
	}
	if (np.own)
		vta_own_free(np.own);
	np.tex = np.own = NULL;
	np.state = NP_IDLE;
	np.page = 0;
	np.free_at = 0;
	np.a = 0.0f;
}

/* Each frame. fade: the leaving hidden page's fade (1 -> 0), or -1 when no such page is leaving. */
static void next_picture(float fade, unsigned int now) {
	if (fade < 0.0f || cur_page < 1 || vta_page_hides_image(cur_page)) {
		/* nothing leaving: hold the picture a moment (the Vita's fade may end a little later), then go */
		if (np.tex && np.a > 0.0f && !np.free_at)
			np.free_at = now + 300000;
		if (np.free_at && (int)(now - np.free_at) >= 0) {
			if (np.a > 0.0f) {
				/* fades off the real (sharp) picture under it over ~0.3 s */
				static unsigned int last;
				float d = last && np.a < 1.0f ? (float)(now - last) / 300000.0f : 0.034f;
				last = now;
				np.a -= d;
				if (np.a <= 0.0f) {
					np.a = 0.0f;
					last = 0;
					np.free_at = now + TEX_FREE_AFTER_US;
				}
				vta_fx_bg_next(np.tex, 0, 0, np.a);
			} else {
				np_free();
			}
		} else if (!np.tex && np.state != NP_IDLE && fade < 0.0f) {
			np_free();
		}
		return;
	}
	if (np.page != cur_page) {
		np_free();
		np.page = cur_page;
		const char *f = vta_page_file(cur_page);
		int k = f ? vta_loader_header(&np_owner, f) : -1;
		np.state = k >= 0 ? NP_HEADER : NP_FAILED;
		np.job = k;
	}
	if (np.state == NP_HEADER) {
		int w = 0, h = 0, r = vta_loader_header_result(np.job, &np_owner, &w, &h);
		if (r == 0)
			return;
		const char *f = vta_page_file(cur_page);
		void *pal = NULL;
		/* decoded at half size (~123 KB for a page picture, not ~500: the next page's own pictures
		 * need the memory, 0.17b); shown at full size for the moment it fades in */
		int hw = w / 2, hh = h / 2;
		if (r < 0 || w <= 0 || hw % 16 || w > 1024 || h <= 0 || !f ||
		    vta_video_pictures(hw, hh, 1, &np.own, &np.tex, &pal) < 0) {
			np.tex = np.own = NULL;
			np.state = NP_FAILED;
			return;
		}
		unsigned char *pix = vta_tex_pixels(np.tex);
		if (!pix || vta_loader_thumb(np.own, 0, f, pix, hw, (unsigned char *)pal, hw, hh) < 0) {
			vta_tex_release(np.tex);
			vta_own_free(np.own);
			np.tex = np.own = NULL;
			np.state = NP_FAILED;
			return;
		}
		np.w = w, np.h = h;
		np.state = NP_DECODING; /* clear until decoded (its palette is) */
	}
	if (np.state == NP_DECODING && np.tex) {
		np.free_at = 0;
		/* the Vita's own picture fade is quicker than the switch interval (user, 0.16j: ours looked
		 * slower than 2 -> 3): full at half the interval, eased out */
		float u = 2.0f * (1.0f - fade);
		u = u > 1.0f ? 1.0f : u;
		np.a = 1.0f - (1.0f - u) * (1.0f - u);
		vta_fx_bg_next(np.tex, np.w, np.h, np.a > 0.01f ? np.a : 0.01f);
	}
}


/* ---- morph (user, 2026-12-09: the wave layer never fades out and in, like the Vita's own) ----
 * When the wave layer goes from one page to another and both show a WaveRender of the same
 * picture size and area, the old page's running renderer is handed to the new page's effect and
 * told to become its design over the switch (video.c: wr_blend), and the old page's sky colours
 * blend into the new one's. Both are shown at full strength the whole time: no fade. */
static int slot_find(const slot_state *s, int want_wr, int id, int only_live) {
	for (int j = 0; j < s->nfx; j++) {
		const vta_effect *e = &T->effects[s->fx[j]];
		if (only_live && (s->gone & (1 << j)))
			continue;
		if (want_wr ? e->wr.on : e->id == id)
			return j;
	}
	return -1;
}
static int same_area(const vta_wavefx *a, const vta_wavefx *b) {
	for (int i = 0; i < 4; i++) {
		float d = a->area[i] - b->area[i];
		if (d > 0.5f || d < -0.5f)
			return 0;
	}
	return 1;
}
static void handover(slot_state *from, slot_state *to) {
	if (!from->page || from->parked || from == to)
		return;
	int jf = slot_find(from, 1, 0, 1), jt = slot_find(to, 1, 0, 0);
	if (jf < 0 || jt < 0)
		return;
	int ia = from->fx[jf], ib = to->fx[jt];
	int moved = ia != ib && !vid[ia] && tex_state[ia] != 1 && vid[ib] && tex_state[ib] == 1;
	if (!moved && (!vid[ia] || tex_state[ia] != 1))
		return; /* the old one isn't running: the new one starts as usual */
	if (moved) {
		/* the other wave layer's slots already handed it over (a hidden-picture page shows on both):
		 * only the bits here */
	} else if (ia != ib) {
		if (tex_state[ib] == 1 || !same_area(&T->effects[ia].wr, &T->effects[ib].wr))
			return; /* the new one runs already, or sits elsewhere: they blend as usual */
		if (vta_video_morph(vid[ia], &T->effects[ib].wr, fade_secs) < 0)
			return; /* another picture size */
		/* the renderer and its pictures become the new effect's */
		vid[ib] = vid[ia];
		vid[ia] = NULL;
		for (int f = 0; f < FX_FRAMES; f++) {
			ftex[ib][f] = ftex[ia][f];
			ftex[ia][f] = NULL;
		}
		tex[ib] = tex[ia];
		tex_own[ib] = tex_own[ia];
		tex_frames[ib] = tex_frames[ia];
		tex_loading[ib] = tex_loading[ia];
		tex_state[ib] = 1;
		tex_idle_us[ib] = 0;
		tex[ia] = NULL;
		tex_own[ia] = NULL;
		tex_frames[ia] = tex_loading[ia] = 0;
		tex_state[ia] = 0;
	}
	from->gone |= 1 << jf;
	from->gone_wait = 2;
	from->gone_hid &= ~(1 << jf);
	from->full &= ~(1 << jf);
	to->gone &= ~(1 << jt);
	to->full |= 1 << jt;
	to->textured &= ~(1 << jt);
	to->cur_frame[jt] = -1;
	/* the skies: the new one shows at once, its colours coming from the old one's */
	int sa = T->effects[ia].sky_id, sb = T->effects[ib].sky_id;
	int ka = sa ? slot_find(from, 0, sa, 1) : -1, kb = sb ? slot_find(to, 0, sb, 0) : -1;
	if (ka >= 0 && kb >= 0) {
		int xa = from->fx[ka], xb = to->fx[kb];
		if (xa != xb) {
			sky_from[xb] = sky_cur_ok[xa] ? sky_cur[xa] : T->effects[xa].sky;
			sky_t0[xb] = clock_s;
			sky_secs[xb] = fade_secs;
			sky_mo[xb] = 1;
			if (tex[xb])
				sky_fill(xb, 1.0f);
		}
		from->gone |= 1 << ka;
		from->gone_hid &= ~(1 << ka);
		from->full &= ~(1 << ka);
		to->gone &= ~(1 << kb);
		to->full |= 1 << kb;
		to->textured &= ~(1 << kb);
	}
}

/* The page's effects of one kind (bg 0: page-attached, 1: wave layer), as indices into the
 * theme's list. */
static int page_effects(int page, int bg, int out[FX_PER_ENTRY]) {
	int ids[FX_PER_ENTRY], m = vta_page_effect_ids(page, ids);
	int n = 0, front = HIDE_BY_COVER && vta_page_hides_image(page); /* old m_hideImage: wave layer in front of the image */
	for (int j = 0; j < m; j++)
		for (int i = 0; i < T->effect_count; i++)
			if (T->effects[i].id == ids[j]) {
				int at = front && T->effects[i].attach == 2 ? 1 : T->effects[i].attach;
				/* m_hideImage: also behind the picture (bg 2), where the stock wave is: hidden there on
				 * the home screen, it is what shows behind a LiveArea (the front copy slides away with
				 * the home page). Same pictures, both slots. */
				if (at == bg || (front && bg == 2 && T->effects[i].attach == 2))
					out[n++] = i;
				break;
			}
	return n;
}

/* Effects with prewarm="0" start empty (their particles cleared, hidden on the next draw). */
static void restart_cold(slot_state *s) {
	for (int j = 0; j < s->nfx; j++)
		if (!T->effects[s->fx[j]].prewarm) {
			for (int k = 0; k < FX_MAX_SPRITES; k++)
				s->p[j][k].alive = 0;
			s->carry[j] = 1.0f; /* the first particle comes at once */
			s->tt[j] = 0.0f;   /* a track starts from its first key */
		}
}

static void assign(slot_state *s, void *inner, int page, int bg) {
	sceClibMemset(s, 0, sizeof(*s));
	s->inner = inner;
	s->bg = bg;
	s->page = page;
	s->nfx = page_effects(page, bg, s->fx);
	/* The widget may still show the last page's particles: every sprite gets one hide pass. */
	for (int j = 0; j < FX_PER_ENTRY; j++)
		for (int k = 0; k < FX_MAX_SPRITES; k++)
			s->p[j][k].shown = 1;
	float warm = 0.0f;
	for (int j = 0; j < s->nfx; j++)
		if (T->effects[s->fx[j]].life[1] > warm)
			warm = T->effects[s->fx[j]].life[1];
	if (warm > FX_PREWARM_MAX)
		warm = FX_PREWARM_MAX;
	for (float t = 0.0f; t < warm; t += 0.05f)
		step(s, 0.05f, 0);
	for (int j = 0; j < s->nfx; j++)
		if (T->effects[s->fx[j]].kind == 1)
			s->tt[j] = clock_s; /* prewarm: mid-timeline, as if it had been running */
	restart_cold(s);
}

/* ---------------------------------------------------------------- tracks */

static float wrap(float v, float period) {
	if (period <= 0.0f)
		return 0.0f;
	v -= (float)(int)(v / period) * period;
	return v < 0.0f ? v + period : v;
}

static float ease(int kind, float f) {
	switch (kind) {
	case EASE_IN: return f * f;
	case EASE_OUT: return f * (2.0f - f);
	case EASE_INOUT: return f * f * (3.0f - 2.0f * f);
	case EASE_STEP: return 0.0f;
	default: return f;
	}
}

/* The track at time t (seconds since its start). 0 when nothing shows (not started yet). */
static int track_at(const vta_track *k, float t, int prewarm, vta_key *out) {
	const vta_key *ks = k->keys;
	int n = k->key_count;
	float end = ks[n - 1].t;
	if (t < 0.0f && (k->loop == LOOP_ONCE || !prewarm))
		return 0; /* a later copy that hasn't started yet */
	float u;
	if (n == 1 || end <= 0.0f)
		u = 0.0f;
	else if (k->loop == LOOP_ONCE)
		u = t > end ? end : t;
	else if (k->loop == LOOP_PINGPONG) {
		u = wrap(t, 2.0f * end);
		if (u > end)
			u = 2.0f * end - u;
	} else
		u = wrap(t, end);
	int i = 0;
	while (i + 1 < n && ks[i + 1].t <= u)
		i++;
	if (i + 1 >= n) {
		*out = ks[i];
		return 1;
	}
	const vta_key *a = &ks[i], *b = &ks[i + 1];
	float span_t = b->t - a->t;
	float f = span_t > 0.0f ? ease(a->ease, (u - a->t) / span_t) : 1.0f;
#define LERP(fld) out->fld = a->fld + (b->fld - a->fld) * f
	LERP(x); LERP(y); LERP(w); LERP(h); LERP(rot); LERP(alpha);
	LERP(color[0]); LERP(color[1]); LERP(color[2]);
#undef LERP
	return 1;
}

/* Sprite i of the layer: made (showing t) when missing and the frame's budget allows, given t
 * when the slot's pictures changed. NULL when there is none. */
static void *sprite_for(slot_state *s, int j, void *layer, int i, void *t, int *budget) {
	void *sp = vta_fx_sprite(layer, i, NULL);
	if (!sp && t && *budget > 0) {
		(*budget)--;
		sp = vta_fx_sprite(layer, i, t);
	}
	if (sp && t && !(s->textured & (1 << j)))
		vta_fx_sprite_tex(sp, t);
	return sp;
}

/* A tiling picture (tile="1"): the first track's keys give the tile's size, alpha, colour and
 * place; scroll="vx vy" moves the tiling. As many sprites as it takes to fill the screen with
 * one tile to spare each way (at most FX_MAX_SPRITES: tiles must not be tiny). */
/* 1 when its sprites were given t this frame (0: nothing drawn, e.g. still faded out; the sprites
 * keep whatever picture they had, so the slot must not count it as given: 2026-12-20, a page reusing
 * another page's sprites showed its tiles with the wrong picture for good) */
static int draw_tiled(slot_state *s, int j, const vta_effect *e, void *t, void *layer, int base, int *budget) {
	static const float white[3] = {1, 1, 1};
	vta_key v;
	int on = t && e->track_count && track_at(&e->tracks[0], s->tt[j], e->prewarm, &v);
	float a = on ? v.alpha * jfade(s, j) * pulse_alpha(e) : 0.0f;
	int used = 0, given = 0;
	if (on && a > 0.003f && v.w >= 8.0f && v.h >= 8.0f) {
		int cols = (int)(960.0f / v.w) + 2, rows = (int)(544.0f / v.h) + 2;
		if (cols * rows <= e->max) {
			given = 1;
			float left = wrap(v.x - v.w * 0.5f + e->scroll[0] * s->tt[j], v.w) - v.w;
			float top = wrap(v.y - v.h * 0.5f + e->scroll[1] * s->tt[j], v.h) - v.h;
			for (int r = 0; r < rows; r++)
				for (int c = 0; c < cols; c++) {
					void *sp = sprite_for(s, j, layer, base + used, t, budget);
					if (!sp) {
						used++;
						continue;
					}
					vta_fx_sprite_set_wh(sp, left + c * v.w + v.w * 0.5f, top + r * v.h + v.h * 0.5f, v.w + 0.5f,
					                     v.h + 0.5f, -v.rot * DEG, v.color, a); /* +0.5: no seams */
					s->p[j][used].shown = 1;
					used++;
				}
		}
	}
	for (int k = used; k < e->max; k++) {
		particle *q = &s->p[j][k];
		if (!q->shown)
			continue;
		void *sp = vta_fx_sprite(layer, base + k, NULL);
		if (sp)
			vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
		q->shown = 0;
	}
	return given;
}

/* A music visualizer (kind 2): one stretched picture per bar, the 16 bands spread over them. */
static void draw_bars(slot_state *s, int j, const vta_effect *e, void *t, void *layer, int base, int *budget) {
	int n = e->max;
	float bw = e->bar_area[2] / n, ww = bw * (1.0f - e->bar_gap), H = e->bar_area[3];
	float a = e->bar_alpha * jfade(s, j) * pulse_alpha(e);
	for (int k = 0; k < n; k++) {
		void *sp = sprite_for(s, j, layer, base + k, t, budget);
		if (!sp)
			continue;
		/* this bar's band: the 16 spread over n bars, in between ones blended */
		float pos = ((float)k + 0.5f) * MUSIC_BARS / n - 0.5f;
		int b0 = (int)pos;
		pos = pos < 0.0f ? 0.0f : pos;
		b0 = b0 < 0 ? 0 : b0 > MUSIC_BARS - 1 ? MUSIC_BARS - 1 : b0;
		int b1 = b0 + 1 < MUSIC_BARS ? b0 + 1 : b0;
		float f = pos - (float)b0, v = 0.0f;
		if (MU && vta_music_on(VTA_MUSIC_EFFECTS))
			v = MU->bars[b0] + (MU->bars[b1] - MU->bars[b0]) * clamp01(f);
		float h = H * v;
		h = h < 2.0f ? 2.0f : h;
		float x = e->bar_area[0] + ((float)k + 0.5f) * bw;
		float y = e->bar_mirror ? e->bar_area[1] + H * 0.5f : e->bar_area[1] + H - h * 0.5f;
		if (e->bar_mirror)
			h = h < 2.0f ? 2.0f : h; /* mirror: h is the full height, centred */
		vta_fx_sprite_set_wh(sp, x, y, ww, h, 0.0f, e->color, t ? a : 0.0f);
		s->p[j][k].shown = 1;
	}
}

/* The WaveRender sprite just placed (draw_tracks): its strength and place, for its sharp specks. */
static float star_a;
static vta_key star_v;

/* Draws one track effect (j) of a slot: one sprite per copy of each track. */
/* 1 when the sprites were given t (see draw_tiled) */
static int draw_tracks(slot_state *s, int j, const vta_effect *e, void *t, void *layer, int base, int *budget) {
	static const float white[3] = {1, 1, 1};
	star_a = 0.0f;
	if (e->tile)
		return draw_tiled(s, j, e, t, layer, base, budget);
	int k = 0;
	for (int ti = 0; ti < e->track_count; ti++) {
		const vta_track *tr = &e->tracks[ti];
		for (int c = 0; c < tr->copies && k < FX_MAX_SPRITES; c++, k++) {
			particle *q = &s->p[j][k];
			void *sp = sprite_for(s, j, layer, base + k, t, budget);
			if (!sp)
				continue;
			vta_key v;
			int on = t && track_at(tr, s->tt[j] - c * tr->offset, e->prewarm, &v);
			float a = on ? v.alpha * jfade(s, j) : 0.0f;
			if (on && e->attach == 0) {
				/* page effects fade near the page's edges like particles (nothing spills over) */
				float top = (v.y - PAGE_TOP) / EDGE_FADE, bottom = (PAGE_BOTTOM - v.y) / EDGE_FADE;
				float left = v.x / EDGE_FADE, right = (960.0f - v.x) / EDGE_FADE;
				float edge = top < bottom ? top : bottom;
				edge = left < edge ? left : edge;
				edge = right < edge ? right : edge;
				a *= clamp01(edge);
			}
			if (a <= 0.003f || v.w <= 0.0f || v.h <= 0.0f) {
				if (q->shown) {
					vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
					q->shown = 0;
				}
				continue;
			}
			float ps = pulse_size(e);
			vta_fx_z(tr->z);
			if (e->wr.on || e->sky.on) {
				a *= wr_gate; /* never together with the stock wave */
				if (a > 0.01f)
					vta_intro_start(e->wr.on ? e->wr.intro : e->sky.intro); /* on screen: its start-up begins */
			}
			if (e->sky.on)
				sky_music(s->fx[j]);
			if (e->wr.on)
				star_a = a * pulse_alpha(e), star_v = v;
			vta_fx_sprite_set_wh(sp, v.x, v.y, v.w * ps, v.h * ps, -v.rot * DEG, v.color, a * pulse_alpha(e));
			vta_fx_z(0.0f);
			q->shown = 1;
		}
	}
	return 1;
}

/* A layered video (j): each layer showing at `step` (< 0: none, a gap in its timing) is a sprite
 * with its picture, placed by the effect's first track: its box is the 960 x 544 the video was
 * made for, scaled to the key's size round the key's place. A sprite gets another picture only
 * when its layer's changes. */
static void draw_layered(slot_state *s, int j, const vta_effect *e, const vta_layered *L, float step, void *layer, int base,
                         int *budget) {
	static const float white[3] = {1, 1, 1};
	if (!(s->textured & (1 << j)))
		sceClibMemset(s->ltex[j], 0, sizeof(s->ltex[j])); /* the sprites' pictures aren't known */
	vta_key v;
	int on = step >= 0.0f && e->track_count && track_at(&e->tracks[0], s->tt[j], e->prewarm, &v);
	float a = on ? v.alpha * jfade(s, j) * pulse_alpha(e) : 0.0f;
	int used = 0;
	if (on && a > 0.003f && v.w > 0.0f && v.h > 0.0f) {
		int lw, lh;
		vta_layered_size(L, &lw, &lh);
		float ps = pulse_size(e), sx = v.w / (float)lw * ps, sy = v.h / (float)lh * ps;
		int n = vta_layered_layers(L);
		vta_fx_z(e->tracks[0].z);
		for (int l = 0; l < n && used < e->max; l++) {
			void *pt;
			float x, y, w, h;
			if (!vta_layered_at(L, l, step, &pt, &x, &y, &w, &h))
				continue;
			void *sp = vta_fx_sprite(layer, base + used, NULL);
			if (!sp && *budget > 0) {
				(*budget)--;
				sp = vta_fx_sprite(layer, base + used, pt);
				if (sp)
					s->ltex[j][used] = pt;
			}
			if (!sp)
				break; /* sprites are made in order: the rest come in later frames */
			if (s->ltex[j][used] != pt) {
				vta_fx_sprite_tex(sp, pt);
				s->ltex[j][used] = pt;
			}
			vta_fx_sprite_set_wh(sp, v.x + (x - lw * 0.5f) * sx, v.y + (y - lh * 0.5f) * sy, w * sx, h * sy, 0.0f, v.color, a);
			s->p[j][used].shown = 1;
			used++;
		}
		vta_fx_z(0.0f);
	}
	static int drawn_told;
	if (drawn_told < 3 && (used || step >= 0.0f)) {
		drawn_told++;
		char note[140];
		sceClibSnprintf(note, sizeof(note), "draw: step %d, on %d, alpha %d%%, box %dx%d, %d sprites, budget %d", (int)step, on,
		                (int)(a * 100.0f), on ? (int)v.w : 0, on ? (int)v.h : 0, used, *budget);
		vta_vtl_log(note);
	}
	for (int k = used; k < e->max; k++) {
		particle *q = &s->p[j][k];
		if (!q->shown)
			continue;
		void *sp = vta_fx_sprite(layer, base + k, NULL);
		if (sp)
			vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
		q->shown = 0;
	}
	s->textured |= 1 << j;
}

/* Its step now: in its song section (its steps round and round), or on its own clock; -1 in a gap
 * of its timing (nothing shows). */
static float layered_step_now(const slot_state *s, int j, const vta_effect *e, const vta_layered *L) {
	if (video_gap(s, j))
		return -1.0f;
	float vt = layered_time(s, j, L);
	int sec = vta_layered_section_at(L, vt);
	if (sec >= 0)
		return vta_layered_step(L, sec, vt >= 0.0f ? vt - vta_layered_section_start(L, sec) : clock_s);
	return vta_layered_step(L, -1, e->kind == 1 ? s->tt[j] : clock_s);
}

/* A WaveRender's sharp specks (e->stars sprites from base, right after its own): where its worker
 * drew them into the picture shown now, as points at the screen's resolution, with its sprite. */
static void draw_stars(slot_state *s, int j, const vta_effect *e, void *layer, int base, int *budget) {
	static const float white[3] = {1, 1, 1};
	void *dot = star_tex();
	const vta_star *st = vid[s->fx[j]] ? vta_video_stars(vid[s->fx[j]]) : NULL;
	int sl = 0;
	for (int l = 0; l < e->wr.layers; l++)
		if (e->wr.layer[l].style == WR_SPARKLE) {
			sl = l;
			break;
		}
	float col[3]; /* the layer's colour, near white (a glint) */
	for (int c = 0; c < 3; c++)
		col[c] = 0.55f + 0.45f * e->wr.layer[sl].color[c];
	int retex = !(s->star_tex & (1 << j));
	if (retex)
		s->star_off[j] = 0; /* not known: set each once */
	for (int m = 0; m < e->stars; m++) {
		void *sp = vta_fx_sprite(layer, base + m, NULL);
		if (!sp) {
			if (!dot || *budget <= 0)
				return; /* made in order: none past this one either (yet) */
			(*budget)--;
			sp = vta_fx_sprite(layer, base + m, dot);
			if (!sp)
				return;
		} else if (retex && dot) {
			vta_fx_sprite_tex(sp, dot);
		}
		float a = st ? st[m].a * star_a : 0.0f;
		unsigned long long bit = 1ull << m;
		if (a < 0.01f) {
			if (!(s->star_off[j] & bit))
				vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
			s->star_off[j] |= bit;
			continue;
		}
		s->star_off[j] &= ~bit;
		float x = star_v.x + (st[m].x - 0.5f) * star_v.w, y = star_v.y + (st[m].y - 0.5f) * star_v.h;
		x = (float)(int)(x + 0.5f), y = (float)(int)(y + 0.5f); /* on whole pixels: sharp */
		/* a glint goes white with the flake's iridescent tint (gold / pale blue / pink) */
		static const float tint[3][3] = {{1.0f, 0.86f, 0.55f}, {0.78f, 0.88f, 1.0f}, {1.0f, 0.8f, 0.9f}};
		const float *tn = tint[(int)(st[m].r * 2.999f)];
		float g = st[m].g, c[3];
		for (int i = 0; i < 3; i++)
			c[i] = col[i] + (tn[i] - col[i]) * g;
		vta_fx_sprite_set(sp, x, y, 8.0f + 8.0f * g, 0.0f, c, a > 1.0f ? 1.0f : a); /* its glare grows as it flashes */
	}
	if (dot)
		s->star_tex |= 1 << j;
}

/* Draws one slot: makes sprites as needed (a few per frame), gives them this page's pictures
 * once, and hides every sprite no particle uses. */
static void draw_pass(slot_state *s, void *layer, int *budget, int front) {
	if (!layer)
		return;
	int base = 0, done_bit = 0x100 << front;
	for (int j = 0; j < s->nfx; j++) {
		const vta_effect *e = &T->effects[s->fx[j]];
		if (!s->bg && e->front != front)
			continue; /* page effects: behind the icons in pass 0, in front of them in pass 1 */
		if (s->gone & (1 << j)) {
			/* handed to the new page's slot (morph): its sprites hidden once, given the placeholder
			 * (the pictures are the new slot's now); two frames late, so there is never a frame
			 * with neither slot's showing (0.17b: a flicker) */
			if (!(s->gone_hid & (1 << j)) && s->gone_wait <= 0) {
				static const float white[3] = {1, 1, 1};
				for (int k = 0; k < e->max + e->stars; k++) {
					void *sp = vta_fx_sprite(layer, base + k, NULL);
					if (!sp)
						break;
					vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
					vta_fx_sprite_tex(sp, placeholder_tex());
				}
				s->gone_hid |= 1 << j;
				s->star_tex &= ~(1 << j);
			}
			base += e->max + e->stars;
			continue;
		}
		void *t = effect_tex(s->fx[j]);
		if (t && lay[s->fx[j]] && e->kind == 1) {
			vta_layered *L = lay[s->fx[j]];
			vta_layered_note(L);
			draw_layered(s, j, e, L, layered_step_now(s, j, e, L), layer, base, budget);
			base += e->max + e->stars;
			continue;
		}
		if (t && tex_frames[s->fx[j]] > 1) {
			/* animated: the frame for now (video: the picture holding it); its sprites get the new
			 * picture when it changes */
			float now = e->kind == 1 ? s->tt[j] : clock_s;
			if (e->wr.on && s->bg) {
				/* a WaveRender fading out with its old page stops drawing new frames (its last one
				 * fades), so it never shares the CPU with the new page's (0.16d: two at ~19 ms each
				 * = skipped frames and a lagging switch) */
				int leaving = cur_page && s->page != cur_page;
				if (leaving && !s->held) {
					s->held = 1;
					s->hold_t = clock_s;
				} else if (!leaving) {
					s->held = 0;
				}
				if (s->held)
					now = s->hold_t;
			}
			int f;
			vta_video *vv = vid[s->fx[j]];
			float vt = vv ? video_time(s, j, vv) : -1.0f;
			int sec = vv ? vta_video_section_at(vv, vt) : -1;
			if (vv && video_gap(s, j)) /* nothing shows: no frame asked for */
				f = s->cur_frame[j] >= 0 ? s->cur_frame[j] : 0;
			else if (sec >= 0) /* the video's own section: loops its frames (no music: on its own clock) */
				f = vta_video_frame_in(vv, sec, vt >= 0.0f ? vt - vta_video_section_start(vv, sec) : clock_s);
			else
				f = vv ? vta_video_frame(vv, now) : frame_at(s->fx[j], now);
			if (f != s->cur_frame[j]) {
				s->cur_frame[j] = (signed char)f;
				s->textured &= ~(1 << j);
			}
			t = ftex[s->fx[j]][f];
		}
		if (e->kind >= 1) {
			int given = 1;
			if (e->kind == 2)
				draw_bars(s, j, e, t, layer, base, budget);
			else
				given = draw_tracks(s, j, e, t, layer, base, budget);
			if (t && given)
				s->textured |= 1 << j;
			if (e->stars)
				draw_stars(s, j, e, layer, base + e->max, budget);
			base += e->max + e->stars;
			continue;
		}
		for (int k = 0; k < e->max; k++) {
			particle *q = &s->p[j][k];
			void *sp = sprite_for(s, j, layer, base + k, t, budget);
			if (!sp)
				continue;
			if (!t || !q->alive) {
				if (q->shown) {
					static const float white[3] = {1, 1, 1};
					vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
					q->shown = 0;
				}
				continue;
			}
			float f = q->age / q->life;
			float a = e->alpha[0] + (e->alpha[1] - e->alpha[0]) * f;
			if (e->fade_in > 0.0f && q->age < e->fade_in)
				a *= q->age / e->fade_in;
			/* Fade out near all four edges of the page, so nothing pokes outside it (or outside
			 * its card in edit mode). */
			float top = (q->y - PAGE_TOP) / EDGE_FADE, bottom = (PAGE_BOTTOM - q->y) / EDGE_FADE;
			float left = q->x / EDGE_FADE, right = (960.0f - q->x) / EDGE_FADE;
			float edge = top < bottom ? top : bottom;
			edge = left < edge ? left : edge;
			edge = right < edge ? right : edge;
			a *= clamp01(edge) * jfade(s, j);
			a *= pulse_alpha(e);
			float size = q->size * (1.0f + (e->grow - 1.0f) * f) * pulse_size(e);
			vta_fx_sprite_set(sp, q->x, q->y, size, q->rot, e->color, a);
			q->shown = 1;
		}
		if (t)
			s->textured |= 1 << j;
		base += e->max;
	}
	/* Sprites past this page's need (left from another page in this widget): hidden once. */
	static const float white[3] = {1, 1, 1};
	void *ph = (s->textured & done_bit) ? NULL : placeholder_tex();
	for (int k = base;; k++) {
		void *sp = vta_fx_sprite(layer, k, NULL);
		if (!sp)
			break;
		if (!(s->textured & done_bit)) {
			vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
			if (ph)
				vta_fx_sprite_tex(sp, ph); /* holds no picture of another page's */
		}
	}
	s->textured |= done_bit;
}

static int slot_has_front(const slot_state *s) {
	for (int j = 0; !s->bg && j < s->nfx; j++)
		if (T->effects[s->fx[j]].front)
			return 1;
	return 0;
}

/* A page's effects go on two layers: behind the icons and (depth="front") in front of them. The
 * front layer, once made in a page widget, is kept (and cleared) when the widget shows another page. */
static void draw(slot_state *s, void *layer, int *budget) {
	draw_pass(s, layer, budget, 0);
	if (s->inner)
		draw_pass(s, vta_fx_layer_front(s->inner, slot_has_front(s)), budget, 1);
}

/* ------------------------------------------------------------- per frame */

/* Moves a slot on by dt. Like the wave: the current page's effects fade in when the Vita
 * switches to it, the others fade out. */
static void advance(slot_state *s, float dt) {
	if (dt <= 0.0f)
		return;
	float target = !cur_page || s->page == cur_page || s->hold_full ? 1.0f : 0.0f;
	if (target > 0.0f && s->fade <= 0.0f)
		restart_cold(s); /* coming back from fully faded out */
	step(s, dt, target > s->fade);
	if (s->hold_full && s->page == cur_page) {
		s->hold_full = 0; /* back to this page mid-switch: it's the current one again */
		s->over = NULL;
	}
	if (s->hold_full && s->over) {
		/* 0.17j: under the incoming page, going as it comes in (1 - f^2: stays up longer, so
		 * little dip; 0.17h held it at full and dropped it at the end, "takes longer to unload") */
		float f = s->over->fade;
		s->fade = 1.0f - f * f;
		return;
	}
	float d = dt / fade_secs;
	/* coming in: wait (up to 0.6 s) until its pictures / video are loaded, so nothing under it
	 * (the stock wave) shows while it isn't there yet (0.17g: a flash of the stock wave, 3 -> 2) */
	if (target > s->fade && s->fade <= 0.0f) {
		int ready = 1;
		for (int j = 0; j < s->nfx; j++)
			if (tex_state[s->fx[j]] == 0)
				ready = 0;
		if (!ready && s->load_wait < 0.6f) {
			s->load_wait += dt;
			return;
		}
	}
	if (s->fade > 0.0f)
		s->load_wait = 0.0f;
	s->fade = s->fade < target ? (s->fade + d > target ? target : s->fade + d)
	                           : (s->fade - d < target ? target : s->fade - d);
}

/* A slot that has faded out away from its page (the Vita shows another page) is parked: its
 * sprites are hidden and given the tiny placeholder, its particles dropped, and it costs nothing
 * per frame. The theme's pictures it used can then be freed. Coming back, it starts again like a
 * newly shown page (pre-warmed), fading in with the wave as before. */
static int slot_idle(const slot_state *s) {
	return cur_page && s->page != cur_page && s->fade <= 0.0f;
}

static void park(slot_state *s, void *layer) {
	static const float white[3] = {1, 1, 1};
	void *ph = placeholder_tex();
	for (int pass = 0; pass < 2; pass++) {
		void *l = pass ? (s->inner ? vta_fx_layer_front(s->inner, 0) : NULL) : layer;
		for (int k = 0; l; k++) {
			void *sp = vta_fx_sprite(l, k, NULL);
			if (!sp)
				break;
			vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
			if (ph)
				vta_fx_sprite_tex(sp, ph);
		}
	}
	for (int j = 0; j < FX_PER_ENTRY; j++)
		for (int k = 0; k < FX_MAX_SPRITES; k++)
			s->p[j][k].alive = s->p[j][k].shown = 0;
	s->textured = 0;
	s->star_tex = 0; /* its specks have the placeholder now: the dot again when back */
	s->parked = 1;
}

/* Runs one slot for this frame (both page and wave-layer slots). */
static void run_slot(slot_state *s, void *layer, float dt, int *budget) {
	if (cur_page && s->page != cur_page && !s->parked && s->fade > 0.0f && room_wanted())
		s->fade = 0.0f; /* the page shown now waits for memory: this one's fade-out ends here */
	if (slot_idle(s)) {
		if (!s->parked)
			park(s, layer);
		return;
	}
	if (s->parked)
		assign(s, s->inner, s->page, s->bg); /* back on its page: start again, pre-warmed */
	advance(s, dt);
	draw(s, layer, budget);
	if (s->gone_wait > 0)
		s->gone_wait--;
}

/* Pictures no running slot uses are freed (after a short wait), loaded again when needed. */
static void free_unused_pictures(unsigned int now) {
	unsigned int need = 0;
	/* the current page's pictures always stay (its widget can vanish for a moment mid-swipe) */
	for (int kind = 0; cur_page && kind <= 2; kind++) {
		int ids[FX_PER_ENTRY];
		int n = page_effects(cur_page, kind, ids);
		for (int k = 0; k < n; k++)
			need |= 1u << ids[k];
	}
	for (int j = 0; j < FX_SLOTS; j++)
		if (S[j].inner && S[j].seen && !S[j].parked)
			for (int k = 0; k < S[j].nfx; k++)
				need |= 1u << S[j].fx[k];
	for (int kind = 0; kind < 2; kind++)
		for (int b = 0; b < 2; b++)
			if (B[kind][b].page && !B[kind][b].parked)
				for (int k = 0; k < B[kind][b].nfx; k++)
					need |= 1u << B[kind][b].fx[k];
	for (int i = 0; T && i < T->effect_count; i++) {
		if (tex_state[i] != 1 || (need & (1u << i))) {
			tex_idle_us[i] = 0;
			continue;
		}
		if (!tex_idle_us[i]) {
			tex_idle_us[i] = now | 1;
			continue;
		}
		if (now - tex_idle_us[i] < (room_wanted() ? TEX_FREE_FAST_US : TEX_FREE_AFTER_US))
			continue;
		if (drop_picture(i, 0)) /* loaded again when a page shows it */
			tex_idle_us[i] = 0;
	}
}

static void fx_cb(void *arg) {
	(void)arg;
	vta_intro_tick();
	loads_this_frame = 0;
	if (!T)
		return;
	unsigned int now = sceKernelGetProcessTimeLow();
	float dt = last_us ? (float)(now - last_us) / 1000000.0f : 0.0f;
	last_us = now;
	if (dt > 0.1f)
		dt = 0.1f; /* after a stall, don't jump */
	static unsigned int poll_us;
	if (now - poll_us > 2000000u) {
		poll_us = now;
		vta_config_poll(); /* test variants switch over FTP, no reboot */
	}
	vta_picture_tick(vta_page_hides_image, placeholder_tex()); /* m_hideImage: the theme's picture see-through */
	if (picker_is_open())
		return; /* frozen, like the LiveArea */
	MU = music_frame(dt);
	music_smooth(dt);
	{
		/* the song's position, smooth: the measured one moves in steps of the audio buffers and
		 * wobbles back and forth by about one (a video then flickered between two frames), so the
		 * clock runs on frame time and leans toward it; a real jump (the loop, a seek) snaps */
		static float smooth_song = -1.0f, last_m = -1.0f, still;
		float m = T && T->bgm_loop[1] > 0.0f && song_timed ? music_song_s() : -1.0f;
		still = m == last_m ? still + dt : 0.0f;
		last_m = m;
		if (m < 0.0f) {
			smooth_song = -1.0f;
		} else if (still > 0.15f) {
			smooth_song = m; /* paused: where it stopped */
		} else {
			float pred = smooth_song + dt;
			float off = m - pred;
			if (smooth_song < 0.0f || off > 0.3f || off < -0.3f)
				smooth_song = m;
			else
				smooth_song = pred + off * 0.05f;
		}
		song_now = smooth_song;
	}
	wr_gate_update(dt);
	clock_s += dt;
	if (clock_s > 36000.0f)
		clock_s -= 36000.0f; /* keep float precision (every track period divides poorly; a jump every 10 h is fine) */
	vta_wave_music(vta_music_on(VTA_MUSIC_WAVES) ? MU : NULL); /* custom waves with <Music> follow it (NULL: plain) */
	vta_wave_tick(); /* hideWave: wave off once the fade to black is done */
	fx_slot sl[FX_SLOTS];
	int n = vta_fx_slots(sl);
	for (int j = 0; j < FX_SLOTS; j++)
		S[j].seen = 0;
	int budget = FX_MAKE_PER_FRAME;
	/* a wave-picker choice or a page edit (another background, a stock wave) changed a page's
	 * effects: every page and the wave layer start over (the wave layer's old effects fade out as
	 * on a page change) */
	static int seen_gen, seen_rows;
	if (picker_gen() != seen_gen || vta_rows_gen() != seen_rows) {
		seen_gen = picker_gen();
		seen_rows = vta_rows_gen();
		for (int j = 0; j < FX_SLOTS; j++)
			S[j].page = 0;
		for (int kind = 0; kind < 2; kind++)
			for (int b = 0; b < 2; b++)
				if (B[kind][b].page == cur_page)
					B[kind][b].page = -1;
	}
	for (int i = 0; i < n; i++) {
		slot_state *s = NULL;
		for (int j = 0; j < FX_SLOTS && !s; j++)
			if (S[j].inner == sl[i].inner)
				s = &S[j];
		for (int j = 0; j < FX_SLOTS && !s; j++)
			if (!S[j].inner || !S[j].seen) {
				int taken = 0;
				for (int m = 0; m < n; m++)
					taken |= S[j].inner && S[j].inner == sl[m].inner;
				if (!taken)
					s = &S[j];
			}
		if (!s)
			continue;
		if (s->inner != sl[i].inner || s->page != sl[i].page)
			assign(s, sl[i].inner, sl[i].page, 0);
		s->seen = 1;
		if (s->nfx == 0 && !vta_fx_layer(s->inner, 0))
			continue; /* nothing to show, nothing to hide */
		run_slot(s, vta_fx_layer(s->inner, s->nfx > 0 && !slot_idle(s)), dt, &budget);
	}
	for (int j = 0; j < FX_SLOTS; j++)
		if (!S[j].seen)
			S[j].inner = NULL; /* that widget no longer holds a page */
	icons_follow_music(sl, n, 0);
	vta_anim_frame(T); /* theme scroll animations: after the music pulse, which they build on */
	vta_sysicons_frame(T, vta_theme_dir()); /* m_systemIcons over the stock icons */

	/* The wave layer: the current page's background effects in one sub-layer; when the page
	 * changes, the other sub-layer takes the new page and the old one fades out with the wave. */
	float leaving_fade = -1.0f; /* a hidden-picture page fading out (for next_picture) */
	for (int kind = 1; kind <= 2; kind++) {
		if (!has_bg[kind - 1])
			continue;
		slot_state *pair = B[kind - 1];
		slot_state *cur = NULL;
		for (int b = 0; b < 2; b++)
			if (pair[b].page && pair[b].page == cur_page)
				cur = &pair[b];
		int fresh = -1; /* the slot (index) that just took the page */
		if (!cur && cur_page > 0) {
			int fx_ids[FX_PER_ENTRY];
			if (page_effects(cur_page, kind, fx_ids) > 0) {
				fresh = pair[0].fade <= pair[1].fade ? 0 : 1; /* the one that's faded out the most */
				assign(&pair[fresh], NULL, cur_page, kind);
			}
		} else if (cur && cur->parked) {
			/* the page's slot still remembers it from a visit before: it starts again here, so
			 * the morph runs (0.17b: after page 3, 1 <-> 2 only cross-faded) */
			fresh = cur == &pair[0] ? 0 : 1;
			assign(cur, NULL, cur_page, kind);
		}
		if (fresh >= 0) {
			{
				int b = fresh;
				cur = &pair[b];
				handover(&pair[1 - b], cur); /* morph the old page's wave into this one's */
				/* no dip: the slot on top fades, the one under it stays at full meanwhile */
				slot_state *old = &pair[1 - b];
				if (old->page && !old->parked) {
					/* 0.17h: the new page's layer always goes on top and fades in over the old one,
					 * which stays at full until it's in (new underneath + instant-in looked like
					 * no transition at all, 2 -> 3) */
					vta_fx_bg_raise(kind, b);
					old->hold_full = 1;
					old->over = cur;
				}
			}
		} else if (cur && cur->gone) {
			/* back to a page whose wave was handed on mid-switch: hand it back */
			handover(&pair[cur == &pair[0] ? 1 : 0], cur);
		}
		for (int b = 0; b < 2; b++) /* the new page is in: the held old one goes (it's under it) */
			if (pair[b].hold_full && cur && cur != &pair[b] && cur->fade >= 1.0f) {
				pair[b].hold_full = 0;
				pair[b].over = NULL;
				pair[b].fade = 0.0f;
			}
		for (int b = 0; b < 2; b++) {
			slot_state *s = &pair[b];
			if (!s->page)
				continue;
			void *layer = vta_fx_bg_layer(kind, b, s->nfx > 0 && !slot_idle(s));
			if (!layer)
				continue;
			run_slot(s, layer, dt, &budget);
			/* m_hideImage: black under the page's effects, fading with them */
			if (HIDE_BY_COVER && kind == 1 && !s->parked && s->page >= 1 && s->page != cur_page && vta_page_hides_image(s->page))
				leaving_fade = s->fade;
			if (HIDE_BY_COVER && kind == 1) {
				/* arriving: 6x (the black is in before the hidden picture shows); leaving: 6x too when we
				 * draw the next picture on top, else 3x so it shows sooner (the hidden one ~8% at the end) */
				int ours = np.state == NP_DECODING && np.page == cur_page;
				/* a morph: the old page's black goes at once (it may sit above the new page's wave),
				 * the new page's is in at once (black to black: nothing to fade) */
				vta_fx_bg_cover(b, s->parked || s->page < 1 || !vta_page_hides_image(s->page) ||
				                       (s->gone && vta_page_hides_image(cur_page))
				                       ? 0.0f
				                   : s->page == cur_page && s->full ? 1.0f
				                                                    : (s->page == cur_page ? 6.0f : ours ? 2.0f : 3.0f) * s->fade);
			}
		}
	}
	next_picture(leaving_fade, now);
	free_unused_pictures(now);
}

/* MusicUI: every page widget's icons scaled / tinted by the music (written only on a change). */
static void *icon_inner[FX_SLOTS];
static float icon_last[FX_SLOTS][4];
/* MusicUI statusTint: the status bar (written only on a change; white on reset). */
static void status_follow_music(int reset) {
	static float last[3] = {-1, -1, -1};
	if (!reset && !(T && T->ui_status_band))
		return;
	float rgb[3] = {1, 1, 1};
	if (!reset) {
		float k = T->ui_status * mval_for(VTA_MUSIC_STATUS, T->ui_status_band); /* switched off: white */
		for (int c = 0; c < 3; c++)
			rgb[c] = 1.0f + (T->ui_status_rgb[c] - 1.0f) * k;
	}
	float d = 0.0f;
	for (int c = 0; c < 3; c++)
		d += rgb[c] > last[c] ? rgb[c] - last[c] : last[c] - rgb[c];
	if (d < 0.004f && !reset)
		return;
	vta_status_music(rgb);
	for (int c = 0; c < 3; c++)
		last[c] = reset ? -1.0f : rgb[c];
}

/* MusicUI screenShake: the home icons shake with the music as one group (anim.cpp moves each by
 * the same amount); the page, its picture and edges, its effects, the wave behind, the status bar
 * and the page dots stay. A rumble of four sines (the same in the app's simulator), SHAKE_PX at
 * full music and sensitivity 1; the icons go back to their places when it stops. */
#define SHAKE_PX 16.0f
void vta_anim_shake(float dx, float dy);
static void shake_follow_music(int reset) {
	static int driven;
	int on = T && T->ui_shake_band && !reset && vta_music_on(VTA_MUSIC_EFFECTS);
	if (!on && !driven)
		return;
	float dx = 0.0f, dy = 0.0f;
	if (on) {
		const float tau = 6.2831853f;
		float a = SHAKE_PX * T->ui_shake * mval_for(VTA_MUSIC_EFFECTS, T->ui_shake_band);
		float t = clock_s - 60.0f * (float)(int)(clock_s / 60.0f); /* small, for float precision */
		dx = a * (0.6f * vta_sinf(tau * 13.1f * t) + 0.4f * vta_sinf(tau * 21.7f * t + 1.3f));
		dy = a * (0.6f * vta_sinf(tau * 15.3f * t + 0.7f) + 0.4f * vta_sinf(tau * 19.9f * t + 2.1f));
	}
	vta_anim_shake(dx, dy); /* 0: the icons go back to their own places */
	driven = on;
}

static void icons_follow_music(const fx_slot *sl, int n, int reset) {
	status_follow_music(reset);
	shake_follow_music(reset);
	static int driven; /* icons were being moved: switched off, they go back to normal once */
	int on = T && (T->ui_pulse_band || T->ui_tint_band) && !reset && vta_music_on(VTA_MUSIC_ICONS);
	if (!on && !reset && !driven)
		return;
	driven = on;
	float scale = 1.0f, rgb[3] = {1, 1, 1};
	if (on) {
		scale += T->ui_pulse * mval_smooth(VTA_MUSIC_ICONS, T->ui_pulse_band); /* size: smoothed */
		float k = T->ui_tint * mval_for(VTA_MUSIC_ICONS, T->ui_tint_band);
		for (int c = 0; c < 3; c++)
			rgb[c] = 1.0f + (T->ui_tint_rgb[c] - 1.0f) * k;
	}
	for (int i = 0; i < n && i < FX_SLOTS; i++) {
		if (icon_inner[i] != sl[i].inner) {
			icon_inner[i] = sl[i].inner;
			icon_last[i][0] = -1.0f; /* another widget: write it */
		}
		float d = 0.0f, v[4] = {scale, rgb[0], rgb[1], rgb[2]};
		for (int c = 0; c < 4; c++)
			d += v[c] > icon_last[i][c] ? v[c] - icon_last[i][c] : icon_last[i][c] - v[c];
		if (d < 0.004f && !reset)
			continue;
		vta_icons_music(sl[i].inner, scale, rgb);
		for (int c = 0; c < 4; c++)
			icon_last[i][c] = v[c];
	}
}

/* -------------------------------------------------------------- lifecycle */

/* Every sprite in the page widgets gets the placeholder picture and is hidden, so the theme's
 * pictures are held by nothing but us. */
static void release_sprites(void) {
	fx_slot sl[FX_SLOTS];
	int n = vta_fx_slots(sl);
	void *ph = placeholder_tex();
	static const float white[3] = {1, 1, 1};
	for (int i = 0; i < 2 * n + 4; i++) {
		void *layer = i < n ? vta_fx_layer(sl[i].inner, 0) : i < 2 * n ? vta_fx_layer_front(sl[i - n].inner, 0)
		                                                         : vta_fx_bg_layer(1 + (i - 2 * n) / 2, (i - 2 * n) % 2, 0);
		for (int k = 0; layer; k++) {
			void *sp = vta_fx_sprite(layer, k, NULL);
			if (!sp)
				break;
			vta_fx_sprite_set(sp, 0, 0, 1, 0, white, 0.0f);
			if (ph)
				vta_fx_sprite_tex(sp, ph);
		}
	}
}

void fx_theme_changed(const vta_theme *t) {
	vta_sysicons_frame(t, vta_theme_dir()); /* the old theme's system icons off, the new one's read */
	if (T)
		np_free(); /* the next-page picture (its loader job and memory) */
	if (T) {
		if (T->ui_pulse_band || T->ui_tint_band || T->ui_status_band || T->ui_shake_band) {
			fx_slot sl[FX_SLOTS];
			icons_follow_music(sl, vta_fx_slots(sl), 1); /* icons, status bar and pages back to normal */
		}
		release_sprites();
		for (int i = 0; i < MAX_EFFECTS; i++) {
			drop_picture(i, 1);
			tex[i] = NULL;
			tex_own[i] = NULL;
			tex_frames[i] = 0;
			tex_state[i] = 0;
			tex_idle_us[i] = 0;
			tex_tries[i] = 0;
			vta_loader_forget(&tex_state[i]); /* a size still being read */
		}
		for (int i = 0; i < MAX_EFFECTS; i++) {
			hdr_job[i] = hdr_done[i] = hdr_w[i] = hdr_h[i] = tex_loading[i] = 0;
		}
	}
	if (t)
		vta_intro_arm(); /* a boot or another theme: an intro wave plays its start-up once */
	int wave_music = 0;
	for (int i = 0; t && i < t->wave_count; i++)
		wave_music |= t->waves[i].music_count > 0;
	T = t && (t->effect_count > 0 || t->ui_pulse_band || t->ui_tint_band || t->ui_status_band || wave_music) ? t : NULL;
	sceClibMemset(S, 0, sizeof(S));
	sceClibMemset(B, 0, sizeof(B));
	has_bg[0] = has_bg[1] = 0;
	int musical = T && (T->ui_pulse_band || T->ui_tint_band || T->ui_status_band || wave_music);
	for (int i = 0; T && i < T->effect_count; i++) {
		if (T->effects[i].attach >= 1)
			has_bg[T->effects[i].attach - 1] = 1;
		if (T->effects[i].attach == 2)
			for (int k = 0; k < T->entry_count; k++)
				if (T->entries[k].hide_image)
					has_bg[0] |= HIDE_BY_COVER; /* old way: a page that hides its image draws its wave layer in front of it */
		musical |= T->effects[i].pulse_band || T->effects[i].rate_band || T->effects[i].kind == 2;
		musical |= T->effects[i].sky.band != 0;
		for (int l = 0; l < T->effects[i].wr.layers; l++)
			musical |= T->effects[i].wr.layer[l].amp_band || T->effects[i].wr.layer[l].glow_band ||
			           T->effects[i].wr.layer[l].col_band || T->effects[i].wr.layer[l].rip_band ||
			           T->effects[i].wr.layer[l].spd_band ||
			           T->effects[i].wr.layer[l].shape >= WS_SPECTRUM;
	}
	music_want(musical); /* the music thread only works for themes that follow the music */
	song_timed = 0;
	for (int i = 0; T && i < T->effect_count; i++) { /* (a video may carry its own song sections) */
		const char *im = T->effects[i].image;
		int n = (int)sceClibStrnlen(im, sizeof T->effects[i].image);
		int vtv = n > 4 && im[n - 4] == '.' && (im[n - 3] | 0x20) == 'v' && (im[n - 2] | 0x20) == 't' &&
		          ((im[n - 1] | 0x20) == 'v' || (im[n - 1] | 0x20) == 'l');
		song_timed |= T->effects[i].song_clock || vtv;
	}
	if (T)
		music_song_loop(T->bgm_loop[0], T->bgm_loop[1]);
	last_us = 0;
	if (T && !registered) {
		mtcl_register(fx_cb, NULL); /* returns nothing */
		registered = 1;
	} else if (!T && registered) {
		mtcl_unregister(fx_cb, NULL);
		registered = 0;
	}
}

void fx_page_current(int page, float interval) {
	cur_page = page > 0 ? page : 0;
	fade_secs = interval > 0.3f ? interval : interval < 0.0f ? 0.02f : 0.3f; /* < 0: at once (boot) */
}

void fx_main_thread(void) {
	/* fx_theme_changed already runs on the main thread (the wave switch / its watch). */
}

void fx_stop(void) {
	if (registered)
		mtcl_unregister(fx_cb, NULL);
	registered = 0;
	T = NULL;
}
