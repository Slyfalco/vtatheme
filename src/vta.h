/* vtatheme: shared declarations. */
#ifndef VTA_H
#define VTA_H

#include <psp2/types.h>

#define WAVE_SIZE   0x2A0
#define WAVE_MAGIC  0x61776976 /* "viwa" */
#define SPARE_SLOT  0x1F       /* "effects_original_01": no stock tile uses it */
#define SLOT_COUNT  0x20

#define MAX_ENTRIES 16 /* BackgroundParam entries in a theme (stock themes have up to 10) */
#define MAX_WAVES   16 /* CustomWave definitions in a theme */
#define MAX_PAGES   32 /* home pages: 10 stock, up to 26 with page-limit plugins (LiveArea NoLimits) */
#define PATH_LEN    256

/* main.c */
int ptr_ok(const void *p);
void vta_touch(const char *path); /* makes an empty file (a marker) */
/* Reads a whole file of 1..max bytes into a memory block of its own with `extra` bytes spare
 * after it (free it with sceKernelFreeMemBlock). *size: the file's size, *got: the bytes read.
 * -1 on failure. Any thread. */
SceUID vta_read_file(const char *path, int max, const char *name, int extra, void **buf, int *size, int *got);
void *vta_memchr(const void *s, int c, unsigned int n);
/* The first up to n bytes of a file into buf: how many (-1: it can't be opened). Any thread; no
 * log, no memory of its own. */
int vta_read_head(const char *path, void *buf, int n);
/* Whether a name ends with ext (4 characters, lower case, the dot included: ".vtv"), any case. */
int vta_ends_with(const char *s, const char *ext);
/* A PNG's size from its first n bytes (>= 26: its IHDR): 1 and *w, *h; 0 not a PNG. b[24] is its
 * bit depth, b[25] its colour type (8, 3: 8-bit indexed). */
int vta_png_size(const unsigned char *b, int n, unsigned *w, unsigned *h);

/* paf_wave.c: the Vita's own wave context (offsets from psp2wpp / psp2waveviewer, MIT). */
int paf_wave_resolve(void);                       /* 0 when ScePaf is a known build */
int paf_wave_can_read(void);                      /* 1 when stock waves can be read back */
int paf_wave_enabled(void);                       /* 1 drawn, 0 off, -1 unknown */
int paf_wave_set_enabled(int on);                 /* off = its draw swapped for just the screen clear */
int paf_wave_read(unsigned int slot, void *out);  /* the slot's current values, 0 on success */
int paf_wave_write(unsigned int slot, void *param);/* sets the header, then the slot */
int paf_wave_set_speed(float time_step);           /* the wave's motion; < 0 = built-in. 0 when set */

/* xml.c: theme.xml (read-only). */
#define MAX_EFFECTS   32 /* Effect definitions in a theme (fx.c keeps a 32-bit mask of them) */
#define FX_PER_ENTRY  4 /* effects one background can show at once */
#define FX_MAX_SPRITES 32 /* particles alive at once, per effect */
/* a WaveRender's first sparkle layer also has VTA_STARS stars, sprites at the screen's own
 * resolution: extra specks that flash bright now and then, like the PS3's glinting stars */
#define VTA_STARS 60
typedef struct {
	float x, y; /* in its picture, 0..1 across and down */
	float a;    /* 0..1, 0 = not shown */
	float r;    /* its own number 0..1 (tint) */
	float g;    /* 0..1: how much its highlight faces you now (the glint) */
} vta_star;

typedef struct {
	char image[64];  /* m_imageFilePath, as written in theme.xml */
	int wave_type;   /* m_waveType (stock fallback) */
	int custom;      /* m_customWave id, 0 = none */
	int hide_image;  /* m_hideImage 1: with the plugin, the wave-layer effects cover the image */
	int effect_count;
	int effects[FX_PER_ENTRY]; /* m_effects: Effect ids shown on this background */
	int scroll_anim; /* m_scrollAnimation: -1 not set (the theme's default), 0 stock, else a ScrollAnimation id */
} vta_entry;

/* <m_customAnimations scroll="id"><ScrollAnimation id effects random intensity fadeOut tilt/>: how the
 * home icons move while a page scrolls (anim.cpp, engram-vita's effects). Nothing set = stock. */
#define MAX_ANIMS   8
#define ANIM_FX_MAX 4
enum { ANIM_FX_COUNT = 15 }; /* engram's effects: stay_put .. fade (anim.cpp) */
enum { VTA_DEPTH_OFF, VTA_DEPTH_FLOAT, VTA_DEPTH_TURN, VTA_DEPTH_BOTH };
enum { VTA_LAYOUT_GRID, VTA_LAYOUT_BOOK, VTA_LAYOUT_SPHERE, VTA_LAYOUT_SPHERE_INSIDE };
/* Stock system apps whose home icon a theme may swap (m_systemIcons): only ones a stock theme
 * can't change; never games or downloaded apps (user: theme sizes must not bloat). */
enum { SYSICON_STORE, SYSICON_WELCOME, SYSICON_PANORAMA, SYSICON_PKG_INSTALLER, SYSICONS };
/* A custom app page swipe: keys over the swipe's progress (at 0 it starts, at 1 it has landed).
 * Offsets are on top of where the page would be: x, y px (screen: x right, y up), scale, turns
 * in radians (degrees in theme.xml), alpha 0..1, slide = how much the page follows the swipe
 * (1 as stock, 0 stays put). ease: the curve into this key. */
#define APP_KEYS 8
enum { APP_FWD_LEAVING, APP_FWD_ARRIVING, APP_BACK_LEAVING, APP_BACK_ARRIVING, APP_TRACKS };
typedef struct {
	float at, x, y, scale, rx, ry, rz, alpha, slide;
	int ease; /* 0 linear, 1 in, 2 out, 3 inOut, 4 outBack, 5 step */
} vta_page_key;
typedef struct {
	int count;
	vta_page_key k[APP_KEYS];
} vta_page_track;
typedef struct {
	int id;
	int fx_count;
	int fx[ANIM_FX_MAX]; /* effect numbers, applied in order */
	int random;          /* 1: one of them per swipe */
	float intensity;     /* 1 = as designed (0 .. 2) */
	int fade_out;        /* the page you swipe away from: 0 no, 1 during the swipe, 2 as the next lands */
	int tilt;            /* 1: icons turn in 3D; 0: flattened instead */
	/* beyond engram (0.18c) */
	int fade_in;         /* the page you swipe to: 0 no, 1 during the swipe, 2 as it lands */
	int ease;            /* how the swipe's progress is shaped: 0 linear (engram), 1 in, 2 out, 3 in-out, 4 out-back */
	float spread;        /* stairs / cascade: how far apart the icons leave (0 .. 0.9; engram 0.5) */
	float eye;           /* 3D depth: the eye's distance in px (300 .. 5000; engram 1000; nearer = deeper) */
	int overlap_fade;    /* 1 (default): an icon fades as it passes into the other page's half */
} vta_anim;

/* Track effects: a picture moved along keyframes. A key only sets what it lists; the rest carry
 * over from the key before (the first key fills in defaults). */
#define FX_TRACKS      4  /* Tracks per effect */
#define FX_FRAMES      24 /* animation frames per effect */
#define FX_TRACK_KEYS 12  /* Keys per track */
#define FX_TRACK_COPY  8  /* copies of one track (each `offset` seconds later) */
enum { EASE_LINEAR, EASE_IN, EASE_OUT, EASE_INOUT, EASE_STEP };
enum { LOOP_REPEAT, LOOP_PINGPONG, LOOP_ONCE };
typedef struct {
	float t;           /* seconds from the track's start */
	float x, y;        /* centre, screen pixels */
	float w, h;        /* size in pixels */
	float rot;         /* degrees, clockwise */
	float alpha;
	float color[3];
	int ease;          /* easing from this key to the next */
} vta_key;
typedef struct {
	int key_count;
	int loop;
	int copies;        /* 1..FX_TRACK_COPY */
	float offset;      /* seconds between copies */
	float z;           /* depth (Track z=): 0 = as before; tests whether a picture can sit behind the wave */
	vta_key keys[FX_TRACK_KEYS];
} vta_track;

/* <WaveRender> (our own wave, drawn by the plugin in the stock wave's place): ribbons drawn by a
 * worker thread into a picture (half the area's resolution, shown 2x), played like a video. The
 * stock wave is ALWAYS off while it shows (user rule: never both), whatever theme.xml says. */
#define WR_LAYERS 4
enum { WR_RIBBON, WR_LINE, WR_FILL, WR_FILL_UP, WR_DOTS, WR_BARS, WR_SHEET, WR_SPARKLE, WR_SURFACE, WR_CREST, WR_CREST_UP };
/* the curve: two travelling waves (sine = the Vita-like default), the live music bars, or none */
enum { WS_SINE, WS_SAW, WS_SQUARE, WS_TRIANGLE, WS_NOISE, WS_FLAT, WS_SPECTRUM, WS_SPECTRUM_MID };
typedef struct {
	unsigned char style;  /* ribbon | line | fill (under the curve) | fillUp (above it) | dots | bars | sheet | sparkle | surface | crest | crestUp */
	unsigned char shape;  /* WS_* */
	unsigned char mirror; /* 1: a reflected copy around the centre line */
	unsigned char count;  /* dots / bars across */
	unsigned char strands; /* sheet: thin light lines along it (0 none) */
	float strand_k;    /* their strength (1; a morph brings them in or out with it) */
	float twist;       /* sheet: folds across the picture (it narrows and brightens at each) */
	float tilt;        /* -1..1: one end bigger than the other (perspective) */
	float rise;        /* -1..1: the centre line slants (fraction of the height, left to right) */
	float color2[3], edge2[3]; /* the colours it shifts towards (colorCycle / colorMusic) */
	float cycle;       /* colorCycle seconds (0 none) */
	unsigned char col_band, rip_band; /* colorMusic / ripple bands (MB_* + 1, 0 none) */
	unsigned char has2;   /* color2/edge2 set (else they follow color/edge) */
	unsigned char along;  /* colorEnd/edgeEnd set: the colours fade along the wave, left to right */
	float color_end[3], edge_end[3]; /* the right end's colours */
	float col_music;
	float ripple;      /* ripple="band amount": a bump runs out along the wave on each hit */
	unsigned char spd_band; /* speedMusic="band amount": it flows faster with the music */
	float spd_music;
	float color[3];    /* body */
	float edge[3];     /* edge glow */
	float alpha;       /* body opacity 0..1 */
	float glow;        /* edge glow opacity 0..1 */
	float height;      /* swing, fraction of the area's height */
	float thick;       /* thickness, fraction of the area's height */
	float speed;       /* x direction (negative = the other way) */
	float freq;        /* waves across (1 = the default shape) */
	float phase;       /* radians added to the shape */
	float y;           /* centre line, 0 top .. 1 bottom of the area */
	int amp_band;      /* music="band amount": swing grows with it */
	float amp_music;
	int glow_band;     /* glowMusic="band amount": edges brighten with it */
	float glow_music;
} vta_wlayer;
typedef struct {
	int on;
	float area[4];     /* x y w h on the 960x544 screen */
	int pw, ph;        /* picture size */
	int layers;        /* 1..WR_LAYERS, drawn back to front */
	int add;           /* blend="add": light adds up where layers cross (one colour ramp, the first layer's) */
	int intro;         /* intro="psp": the PSP's start-up, once after a boot or theme change (WI_*) */
	vta_wlayer layer[WR_LAYERS];
} vta_wavefx;

/* A playing WaveRender's running state (video.c's worker): ripples, the music smoothed (it jumps
 * frame to frame) and how far each layer has travelled (speed can follow the music). */
typedef struct {
	int ready;
	float rip_t[WR_LAYERS][4], rip_prev[WR_LAYERS];
	int rip_next[WR_LAYERS];
	float amp[WR_LAYERS], glow[WR_LAYERS], col[WR_LAYERS], spd[WR_LAYERS], tl[WR_LAYERS];
	float last_t;
} vta_wrstate;

/* <Sky top horizon bottom at area music/> inside a WaveRender: a gradient behind our wave (the
 * screen isn't just black). Loaded as an effect of its own (id SKY_ID + the wave's id), always
 * listed first on a page that shows its wave; a tiny picture stretched over the area. */
#define SKY_ID 0x7000
typedef struct {
	int on;
	float top[3], horizon[3], bottom[3];
	float at;          /* where the horizon colour is, 0 top .. 1 bottom */
	int band;          /* music="band amount": brighter with it */
	float amt;
	/* glow / glow2="x y radius r g b": a soft round light added (x, y 0..1 of the area,
	 * radius a fraction of its width; round on screen); radius 0 = none */
	float glow[2][6];
	int intro;         /* its WaveRender's intro (its start-up starts when the sky shows, if first) */
} vta_skyfx;

/* The PSP's start-up a WaveRender can play (intro="psp"): once per boot / theme load, on a clock
 * that starts when its sky or wave first shows on the home screen (video.c); then the PSP's idle
 * wave. The background is there from the start. */
enum { WI_NONE, WI_PSP };
typedef struct {
	float w;    /* 0..1: how much the wave is the PSP's one long wave (else the layers' own shape) */
	float xc;   /* the start-up wave's crest, across the screen (0..1, runs past 1) */
	float c;    /* its centre line, down the screen (0 top .. 1 bottom) */
	float a;    /* its swing, a fraction of the screen's height */
} vta_intro_k;
float vta_intro_time(int kind); /* seconds into the start-up of that kind (0 while armed), < 0 none (video.c) */
void vta_intro_start(int kind); /* its sky or wave is drawn on screen: the clock starts (once per load) */
void vta_intro_hold(int kind); /* worker: a morph into its wave is still running: its clock waits at 0 */
void vta_intro_arm(void);       /* a theme loaded: the first intro wave shown plays its start-up */
void vta_intro_tick(void);      /* each frame: it starts only with the home screen in sight (no lock
                                 * screen, no app over it) */
int vta_home_seen(void);        /* the home screen is in sight (page.cpp, main thread) */
void vta_own_note_short(void);  /* a load failed for lack of memory: try it again later (page.cpp) */
/* A video's song sections (.vtv and .vtl alike, video.c): each a stretch of song looping its
 * frames / steps [a, b) (a == b: an empty one, nothing shows), on the song's time or (own_len > 0)
 * on its own, round that long. */
#define VID_SECTIONS 64
typedef struct {
	int n;
	float own_len;
	float song[VID_SECTIONS][2];
	int frame[VID_SECTIONS][2];
} vta_sections;
int vta_section_at(const vta_sections *S, float song); /* -1 none; song < 0 (no music): the first with frames */

/* Working memory counted in the plugin's budget with its pictures (page.cpp): every block a
 * video keeps while it shows or loads goes through here, so the budget always knows it. All zero
 * = none held. */
typedef struct {
	SceUID blk;
	unsigned bytes;
} vta_own_mem;
void *vta_own_take(vta_own_mem *m, const char *name, unsigned bytes); /* its memory, or NULL (short: noted) */
void vta_own_give(vta_own_mem *m);                                    /* back (none held: nothing) */

static inline float vta_ramp(float e, float a, float b) {
	float u = e <= a ? 0.0f : e >= b ? 1.0f : (e - a) / (b - a);
	return u * u * (3.0f - 2.0f * u);
}
/* The PSP's start-up wave, measured from a real PSP booting: its top edge at 8 points across,
 * every 1/16 s, each frame fitted with one long sine (1.2 screens; within 1-5% of the height).
 * Every 1/8 s from the first frame the waves show: centre line, swing, crest (it races right
 * ~1.4 screens, flattening while fastest, then creeps at its normal pace). */
#define VTA_INTRO_ROWS 25
static const float vta_intro_c[VTA_INTRO_ROWS] = {0.598f, 0.628f, 0.635f, 0.627f, 0.61f, 0.588f, 0.573f, 0.56f, 0.545f,
	0.531f, 0.524f, 0.523f, 0.524f, 0.523f, 0.525f, 0.525f, 0.526f, 0.531f, 0.529f, 0.534f, 0.535f, 0.537f, 0.538f, 0.54f, 0.54f};
static const float vta_intro_a[VTA_INTRO_ROWS] = {0.149f, 0.113f, 0.049f, 0.059f, 0.089f, 0.093f, 0.103f, 0.108f, 0.112f,
	0.117f, 0.121f, 0.136f, 0.144f, 0.15f, 0.156f, 0.164f, 0.165f, 0.165f, 0.169f, 0.169f, 0.169f, 0.172f, 0.174f, 0.172f, 0.172f};
static const float vta_intro_x[VTA_INTRO_ROWS] = {0.647f, 0.794f, 0.964f, 1.325f, 1.458f, 1.513f, 1.586f, 1.663f, 1.726f,
	1.778f, 1.824f, 1.858f, 1.872f, 1.889f, 1.901f, 1.915f, 1.932f, 1.941f, 1.957f, 1.965f, 1.97f, 1.981f, 1.991f, 1.998f, 2.005f};
#define VTA_PSP_WAVE 1.2f   /* the PSP's wave: its length, in screens */
#define VTA_PSP_DRIFT 0.05f /* the PSP's idle wave: screens a second it drifts right */
#define VTA_INTRO_END 4.5f /* the table's 3 s, then 1.5 s settling into the PSP's idle wave */

/* The start-up at e seconds: 1 while it runs, 0 once over (k then the first moment) */
static inline int vta_intro_at(int kind, float e, vta_intro_k *k) {
	k->w = 0.0f, k->xc = vta_intro_x[0], k->c = vta_intro_c[0], k->a = vta_intro_a[0];
	if (e < 0.0f || kind != WI_PSP || e >= VTA_INTRO_END)
		return 0;
	float r = e * 8.0f;
	int i = (int)r;
	if (i >= VTA_INTRO_ROWS - 1) {
		/* past the table: it keeps creeping right at the PSP's idle pace (VTA_PSP_DRIFT) */
		float last = VTA_INTRO_ROWS - 1;
		k->xc = vta_intro_x[VTA_INTRO_ROWS - 1] + VTA_PSP_DRIFT * (e - last / 8.0f);
		k->c = vta_intro_c[VTA_INTRO_ROWS - 1], k->a = vta_intro_a[VTA_INTRO_ROWS - 1];
	} else {
		float f = r - (float)i;
		k->xc = vta_intro_x[i] + (vta_intro_x[i + 1] - vta_intro_x[i]) * f;
		k->c = vta_intro_c[i] + (vta_intro_c[i + 1] - vta_intro_c[i]) * f;
		k->a = vta_intro_a[i] + (vta_intro_a[i + 1] - vta_intro_a[i]) * f;
	}
	/* then the PSP's idle (video.c): the same long wave drifting right, 3/4 of the look, the
	 * theme's own layers the other 1/4 (it stays lively, never flattens) */
	k->w = 1.0f - 0.25f * vta_ramp(e, 3.0f, VTA_INTRO_END);
	return 1;
}

/* The sky's colour at (fx, fy), 0..1 across / down its area (not clamped) */
static inline void vta_sky_at(const vta_skyfx *y, float fx, float fy, float *c) {
	for (int n = 0; n < 3; n++)
		c[n] = fy < y->at ? y->top[n] + (y->horizon[n] - y->top[n]) * (fy / y->at)
		                  : y->horizon[n] + (y->bottom[n] - y->horizon[n]) * ((fy - y->at) / (1.0f - y->at));
	for (int g = 0; g < 2; g++) {
		const float *v = y->glow[g];
		if (v[2] <= 0.0f)
			continue;
		/* round on a 960 x 544 screen: across in widths, down in heights scaled to widths */
		float dx = (fx - v[0]) / v[2], dy = (fy - v[1]) * (544.0f / 960.0f) / v[2], d2 = dx * dx + dy * dy;
		if (d2 >= 1.0f)
			continue;
		float w = (1.0f - d2) * (1.0f - d2);
		for (int n = 0; n < 3; n++)
			c[n] += w * v[3 + n];
	}
}

/* An Effect (m_vtaExtensions/m_effects/Effect) with one particle Emitter, or Tracks. Screen units are
 * pixels on the 960x544 screen, origin top-left, y down; angles in degrees, 0 = right,
 * 90 = up; ranges are "min max" (one number = both). */
typedef struct {
	int id;
	char image[64];    /* PNG in the theme folder (decoded by the Vita's own Paf) */
	int attach;        /* 0 page: scrolls with its page; 1 background: stays like the wave, in
	                      front of the page image; 2 background behind the page image */
	int front;         /* 0 behind the icons; 1 in front (later) */
	int hide_wave;     /* 1: the page's wave is off while this shows (later) */
	int covers;        /* hide_wave only because it covers the screen (a backdrop, not a wave of its own) */
	int start_after;   /* start="afterFade": held still while the page fades in, then moves */
	int prewarm;       /* 1 (default): a page appears mid-flight; prewarm="0": starts empty */
	/* clock="song" from="s" to="s": its time is the theme music's position (in the music's loop)
	 * less `from`; it shows from `from` to `to` (fading over SONG_FADE), particles only spawn
	 * then. No music playing: its own clock, always shown. */
	int song_clock;
	float song_from, song_to; /* song_to < 0: to the end */
	int max;           /* particles alive at once (<= FX_MAX_SPRITES) */
	float rate;        /* spawned per second */
	float life[2];     /* seconds */
	float area[4];     /* spawn rectangle: x y w h */
	float speed[2];    /* px/s */
	float angle[2];    /* degrees */
	float gravity[2];  /* px/s^2, x right, y down */
	float size[2];     /* px at spawn */
	float grow;        /* size multiplier at the end of life */
	float spin[2];     /* degrees/s */
	float alpha[2];    /* opacity at birth and death */
	float fade_in;     /* seconds each particle takes to fade in from 0 */
	float color[3];    /* tint, multiplies the picture */
	int kind;          /* 0 particles (Emitter), 1 tracks */
	int tile;          /* tracks: the picture repeats to fill the screen (patterns) */
	int frames;        /* animation: pictures in turn (image names the first: name_00.png, name_01.png ...) */
	float fps;         /* frames a second */
	int frame_pingpong;/* frameLoop="pingpong": forwards then back */
	int stream;        /* stream="1": frames read from the card as they play (video), up to 9000 */
	float scroll[2];   /* tracks: px/s the picture (or its tiling) moves, x right, y down */
	/* music (step 4): pulse="band size alpha" scales size by 1 + size*v and alpha by
	 * 1 - alpha + alpha*v; musicRate="band amount" spawns particles amount*v times faster too */
	int pulse_band;    /* MB_* + 1, 0 = none */
	float pulse_size, pulse_alpha;
	int rate_band;     /* MB_* + 1, 0 = none */
	float rate_amt;
	/* kind 2: <Bars count area gap mirror color alpha/>: a bar per band, heights from the music */
	float bar_area[4]; /* x y w h: bars stand on the bottom edge (mirror: grow both ways from the middle) */
	float bar_gap;     /* 0..0.9 of each bar's slot left empty */
	int bar_mirror;
	float bar_alpha;
	int track_count;
	vta_track tracks[FX_TRACKS];
	vta_wavefx wr;     /* <WaveRender>: our own wave (kind 1, one track) */
	vta_skyfx sky;     /* a WaveRender's <Sky> (its own effect, see SKY_ID) */
	int sky_id;        /* a WaveRender with a sky: the sky effect's id (0 = none) */
	int stars;         /* a WaveRender with sparkle: its sharp specks' sprites (0 or VTA_STARS), after its own */
} vta_effect;

/* <Music section field band add/> in a CustomWave: the field (up to 4 floats) gets add * value
 * of the band added every frame while the wave is on screen. */
#define WAVE_MUSIC 8
typedef struct {
	unsigned short off;  /* byte offset in the wave's parameters */
	unsigned char band;  /* MB_* + 1 */
	unsigned char n;     /* floats */
	float add[4];
} vta_wave_bind;

typedef struct {
	int id;
	int base;        /* basedOn stock wave */
	unsigned char param[WAVE_SIZE] __attribute__((aligned(16)));
	float speed;     /* its own FFTWave time_step for the motion; < 0 = the Vita's built-in speed */
	int music_count;
	vta_wave_bind music[WAVE_MUSIC];
} vta_wave;

/* music.c: the theme music as it plays (SceShell's BGM port), analysed once a frame. */
#define MUSIC_BARS 16
enum { MB_LEVEL, MB_BASS, MB_MID, MB_TREBLE, MB_BEAT, MB_PEAK, MB_BAR0 };
typedef struct {
	int playing;
	float level, bass, mid, treble; /* 0..1 */
	float beat;                     /* on a beat: as loud as the bass is then, then falls away */
	float peak;                     /* on a loud hit anywhere in the music: as loud as it is, then falls away */
	float bars[MUSIC_BARS];         /* 40 Hz .. 16 kHz */
	float song_s;                   /* seconds since the music port opened */
} vta_music;
void music_start(void);
void music_stop(void);
const vta_music *music_frame(float dt);
void music_want(int on);
float music_band(const vta_music *m, int band);
/* The theme music's loop (seconds): where the song position goes back to, and from where. */
void music_song_loop(float start, float end);
/* Where the theme music is now (seconds, its loop applied), from the samples SceShell has played
 * on its BGM port; -1 when no music is on. Cheap (no analysis): any thread. */
float music_song_s(void);
#define SONG_FADE 0.25f
/* The user's switches (config.txt: music, music_icons, music_status, music_waves, music_effects;
 * all on unless set to 0, read again live): may this part follow the music? */
enum { VTA_MUSIC_ICONS = 1, VTA_MUSIC_STATUS = 2, VTA_MUSIC_WAVES = 4, VTA_MUSIC_EFFECTS = 8 };
int vta_music_on(int what);

typedef struct {
	char theme_id[64];
	int entry_count;
	vta_entry entries[MAX_ENTRIES];
	int wave_count;
	vta_wave waves[MAX_WAVES];
	int effect_count;
	vta_effect effects[MAX_EFFECTS];
	/* <MusicUI iconPulse="band amount" iconTint="band amount r g b"/>: the home icons follow the music */
	int ui_pulse_band, ui_tint_band; /* MB_* + 1, 0 = none */
	float ui_pulse, ui_tint, ui_tint_rgb[3];
	int ui_status_band;              /* statusTint="band amount r g b": the status bar */
	float ui_status, ui_status_rgb[3];
	int ui_shake_band;               /* screenShake="band sensitivity": the pages shake */
	float ui_shake;                  /* 0..1 */
	int anim_count;
	vta_anim anims[MAX_ANIMS];
	int anim_default; /* m_customAnimations scroll="id": every page's, unless it sets its own; 0 = stock */
	/* <MotionDepth style strength/>: the home icons follow the Vita's tilt (anim.cpp) */
	int depth_style, depth_strength;      /* VTA_DEPTH_*, strength 0 subtle .. 3 strongest */
	/* <IconLayout layout strength folders folderStrength/>: home icons (and an open folder's) laid out */
	int layout, layout_strength;          /* VTA_LAYOUT_* */
	int folder_layout, folder_strength;
	/* <AppPageAnimation effects .../>: the LiveArea pages turn as you swipe between them */
	int app_on;
	vta_anim app_anim;
	/* <AppPageAnimation><Forward><Leaving><Key at x y scale rotX rotY rotZ alpha slide ease/>...
	 * </Leaving><Arriving>..</Arriving></Forward><Back>..</Back></AppPageAnimation>: a swipe made
	 * by hand, used instead of the effects. Back missing = Forward mirrored (and the other way). */
	int app_custom;
	vta_page_track app_tracks[APP_TRACKS];
	/* <m_systemIcons><m_store><m_iconFilePath>icon_store.png</m_iconFilePath></m_store>...:
	 * the stock icon scheme, for apps stock themes can't change ("" = left as it is) */
	char sysicon[SYSICONS][64];
	/* the BGM's loop (seconds of output): it plays to bgm_loop[1], then from bgm_loop[0] (its
	 * smpl loop, else the whole song; bgm_loop[1] = 0: not read) */
	float bgm_loop[2];
} vta_theme;

/* anim.cpp: theme scroll animations, each frame on SceShell's main thread (from fx.c). */
void vta_anim_frame(const vta_theme *t);
/* fx.c: page pictures drawn by us while an animated page scrolls */
int vta_anim_effect(const char *name, int len); /* an effect's number by engram's key, -1 unknown */

/* Reads <dir>/theme.xml. Returns 1 when it has m_vtaExtensions with usable data, 0 when it
 * has none (the plugin stays idle), <0 on a read error. get_base fills a stock wave's values. */
int theme_load(const char *dir, vta_theme *t, int (*get_base)(int slot, void *out));
/* The theme's CustomWave / Effect with this id (NULL if none, or no theme). */
const vta_wave *vta_wave_by_id(const vta_theme *t, int id);
const vta_effect *vta_effect_by_id(const vta_theme *t, int id);

/* appdb.c: home page rows read straight from app.db's file (read-only). */
typedef struct {
	int valid;
	int wave;            /* bgColor: the stock wave the Vita saved for the page */
	char file[PATH_LEN]; /* themeFile: full image path, "" for a wave-only page */
} page_row;
/* Returns the number of rows, -2 if app.db was being written (try later), -1 on error. */
int appdb_read_rows(page_row out[MAX_PAGES]);
/* iconload.c: the theme's system icons, given to the shell when it loads them */
void vta_sysicons_frame(const vta_theme *t, const char *dir);
void iconload_start(void);
void iconload_stop(void);
void iconload_boot_theme(const char *dir);

/* page.cpp: the home page on screen (1-based), from topmenu's scroll position; 0 if unknown. */
int vta_current_page(void);

/* main.c: the active theme with custom waves (NULL when idle). */
const vta_theme *vta_active_theme(void);
void vta_reapply(void); /* decide the wave on screen again (after a picker choice) */

/* picker.c: custom wave tiles in the stock background picker + the per-page choices. */
void picker_start(unsigned int shell_nid);
void picker_stop(void);
void choices_load(const char *dir, int keep_saved);
void picker_choices_check(const vta_theme *t);
int picker_choice(int page); /* custom wave id picked for the page (PICK_EFFECT + id: an effect), 0 = none */
int picker_gen(void);         /* changes whenever a choice does */
int vta_rows_gen(void);       /* changes whenever the home page rows (app.db) do */

void picker_rows_seen(const page_row *rows, const char *theme_dir);
const char *vta_page_file(int page); /* main.c: the page's image from app.db, NULL if unknown */
int picker_is_open(void);            /* picker.c: the wave picker is up */

/* main.c: the active theme's background shown on a home page (NULL if none/unknown), and the
 * active theme's folder. */
const vta_entry *vta_page_entry(int page);
/* The page's effect ids (its entry's, changed by a wave-picker choice). PICK_EFFECT + id = a picked
 * replacement effect in picker choices (custom wave ids are small). */
#define PICK_EFFECT 0x10000
#define PICK_SET    0x20000 /* + entry index: that background's wave-layer effects (its backdrop), wave off */
int vta_page_effect_ids(int page, int out[FX_PER_ENTRY]);
int vta_page_hides_image(int page); /* its wave-layer effects go in front of its image, on black */
const char *vta_theme_dir(void);

/* fx.c: the effects layer (main thread only). */
void fx_main_thread(void);                  /* from the wave switch: registers the frame callback */
void fx_theme_changed(const vta_theme *t);  /* before the theme memory goes (NULL) / after a load */
void fx_stop(void);                         /* module_stop */
int vta_file_solid(const char *path);
/* A layer of a wave-list tile drawn as the page's whole backdrop set (picker -> loader). */
typedef struct {
	char path[176];
	float x, y, w, h;  /* its first key: centre and size on the 960x544 screen (tile: tile size, offset) */
	float alpha;
	int tile;
} vta_thumb_layer;
int vta_loader_set_thumb(void *owner, int tag, const vta_thumb_layer *layers, int n, unsigned char *pix, int pitch,
                         unsigned char *pal, int tw, int th);
void vta_custom_wave_thumb(const unsigned char *param, unsigned char *pix, int pitch, unsigned char *pal, int w, int h);
void fx_page_current(int page, float interval); /* the wave switch: that page's effects fade in */

/* page.cpp: effect widgets. A "slot" is one of SceShell's page widgets that holds a page. */
#define FX_SLOTS 4
typedef struct {
	void *inner;  /* the page's inner widget */
	int page;     /* home page number (1-based) it shows now */
} fx_slot;
int vta_fx_slots(fx_slot out[FX_SLOTS]);                /* page widgets with content */
void *vta_fx_layer(void *inner, int make);               /* our layer on that page */
void *vta_fx_sprite(void *layer, int k, void *tex);      /* k-th sprite; made (with tex) if missing and tex given */
void vta_fx_sprite_set(void *sprite, float x, float y, float size, float rot, const float rgb[3], float a);
int vta_fx_sprite_tex(void *sprite, void *tex);
void *vta_tex_load_png(const char *path, int max_bytes, int *w, int *h); /* NULL on failure */
int vta_tex_refs(void *tex);
int vta_tex_destroy(void *tex);
long vta_pool_free(void);

#endif
