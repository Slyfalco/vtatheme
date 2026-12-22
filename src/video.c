/* Video backdrops (step 3): a .vtv file of 8-bit frames made by the app, streamed from the
 * memory card. Never the whole clip in memory: 3 pictures on the GPU side (the one shown, the
 * one shown before it that the GPU may still be drawing, one to fill) and 4 read-ahead buffers
 * that a worker thread (on cores 1-2, away from SceShell's) keeps filled with the next frames,
 * unpacking compressed frames itself. SceShell's thread only copies a ready frame into a free
 * picture (~130 KB at 480x272) when the frame changes.
 *
 * 0.11a measured raw frames at ~1.2 MB/s from the card (9 of 15 fps): frames are now zlib
 * compressed by the app (kind 1). zlib's inflate is the same code PNG frames will need.
 *
 * .vtv (little endian):
 *   0  "VTV1"          4  u16 width, u16 height     8  u32 frame count
 *   12 u32 fps x 1000  16 u32 flags                 20 u32 loop start frame
 *   24 u32 reserved x2
 *   32 u32 offsets[count + 1]   (byte offset of each frame; the last = end of file)
 *   flags & 1 (frames share data): then u32 sizes[count], each frame's stored size
 *   flags & 2 (song sections): then f32 x 3 the music they were timed to (its length, loop
 *     start, loop end: the app checks them when the theme's music changes),
 *   flags & 4 (with 2: timed on its own clock, not the music's): the sections are on the video's
 *     own time, which goes round every "length" seconds (the first of the three),
 *     u32 n (<= VID_SECTIONS), n x {f32 song from, f32 song to,
 *     u32 first frame, u32 end frame}: while the theme music is between song from and to, the
 *     video loops frames first..end-1; an empty section (first = end = 0) and the song between
 *     sections show nothing, and no frame is read for them. The video follows the
 *     music by itself (it goes back with it at its loop point).
 *   frame: u32 kind (0 raw, 1 zlib), u32 stored bytes, then (unpacked) 256 x RGBA + w*h indices
 */
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/cpu.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <zlib.h>
#include "vta.h"
#include "vmath.h"

/* zlib's zutil.o refers to these; every stream here brings its own allocator, so never called. */
void *malloc(unsigned int n) { (void)n; return NULL; }
void free(void *p) { (void)p; }

int vta_video_pictures(int w, int h, int count, void **handle, void **texs, void **pals);
int vta_frame_path(const char *first, int k, char *out, int size);
int vta_own_reserve(unsigned bytes);
void vta_own_unreserve(unsigned bytes);
void vta_own_note_short(void);
unsigned char *vta_tex_pixels(void *tex);

#define VID_PICS   3
#define VID_SECTIONS 64
#define VID_MAX_W  960
#define VID_MAX_H  544
#define VID_MAX_FRAMES 9000 /* 10 minutes at 15 fps: the offsets table stays small */
#define VID_ZMEM   (48 * 1024) /* inflate's state (~7 KB) + its 32 KB window */
#define VID_CHUNK  (8 * 1024)  /* a frame is unpacked this much at a time here, then copied in */

/* PNG / zlib decoding state: inflate with its own arena, and two rows in cached memory (the row
 * being unfiltered and the one above it), so the picture's (uncached) memory is only written. */
typedef struct png_dec {
	z_stream zs;
	int zready;
	unsigned char *zmem;
	unsigned zused;
	unsigned char *row;  /* filter byte + w */
	unsigned char *prev; /* the row above, unfiltered (w) */
	/* thumbnail mode (tw > 0): any size of PNG (up to 1039 wide) scaled into tw x th, whole and
	 * centred (nearest pixel); the rest filled with the PNG's first pixel (usually clear) */
	int tw, th;
} png_dec;

typedef struct vta_video {
	SceUID fd;
	int w, h, loop_start;
	volatile int count;    /* PNG frames: lowered by the reader when a frame file is missing */
	float fps;
	unsigned *offsets;     /* count + 1 */
	unsigned *sizes;       /* flags & 1 (shared frames): each frame's size (count); else none */
	SceUID offsets_blk;
	/* the worker's memory: a stored frame as read + PNG rows + inflate (or our wave's drawing) */
	SceUID buf_blk;
	unsigned buf_bytes;    /* counted in the plugin's memory budget */
	unsigned char *packed;
	unsigned packed_max;
	unsigned char *scratch; /* our wave: drawn here (cached), then copied into the picture */
	unsigned char *chunk;   /* a .vtv frame: unpacked here a piece at a time, then copied into
	                         * the picture (the picture's memory is slow to read, and unpacking
	                         * reads back what it wrote: straight in, a frame took ~60 ms) */
	png_dec dec;
	unsigned char pal_tmp[1024]; /* a frame's palette, built here, copied in last */
	int png;                /* a folder of 8-bit PNG frames instead of a .vtv */
	int gen;                /* our own wave (WaveRender): frames are drawn, not read */
	vta_wavefx wf;          /* its settings (a copy: the theme's memory may go first) */
	/* morph (another page's WaveRender takes this one over): the worker blends wf from mo_from
	 * to mo_to over mo_secs from mo_t0. Requests come from SceShell's thread through req (a
	 * sequence count, odd while it is being written). */
	vta_wavefx mo_from, mo_to, mo_req;
	float mo_t0, mo_secs, mo_req_secs;
	int morphing;
	float psp_off;          /* intro="psp": the idle wave's crest = drift clock + this (set by the start-up) */
	volatile unsigned mo_seq, mo_seen;
	vta_wrstate ws;         /* its running state (worker) */
	char first[PATH_LEN + 80];

	volatile int want;     /* the frame showing now (the worker reads it and the next ones) */
	volatile int sec_a, sec_b; /* a song section playing: it loops frames sec_a..sec_b-1 (none: equal) */
	int nsec;              /* the file's song sections (flags & 2) */
	float own_len;         /* flags & 4: its sections are on its own time, round this long (s) */
	float sec_song[VID_SECTIONS][2];
	int sec_frame[VID_SECTIONS][2];
	volatile int stop;
	volatile int ended;    /* the reader thread has finished */
	SceUID thread;
	SceUID wake;           /* signalled when a new frame is wanted: the worker sleeps until then
	                        * (no polling while the home screen isn't drawn, e.g. screen off) */
	/* pictures */
	void *own;
	void *pic[VID_PICS];
	void *pal[VID_PICS];
	unsigned char *pix[VID_PICS];    /* their pixels (rows w bytes apart: w a multiple of 16) */
	volatile int pic_frame[VID_PICS]; /* frame held, -1 none, -2 being written */
	volatile int shown, before;      /* picture shown now and the one before it (the GPU may still draw it) */
	volatile int target;             /* the third: the worker writes the next frame straight into it */
	volatile int lock;               /* held by the worker while it writes; SceShell's thread only tries */
	volatile int done;               /* the frame the worker finished last (-1 none) */
	volatile unsigned read_us;       /* how long reading a frame takes (average): the worker reads
	                                  * that far ahead, so the frame is ready when it's due */
	vta_star star[VID_PICS][VTA_STARS]; /* each picture's sharp specks (sprites), drawn with it */
} vta_video;

/* Where the frame drawn into pix puts its sharp specks: that picture's own list. */
static vta_star *wr_stars_for(vta_video *v, const unsigned char *pix) {
	for (int k = 0; k < VID_PICS; k++)
		if (v->pix[k] == pix)
			return v->star[k];
	return NULL;
}

/* The shown picture's sharp specks (SceShell's thread; the worker never writes the shown one). */
const vta_star *vta_video_stars(vta_video *v) {
	return v && v->gen ? v->star[v->shown] : NULL;
}

static vta_video vids[2]; /* at most two videos at once */

/* The start-up clock (vta.h's intro): armed by a theme load, started by the first intro sky or
 * wave to show, read by SceShell's thread (the sky) and the worker (the wave). */
static volatile int intro_state; /* 0 none / over, 1 armed, 2 running */
static volatile int intro_kind;
static volatile unsigned intro_t0;
void vta_intro_arm(void) {
	intro_state = 1;
}
/* SceShell's thread, each frame: whether the home screen is in sight, while one waits */
static volatile int intro_seen; /* the home screen is in sight (SceShell's thread, each frame) */
void vta_intro_tick(void) {
	if (intro_state != 1)
		return;
	intro_seen = vta_home_seen(); /* asked only while one waits */
}
void vta_intro_start(int kind) {
	if (intro_state != 1 || !kind || !intro_seen)
		return; /* behind the lock screen (boot) or an app (a theme change in Settings): it waits */
	intro_kind = kind;
	intro_t0 = sceKernelGetProcessTimeLow();
	__sync_synchronize();
	intro_state = 2;
}
void vta_intro_hold(int kind) {
	if (intro_state == 2 && kind == intro_kind)
		intro_t0 = sceKernelGetProcessTimeLow();
}
float vta_intro_time(int kind) {
	if (intro_state == 1 && kind)
		return 0.0f; /* armed: held at its first moment until it shows (no flash of the plain look) */
	if (intro_state != 2 || kind != intro_kind)
		return -1.0f;
	float e = (float)(sceKernelGetProcessTimeLow() - intro_t0) / 1000000.0f;
	if (e > 30.0f)
		intro_state = 0; /* long over: never again until the next load */
	return e;
}

static unsigned unpacked_bytes(const vta_video *v) {
	return 1024 + (unsigned)(v->w * v->h);
}

static voidpf z_alloc(voidpf opaque, uInt items, uInt size) {
	png_dec *d = (png_dec *)opaque;
	unsigned n = ((unsigned)items * size + 15) & ~15u;
	if (d->zused + n > VID_ZMEM)
		return Z_NULL;
	void *p = d->zmem + d->zused;
	d->zused += n;
	return p;
}

static void z_free(voidpf opaque, voidpf p) {
	(void)opaque;
	(void)p; /* the arena goes with the video */
}

static int paeth(int a, int b, int c) {
	int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
	return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

static int z_begin(png_dec *d) {
	if (!d->zready) {
		sceClibMemset(&d->zs, 0, sizeof(d->zs));
		d->zs.zalloc = z_alloc;
		d->zs.zfree = z_free;
		d->zs.opaque = d;
		if (inflateInit(&d->zs) != Z_OK)
			return -1;
		d->zready = 1;
	} else {
		inflateReset(&d->zs);
	}
	return 0;
}

/* An 8-bit indexed PNG (non-interlaced, w x h) of n bytes into pal (256 x RGBA, from PLTE + tRNS)
 * and pix (rows pitch bytes apart). Rows are unfiltered in d's cached rows, then copied out, so pix
 * may be a picture's uncached memory. 0 ok, -2 not 8-bit indexed of that size, -1 broken. */
static int png_decode(png_dec *d, const unsigned char *data, unsigned n, int w, int h, unsigned char *pal,
                      unsigned char *pix, int pitch) {
	const unsigned char *p = data, *end = data + n;
	if (n < 57 || sceClibMemcmp(p, "\x89PNG\r\n\x1a\n", 8) != 0)
		return -1;
	p += 8;
	int y = 0, fill = 0, ok_hdr = 0;
	int t_rx = 0, t_ry = 0, t_rw = 0, t_rh = 0, t_last = -1; /* thumbnail mode */
	sceClibMemset(pal, 0, 1024);
	for (int i = 0; i < 256; i++)
		pal[i * 4 + 3] = 255;
	if (z_begin(d) < 0)
		return -1;
	while (p + 12 <= end) {
		unsigned len = be32(p);
		const unsigned char *type = p + 4, *c = p + 8;
		if (len > (unsigned)(end - c) - 4)
			return -1;
		if (!sceClibMemcmp(type, "IHDR", 4)) {
			if (d->tw > 0) {
				w = (int)be32(c);
				h = (int)be32(c + 4);
				if (w < 1 || h < 1 || w > 1039)
					return -2;
				/* contain: scale = min(tw/w, th/h) */
				if (d->tw * h <= d->th * w) {
					t_rw = d->tw;
					t_rh = h * d->tw / w;
				} else {
					t_rh = d->th;
					t_rw = w * d->th / h;
				}
				t_rw = t_rw < 1 ? 1 : t_rw;
				t_rh = t_rh < 1 ? 1 : t_rh;
				t_rx = (d->tw - t_rw) / 2;
				t_ry = (d->th - t_rh) / 2;
			}
			if (len < 13 || (int)be32(c) != w || (int)be32(c + 4) != h || c[8] != 8 || c[9] != 3 || c[12] != 0)
				return -2;
			ok_hdr = 1;
		} else if (!sceClibMemcmp(type, "PLTE", 4)) {
			for (unsigned i = 0; i < len / 3 && i < 256; i++) {
				pal[i * 4] = c[i * 3];
				pal[i * 4 + 1] = c[i * 3 + 1];
				pal[i * 4 + 2] = c[i * 3 + 2];
			}
		} else if (!sceClibMemcmp(type, "tRNS", 4)) {
			for (unsigned i = 0; i < len && i < 256; i++)
				pal[i * 4 + 3] = c[i];
		} else if (!sceClibMemcmp(type, "IDAT", 4) && ok_hdr) {
			d->zs.next_in = (unsigned char *)c;
			d->zs.avail_in = len;
			while (d->zs.avail_in && y < h) {
				d->zs.next_out = d->row + fill;
				d->zs.avail_out = (unsigned)(w + 1 - fill);
				int z = inflate(&d->zs, Z_NO_FLUSH);
				fill = w + 1 - (int)d->zs.avail_out;
				if (fill == w + 1) {
					/* unfilter in place in d->row (+1), the row above in d->prev */
					unsigned char *cur = d->row + 1;
					const unsigned char *up = y ? d->prev : NULL;
					switch (d->row[0]) {
					case 0: break;
					case 1: for (int i = 1; i < w; i++) cur[i] += cur[i - 1]; break;
					case 2: if (up) for (int i = 0; i < w; i++) cur[i] += up[i]; break;
					case 3:
						for (int i = 0; i < w; i++)
							cur[i] += ((i ? cur[i - 1] : 0) + (up ? up[i] : 0)) >> 1;
						break;
					case 4:
						for (int i = 0; i < w; i++)
							cur[i] += paeth(i ? cur[i - 1] : 0, up ? up[i] : 0, i && up ? up[i - 1] : 0);
						break;
					default: return -1;
					}
					if (d->tw > 0) {
						if (y == 0) /* the space around the picture: its first pixel's colour */
							for (int r = 0; r < d->th; r++)
								sceClibMemset(pix + r * pitch, cur[0], (unsigned)d->tw);
						/* the tile rows this source row covers (several when scaling up) */
						int ty0 = t_ry + y * t_rh / h, ty1 = t_ry + (y + 1) * t_rh / h;
						for (int ty = ty0 > t_last ? ty0 : t_last + 1; ty <= ty0 || ty < ty1; ty++) {
							if (ty >= d->th)
								break;
							t_last = ty;
							unsigned char *o = pix + ty * pitch + t_rx;
							for (int tx = 0; tx < t_rw; tx++)
								o[tx] = cur[tx * w / t_rw];
						}
					} else {
						sceClibMemcpy(pix + y * pitch, cur, w);
					}
					sceClibMemcpy(d->prev, cur, w);
					y++;
					fill = 0;
				}
				if (z == Z_STREAM_END)
					break;
				if (z != Z_OK && z != Z_BUF_ERROR)
					return -1;
			}
		} else if (!sceClibMemcmp(type, "IEND", 4)) {
			break;
		}
		p = c + len + 4;
	}
	return y == h ? 0 : -1;
}

/* ---- our own wave (WaveRender) -------------------------------------------------------------
 * Ribbons like the Vita's: each a band whose centre swings on two travelling sines, with a soft
 * body and bright edges that glow out. Drawn at half resolution into palette + indices (index 0
 * clear; 63 shades per ribbon: 0 = nothing .. 62 = brightest edge), each frame for its own time,
 * with the music read as the frame is drawn. Only the rows near each ribbon are touched. */
#define WR_SHADES 63
#define WR_TWO_PI 6.2831853f

static float wr_sin(float x) {
	x = x - WR_TWO_PI * (float)(int)(x * (1.0f / WR_TWO_PI)); /* a multiply: a divide is slow on the Vita */
	if (x < 0.0f)
		x += WR_TWO_PI;
	if (x > 3.14159265f)
		x -= WR_TWO_PI; /* -pi..pi */
	float y = 1.27323954f * x - 0.405284735f * x * (x < 0.0f ? -x : x);
	return 0.225f * (y * (y < 0.0f ? -y : y) - y) + y;
}

/* What a frame of our wave gets from outside: per layer music multipliers, the colour mix, the
 * music bars (spectrum shapes) and the running ripples. */
#define WR_RIPPLES  4
#define WR_RIP_LIFE 0.9f /* seconds a ripple takes to reach the ends */
typedef struct {
	float ampk[WR_LAYERS], glowk[WR_LAYERS], colk[WR_LAYERS];
	float bars[MUSIC_BARS];
	float rip[WR_LAYERS][WR_RIPPLES]; /* start times (s), < 0 none */
	float tl[WR_LAYERS];              /* how far each layer has travelled (time x speed) */
	vta_star *star;                   /* NULL: none; else the first sparkle layer's sharp specks go here */
	float iw, ixc;                    /* a start-up: how much the curve is its one long wave, its crest */
} wr_in;

/* How a layer uses the 255 palette entries: S shades (faint .. brightest edge) of each of C
 * colours along the wave, from index base. Fading layers with the same colours share one set
 * (the shades are only opacity + colour; the brightest layer's alpha/glow shape the colour). Without
 * colorEnd: 63 shades, 1 colour, as before. A set fading along gets as many shades as fit (up to
 * 63) in at least 4 colours (3 if tight); colours (and shades under 48) are dithered with a 4x4
 * pattern so neither the glow nor the fade shows steps. Same memory either way. */
typedef struct {
	int base, S, C, owner; /* owner: the layer whose palette set this is (itself or an earlier one) */
	int add;               /* blend="add": pixels add up light (0..255 = the ramp's index) */
	short qi[129], qo[129]; /* shade x16 - 16 by u*32 (WR_LUT + 1): inside / outside the shape */
} wr_lay;

static const unsigned char wr_bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static int same_colours(const vta_wlayer *a, const vta_wlayer *b) {
	for (int c = 0; c < 3; c++)
		if (a->color[c] != b->color[c] || a->edge[c] != b->edge[c] ||
		    (a->along && (a->color_end[c] != b->color_end[c] || a->edge_end[c] != b->edge_end[c])) ||
		    (a->has2 && (a->color2[c] != b->color2[c] || a->edge2[c] != b->edge2[c])))
			return 0;
	return a->along == b->along && a->has2 == b->has2 && a->cycle == b->cycle && a->col_band == b->col_band &&
	       a->col_music == b->col_music && a->glow_band == b->glow_band && a->glow_music == b->glow_music;
}

static int wr_alloc(const vta_wavefx *g, wr_lay *lay) {
	if (g->add) {
		/* one ramp of 255 for everything: a pixel's index is the light added up there */
		for (int l = 0; l < g->layers; l++)
			lay[l].base = 1, lay[l].S = 255, lay[l].C = 1, lay[l].owner = 0, lay[l].add = 1;
		return 256;
	}
	for (int l = 0; l < g->layers; l++)
		lay[l].add = 0;
	int along = 0, plain = 0;
	for (int l = 0; l < g->layers; l++) {
		lay[l].owner = l;
		for (int j = 0; j < l; j++)
			if (g->layer[l].along && lay[j].owner == j && same_colours(&g->layer[j], &g->layer[l])) {
				lay[l].owner = j;
				break;
			}
		if (lay[l].owner == l)
			along += g->layer[l].along, plain += !g->layer[l].along;
	}
	/* plain sets keep 63 shades when they can; a fading set gets at least 3 colours x 28 */
	int sp = WR_SHADES, ca = 1, sa = WR_SHADES;
	if (along) {
		if (plain && plain * sp > 255 - along * 84)
			sp = (255 - along * 84) / plain;
		int b = (255 - plain * sp) / along; /* entries per fading set */
		ca = b / WR_SHADES;
		ca = ca < 3 ? (b >= 4 * 40 ? 4 : 3) : ca > 8 ? 8 : ca; /* 2 colours dithered showed as a checker */
		sa = b / ca;
		sa = sa > WR_SHADES ? WR_SHADES : sa;
	}
	int next = 1;
	for (int l = 0; l < g->layers; l++) {
		if (lay[l].owner != l) {
			const wr_lay *o = &lay[lay[l].owner];
			lay[l].base = o->base, lay[l].S = o->S, lay[l].C = o->C;
			continue;
		}
		lay[l].base = next;
		lay[l].S = g->layer[l].along ? sa : sp;
		lay[l].C = g->layer[l].along ? ca : 1;
		next += lay[l].S * lay[l].C;
	}
	return next; /* the first entry left over */
}

static void wave_palette(const vta_wavefx *g, const wr_lay *lay, const wr_in *in, unsigned char *pal) {
	sceClibMemset(pal, 0, 1024);
	if (g->add) {
		/* light added up: faint = the first layer's colour, see-through; strong = its edge colour */
		const vta_wlayer *y = &g->layer[0];
		float k = y->has2 ? in->colk[0] : 0.0f;
		for (int i = 1; i < 256; i++) {
			float val = (float)i / 255.0f, e = clamp01((val - 0.25f) / 0.75f);
			e = e * e * (3.0f - 2.0f * e);
			unsigned char *p = pal + 4 * i;
			for (int c = 0; c < 3; c++) {
				float b = y->color[c] + (y->color2[c] - y->color[c]) * k;
				float ed = (y->edge[c] + (y->edge2[c] - y->edge[c]) * k) * in->glowk[0];
				p[c] = (unsigned char)(clamp01(b + (ed - b) * e) * 255.0f);
			}
			p[3] = (unsigned char)(clamp01(val * 1.25f) * 255.0f);
		}
		return;
	}
	for (int l = 0; l < g->layers; l++) {
		if (lay[l].owner != l)
			continue;
		const vta_wlayer *y = &g->layer[l];
		float k = y->has2 ? in->colk[l] : 0.0f;
		/* a shared set's colours follow its brightest layer (the one seen most) */
		float alpha = y->alpha, glow = y->glow;
		for (int j = l + 1; j < g->layers; j++)
			if (lay[j].owner == l && g->layer[j].glow > glow)
				alpha = g->layer[j].alpha, glow = g->layer[j].glow;
		for (int ci = 0; ci < lay[l].C; ci++) {
			float m = lay[l].C > 1 ? (float)ci / (float)(lay[l].C - 1) : 0.0f; /* left .. right */
			float body[3], edge[3];
			for (int c = 0; c < 3; c++) {
				float b = y->along ? y->color[c] + (y->color_end[c] - y->color[c]) * m : y->color[c];
				float e = y->along ? y->edge[c] + (y->edge_end[c] - y->edge[c]) * m : y->edge[c];
				body[c] = b + (y->color2[c] - b) * k;
				edge[c] = (e + (y->edge2[c] - e) * k) * in->glowk[l];
			}
			int S = lay[l].S;
			for (int q = 0; q < S; q++) {
				float val = (float)(q + 1) / (float)S; /* opacity of the shade */
				float e = clamp01((val - alpha) / (glow - alpha + 0.0001f));
				e = e * e;
				unsigned char *p = pal + 4 * (lay[l].base + ci * S + q);
				for (int c = 0; c < 3; c++)
					p[c] = (unsigned char)(clamp01(body[c] + (edge[c] - body[c]) * e) * 255.0f);
				p[3] = (unsigned char)(clamp01(val) * 255.0f);
			}
		}
	}
}

/* 1/(1 + u^4) for u = i/32, i = 0..WR_LUT: the falloff of an edge glow */
#define WR_LUT 128
static float wr_fall[WR_LUT + 1];
static int wr_fall_ready;
/* 2^20 / n for a length of n/16 pixels (n 16..1023): a strip's light per pixel without a divide */
static int wr_rcp[1024];

static float wr_frac(float x) {
	return x - (float)(int)x + (x < 0.0f && x != (float)(int)x ? 1.0f : 0.0f);
}

/* The main wave's shape at angle a, -1..1 */
static float wr_shape(int shape, float a) {
	switch (shape) {
	case WS_SAW: /* three harmonics: soft corners */
		return 0.6f * (wr_sin(a) - 0.5f * wr_sin(2.0f * a) + 0.333f * wr_sin(3.0f * a));
	case WS_SQUARE: {
		float s = 2.5f * wr_sin(a);
		return s > 1.0f ? 1.0f : s < -1.0f ? -1.0f : s;
	}
	case WS_TRIANGLE: {
		float u = wr_frac(a / WR_TWO_PI + 0.25f);
		return 4.0f * (u < 0.5f ? 0.5f - u : u - 0.5f) - 1.0f;
	}
	case WS_NOISE:
		return 0.55f * wr_sin(a) + 0.3f * wr_sin(2.71f * a + 1.3f) + 0.15f * wr_sin(6.13f * a + 0.7f);
	default:
		return wr_sin(a);
	}
}

/* One layer's curve for a frame */
typedef struct {
	const vta_wlayer *L;
	float W, H, k1, k2, k3, a1, a2, a3, swing, t;
	const float *bars, *rip;
	float rip_amp;
	int limit;  /* keep the curve inside the picture column by column (softly) */
	float iw, ixc; /* the start-up's one long wave: its weight and crest (wr_in) */
	float pad;  /* the half thickness + glow kept clear of the edges, x the height */
} wr_curve;

static void curve_begin(wr_curve *c, const vta_wlayer *L, const wr_in *in, int l, float t, int W, int H) {
	c->L = L;
	c->W = (float)W, c->H = (float)H, c->t = t;
	float tl = in->tl[l], fr = L->freq, p = L->phase;
	c->k1 = WR_TWO_PI * 1.1f * fr / c->W, c->k2 = WR_TWO_PI * 2.2f * fr / c->W, c->k3 = WR_TWO_PI * 0.8f * fr / c->W;
	c->a1 = 0.55f * tl + p, c->a2 = -0.37f * tl + 2.0f * p, c->a3 = -0.31f * tl + 0.5f * p;
	float swing = L->height * in->ampk[l];
	float pad = L->style == WR_RIBBON || L->style == WR_LINE || L->style == WR_DOTS || L->style == WR_BARS ? 1.6f * L->thick
	            : L->style == WR_SHEET ? 1.15f * L->thick : 0.0f;
	c->pad = pad * c->H;
	c->limit = 0;
	if (L->shape < WS_FLAT && !L->tilt && !L->rise && !L->rip_band && !L->mirror) {
		/* the classic wave: its swing and glow stay inside the picture (as it always did) */
		float room = (L->y < 1.0f - L->y ? L->y : 1.0f - L->y) - 0.05f - pad;
		room = room < 0.0f ? 0.0f : room;
		swing = swing > room ? room : swing;
	} else {
		/* tilt, slant, ripples, spectrum, mirror: the swing stays, and each column is squeezed
		 * softly only where it would reach an edge (one clamp for the whole wave left it flat) */
		c->limit = 1;
	}
	c->swing = swing;
	c->bars = in->bars;
	c->rip = L->rip_band ? in->rip[l] : NULL;
	c->rip_amp = L->ripple * 0.5f * c->H;
	c->iw = in->iw, c->ixc = in->ixc;
}

/* At column x: the centre line, the curve, the half thickness and the size (tilt) */
static void curve_at(const wr_curve *c, float x, float *base, float *cy, float *half, float *scale) {
	const vta_wlayer *L = c->L;
	float fx = x / c->W; /* 0..1 */
	float s = 1.0f + L->tilt * (2.0f * fx - 1.0f);
	s = s < 0.15f ? 0.15f : s;
	float v;
	if (L->shape == WS_FLAT) {
		v = 0.0f;
	} else if (L->shape >= WS_SPECTRUM) {
		float pos = L->shape == WS_SPECTRUM ? fx : (fx < 0.5f ? 1.0f - 2.0f * fx : 2.0f * fx - 1.0f);
		pos *= (float)(MUSIC_BARS - 1);
		int i = (int)pos;
		i = i < 0 ? 0 : i > MUSIC_BARS - 2 ? MUSIC_BARS - 2 : i;
		float f = pos - (float)i;
		f = f * f * (3.0f - 2.0f * f); /* eased between bars: no corners */
		float b = c->bars[i] + (c->bars[i + 1] - c->bars[i]) * f;
		v = -2.0f * b + 0.08f * wr_sin(c->k1 * x + c->a1); /* peaks rise from the centre line */
	} else {
		/* sine: two waves (the Vita-like look); other shapes stay mostly themselves */
		float w1 = L->shape == WS_SINE ? 0.62f : 0.85f;
		v = w1 * wr_shape(L->shape, c->k1 * x + c->a1) + (1.0f - w1) * wr_sin(c->k2 * x + c->a2);
	}
	if (c->iw > 0.0f) {
		/* the PSP's one long wave, its crest (up) at ixc */
		float vi = -wr_sin(WR_TWO_PI / VTA_PSP_WAVE * (fx - c->ixc) + 1.5707963f);
		v += (vi - v) * c->iw;
	}
	float b0 = c->H * (L->y + L->rise * (fx - 0.5f));
	float y = b0 + c->H * c->swing * s * v;
	if (c->rip) {
		/* ripples: bumps running out from the middle, fading as they go */
		float from = x - 0.5f * c->W;
		from = from < 0.0f ? -from : from;
		float wid = c->W / 14.0f;
		for (int r = 0; r < WR_RIPPLES; r++) {
			float age = c->t - c->rip[r];
			if (c->rip[r] < 0.0f || age < 0.0f || age > WR_RIP_LIFE)
				continue;
			float d = from - age / WR_RIP_LIFE * 0.55f * c->W;
			d = d < 0.0f ? -d : d;
			int i = (int)(d * 32.0f / wid);
			if (i < WR_LUT)
				y -= c->rip_amp * s * wr_fall[i] * (1.0f - age / WR_RIP_LIFE);
		}
	}
	if (c->limit) {
		/* room above / below the centre line here (the reflection needs the same both ways) */
		float keep = 0.05f * c->H + c->pad * s;
		float up = b0 - keep, down = c->H - keep - b0;
		if (L->mirror)
			up = down = up < down ? up : down;
		float d = y - b0, room = d < 0.0f ? up : down, a = d < 0.0f ? -d : d;
		room = room < 1.0f ? 1.0f : room;
		if (a > 0.6f * room) {
			/* the last 40% eases in: never past the edge, never a flat top */
			float u = (a - 0.6f * room) / (0.4f * room);
			a = 0.6f * room + 0.4f * room * u / (1.0f + u);
		}
		y = b0 + (d < 0.0f ? -a : a);
	}
	*base = b0;
	*cy = y;
	*half = c->H * L->thick * s * (0.65f + 0.35f * wr_sin(c->k3 * x + c->a3));
	*scale = s;
}

/* Puts a layer's shade (x16 - 16, from its tables) at o, dithered, in the colour for cpos16 (the
 * position along the wave x (C-1) x 16), unless a more opaque one is there. */
static inline void wr_put(unsigned char *o, const wr_lay *ly, int q16, int cpos16, int x, int y, const unsigned char *pal) {
	if (q16 < -16)
		return; /* nothing here (most pixels near a wave) */
	if (ly->add) {
		int v = *o + ((q16 + 16) >> 4); /* light adds up */
		*o = (unsigned char)(v > 255 ? 255 : v);
		return;
	}
	int q = (q16 + (ly->S < 48 ? wr_bayer[y & 3][x & 3] : 0)) >> 4; /* 48+ shades: smooth as is */
	if (q < 0)
		return;
	q = q >= ly->S ? ly->S - 1 : q;
	int ci = cpos16 >> 4;
	if (cpos16 & 15) { /* between two colour steps: dithered (exactly on one: that one) */
		ci = (cpos16 + wr_bayer[(x + 2) & 3][(y + 1) & 3]) >> 4;
		ci = ci >= ly->C ? ly->C - 1 : ci < 0 ? 0 : ci;
	}
	int idx = ly->base + ci * ly->S + q;
	if (*o && pal[4 * *o + 3] > pal[4 * idx + 3])
		return;
	*o = (unsigned char)idx;
}

static int wr_cpos(const wr_lay *ly, float x, int W) {
	return ly->C > 1 ? (int)(x / (float)W * (float)(ly->C - 1) * 16.0f) : 0;
}

/* wr_put for one column, with what is the same all the way down worked out once: the dither
 * rows for this x, the colour step and whether it sits between two. Same pixels as wr_put. */
typedef struct {
	const wr_lay *ly;
	const unsigned char *pal;
	int S, base, ci, cp, between;
	unsigned char bq[4], bc[4]; /* by y & 3: the shade's and the colour's dither */
} wr_col;

static inline void wr_col_begin(wr_col *k, const wr_lay *ly, int cp, int x, const unsigned char *pal) {
	k->ly = ly, k->pal = pal, k->S = ly->S, k->base = ly->base, k->cp = cp;
	k->ci = cp >> 4, k->between = cp & 15;
	for (int j = 0; j < 4; j++) {
		k->bq[j] = ly->S < 48 ? wr_bayer[j][x & 3] : 0; /* 48+ shades: smooth as is */
		k->bc[j] = wr_bayer[(x + 2) & 3][(j + 1) & 3];
	}
}

/* not for blend="add" (its callers add the light themselves) */
static inline void wr_col_put(const wr_col *k, unsigned char *o, int q16, int y) {
	if (q16 < -16)
		return;
	int q = (q16 + k->bq[y & 3]) >> 4;
	if (q < 0)
		return;
	q = q >= k->S ? k->S - 1 : q;
	int ci = k->ci;
	if (k->between) {
		ci = (k->cp + k->bc[y & 3]) >> 4;
		ci = ci >= k->ly->C ? k->ly->C - 1 : ci < 0 ? 0 : ci;
	}
	int idx = k->base + ci * k->S + q;
	if (*o && k->pal[4 * *o + 3] > k->pal[4 * idx + 3])
		return;
	*o = (unsigned char)idx;
}

static inline void wr_add(unsigned char *o, int q16) {
	if (q16 < -16)
		return;
	int v = *o + ((q16 + 16) >> 4); /* light adds up */
	*o = (unsigned char)(v > 255 ? 255 : v);
}

/* One column of a ribbon / line / fill at centre cy (half thickness h, glow width gw) */
static void wr_column(unsigned char *pix, int x, int W, int H, int pitch, int style, float cy, float h, float gw,
                      const wr_lay *ly, const unsigned char *pal) {
	float k = 32.0f / gw;
	int cp = wr_cpos(ly, (float)x, W);
	int y0, y1;
	if (style == WR_FILL)
		y0 = (int)(cy - 3.0f * gw), y1 = H;
	else if (style == WR_FILL_UP)
		y0 = 0, y1 = (int)(cy + 3.0f * gw) + 1;
	else
		y0 = (int)(cy - h - 3.0f * gw), y1 = (int)(cy + h + 3.0f * gw) + 1;
	y0 = y0 < 0 ? 0 : y0;
	y1 = y1 > H ? H : y1;
	unsigned char *o = pix + x + y0 * pitch;
	wr_col col;
	wr_col_begin(&col, ly, cp, x, pal);
	const short *qi = ly->qi, *qo = ly->qo;
	/* fixed point (16.16): the distance below the curve x k, stepping by k a row */
	int dk = (int)(((float)y0 + 0.5f - cy) * k * 65536.0f), step = (int)(k * 65536.0f);
	if (style == WR_FILL || style == WR_FILL_UP) {
		if (style == WR_FILL_UP)
			dk = -dk, step = -step; /* depth into the surface */
		for (int y = y0; y < y1; y++, o += pitch, dk += step) {
			int i = (dk < 0 ? -dk : dk) >> 16;
			i = i > WR_LUT ? WR_LUT : i;
			int q16 = dk >= 0 ? qi[i] : qo[i];
			if (ly->add)
				wr_add(o, q16);
			else
				wr_col_put(&col, o, q16, y);
		}
		return;
	}
	int hk = (int)(h * k * 65536.0f);
	if (ly->add) {
		for (int y = y0; y < y1; y++, o += pitch, dk += step) {
			int t = (dk < 0 ? -dk : dk) - hk; /* < 0 inside the ribbon */
			int i = (t < 0 ? -t : t) >> 16;
			i = i > WR_LUT ? WR_LUT : i;
			wr_add(o, t < 0 ? qi[i] : qo[i]);
		}
		return;
	}
	for (int y = y0; y < y1; y++, o += pitch, dk += step) {
		int t = (dk < 0 ? -dk : dk) - hk; /* < 0 inside the ribbon */
		int i = (t < 0 ? -t : t) >> 16;
		i = i > WR_LUT ? WR_LUT : i;
		wr_col_put(&col, o, t < 0 ? qi[i] : qo[i], y);
	}
}

/* A sheet's per-frame tables (light x16 in shade units, by u*32 like the others): its edge glow
 * and its strands */
typedef struct {
	int edge[WR_LUT + 1], strand[WR_LUT + 1];
} wr_sheet_tab;

static void sheet_tables(const vta_wlayer *L, const wr_lay *ly, wr_sheet_tab *st) {
	float S16 = (float)ly->S * 16.0f;
	for (int i = 0; i <= WR_LUT; i++) {
		st->edge[i] = (int)(L->glow * 0.55f * wr_fall[i] * S16);
		st->strand[i] = (int)(L->glow * 0.45f * L->strand_k * wr_fall[i] * S16);
	}
}

/* One column of a sheet: a see-through band of half width wid around cy whose light is denser
 * where it is narrow (a fold, seen edge on: bright), with soft bright edges and `strands` thin
 * light lines across it (they meet at the folds). Fixed point (16.16) inside. */
static void wr_sheet_column(unsigned char *pix, int x, int W, int H, int pitch, float cy, float wid, float bright,
                            const vta_wlayer *L, const wr_lay *ly, const wr_sheet_tab *st, const unsigned char *pal) {
	int cp = wr_cpos(ly, (float)x, W);
	wr_col col;
	wr_col_begin(&col, ly, cp, x, pal);
	wid = wid < 0.5f ? 0.5f : wid;
	float gw = 1.0f + 0.12f * wid, k = 32.0f / gw;
	float S16 = (float)ly->S * 16.0f, body = L->alpha * bright * S16;
	int eb = (int)((bright > 1.0f ? 1.0f : bright) * 256.0f); /* the edges dim where the sheet is wide */
	int y0 = (int)(cy - wid - 3.0f * gw), y1 = (int)(cy + wid + 3.0f * gw) + 1;
	y0 = y0 < 0 ? 0 : y0;
	y1 = y1 > H ? H : y1;
	int w16 = (int)(wid * 65536.0f), kk = (int)(k * 256.0f), rim16 = w16 + 32768;
	int b0 = (int)(body * 0.55f), b1 = (int)(body * 0.45f);
	int invw = (int)(65536.0f / wid); /* u = ad / wid, 16.16 */
	int d16 = (int)(((float)y0 + 0.5f - cy) * 65536.0f);
	unsigned char *o = pix + x + y0 * pitch;
	for (int y = y0; y < y1; y++, o += pitch, d16 += 65536) {
		int ad = d16 < 0 ? -d16 : d16, v = 0;
		if (ad < rim16) {
			int u = (int)(((long long)ad * invw) >> 16); /* 0..1 as 16.16 */
			u = u > 65536 ? 65536 : u;
			v = b0 + (int)(((long long)b1 * ((long long)u * u >> 16)) >> 16); /* brighter towards the edges */
			int rim = rim16 - ad; /* the last pixel fades: no stair steps */
			if (rim < 65536)
				v = (int)(((long long)v * rim) >> 16);
		}
		int e = ad - w16;
		e = e < 0 ? -e : e;
		int i = (int)(((long long)e * kk) >> 24);
		if (i < WR_LUT)
			v += (st->edge[i] * eb) >> 8;
		if (v < 16)
			continue; /* under one step of light */
		if (ly->add)
			wr_add(o, v - 16);
		else
			wr_col_put(&col, o, v - 16, y);
	}
	int n = L->strands;
	if (!n)
		return;
	for (int j = 0; j < n; j++) {
		float ys = cy + ((float)(2 * j + 1) / (float)n - 1.0f) * wid * 0.9f;
		int a = (int)(ys - 3.0f), b = (int)(ys + 3.0f) + 1;
		a = a < 0 ? 0 : a;
		b = b > H ? H : b;
		int s16 = (int)(((float)a + 0.5f - ys) * 65536.0f);
		for (int y = a; y < b; y++, s16 += 65536) {
			int i = (int)(((long long)(s16 < 0 ? -s16 : s16) * 9102) >> 24); /* x 32 / 0.9 (x256) */
			if (i >= WR_LUT)
				continue;
			int v = st->strand[i];
			if (v < 16)
				continue;
			if (ly->add)
				wr_add(pix + x + y * pitch, v - 16);
			else
				wr_col_put(&col, pix + x + y * pitch, v - 16, y);
		}
	}
}

/* One column of a bar from the centre line (root) to its tip, the tip glowing */
static void wr_bar_column(unsigned char *pix, int x, int W, int H, int pitch, float root, float tip, float gw, int cp,
                          const wr_lay *ly, const unsigned char *pal) {
	(void)W;
	float k = 32.0f / gw;
	int up = tip < root;
	int y0 = up ? (int)(tip - 3.0f * gw) : (int)root, y1 = up ? (int)root : (int)(tip + 3.0f * gw) + 1;
	y0 = y0 < 0 ? 0 : y0;
	y1 = y1 > H ? H : y1;
	unsigned char *o = pix + x + y0 * pitch;
	for (int y = y0; y < y1; y++, o += pitch) {
		float d = up ? (float)y + 0.5f - tip : tip - ((float)y + 0.5f); /* into the bar > 0 */
		int i = (int)((d < 0.0f ? -d : d) * k);
		i = i > WR_LUT ? WR_LUT : i;
		wr_put(o, ly, d >= 0.0f ? ly->qi[i] : ly->qo[i], cp, x, y, pal);
	}
}

/* A round glowing dot (brightest in the middle, half bright at r + gw) at (cx, cy) */
/* bright 0..1 dims the dot: its light starts further down the fall-off, where it is that bright */
static void wr_dot(unsigned char *pix, int W, int H, int pitch, float cx, float cy, float r, float gw, float bright,
                   const wr_lay *ly, const unsigned char *pal) {
	float k = 32.0f / (r + gw), reach = r + 3.0f * gw;
	int cp = wr_cpos(ly, cx, W), add = 0;
	if (bright < 1.0f) {
		/* the first step no brighter than bright (the table only falls): halving, 7 looks */
		int lo = 0, hi = WR_LUT;
		while (lo < hi) {
			int mid = (lo + hi) >> 1;
			if (wr_fall[mid] > bright)
				lo = mid + 1;
			else
				hi = mid;
		}
		add = lo;
	}
	int x0 = (int)(cx - reach), x1 = (int)(cx + reach) + 1, y0 = (int)(cy - reach), y1 = (int)(cy + reach) + 1;
	x0 = x0 < 0 ? 0 : x0;
	x1 = x1 > W ? W : x1;
	y0 = y0 < 0 ? 0 : y0;
	y1 = y1 > H ? H : y1;
	for (int y = y0; y < y1; y++) {
		float dy = (float)y + 0.5f - cy;
		unsigned char *o = pix + y * pitch + x0;
		for (int x = x0; x < x1; x++, o++) {
			float dx = (float)x + 0.5f - cx, d2 = dx * dx + dy * dy;
			if (d2 > reach * reach)
				continue;
			int i = (int)(__builtin_sqrtf(d2) * k) + add;
			i = i > WR_LUT ? WR_LUT : i;
			wr_put(o, ly, ly->qo[i], cp, x, y, pal);
		}
	}
}

/* Draws the layers at time t into pal + pix (rows pitch apart, W x H, W <= 480; index 0 left as
 * it is = clear). Returns the first palette entry left unused. */
static int wr_draw(const vta_wavefx *g, float t, const wr_in *in, unsigned char *pal, unsigned char *pix, int W, int H,
                   int pitch) {
	vta_star *stars_out = in->star; /* taken by the first sparkle layer */
	if (!wr_fall_ready) {
		for (int i = 0; i <= WR_LUT; i++) {
			float u = (float)i / 32.0f;
			wr_fall[i] = 1.0f / (1.0f + u * u * u * u);
		}
		for (int n = 1; n < 1024; n++)
			wr_rcp[n] = (1 << 20) / n;
		wr_fall_ready = 1;
	}
	wr_lay lay[WR_LAYERS];
	int used = wr_alloc(g, lay);
	wave_palette(g, lay, in, pal);
	for (int l = 0; l < g->layers; l++) {
		const vta_wlayer *L = &g->layer[l];
		wr_lay *ly = &lay[l];
		/* shade tables by u*32, x16: inside (body brightening to the edge) and outside (glow) */
		float body = L->style == WR_LINE ? 0.0f : L->alpha, S16 = (float)ly->S * 16.0f;
		for (int i = 0; i <= WR_LUT; i++) {
			int a = (int)((body + (L->glow - body) * wr_fall[i]) * S16) - 16;
			int b = (int)(L->glow * wr_fall[i] * S16) - 16;
			ly->qi[i] = (short)a;
			ly->qo[i] = (short)b;
		}
		wr_curve c;
		curve_begin(&c, L, in, l, t, W, H);
		int passes = L->mirror ? 2 : 1;
		if (L->style == WR_DOTS) {
			int n = L->count ? L->count : 24;
			float drift = wr_frac(in->tl[l] * 0.04f);
			for (int i = 0; i < n; i++) {
				float x = wr_frac((float)i / (float)n + drift) * (float)W, b0, cy, h, s;
				curve_at(&c, x, &b0, &cy, &h, &s);
				float r = h < 1.0f ? 1.0f : h, gw = (1.2f + 0.3f * h);
				for (int p = 0; p < passes; p++)
					wr_dot(pix, W, H, pitch, x, p ? 2.0f * b0 - cy : cy, r, gw, 1.0f, ly, pal);
			}
			continue;
		}
		if (L->style == WR_CREST || L->style == WR_CREST_UP) {
			/* a thin bright crest whose light falls away to one side only (below it, or above
			 * for crestUp) over `thickness` x4 of the height: `glow` the line, `alpha` the fall.
			 * The fall is a table by whole pixels; only the line's few pixels are worked out. */
			float S16 = (float)ly->S * 16.0f, line = L->glow * S16;
			int fall = (int)((float)H * L->thick * 4.0f);
			fall = fall < 2 ? 2 : fall > 255 ? 255 : fall;
			short tab[256];
			unsigned char tab4[256]; /* blend="add": the light each step adds (what wr_put would) */
			int addn = 0;            /* steps that add any (the fall only shrinks) */
			for (int i = 0; i < fall; i++) {
				float u = 1.0f - (float)i / (float)fall;
				tab[i] = (short)(L->alpha * S16 * u * u);
				tab4[i] = (unsigned char)(tab[i] > 0 ? tab[i] >> 4 : 0);
				if (tab4[i])
					addn = i + 1;
			}
			int up = L->style == WR_CREST_UP;
			for (int x = 0; x < W; x++) {
				float b0, cy, hh, sc;
				curve_at(&c, (float)x, &b0, &cy, &hh, &sc);
				int cp = wr_cpos(ly, (float)x, W);
				int yc = (int)cy;
				float fr = cy - (float)yc;
				/* the line: a soft 5-pixel band, brightest on the curve */
				for (int k = -2; k <= 2; k++) {
					int y = yc + k;
					if (y < 0 || y >= H)
						continue;
					float d = (float)y + 0.5f - cy, e = 1.0f - (d < 0.0f ? -d : d) / 2.6f;
					if (e > 0.0f)
						wr_put(pix + y * pitch + x, ly, (int)(line * e * e) - 16, cp, x, y, pal);
				}
				/* the fall: away from the line, one side only */
				int step = up ? -1 : 1, y = yc + step, i = 0;
				(void)fr;
				unsigned char *o = pix + y * pitch + x;
				if (ly->add) {
					/* light adds up: the plain loop, stopping where the fall is spent */
					int n = up ? (y + 1 < fall ? y + 1 : fall) : (H - y < fall ? H - y : fall);
					n = n < addn ? n : addn;
					int sp = step * pitch;
					if (y >= 0 && y < H)
						for (; i < n; i++, o += sp) {
							int v = *o + tab4[i];
							*o = (unsigned char)(v > 255 ? 255 : v);
						}
					continue;
				}
				for (; i < fall; i++, y += step, o += step * pitch) {
					if (y < 0 || y >= H)
						break;
					if (tab[i] > 0)
						wr_put(o, ly, tab[i] - 16, cp, x, y, pal);
				}
			}
			continue;
		}
		if (L->style == WR_SURFACE) {
			/* a see-through sheet seen at an angle, `count` strips deep, drawn as light: each strip
			 * of it spreads the same light over however many pixels it covers on screen, so where
			 * the sheet turns edge-on (a fold) the light bunches up and glows by itself, and where
			 * it faces you it is a faint veil. Its height is worked out every 4 columns and joined. */
			int nz = L->count ? L->count : 24;
			nz = nz < 6 ? 6 : nz > 48 ? 48 : nz;
			float T = in->tl[l] * 2.5f, span = 1.12f * L->freq, mid = L->y * (float)H;
			float scale = (float)H * 0.5f * L->height / 0.25f;
			float S16 = (float)ly->S * 16.0f;
			/* the light of one strip when the sheet faces you, and the most a pixel may get */
			float ref = (float)H * 0.35f / (float)nz;
			float body = L->alpha * 0.25f * S16 * ref, cap = L->glow * S16;
			/* thickness: the narrowest a strip may be on screen, so folds glow softly (blurred),
			 * not as hard lines; tilt: how far the whole sheet slowly rocks its slope */
			float soft = L->thick * (float)H, rock = L->tilt * wr_sin(0.025f * T + L->phase);
			float lite[49];
			for (int i = 0; i < nz; i++) {
				float z = -1.0f + 2.0f * ((float)i + 0.5f) / (float)nz, az = z < 0.0f ? -z : z;
				float fade = az < 0.7f ? 1.0f : 1.0f - (az - 0.7f) / 0.3f; /* soft far and near edges */
				lite[i] = body * fade * (0.85f + 0.15f * wr_sin(14.0f * z + 1.5708f)); /* faint silk lines */
			}
			/* what depends only on the depth: once a frame, not at every point */
			float zb[49], zbx[49], zc[49], zd[49], zdx[49], zy[49], zs[49];
			for (int i = 0; i <= nz; i++) {
				float z = -1.0f + 2.0f * (float)i / (float)nz;
				zb[i] = 1.6f * z - 0.06f * T + 1.5708f, zbx[i] = 1.0f + 0.5f * z;
				zc[i] = z * (5.2f + 1.4f * z) - 0.09f * T + 1.5708f;
				zd[i] = 9.0f * z + 0.075f * T, zdx[i] = 2.0f - 0.5f * z;
				zy[i] = 0.06f * z, zs[i] = scale / (1.0f + 0.1f * z);
			}
			int lite_i[48], cap_i = (int)cap, H16 = H << 16, soft16 = (int)(soft * 65536.0f);
			for (int i = 0; i < nz; i++)
				lite_i[i] = (int)lite[i];
			/* the heights every SEG columns, joined straight (they change slowly along) */
			enum { SEG = 8 };
			float p0[49], p1[49];
			for (int x0 = 0; x0 < W; x0 += SEG) {
				for (int side = 0; side < 2; side++) {
					float *pp = side ? p1 : p0;
					if (!side && x0 > 0)
						continue; /* the left edge is the last segment's right edge */
					float fx = (float)(x0 + SEG * side) / (float)W;
					float X = span * (2.0f * fx - 1.0f), base = mid + (L->rise + rock) * (fx - 0.5f) * (float)H - 0.25f * scale;
					float a = 1.3f * X + 0.08f * T + L->phase, sa = 0.12f * wr_sin(a), wd = 0.13f + 0.05f * wr_sin(a + 1.5708f);
					float cx = 0.7f * X;
					for (int i = 0; i <= nz; i++) {
						float y = sa + wd * wr_sin(zb[i] + X * zbx[i]) * wr_sin(zc[i] + cx) + 0.04f * wr_sin(zd[i] + X * zdx[i]) + zy[i];
						pp[i] = base - y * zs[i];
					}
				}
				/* across the segment in whole numbers (16.16): no float compares or conversions
				 * per strip, which stall the Vita's CPU (the float unit hands each one over) */
				int pc[49], pd[49];
				for (int i = 0; i <= nz; i++) {
					pc[i] = (int)(p0[i] * 65536.0f);
					pd[i] = (int)((p1[i] - p0[i]) * (65536.0f / SEG));
				}
				int x1 = x0 + SEG > W ? W : x0 + SEG;
				for (int x = x0; x < x1; x++) {
					int ya = pc[0];
					pc[0] += pd[0];
					for (int i = 0; i < nz; i++) {
						int yb = pc[i + 1];
						pc[i + 1] += pd[i + 1];
						int lo = ya < yb ? ya : yb, hi = ya < yb ? yb : ya;
						ya = yb;
						if (hi < 0 || lo >= H16)
							continue;
						int len = hi - lo;
						if (len < soft16) {
							lo = lo + ((len - soft16) >> 1), hi = lo + soft16, len = soft16;
						}
						if (len < 65536) {
							/* edge-on here: all its light in one or two pixels */
							int v = lite_i[i] > cap_i ? cap_i : lite_i[i], y = lo >> 16, fy = lo & 0xFFFF;
							if (y >= 0 && y < H)
								wr_put(pix + y * pitch + x, ly, ((v * (65536 - fy)) >> 16) - 16, 0, x, y, pal);
							if (y + 1 >= 0 && y + 1 < H)
								wr_put(pix + (y + 1) * pitch + x, ly, ((v * fy) >> 16) - 16, 0, x, y + 1, pal);
							continue;
						}
						/* the strip's light spread over its length: by the table up to 64 pixels */
						int v = len < (64 << 16) ? (int)(((long long)lite_i[i] * wr_rcp[len >> 12]) >> 16) : (int)((float)lite_i[i] * 65536.0f / (float)len);
						v = v > cap_i ? cap_i : v;
						if (v < 16)
							continue;
						int ys = lo >> 16, ye = hi >> 16, q = v - 16;
						/* the two end pixels get only the part the strip covers: smooth edges */
						if (ys >= 0)
							wr_put(pix + ys * pitch + x, ly, ((v * (((ys + 1) << 16) - lo)) >> 16) - 16, 0, x, ys, pal);
						if (ye < H && ye > ys)
							wr_put(pix + ye * pitch + x, ly, ((v * (hi - (ye << 16))) >> 16) - 16, 0, x, ye, pal);
						ys = ys < 0 ? 0 : ys + 1;
						ye = ye > H ? H : ye;
						unsigned char *o = pix + ys * pitch + x;
						if (ly->add) {
							/* light adds up: the plain loop (most of the sheet's pixels) */
							int a = v >> 4;
							for (int y = ys; y < ye; y++, o += pitch) {
								int w = *o + a;
								*o = (unsigned char)(w > 255 ? 255 : w);
							}
						} else {
							for (int y = ys; y < ye; y++, o += pitch)
								wr_put(o, ly, q, 0, x, y, pal);
						}
					}
				}
				sceClibMemcpy(p0, p1, sizeof(float) * (unsigned)(nz + 1)); /* the next segment's left edge */
			}
			continue;
		}
		if (L->style == WR_SPARKLE) {
			/* specks born on the curve that drift away from it (up or down, wandering a
			 * little) and fade as they age, then are born again somewhere else; how long
			 * each lives, where and how far it goes come from its number */
			/* as the PS3's particles: most rise from the wave (a few fall), fast at first then
			 * slowing (friction), carried a little to the right (wind), fading as they age */
			int n = 8 * (L->count ? L->count : 10); /* count 64: 512 specks */
			float tl = in->tl[l];
			/* the first sparkle layer also has VTA_STARS more: sharp points drawn as sprites at the
			 * screen's resolution that flash bright now and then, like the PS3's glinting stars */
			vta_star *star = stars_out;
			stars_out = NULL;
			if (star)
				for (int i = 0; i < VTA_STARS; i++)
					star[i].a = 0.0f;
			int all = n + (star ? VTA_STARS : 0);
			for (int i = 0; i < all; i++) {
				unsigned h = (unsigned)(i + 1) * 2654435761u;
				h ^= h >> 15, h *= 2246822519u, h ^= h >> 13;
				float r1 = (float)(h & 1023) / 1024.0f, r2 = (float)((h >> 10) & 1023) / 1024.0f;
				float r3 = (float)((h >> 20) & 1023) / 1024.0f, r4 = (float)((h * 3266489917u) >> 22) / 1024.0f;
				float life = tl * (0.05f + 0.05f * r4) + r2; /* 10..20 s at speed 1 */
				float age = wr_frac(life);
				float born = life - age; /* which life this is: a new place each time */
				unsigned g = h ^ ((unsigned)(int)born * 2246822519u);
				g ^= g >> 13, g *= 3266489917u, g ^= g >> 16;
				float gx = (float)(g & 1023) / 1024.0f, gd = (float)((g >> 10) & 1023) / 1024.0f;
				float x = gx * (float)W, b0, cy, hh, sc;
				curve_at(&c, x, &b0, &cy, &hh, &sc);
				float away = (gd < 0.17f ? 1.0f : -1.0f) * (0.2f + 0.8f * r3) * 0.5f * (float)H;
				float go = age * (2.0f - age);
				x += (0.04f + 0.08f * r1) * (float)W * go + 3.0f * wr_sin(tl * (0.3f + 0.3f * r1) + WR_TWO_PI * r3);
				float y = cy + away * go + 2.0f * wr_sin(tl * (0.25f + 0.2f * r2) + 7.0f * r4);
				if (x < -4.0f || x > (float)W + 4.0f)
					continue;
				/* in quickly, out slowly */
				float k = age < 0.05f ? age / 0.05f : 1.0f - (age - 0.05f) / 0.95f;
				if (i >= n) {
					/* a star, as the PS3's particles (its PARTICLES settings): a flake that keeps
					 * spinning under a spotlight with a sharp, strong highlight (specular power 35),
					 * so it shows dim and flashes bright for a moment each time the highlight
					 * faces you; it jitters as it drifts (brownian) */
					float sp = wr_sin(tl * (0.8f + 1.6f * r4) + WR_TWO_PI * r1 + 1.5707963f);
					float gl = sp > 0.0f ? sp : 0.0f;
					gl *= gl, gl *= gl, gl *= gl, gl *= gl, gl *= gl; /* ^32 */
					x += 1.4f * wr_sin(tl * (2.3f + 1.4f * r2) + 9.0f * r3) + 0.8f * wr_sin(tl * (4.1f + r1) + 5.0f * r4);
					y += 1.4f * wr_sin(tl * (2.0f + 1.5f * r3) + 3.0f * r1) + 0.8f * wr_sin(tl * (3.7f + r4) + 7.0f * r2);
					gl *= k * 4.0f > 1.0f ? 1.0f : k * 4.0f; /* no glint while it fades in or out */
					k = k * 1.6f > 1.0f ? 1.0f : k * 1.6f;
					vta_star *o = &star[i - n];
					o->x = x / (float)W, o->y = y / (float)H;
					o->a = (0.4f * k + gl) * (L->alpha > 1.0f ? 1.0f : L->alpha); /* a glint saturates (the PS3's HDR) */
					o->r = r2;
					o->g = gl;
					continue;
				}
				/* twinkling a little */
				k *= 0.75f + 0.25f * wr_sin(tl * (1.5f + 2.0f * r4) + WR_TWO_PI * r1);
				if (k < 0.04f)
					continue;
				float r = hh * 0.25f * (0.6f + 0.4f * r4); /* tiny sharp points */
				r = r < 0.35f ? 0.35f : r;
				wr_dot(pix, W, H, pitch, x, y, r, 0.3f, k, ly, pal);
			}
			continue;
		}
		if (L->style == WR_BARS) {
			int n = L->count ? L->count : 24;
			float bw = (float)W / (float)n;
			for (int i = 0; i < n; i++) {
				float x = ((float)i + 0.5f) * bw, b0, cy, h, s;
				curve_at(&c, x, &b0, &cy, &h, &s);
				/* the bar reaches the curve, at least its own thickness */
				if (cy > b0 - h && cy < b0 + h)
					cy = cy <= b0 ? b0 - h : b0 + h;
				float gw = 1.2f + 0.3f * h * 0.5f;
				int cp = wr_cpos(ly, x, W); /* one colour per bar */
				int xa = (int)((float)i * bw + 0.15f * bw), xb = (int)((float)(i + 1) * bw - 0.15f * bw);
				xb = xb <= xa ? xa + 1 : xb;
				xb = xb > W ? W : xb;
				for (int x2 = xa; x2 < xb; x2++)
					for (int p = 0; p < passes; p++)
						wr_bar_column(pix, x2, W, H, pitch, b0, p ? 2.0f * b0 - cy : cy, gw, cp, ly, pal);
			}
			continue;
		}
		if (L->style == WR_SHEET) {
			/* the width folds: |sin| along the picture, travelling slower than the wave */
			float kt = WR_TWO_PI * 0.65f * L->twist / (float)W, at = 0.4f * in->tl[l] + 1.3f * L->phase;
			wr_sheet_tab st;
			sheet_tables(L, ly, &st);
			for (int x = 0; x < W; x++) {
				float b0, cy, h, s;
				curve_at(&c, (float)x, &b0, &cy, &h, &s);
				float tw = wr_sin(kt * (float)x + at);
				tw = tw < 0.0f ? -tw : tw;
				float f = L->twist > 0.0f ? 0.12f + 0.88f * tw : 1.0f;
				float wid = (float)H * L->thick * s * f, bright = 0.35f / f;
				for (int p = 0; p < passes; p++)
					wr_sheet_column(pix, x, W, H, pitch, p ? 2.0f * b0 - cy : cy, wid, bright, L, ly, &st, pal);
			}
			continue;
		}
		for (int x = 0; x < W; x++) {
			float b0, cy, h, s;
			curve_at(&c, (float)x, &b0, &cy, &h, &s);
			float gw = 1.2f + 0.3f * (L->style == WR_LINE ? h * 0.5f : h); /* glow width */
			if (L->style == WR_LINE)
				h = 0.0f;
			wr_column(pix, x, W, H, pitch, L->style, cy, h, gw, ly, pal);
			if (passes == 2) {
				/* the reflection: a fill becomes the surface above it */
				int st = L->style == WR_FILL ? WR_FILL_UP : L->style == WR_FILL_UP ? WR_FILL : L->style;
				wr_column(pix, x, W, H, pitch, st, 2.0f * b0 - cy, h, gw, ly, pal);
			}
		}
	}
	return used;
}

/* Music follows smoothly: quick to rise, slow to fall (raw levels jump frame to frame) */
static float wr_follow(float s, float target) {
	return s + (target - s) * (target > s ? 0.45f : 0.12f);
}

/* The music's part for a frame (worker): multipliers, colour mix, bars, travel, new ripples */
static void wr_music(vta_video *v, float t, wr_in *in) {
	const vta_wavefx *g = &v->wf;
	vta_wrstate *ws = &v->ws;
	const vta_music *m = music_frame(0.0f);
	int on = m && m->playing && vta_music_on(VTA_MUSIC_WAVES); /* switched off: it eases back to plain */
	float dt = t - ws->last_t;
	dt = dt < 0.0f ? 0.0f : dt > 0.2f ? 0.2f : dt; /* after a skip or the hourly wrap */
	ws->last_t = t;
	in->star = NULL;
	in->iw = 0.0f, in->ixc = 0.0f;
	for (int i = 0; i < MUSIC_BARS; i++)
		in->bars[i] = on ? m->bars[i] : 0.0f;
	for (int l = 0; l < g->layers; l++) {
		const vta_wlayer *L = &g->layer[l];
		float amp = 0.0f, glow = 0.0f, col = 0.0f, spd = 0.0f;
		if (on) {
			if (L->amp_band)
				amp = L->amp_music * music_band(m, L->amp_band - 1);
			if (L->glow_band)
				glow = L->glow_music * music_band(m, L->glow_band - 1);
			if (L->col_band)
				col = L->col_music * music_band(m, L->col_band - 1);
			if (L->spd_band)
				spd = L->spd_music * music_band(m, L->spd_band - 1);
		}
		ws->amp[l] = wr_follow(ws->amp[l], amp);
		ws->glow[l] = wr_follow(ws->glow[l], glow);
		ws->col[l] = wr_follow(ws->col[l], col);
		ws->spd[l] = wr_follow(ws->spd[l], spd);
		in->ampk[l] = 1.0f + ws->amp[l];
		in->glowk[l] = 1.0f + ws->glow[l];
		float k = L->cycle > 0.0f ? 0.5f - 0.5f * wr_sin(WR_TWO_PI * t / L->cycle + 1.5707963f) : 0.0f;
		in->colk[l] = clamp01(k + ws->col[l]);
		/* travel: speed (faster with the music if set), added up so a change never jumps */
		ws->tl[l] += dt * L->speed * (1.0f + ws->spd[l]);
		if (ws->tl[l] > 20000.0f || ws->tl[l] < -20000.0f)
			ws->tl[l] = 0.0f; /* the sines lose precision far out (hours in) */
		in->tl[l] = ws->tl[l];
		/* a ripple starts when the band (raw: a beat is a jump) rises past 0.6 */
		float r = on && L->rip_band ? music_band(m, L->rip_band - 1) : 0.0f;
		if (r > 0.6f && ws->rip_prev[l] <= 0.6f) {
			ws->rip_t[l][ws->rip_next[l]] = t;
			ws->rip_next[l] = (ws->rip_next[l] + 1) % WR_RIPPLES;
		}
		ws->rip_prev[l] = r;
		for (int i = 0; i < WR_RIPPLES; i++)
			in->rip[l][i] = ws->rip_t[l][i];
	}
}

/* ---- morph: one WaveRender's settings blended into another's (k 0..1) ----
 * Layers by index. Two layers of the same kind (style, shape, mirror, count, strands) blend every
 * number; different kinds fade through (the old one out by k = 0.5, the new one in after), so no
 * extra layers (the palette has room for 4). A layer only one side has fades out / in. */
static float wr_mix(float a, float b, float k) {
	return a + (b - a) * k;
}
static void wr_mix3(float *o, const float *a, const float *b, float k) {
	for (int i = 0; i < 3; i++)
		o[i] = wr_mix(a[i], b[i], k);
}
static int same_kind(const vta_wlayer *a, const vta_wlayer *b) {
	return a->style == b->style && a->shape == b->shape && a->mirror == b->mirror && a->count == b->count;
}
/* the layer's end / second colours as plain values (unset = its own colours) */
static void wr_norm(vta_wlayer *L) {
	if (!L->along) {
		sceClibMemcpy(L->color_end, L->color, sizeof(L->color));
		sceClibMemcpy(L->edge_end, L->edge, sizeof(L->edge));
	}
	if (!L->has2) {
		sceClibMemcpy(L->color2, L->color, sizeof(L->color));
		sceClibMemcpy(L->edge2, L->edge, sizeof(L->edge));
	}
}
/* a music link: the same band blends its amount; a different one hands over through 0 */
static void wr_mix_band(unsigned char *ob, float *oa, int ab, float aa, int bb, float ba, float k) {
	if (ab == bb) {
		*ob = (unsigned char)ab;
		*oa = wr_mix(ab ? aa : 0.0f, bb ? ba : 0.0f, k);
	} else if (k < 0.5f) {
		*ob = (unsigned char)ab;
		*oa = aa * (1.0f - 2.0f * k);
	} else {
		*ob = (unsigned char)bb;
		*oa = ba * (2.0f * k - 1.0f);
	}
}
static void wr_mix_band_i(int *ob, float *oa, int ab, float aa, int bb, float ba, float k) {
	unsigned char c;
	wr_mix_band(&c, oa, ab, aa, bb, ba, k);
	*ob = c;
}
static void wr_blend(const vta_wavefx *A, const vta_wavefx *B, float k, vta_wavefx *o) {
	k = clamp01(k);
	*o = *B;
	int through = A->add != B->add; /* a blend-mode change: every layer fades through */
	o->add = k < 0.5f ? A->add : B->add;
	for (int i = 0; i < 4; i++)
		o->area[i] = wr_mix(A->area[i], B->area[i], k);
	int n = A->layers > B->layers ? A->layers : B->layers;
	o->layers = n;
	for (int l = 0; l < n; l++) {
		vta_wlayer a = A->layer[l], b = B->layer[l], *L = &o->layer[l];
		int has_a = l < A->layers, has_b = l < B->layers;
		if (has_a)
			wr_norm(&a);
		if (has_b)
			wr_norm(&b);
		if (!has_b || (has_a && (through || !same_kind(&a, &b)) && k < 0.5f)) {
			/* the old layer, going */
			*L = a;
			float f = has_b ? 1.0f - 2.0f * k : 1.0f - k;
			L->alpha *= f;
			L->glow *= f;
			continue;
		}
		if (!has_a || through || !same_kind(&a, &b)) {
			/* the new layer, coming */
			*L = b;
			float f = has_a ? 2.0f * k - 1.0f : k;
			L->alpha *= f;
			L->glow *= f;
			continue;
		}
		*L = b;
		/* only when either side has them: a fade along the wave is the slower drawing path
		 * (0.17a set it always and lagged on quick switches) */
		L->along = a.along || b.along;
		L->has2 = a.has2 || b.has2;
		wr_mix3(L->color, a.color, b.color, k);
		wr_mix3(L->edge, a.edge, b.edge, k);
		wr_mix3(L->color2, a.color2, b.color2, k);
		wr_mix3(L->edge2, a.edge2, b.edge2, k);
		wr_mix3(L->color_end, a.color_end, b.color_end, k);
		wr_mix3(L->edge_end, a.edge_end, b.edge_end, k);
		/* strands: brought in / out with the morph (a different count changes over at the middle) */
		if (a.strands == b.strands) {
			L->strand_k = wr_mix(a.strand_k, b.strand_k, k);
		} else if (!a.strands || (b.strands && k >= 0.5f)) {
			L->strands = b.strands;
			L->strand_k = b.strand_k * (a.strands ? 2.0f * k - 1.0f : k);
		} else {
			L->strands = a.strands;
			L->strand_k = a.strand_k * (b.strands ? 1.0f - 2.0f * k : 1.0f - k);
		}
		L->twist = wr_mix(a.twist, b.twist, k);
		L->tilt = wr_mix(a.tilt, b.tilt, k);
		L->rise = wr_mix(a.rise, b.rise, k);
		L->cycle = wr_mix(a.cycle, b.cycle, k);
		L->ripple = wr_mix(a.ripple, b.ripple, k);
		L->alpha = wr_mix(a.alpha, b.alpha, k);
		L->glow = wr_mix(a.glow, b.glow, k);
		L->height = wr_mix(a.height, b.height, k);
		L->thick = wr_mix(a.thick, b.thick, k);
		L->speed = wr_mix(a.speed, b.speed, k);
		L->freq = wr_mix(a.freq, b.freq, k);
		L->phase = wr_mix(a.phase, b.phase, k);
		L->y = wr_mix(a.y, b.y, k);
		wr_mix_band_i(&L->amp_band, &L->amp_music, a.amp_band, a.amp_music, b.amp_band, b.amp_music, k);
		wr_mix_band_i(&L->glow_band, &L->glow_music, a.glow_band, a.glow_music, b.glow_band, b.glow_music, k);
		wr_mix_band(&L->col_band, &L->col_music, a.col_band, a.col_music, b.col_band, b.col_music, k);
		wr_mix_band(&L->spd_band, &L->spd_music, a.spd_band, a.spd_music, b.spd_band, b.spd_music, k);
		unsigned char rb;
		float ra;
		wr_mix_band(&rb, &ra, a.rip_band, a.ripple, b.rip_band, b.ripple, k);
		L->rip_band = rb;
		L->ripple = ra;
	}
}

/* Worker, each frame: takes a new morph request and moves the running one on. */
static void wr_morph_step(vta_video *v, float t) {
	unsigned s = v->mo_seq;
	if (s != v->mo_seen && !(s & 1)) {
		__sync_synchronize();
		vta_wavefx req = v->mo_req;
		float secs = v->mo_req_secs;
		__sync_synchronize();
		if (v->mo_seq == s) { /* not rewritten meanwhile */
			v->mo_seen = s;
			v->mo_from = v->wf; /* from where it is now (even mid-morph) */
			v->mo_to = req;
			v->mo_to.pw = v->wf.pw; /* the picture keeps its size */
			v->mo_to.ph = v->wf.ph;
			v->mo_t0 = t;
			v->mo_secs = secs > 0.05f ? secs : 0.05f;
			v->morphing = 1;
		}
	}
	if (!v->morphing)
		return;
	float u = (t - v->mo_t0) / v->mo_secs;
	if (u < 0.0f || u >= 1.0f) {
		v->wf = v->mo_to;
		v->morphing = 0;
		return;
	}
	u = u * u * (3.0f - 2.0f * u); /* eased both ends, like the Vita's own */
	wr_blend(&v->mo_from, &v->mo_to, u, &v->wf);
}

static int wave_frame(vta_video *v, int f, unsigned char *pal, unsigned char *pix) {
	float t = (float)(f % 108000) / v->fps; /* wraps once an hour */
	wr_morph_step(v, t);
	vta_wrstate *ws = &v->ws;
	if (!ws->ready) {
		sceClibMemset(ws, 0, sizeof(*ws));
		for (int l = 0; l < WR_LAYERS; l++)
			for (int i = 0; i < WR_RIPPLES; i++)
				ws->rip_t[l][i] = -1.0f;
		for (int l = 0; l < v->wf.layers; l++)
			ws->tl[l] = t * v->wf.layer[l].speed; /* where the clock says (continues smoothly) */
		ws->last_t = t;
		ws->ready = 1;
	}
	vta_intro_k k;
	float mo_u = v->morphing ? vta_ramp(t - v->mo_t0, 0.0f, v->mo_secs) : 1.0f;
	if (v->morphing && v->wf.intro)
		vta_intro_hold(v->wf.intro); /* a morph into an intro wave: its start-up begins once it is done */
	/* intro="psp": the PSP's start-up once, then the PSP's idle wave for good: the same long wave
	 * drifting right at the PSP's pace (0.05 screens a second; the hourly clock wrap is a whole
	 * number of waves, so seamless), carrying on from where the start-up left its crest. A morph
	 * to another page's wave fades it out. */
	int psp_in = v->wf.intro == WI_PSP, psp_out = v->morphing && !psp_in && v->mo_from.intro == WI_PSP;
	int intro = 0;
	if (psp_in || psp_out) {
		float xi = VTA_PSP_DRIFT * t;
		xi -= VTA_PSP_WAVE * (float)(int)(xi / VTA_PSP_WAVE);
		float e = psp_in ? vta_intro_time(WI_PSP) : -1.0f;
		if (e >= 0.0f && vta_intro_at(WI_PSP, e, &k)) {
			if (e >= 3.0f)
				v->psp_off = k.xc - xi; /* past the table it drifts at the idle pace: the idle carries on */
		} else {
			vta_intro_at(WI_PSP, VTA_INTRO_END - 0.001f, &k); /* the idle: the start-up's last look */
			k.xc = xi + v->psp_off;
		}
		k.xc -= VTA_PSP_WAVE * (float)(int)(k.xc / VTA_PSP_WAVE);
		if (v->morphing)
			k.w *= psp_in ? mo_u : 1.0f - mo_u; /* into it: held at its first moment until done */
		intro = 1;
	}
	wr_in in;
	wr_music(v, t, &in);
	if (intro)
		in.iw = k.w, in.ixc = k.xc;
	in.star = wr_stars_for(v, pix);
	unsigned n = (unsigned)(v->w * v->h);
	sceClibMemset(v->scratch, 0, n);
	const vta_wavefx *g = &v->wf;
	static vta_wavefx gi; /* the worker's only: the start-up's changed copy */
	if (intro && k.w > 0.0f) {
		/* the PSP's wave (its shape: curve_at): its measured centre line and swing (in this area's
		 * units); each layer keeps its own offset and size from the first */
		gi = v->wf;
		float ar_y = g->area[1], ar_h = g->area[3] > 1.0f ? g->area[3] : 544.0f;
		float yc = (k.c * 544.0f - ar_y) / ar_h, sw = k.a * 544.0f / ar_h;
		float y0 = v->wf.layer[0].y, h0 = v->wf.layer[0].height > 0.01f ? v->wf.layer[0].height : 0.1f;
		for (int l = 0; l < gi.layers; l++) {
			vta_wlayer *L = &gi.layer[l];
			float y_i = yc + (L->y - y0), h_i = sw * L->height / h0;
			L->y += (y_i - L->y) * k.w;
			L->height += (h_i - L->height) * k.w;
		}
		g = &gi;
	}
	wr_draw(g, t, &in, pal, v->scratch, v->w, v->h, v->w);
	sceClibMemcpy(pix, v->scratch, n); /* one straight copy into the (uncached) picture */
	return 0;
}

/* A wave picker tile's picture of a WaveRender: the layers on its sky (or a dark one) (pal + pix,
 * w x h, rows pitch apart, w <= 480). SceShell's thread, once per picker open: small. */
void vta_wave_thumb(const vta_wavefx *g, const vta_skyfx *sky, unsigned char *pix, int pitch, unsigned char *pal, int w, int h) {
	static unsigned char cpal[1024];
	static unsigned char row[480];
	vta_wavefx s = *g;
	for (int l = 0; l < s.layers; l++)
		s.layer[l].thick *= 1.6f; /* a small picture: thicker ribbons read better */
	wr_in in;
	in.star = NULL;
	in.iw = 0.0f, in.ixc = 0.0f;
	for (int l = 0; l < WR_LAYERS; l++) {
		in.ampk[l] = in.glowk[l] = 1.0f;
		in.colk[l] = 0.0f;
		in.tl[l] = 2.0f * (l < s.layers ? s.layer[l].speed : 1.0f);
		for (int i = 0; i < WR_RIPPLES; i++)
			in.rip[l][i] = -1.0f;
	}
	for (int i = 0; i < MUSIC_BARS; i++)
		in.bars[i] = 0.25f + 0.2f * wr_sin(0.9f * (float)i) + 0.15f * wr_sin(2.3f * (float)i + 1.0f); /* a stand-in tune */
	sceClibMemset(row, 0, sizeof(row));
	/* drawn into the (uncached) picture directly: it's small */
	for (int y = 0; y < h; y++)
		sceClibMemcpy(pix + y * pitch, row, (unsigned)w);
	int first = wr_draw(&s, 2.0f, &in, cpal, pix, w, h, pitch);
	/* the sky: its colour at each row (or dark navy); the spare palette entries hold its rows */
	float back[3] = {10.0f / 255.0f, 12.0f / 255.0f, 40.0f / 255.0f};
	int spare = 256 - first, steps = spare > 32 ? 32 : spare;
	if (sky && sky->on) {
		float at = s.layer[0].y; /* the shades are mixed onto the sky where the wave is */
		for (int c = 0; c < 3; c++)
			back[c] = at < sky->at ? sky->top[c] + (sky->horizon[c] - sky->top[c]) * at / sky->at
			                       : sky->horizon[c] + (sky->bottom[c] - sky->horizon[c]) * (at - sky->at) / (1.0f - sky->at);
	}
	/* one index per pixel: each shade is mixed onto the sky here (a tile can't blend two) */
	for (int i = 0; i < 256; i++) {
		unsigned char *p = cpal + 4 * i;
		unsigned a = i && i < first ? p[3] : 0;
		for (int c = 0; c < 3; c++)
			p[c] = (unsigned char)((p[c] * a + (unsigned)(back[c] * 255.0f) * (255 - a)) / 255);
		p[3] = 255;
	}
	if (sky && sky->on && steps >= 8) {
		for (int k = 0; k < steps; k++) {
			float f = ((float)k + 0.5f) / (float)steps;
			unsigned char *p = cpal + 4 * (first + k);
			for (int c = 0; c < 3; c++) {
				float v = f < sky->at ? sky->top[c] + (sky->horizon[c] - sky->top[c]) * f / sky->at
				                      : sky->horizon[c] + (sky->bottom[c] - sky->horizon[c]) * (f - sky->at) / (1.0f - sky->at);
				p[c] = (unsigned char)(clamp01(v) * 255.0f);
			}
		}
		for (int y = 0; y < h; y++) {
			unsigned char idx = (unsigned char)(first + y * steps / h), *o = pix + y * pitch;
			for (int x = 0; x < w; x++)
				if (!o[x])
					o[x] = idx;
		}
	}
	sceClibMemcpy(pal, cpal, 1024); /* last: the picture shows whole */
}

/* Reads frame f into pal (256 x RGBA, cached) + pix (a picture's pixels, w x h). Worker only. */
static int read_frame(vta_video *v, int f, unsigned char *pal, unsigned char *pix) {
	if (v->gen)
		return wave_frame(v, f, pal, pix);
	if (v->png) {
		char path[PATH_LEN + 80];
		if (!vta_frame_path(v->first, f, path, sizeof(path)))
			return -1;
		SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
		if (fd < 0) {
			if (f > 0 && f < v->count)
				v->count = f; /* the first missing frame ends the clip */
			return -1;
		}
		int got = 0, r;
		while (got < (int)v->packed_max && (r = sceIoRead(fd, v->packed + got, v->packed_max - got)) > 0)
			got += r;
		sceIoClose(fd);
		if (got >= (int)v->packed_max)
			return -1; /* bigger than a frame file may be */
		return png_decode(&v->dec, v->packed, (unsigned)got, v->w, v->h, pal, pix, v->w);
	}
	unsigned at = v->offsets[f], n = v->sizes ? v->sizes[f] : v->offsets[f + 1] - at;
	if (n < 8 || n > v->packed_max)
		return -1;
	if (sceIoLseek(v->fd, at, SCE_SEEK_SET) < 0)
		return -1;
	int got = 0, r;
	while (got < (int)n && (r = sceIoRead(v->fd, v->packed + got, n - got)) > 0)
		got += r;
	if (got != (int)n)
		return -1;
	unsigned kind = v->packed[0] | v->packed[1] << 8, bytes = v->packed[4] | v->packed[5] << 8 | v->packed[6] << 16;
	if (bytes != n - 8)
		return -1;
	unsigned px = (unsigned)(v->w * v->h);
	if (kind == 0) {
		if (bytes != unpacked_bytes(v))
			return -1;
		sceClibMemcpy(pal, v->packed + 8, 1024);
		sceClibMemcpy(pix, v->packed + 8 + 1024, px);
		return 0;
	}
	if (kind != 1 || z_begin(&v->dec) < 0)
		return -1;
	/* the palette into pal, then the indices straight into the picture */
	v->dec.zs.next_in = v->packed + 8;
	v->dec.zs.avail_in = bytes;
	v->dec.zs.next_out = pal;
	v->dec.zs.avail_out = 1024;
	int z = inflate(&v->dec.zs, Z_NO_FLUSH);
	if ((z != Z_OK && z != Z_STREAM_END) || v->dec.zs.avail_out != 0)
		return -1;
	unsigned out = 0;
	for (;;) {
		unsigned n = px - out < VID_CHUNK ? px - out : VID_CHUNK;
		v->dec.zs.next_out = v->chunk;
		v->dec.zs.avail_out = n;
		z = inflate(&v->dec.zs, Z_NO_FLUSH);
		unsigned got = n - v->dec.zs.avail_out;
		sceClibMemcpy(pix + out, v->chunk, got);
		out += got;
		if (z == Z_STREAM_END)
			return out == px ? 0 : -1;
		if (z != Z_OK || out >= px || got == 0)
			return -1;
	}
}

static int next_frame(const vta_video *v, int f) {
	if (v->sec_b > v->sec_a && f >= v->sec_a && f < v->sec_b) /* in its section: round it */
		return f + 1 < v->sec_b ? f + 1 : v->sec_a;
	f++;
	return f < v->count ? f : (v->loop_start < v->count ? v->loop_start : 0);
}

/* How many frames on from `from` `to` is, going forward (round its section or the clip); -1 not
 * on the way (another section). */
static int frames_on(const vta_video *v, int from, int to) {
	int a = 0, b = v->count;
	if (v->sec_b > v->sec_a)
		a = v->sec_a, b = v->sec_b;
	if (from < a || from >= b || to < a || to >= b)
		return -1;
	int n = b - a;
	return ((to - from) % n + n) % n;
}

/* Whether the screen takes finished frame `kf` now, `sf` showing and `f` wanted: a frame between
 * the one showing and the one for now (never one still to come, never going back). */
static int takeable(const vta_video *v, int kf, int sf, int f) {
	if (kf < 0 || kf == sf)
		return 0;
	if (kf == f)
		return 1;
	int to_kf = frames_on(v, sf, kf), to_f = frames_on(v, sf, f);
	if (to_f >= 0) /* the one showing is on the way: what's ready, if it's no further on */
		return to_kf > 0 && to_kf <= to_f;
	/* nothing showing yet, or another section: what's ready, if it's not to come */
	int behind = frames_on(v, kf, f), n = v->sec_b > v->sec_a ? v->sec_b - v->sec_a : v->count;
	return behind >= 0 && behind <= n / 2;
}

/* The frame the worker should read next for `w` wanted now: as far ahead as reading takes. */
static int frame_to_read(const vta_video *v, int w, int showing) {
	int lead = 1 + (int)((float)v->read_us * v->fps / 1000000.0f);
	if (lead > 8)
		lead = 8;
	if (showing != w)
		lead--; /* the one for now isn't in yet */
	int f = w;
	for (int i = 0; i < lead; i++)
		f = next_frame(v, f);
	return f;
}

/* The worker: the next frame straight into the free picture (target), palette last. It holds
 * v->lock while writing; SceShell's thread only takes a finished frame when it gets the lock. */
static int worker(SceSize args, void *argp) {
	vta_video *v = *(vta_video **)argp;
	while (!v->stop) {
		if (!__sync_bool_compare_and_swap(&v->lock, 0, 1)) {
			sceKernelDelayThread(500);
			continue;
		}
		int k = v->target, w = v->want;
		/* the frame showing now is in: get the one after it ready; else the one for now. Our
		 * wave (drawn, ~20 ms) aims one ahead even then: "now" would land late every time, and
		 * the wave would stay a frame behind for good. A video reads as far ahead as reading
		 * takes (it may be slower than its frame rate). */
		int sf = v->pic_frame[v->shown], kf = v->pic_frame[k];
		int desired = v->gen ? next_frame(v, w) : frame_to_read(v, w, sf);
		/* a video: a finished frame waits for the screen to take it (now, or when it's due);
		 * only one already behind what's showing is read over. Reading the next one straight
		 * into it (reading slower than the video) left the screen almost never a whole frame */
		int waiting = 0;
		if (!v->gen && kf >= 0 && kf != sf) {
			int due = frames_on(v, w, kf);
			waiting = takeable(v, kf, sf, w) || (due > 0 && due <= 9);
		}
		if (v->pic_frame[k] == desired || waiting) {
			__sync_synchronize();
			v->lock = 0;
			/* nothing to do until SceShell's thread wants another frame (at most 100 ms, so a
			 * missed signal never stalls it) */
			SceUInt timeout = 100 * 1000;
			if (v->wake > 0)
				sceKernelWaitSema(v->wake, 1, &timeout);
			else
				sceKernelDelayThread(2000);
			continue;
		}
		v->pic_frame[k] = -2;
		__sync_synchronize();
		/* the picture is ours while it's -2 (SceShell's thread never takes it then, nor changes
		 * which is the target): read without holding the lock, or SceShell's thread, trying once
		 * a frame, almost never got a frame in when reading was slower than the video (it
		 * showed one now and then: the picture jumped about) */
		v->lock = 0;
		unsigned t0 = sceKernelGetProcessTimeLow();
		int ok = read_frame(v, desired, v->pal_tmp, v->pix[k]) == 0;
		unsigned took = sceKernelGetProcessTimeLow() - t0;
		v->read_us = v->read_us ? (v->read_us * 7 + took) / 8 : took;
		if (ok)
			sceClibMemcpy(v->pal[k], v->pal_tmp, 1024); /* last: the picture shows whole */
		while (!__sync_bool_compare_and_swap(&v->lock, 0, 1))
			sceKernelDelayThread(200);
		__sync_synchronize();
		v->pic_frame[k] = ok ? desired : -1;
		if (ok)
			v->done = desired; /* the newest drawn: the only one the picture may take next */
		__sync_synchronize();
		v->lock = 0;
		if (!ok)
			sceKernelDelayThread(4000);
	}
	__sync_synchronize();
	v->ended = 1;
	return sceKernelExitDeleteThread(0);
}

/* Asks the reader to stop without waiting (it may be mid-read for ~20 ms): 1 once it has, so
 * vta_video_close won't wait on SceShell's thread. */
int vta_video_stopping(vta_video *v) {
	if (!v || v->thread <= 0)
		return 1;
	v->stop = 1;
	if (v->wake > 0)
		sceKernelSignalSema(v->wake, 1);
	return v->ended;
}

/* The reader finished (asked to stop and then needed again too late): the video must reopen. */
int vta_video_dead(vta_video *v) {
	return v && v->thread > 0 && v->ended;
}

void vta_video_close(vta_video *v) {
	if (!v)
		return;
	if (v->thread > 0) {
		v->stop = 1;
		if (v->wake > 0)
			sceKernelSignalSema(v->wake, 1);
		SceUInt timeout = 500000;
		sceKernelWaitThreadEnd(v->thread, NULL, &timeout);
	}
	if (v->wake > 0)
		sceKernelDeleteSema(v->wake);
	if (v->fd >= 0)
		sceIoClose(v->fd);
	if (v->buf_blk > 0) {
		sceKernelFreeMemBlock(v->buf_blk);
		vta_own_unreserve(v->buf_bytes);
	}
	if (v->offsets_blk > 0)
		sceKernelFreeMemBlock(v->offsets_blk);
	/* the pictures and their memory are freed by the caller (vta_tex_release + vta_own_free) */
	sceClibMemset(v, 0, sizeof(*v));
	v->fd = -1;
}

static vta_video *video_slot(const char *path) {
	for (int i = 0; i < 2; i++)
		if (!vids[i].w && !vids[i].png) {
			vta_video *v = &vids[i];
			sceClibMemset(v, 0, sizeof(*v));
			v->fd = -1;
			return v;
		}
	return NULL;
}

/* What both kinds share once the size and frames are known: read-ahead buffers, pictures, frame 0
 * and the reader thread. v->packed_max set by the caller. 0 on success (else v is closed). */
/* What all kinds share once the size and frames are known: the worker's memory, the pictures and
 * the worker thread. v->packed_max set by the caller. 0 on success (else v is closed). */
static int video_start(vta_video *v, const char *path, void **texs, void **own, int *w_out, int *h_out) {
	unsigned rowb = 2 * (((unsigned)v->w + 16) & ~15u); /* PNG: the row + the one above */
	unsigned total = v->gen ? (unsigned)(v->w * v->h) : v->packed_max + rowb + VID_ZMEM + (v->png ? 0 : VID_CHUNK);
	total = (total + 0xFFF) & ~0xFFFu;
	if (vta_own_reserve(total) < 0)
		goto fail;
	v->buf_blk = sceKernelAllocMemBlock("vtatheme_vbuf", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, total, NULL);
	if (v->buf_blk < 0) {
		vta_own_unreserve(total);
		vta_own_note_short();
		v->buf_blk = 0;
		goto fail;
	}
	v->buf_bytes = total;
	unsigned char *base;
	sceKernelGetMemBlockBase(v->buf_blk, (void **)&base);
	if (v->gen) {
		v->scratch = base;
	} else {
		v->packed = base;
		v->dec.row = v->packed + v->packed_max;
		v->dec.prev = v->dec.row + rowb / 2;
		v->dec.zmem = v->dec.row + rowb;
		v->chunk = v->png ? NULL : v->dec.zmem + VID_ZMEM;
	}
	if (vta_video_pictures(v->w, v->h, VID_PICS, own, v->pic, v->pal) != 0)
		goto fail;
	for (int k = 0; k < VID_PICS; k++) {
		texs[k] = v->pic[k];
		v->pic_frame[k] = -1;
		v->done = -1;
		v->pix[k] = vta_tex_pixels(v->pic[k]);
		if (!v->pix[k]) {
			goto fail; /* pictures go back via the caller's failure path */
		}
	}
	v->shown = 0;
	v->before = 1;
	v->target = 2;
	/* frame 0 comes from the worker too (nothing slow on SceShell's thread): until then the
	 * pictures' palettes are all clear, so nothing shows */
	v->want = 0;
	static vta_video *arg;
	arg = v;
	v->wake = sceKernelCreateSema("vtatheme_video_wake", 0, 0, 1, NULL);
	/* below normal priority (0.17t): on a boot SceShell's own threads on these cores (icons,
	 * app.db, the LiveArea) start up while the first wave plays; it lagged when we competed. A
	 * frame we're late with is just skipped. On the cores SceShell's UI thread doesn't use. */
	v->thread = sceKernelCreateThread("vtatheme_video", worker, 0x10000100 + 16, 0x4000, 0, /* 16 KB: the wave's tables */
	                                  SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
	if (v->thread < 0 || sceKernelStartThread(v->thread, sizeof(arg), &arg) < 0) {
		v->thread = 0;
		goto fail;
	}
	*w_out = v->w;
	*h_out = v->h;
	return 0;
fail:
	vta_video_close(v);
	return -1;
}

static int size_ok(const vta_video *v, const char *path) {
	if (v->w < 16 || v->h < 16 || v->w > VID_MAX_W || v->h > VID_MAX_H || (v->w & 15) || v->count < 1 ||
	    v->count > VID_MAX_FRAMES || v->fps < 1.0f || v->fps > 60.0f) {
		return 0;
	}
	return 1;
}

/* Opens a .vtv and starts reading ahead. texs[VID_PICS] get the pictures, *own their memory. */
vta_video *vta_video_open(const char *path, void **texs, void **own, int *w_out, int *h_out) {
	vta_video *v = video_slot(path);
	if (!v)
		return NULL;
	v->fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	unsigned char hd[32];
	if (v->fd < 0 || sceIoRead(v->fd, hd, 32) != 32 || sceClibMemcmp(hd, "VTV1", 4) != 0) {
		goto fail;
	}
	v->w = hd[4] | hd[5] << 8;
	v->h = hd[6] | hd[7] << 8;
	v->count = hd[8] | hd[9] << 8 | hd[10] << 16 | hd[11] << 24;
	unsigned fpsk = hd[12] | hd[13] << 8 | hd[14] << 16 | (unsigned)hd[15] << 24;
	v->loop_start = hd[20] | hd[21] << 8 | hd[22] << 16 | hd[23] << 24;
	unsigned flags = hd[16] | hd[17] << 8 | hd[18] << 16 | (unsigned)hd[19] << 24;
	v->fps = fpsk / 1000.0f;
	if (!size_ok(v, path))
		goto fail;
	/* flags & 1: frames may share their data (the same picture used again is stored once), so
	 * each frame's size follows the offsets */
	unsigned obytes = (unsigned)(v->count + 1) * 4, sbytes = flags & 1 ? (unsigned)v->count * 4 : 0;
	v->offsets_blk = sceKernelAllocMemBlock("vtatheme_vidx", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (obytes + sbytes + 0xFFF) & ~0xFFFu, NULL);
	if (v->offsets_blk < 0) {
		v->offsets_blk = 0;
		goto fail;
	}
	sceKernelGetMemBlockBase(v->offsets_blk, (void **)&v->offsets);
	if (sceIoRead(v->fd, v->offsets, obytes + sbytes) != (int)(obytes + sbytes))
		goto fail;
	v->sizes = sbytes ? v->offsets + v->count + 1 : NULL;
	v->nsec = 0;
	if (flags & 2) {
		unsigned n = 0;
		float bgm[3];
		if (sceIoRead(v->fd, bgm, 12) != 12 || sceIoRead(v->fd, &n, 4) != 4 || n > VID_SECTIONS)
			goto fail;
		v->own_len = flags & 4 && bgm[0] > 0.05f && bgm[0] <= 3600.0f ? bgm[0] : 0.0f;
		for (unsigned k = 0; k < n; k++) {
			unsigned char r[16];
			if (sceIoRead(v->fd, r, 16) != 16)
				goto fail;
			float *song = v->sec_song[v->nsec];
			sceClibMemcpy(song, r, 8);
			int a = r[8] | r[9] << 8 | r[10] << 16 | r[11] << 24, b = r[12] | r[13] << 8 | r[14] << 16 | r[15] << 24;
			if (song[0] >= 0.0f && song[1] > song[0] && song[1] <= 3600.0f && ((a >= 0 && b > a && b <= v->count) || (a == 0 && b == 0))) {
				v->sec_frame[v->nsec][0] = a, v->sec_frame[v->nsec][1] = b;
				v->nsec++;
			}
		}
	}
	unsigned ub = unpacked_bytes(v), biggest = 0;
	for (int f = 0; f < v->count; f++) {
		unsigned n = v->sizes ? v->sizes[f] : v->offsets[f + 1] - v->offsets[f];
		biggest = n > biggest ? n : biggest;
	}
	if (biggest > ub + 8 + 4096) {
		goto fail;
	}
	v->packed_max = (biggest + 15) & ~15u;
	return video_start(v, path, texs, own, w_out, h_out) == 0 ? v : NULL;
fail:
	vta_video_close(v);
	return NULL;
}

/* Opens a folder of 8-bit indexed PNG frames: first names frame 0 (its number counts up, like
 * frame animations), up to frames of them (fewer if one is missing), played at fps. */
vta_video *vta_video_open_png(const char *first, int w, int h, int frames, float fps, void **texs, void **own, int *w_out, int *h_out) {
	vta_video *v = video_slot(first);
	if (!v)
		return NULL;
	v->png = 1;
	sceClibSnprintf(v->first, sizeof(v->first), "%s", first);
	v->w = w; /* frame 0's size: read by the background loader (vta_loader_header) */
	v->h = h;
	v->fps = fps;
	/* Frames aren't checked here (0.11d: a stat of all 120 files stalled the home screen): the
	 * reader ends the clip at the first missing one. A frame file may be up to 3/4 of the raw
	 * pixels (8-bit PNGs of real video are usually far smaller). */
	v->count = frames < VID_MAX_FRAMES ? frames : VID_MAX_FRAMES;
	if (!size_ok(v, first))
		goto fail;
	v->packed_max = (unpacked_bytes(v) * 3 / 4 + 4096 + 15) & ~15u;
	return video_start(v, first, texs, own, w_out, h_out) == 0 ? v : NULL;
fail:
	vta_video_close(v);
	return NULL;
}

/* Our own wave (WaveRender): a video whose frames a worker draws, 30 a second. */
vta_video *vta_video_open_wave(const vta_wavefx *g, void **texs, void **own, int *w_out, int *h_out) {
	vta_video *v = video_slot("wave render");
	if (!v)
		return NULL;
	v->gen = 1;
	v->wf = *g;
	v->wf.pw = v->wf.pw > 480 ? 480 : v->wf.pw < 16 ? 16 : v->wf.pw;
	v->w = v->wf.pw;
	v->h = v->wf.ph;
	v->fps = 30.0f;
	v->count = 0x3FFFFFF0; /* endless */
	v->packed_max = 0;
	sceClibSnprintf(v->first, sizeof(v->first), "(wave render)");
	return video_start(v, v->first, texs, own, w_out, h_out) == 0 ? v : NULL;
}

/* Another page's WaveRender takes this one over (SceShell's thread): it becomes g over secs.
 * 0 when it can (a wave render with the same picture size), else -1. */
int vta_video_morph(vta_video *v, const vta_wavefx *g, float secs) {
	if (!v || !v->gen || g->ph != v->wf.ph || (g->pw > 480 ? 480 : g->pw < 16 ? 16 : g->pw) != v->wf.pw)
		return -1;
	unsigned s = v->mo_seq;
	v->mo_seq = s | 1; /* being written */
	__sync_synchronize();
	v->mo_req = *g;
	v->mo_req_secs = secs;
	__sync_synchronize();
	v->mo_seq = (s | 1) + 1;
	return 0;
}

/* The frame for time t (seconds): loops from loop_start after the first pass. */
static int frame_for(const vta_video *v, float t) {
	int f = (int)(t * v->fps);
	if (f < 0)
		f = 0;
	if (f >= v->count) {
		int span = v->count - v->loop_start;
		f = span > 0 ? v->loop_start + (f - v->count) % span : 0;
	}
	return f;
}

/* The picture to show at time t (index into the texs given to open). A new frame is copied in
 * only when it is ready; until then the last one stays. */
static int show_frame(vta_video *v, int f);
int vta_video_frame(vta_video *v, float t) {
	v->sec_a = v->sec_b = 0;
	return show_frame(v, frame_for(v, t));
}

/* The video's song section at song time `song` (seconds; < 0: no music, the first); -1 none
 * (or it has none: vta_video_sections). */
int vta_video_sections(const vta_video *v) {
	return v->nsec;
}
float vta_video_own_len(const vta_video *v) {
	return v->own_len;
}
int vta_video_section_empty(const vta_video *v, int sec) {
	return v->sec_frame[sec][1] <= v->sec_frame[sec][0];
}
int vta_video_section_at(const vta_video *v, float song) {
	if (!v->nsec)
		return -1;
	if (song < 0.0f) { /* no music: the first with frames, on its own clock */
		for (int k = 0; k < v->nsec; k++)
			if (v->sec_frame[k][1] > v->sec_frame[k][0])
				return k;
		return -1;
	}
	for (int k = v->nsec - 1; k >= 0; k--)
		if (song >= v->sec_song[k][0] && song < v->sec_song[k][1])
			return k;
	return -1;
}

float vta_video_section_start(const vta_video *v, int sec) {
	return v->sec_song[sec][0];
}

/* The picture `t` seconds into song section `sec` (its frames round and round). */
int vta_video_frame_in(vta_video *v, int sec, float t) {
	int a = v->sec_frame[sec][0], b = v->sec_frame[sec][1];
	if (b > v->count)
		b = v->count;
	if (a > b - 1)
		a = b - 1;
	if (a < 0)
		a = 0, b = b > 0 ? b : 1;
	int k = (int)(t * v->fps);
	if (k < 0)
		k = 0;
	v->sec_a = a, v->sec_b = b;
	return show_frame(v, a + k % (b - a));
}

static int show_frame(vta_video *v, int f) {
	if (v->stop && !v->ended)
		v->stop = 0; /* asked to stop, then shown again before it did */
	if (v->want != f) {
		v->want = f;
		if (v->wake > 0)
			sceKernelSignalSema(v->wake, 1);
	}
	if (v->pic_frame[v->shown] == f)
		return v->shown;
	/* the worker's picture, if it's done (never wait: the worker may be mid-frame) */
	if (!__sync_bool_compare_and_swap(&v->lock, 0, 1))
		return v->shown;
	int k = v->target, kf = v->pic_frame[k];
	/* done, not the one already showing, and not the next one got ready early. Our wave: only
	 * the newest drawn (an older one left in the spare picture showed again and again, and the
	 * worker, finding nothing to do, stopped: the wave stood still, a new page kept the old one) */
	int sf = v->pic_frame[v->shown];
	/* a video: a frame between the one showing and the one for now (never one still to come,
	 * never going back); our wave: as before */
	int take;
	if (v->gen) {
		take = (kf == f || kf != next_frame(v, f)) && kf == v->done;
	} else {
		take = takeable(v, kf, sf, f);
	}
	if (kf >= 0 && kf != sf && take) {
		v->before = v->shown;
		v->shown = k;
		v->target = 3 - k - v->before; /* shown two frames ago: the GPU is done with it */
	}
	__sync_synchronize();
	v->lock = 0;
	return v->shown;
}

/* ---- background picture loader -------------------------------------------------------------
 * Big 8-bit PNG pictures (backdrops, pattern and animation frames) are decoded on this thread
 * straight into pictures SceShell's thread made empty (palette all clear, so nothing shows).
 * 0.11e: Paf decoding them on SceShell's thread stalled swipes (sky 960x544 ~50+ ms). The palette
 * goes in last, so a picture appears whole. Jobs belong to an owner (the picture's memory block):
 * vta_loader_forget(owner) before that memory goes. */
#define LOAD_JOBS     32
#define LOAD_FILE_MAX (1024 * 1024)

typedef struct {
	volatile int state; /* 0 free, 1 queued, 2 working, 3 done, 4 failed (3/4 until collected) */
	void *owner;
	int tag;            /* the caller's number for it (an animation's frame) */
	char path[PATH_LEN + 80];
	unsigned char *pix, *pal;
	int pitch, w, h;
	int thumb;          /* w x h is a picker tile's picture: the PNG (any size) scaled into it;
	                     * 2: drawn from layers (a backdrop set, set_thumb) */
	const vta_thumb_layer *layers;
	int nl;
	struct vta_layered *lay; /* thumb 3: all of a layered video's pictures (lay_decode) */
} load_job;
static int set_thumb(load_job *j);
static int lay_decode(load_job *j);

static load_job jobs[LOAD_JOBS];
static SceUID load_thread = -1, load_sema = -1;
static png_dec load_dec;
static unsigned char *load_pal; /* cached: the palette is built here, then copied in */
static volatile int load_busy_owner_set;
static void *volatile load_busy_owner;

static int loader(SceSize args, void *argp) {
	(void)args;
	(void)argp;
	SceUID blk = sceKernelAllocMemBlock("vtatheme_load", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
	                                    (VID_ZMEM + 2 * 1040 + 1024 + 0xFFF) & ~0xFFFu, NULL);
	if (blk < 0)
		return sceKernelExitDeleteThread(0);
	unsigned char *base;
	sceKernelGetMemBlockBase(blk, (void **)&base);
	load_dec.zmem = base;
	load_dec.row = base + VID_ZMEM;
	load_dec.prev = load_dec.row + 1040;
	load_pal = load_dec.prev + 1040;
	for (;;) {
		sceKernelWaitSema(load_sema, 1, NULL);
		for (int i = 0; i < LOAD_JOBS; i++) {
			load_job *j = &jobs[i];
			if (!__sync_bool_compare_and_swap(&j->state, 1, 2))
				continue;
			load_busy_owner = j->owner;
			__sync_synchronize();
			if (j->state != 2) { /* forgotten meanwhile */
				load_busy_owner = NULL;
				continue;
			}
			int ok = -1;
			if (j->w == 0) { /* header only: an 8-bit indexed PNG's size */
				unsigned char hd[33];
				SceUID fd = sceIoOpen(j->path, SCE_O_RDONLY, 0);
				int n = fd >= 0 ? sceIoRead(fd, hd, sizeof(hd)) : -1;
				if (fd >= 0)
					sceIoClose(fd);
				if (n == 33 && sceClibMemcmp(hd, "\x89PNG", 4) == 0 && hd[24] == 8 && hd[25] == 3 && hd[28] == 0) {
					j->w = (int)be32(hd + 16);
					j->h = (int)be32(hd + 20);
					ok = 0;
				} else if (n == 33 && sceClibMemcmp(hd, "\x89PNG", 4) == 0) {
					j->w = -1; /* a PNG, not 8-bit indexed */
				}
				__sync_synchronize();
				j->state = ok == 0 ? 3 : 4;
				load_busy_owner = NULL;
				continue;
			}
			if (j->thumb == 2 || j->thumb == 3) {
				ok = j->thumb == 2 ? set_thumb(j) : lay_decode(j);
				__sync_synchronize();
				j->state = ok == 0 ? 3 : 4;
				load_busy_owner = NULL;
				continue;
			}
			{
				unsigned char *buf;
				int size, got;
				SceUID fb = vta_read_file(j->path, LOAD_FILE_MAX, "vtatheme_lfile", 0, (void **)&buf, &size, &got);
				if (fb >= 0) {
					if (got == size && j->w <= 1024) {
						load_dec.tw = j->thumb ? j->w : 0;
						load_dec.th = j->thumb ? j->h : 0;
						ok = png_decode(&load_dec, buf, size, j->w, j->h, load_pal, j->pix, j->pitch);
						load_dec.tw = 0;
						if (ok == 0)
							sceClibMemcpy(j->pal, load_pal, 1024); /* last: the picture shows whole */
					}
					sceKernelFreeMemBlock(fb);
				}
			}
			__sync_synchronize();
			j->state = ok == 0 ? 3 : 4;
			load_busy_owner = NULL;
		}
	}
	return 0;
}

static const vta_thumb_layer *q_layers; /* for the next queued job (set_thumb); SceShell's thread only */
static int q_nl;
static struct vta_layered *q_lay;
/* Queues a decode of the PNG at path into pix (rows pitch apart) + pal. 0 queued, -1 not. */
static int loader_queue(void *owner, int tag, const char *path, unsigned char *pix, int pitch, unsigned char *pal, int w, int h, int thumb) {
	if (load_sema < 0) {
		load_sema = sceKernelCreateSema("vtatheme_load", 0, 0, LOAD_JOBS * 4, NULL);
		if (load_sema < 0)
			return -1;
		load_thread = sceKernelCreateThread("vtatheme_loader", loader, 0x10000100 + 16, 0x2000, 0,
		                                    SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
		if (load_thread < 0 || sceKernelStartThread(load_thread, 0, NULL) < 0) {
			sceKernelDeleteSema(load_sema);
			load_sema = -1;
			load_thread = -1;
			return -1;
		}
	}
	for (int i = 0; i < LOAD_JOBS; i++) {
		load_job *j = &jobs[i];
		if (j->state == 0) {
			j->owner = owner;
			j->tag = tag;
			sceClibSnprintf(j->path, sizeof(j->path), "%s", path);
			j->pix = pix;
			j->pal = pal;
			j->pitch = pitch;
			j->w = w;
			j->h = h;
			j->thumb = thumb;
			j->layers = q_layers;
			j->nl = q_nl;
			j->lay = q_lay;
			__sync_synchronize();
			j->state = 1;
			sceKernelSignalSema(load_sema, 1);
			return i;
		}
	}
	return -1;
}

/* Queues a decode of the PNG at path (w x h) into pix (rows pitch apart) + pal. -1 not queued. */
int vta_loader_add(void *owner, int tag, const char *path, unsigned char *pix, int pitch, unsigned char *pal, int w, int h) {
	return w > 0 && h > 0 ? loader_queue(owner, tag, path, pix, pitch, pal, w, h, 0) : -1;
}

/* Queues a picker tile's picture: the 8-bit PNG at path (any size up to 1039 wide) scaled into
 * pix (tw x th, rows pitch apart) + pal. -1 not queued. */
int vta_loader_thumb(void *owner, int tag, const char *path, unsigned char *pix, int pitch, unsigned char *pal, int tw, int th) {
	if (tw <= 0 || th <= 0)
		return -1;
	return loader_queue(owner, tag, path, pix, pitch, pal, tw, th, 1);
}

/* Queues a wave-list tile drawn from a backdrop set's layers (kept by the caller until done). */
int vta_loader_set_thumb(void *owner, int tag, const vta_thumb_layer *layers, int n, unsigned char *pix, int pitch,
                         unsigned char *pal, int tw, int th) {
	if (n < 1 || tw <= 0 || th <= 0 || tw * th > 128 * 80) /* the 64 KB block */
		return -1;
	q_layers = layers;
	q_nl = n;
	int i = loader_queue(owner, tag, layers[0].path, pix, pitch, pal, tw, th, 2);
	q_layers = NULL;
	q_nl = 0;
	return i;
}

/* Queues a read of a PNG's size: the job number, or -1. */
int vta_loader_header(void *owner, const char *path) {
	return loader_queue(owner, 0, path, NULL, 0, NULL, 0, 0, 0);
}

/* A header job's answer: 0 still waiting, 1 an 8-bit indexed PNG of *w x *h, -1 missing or not
 * one (*w = -1: a PNG of another kind). The job is collected once answered. */
int vta_loader_header_result(int idx, void *owner, int *w, int *h) {
	if (idx < 0 || idx >= LOAD_JOBS || jobs[idx].owner != owner)
		return -1;
	load_job *j = &jobs[idx];
	if (j->state == 1 || j->state == 2)
		return 0;
	int ok = j->state == 3;
	*w = j->w;
	*h = j->h;
	j->owner = NULL;
	__sync_synchronize();
	j->state = 0;
	return ok ? 1 : -1;
}

/* Before owner's memory goes: drops its queued jobs and waits for one being decoded into it. */
void vta_loader_forget(void *owner) {
	if (!owner)
		return;
	for (int i = 0; i < LOAD_JOBS; i++)
		if (jobs[i].owner == owner)
			__sync_bool_compare_and_swap(&jobs[i].state, 1, 0);
	for (int n = 0; n < 500; n++) { /* at most 0.5 s: one decode */
		int busy = 0;
		for (int i = 0; i < LOAD_JOBS; i++)
			busy |= jobs[i].owner == owner && jobs[i].state == 2;
		if (!busy)
			break;
		sceKernelDelayThread(1000);
	}
	for (int i = 0; i < LOAD_JOBS; i++)
		if (jobs[i].owner == owner && jobs[i].state != 2) {
			jobs[i].owner = NULL;
			__sync_synchronize();
			jobs[i].state = 0;
		}
}

/* Decode jobs of owner still waiting or working (0 = all its pictures are in). Finished ones are
 * collected; *first_failed = the lowest tag of the ones that failed this call (else unchanged). */
int vta_loader_poll(void *owner, int *first_failed) {
	int n = 0;
	for (int i = 0; i < LOAD_JOBS; i++) {
		load_job *j = &jobs[i];
		if (j->owner != owner)
			continue;
		if (j->state == 1 || j->state == 2) {
			n++;
			continue;
		}
		if (j->state == 4) {
			if (*first_failed < 0 || j->tag < *first_failed)
				*first_failed = j->tag;
		}
		if (j->state >= 3) {
			j->owner = NULL;
			__sync_synchronize();
			j->state = 0;
		}
	}
	return n;
}

/* ---- layered videos (.vtl) -------------------------------------------------------------------
 * A clip the app took apart into pictures (a background for each scene, the parts that move, what
 * stays put on the screen) and where each one is at every step. Read once when its page's effects
 * load: the set-up (picture table, the layers' keys) on SceShell's thread in one read, the pictures
 * by the background loader straight into their 8-bit pictures (palette last, so each appears
 * whole). Nothing is read while it plays: each step its layers are sprites (fx.c).
 *
 * .vtl (little endian):
 *   0  "VTL1"          4  u16 width, u16 height (960 x 544)    8  u32 steps
 *   12 u32 steps a second x 1000   16 u32 flags (2, 4: song sections, as .vtv, in steps)
 *   20 u32 loop start step         24 u16 pictures, u16 layers  28 u32 keys
 *   32 flags & 2: the song timing block, as a .vtv's
 *   then in one piece: pictures x {u16 w (a multiple of 16), u16 h, u32 offset from the picture
 *   data, u32 stored bytes}; layers x {u16 keys, u16 0}; keys x {u32 step, u16 picture,
 *   i16 centre x, i16 centre y, u16 w, u16 h, u16 flags (1: hidden)}, each layer's in turn
 *   then the picture data: each zlib of 256 x RGBA + w*h indices */
#define LAY_SLOTS      4
#define LAY_MAX_PICS   256
#define LAY_MAX_LAYERS 2048
#define LAY_MAX_KEYS   65536

int vta_pictures_sized(int count, const unsigned char *table, int stride, void **handles, int max_handles, void **texs, void **pals);
#define LAY_BLOCKS 6

/* A short record of what layered videos did (ur0:data/vtatheme/vtl_log.txt, a few lines a boot):
 * SceShell's thread only (the loader's results are kept and written from there). */
static int vtl_lines;
void vta_vtl_log(const char *text) {
	if (vtl_lines >= 40)
		return;
	vtl_lines++;
	SceUID fd = sceIoOpen("ur0:data/vtatheme/vtl_log.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
	if (fd < 0)
		return;
	sceIoWrite(fd, text, sceClibStrnlen(text, 200));
	sceIoWrite(fd, "\n", 1);
	sceIoClose(fd);
}
void vta_own_free(void *handle);
int vta_tex_release(void *tex);

typedef struct vta_layered {
	int used;
	int w, h, count, loop_start, npic, nlay, nkeys;
	float fps;
	int nsec;
	float own_len;
	float sec_song[VID_SECTIONS][2];
	int sec_frame[VID_SECTIONS][2];
	SceUID meta_blk;
	unsigned meta_bytes;
	const unsigned char *ptab, *keys; /* as read */
	unsigned *lfirst;                 /* each layer's first key */
	unsigned short *lnum;             /* ...and how many */
	void **tex;
	unsigned char **pix, **pal;
	unsigned data_at, packed_max;
	void *own[LAY_BLOCKS];            /* the pictures' memory (own[0] owns the loader's job) */
	int nown;
	volatile int cancel;              /* closing: the loader stops between pictures */
	volatile int decoded;             /* the loader's answer: 0 working, 1 all in, -1 some failed */
	volatile int bad_pics;
	char path[PATH_LEN + 80];
} vta_layered;
static vta_layered lays[LAY_SLOTS];

static unsigned le16(const unsigned char *b) {
	return b[0] | b[1] << 8;
}
static unsigned le32(const unsigned char *b) {
	return b[0] | b[1] << 8 | b[2] << 16 | (unsigned)b[3] << 24;
}

void vta_layered_close(vta_layered *L, int free_memory);

/* Opens a .vtl: its set-up read, its pictures made (empty: they show once the loader has filled
 * them) in blocks of the plugin's own memory (*own: the first, whose loader job fills them all),
 * the loader asked to fill them. NULL on failure (short of memory: vta_own_take_short says so). */
vta_layered *vta_layered_open(const char *path, void **own) {
	*own = NULL;
	char note[160];
	const char *why = "no slot";
	vta_layered *L = NULL;
	for (int i = 0; i < LAY_SLOTS && !L; i++)
		if (!lays[i].used)
			L = &lays[i];
	if (!L)
		return NULL;
	sceClibMemset(L, 0, sizeof(*L));
	L->used = 1;
	L->meta_blk = -1;
	sceClibSnprintf(L->path, sizeof(L->path), "%s", path);
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	unsigned char hd[32];
	why = "header";
	if (fd < 0 || sceIoRead(fd, hd, 32) != 32 || sceClibMemcmp(hd, "VTL1", 4) != 0)
		goto fail;
	L->w = (int)le16(hd + 4);
	L->h = (int)le16(hd + 6);
	L->count = (int)le32(hd + 8);
	L->fps = le32(hd + 12) / 1000.0f;
	unsigned flags = le32(hd + 16);
	L->loop_start = (int)le32(hd + 20);
	L->npic = (int)le16(hd + 24);
	L->nlay = (int)le16(hd + 26);
	L->nkeys = (int)le32(hd + 28);
	if (L->count < 1 || L->count > VID_MAX_FRAMES || L->fps < 1.0f || L->fps > 60.0f || L->npic < 1 ||
	    L->npic > LAY_MAX_PICS || L->nlay < 1 || L->nlay > LAY_MAX_LAYERS || L->nkeys < 1 || L->nkeys > LAY_MAX_KEYS)
		goto fail;
	if (L->loop_start < 0 || L->loop_start >= L->count)
		L->loop_start = 0;
	why = "timing";
	unsigned at = 32;
	if (flags & 2) {
		unsigned n = 0;
		float bgm[3];
		if (sceIoRead(fd, bgm, 12) != 12 || sceIoRead(fd, &n, 4) != 4 || n > VID_SECTIONS)
			goto fail;
		L->own_len = flags & 4 && bgm[0] > 0.05f && bgm[0] <= 3600.0f ? bgm[0] : 0.0f;
		for (unsigned k = 0; k < n; k++) {
			unsigned char r[16];
			if (sceIoRead(fd, r, 16) != 16)
				goto fail;
			float *song = L->sec_song[L->nsec];
			sceClibMemcpy(song, r, 8);
			int a = (int)le32(r + 8), b = (int)le32(r + 12);
			if (song[0] >= 0.0f && song[1] > song[0] && song[1] <= 3600.0f && ((a >= 0 && b > a && b <= L->count) || (a == 0 && b == 0))) {
				L->sec_frame[L->nsec][0] = a, L->sec_frame[L->nsec][1] = b;
				L->nsec++;
			}
		}
		at += 16 + n * 16;
	}
	why = "set-up memory";
	/* the set-up, and room for each layer's first key and each picture's pointers after it */
	unsigned meta = (unsigned)L->npic * 12 + (unsigned)L->nlay * 4 + (unsigned)L->nkeys * 16;
	unsigned extra = (unsigned)L->nlay * 6 + 4 + (unsigned)L->npic * 12;
	L->meta_bytes = (meta + extra + 16 + 0xFFF) & ~0xFFFu;
	if (vta_own_reserve(L->meta_bytes) < 0) {
		L->meta_bytes = 0;
		goto fail;
	}
	L->meta_blk = sceKernelAllocMemBlock("vtatheme_vtl", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, L->meta_bytes, NULL);
	if (L->meta_blk < 0) {
		vta_own_unreserve(L->meta_bytes);
		vta_own_note_short();
		L->meta_bytes = 0;
		goto fail;
	}
	unsigned char *m;
	sceKernelGetMemBlockBase(L->meta_blk, (void **)&m);
	why = "set-up read";
	if (sceIoRead(fd, m, meta) != (int)meta)
		goto fail;
	L->data_at = at + meta;
	L->ptab = m;
	const unsigned char *counts = m + (unsigned)L->npic * 12;
	L->keys = counts + (unsigned)L->nlay * 4;
	unsigned char *x = m + ((meta + 15) & ~15u);
	L->tex = (void **)x;
	L->pix = (unsigned char **)(x + (unsigned)L->npic * 4);
	L->pal = (unsigned char **)(x + (unsigned)L->npic * 8);
	L->lfirst = (unsigned *)(x + (unsigned)L->npic * 12);
	L->lnum = (unsigned short *)(L->lfirst + L->nlay);
	unsigned first = 0;
	for (int l = 0; l < L->nlay; l++) {
		L->lfirst[l] = first;
		L->lnum[l] = (unsigned short)le16(counts + l * 4);
		first += L->lnum[l];
	}
	why = "layers";
	if (first != (unsigned)L->nkeys)
		goto fail;
	why = "picture table";
	for (int k = 0; k < L->npic; k++) {
		const unsigned char *e = L->ptab + k * 12;
		unsigned w = le16(e), h = le16(e + 2), n = le32(e + 8);
		if (w < 16 || (w & 15) || w > 1024 || h < 1 || h > 1024 || n < 8 || n > 1024 + w * h + 4096)
			goto fail;
		L->packed_max = n > L->packed_max ? n : L->packed_max;
	}
	sceIoClose(fd);
	fd = -1;
	why = "picture memory";
	L->nown = vta_pictures_sized(L->npic, L->ptab, 12, L->own, LAY_BLOCKS, L->tex, (void **)L->pal);
	if (L->nown < 1) {
		L->nown = 0;
		goto fail;
	}
	why = "picture pixels";
	for (int k = 0; k < L->npic; k++) {
		L->pix[k] = vta_tex_pixels(L->tex[k]);
		if (!L->pix[k])
			goto fail;
	}
	why = "loader";
	q_lay = L;
	int job = loader_queue(L->own[0], 0, path, NULL, 0, NULL, L->w, L->h, 3);
	q_lay = NULL;
	if (job < 0)
		goto fail;
	*own = L->own[0];
	sceClibSnprintf(note, sizeof(note), "open ok: %d pictures in %d blocks, %d layers, %d keys, %d steps", L->npic, L->nown,
	                L->nlay, L->nkeys, L->count);
	vta_vtl_log(note);
	return L;
fail:
	sceClibSnprintf(note, sizeof(note), "open failed at %s (pictures %d, layers %d)", why, L ? L->npic : 0, L ? L->nlay : 0);
	vta_vtl_log(note);
	if (fd >= 0)
		sceIoClose(fd);
	vta_layered_close(L, 1);
	*own = NULL;
	return NULL;
}

/* The loader's answer for it, once (SceShell's thread): logged. */
void vta_layered_note(vta_layered *L) {
	static vta_layered *told[LAY_SLOTS];
	if (!L || !L->decoded)
		return;
	int slot = (int)(L - lays);
	if (slot < 0 || slot >= LAY_SLOTS || told[slot] == L)
		return;
	told[slot] = L;
	char note[120];
	sceClibSnprintf(note, sizeof(note), "pictures %s (%d not unpacked)", L->decoded > 0 ? "all in" : "failed", L->bad_pics);
	vta_vtl_log(note);
}

/* The loader's part: every picture unpacked into its own (palette last). Stops when the video is
 * being closed. 0 when all are in. */
static int lay_decode(load_job *j) {
	vta_layered *L = j->lay;
	if (!L || !L->used)
		return -1;
	SceUID fd = sceIoOpen(L->path, SCE_O_RDONLY, 0);
	if (fd < 0) {
		L->bad_pics = L->npic;
		L->decoded = -1;
		return -1;
	}
	unsigned bytes = (L->packed_max + VID_CHUNK + 0xFFF) & ~0xFFFu;
	SceUID blk = sceKernelAllocMemBlock("vtatheme_vtlz", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, bytes, NULL);
	if (blk < 0) {
		sceIoClose(fd);
		L->bad_pics = L->npic;
		L->decoded = -1;
		return -1;
	}
	unsigned char *packed, *chunk;
	sceKernelGetMemBlockBase(blk, (void **)&packed);
	chunk = packed + ((L->packed_max + 15) & ~15u);
	int bad = 0;
	for (int k = 0; k < L->npic && !L->cancel; k++) {
		const unsigned char *e = L->ptab + k * 12;
		unsigned px = le16(e) * le16(e + 2), n = le32(e + 8);
		if (sceIoLseek(fd, L->data_at + le32(e + 4), SCE_SEEK_SET) < 0) {
			bad = 1, L->bad_pics++;
			continue;
		}
		int got = 0, r;
		while (got < (int)n && (r = sceIoRead(fd, packed + got, n - got)) > 0)
			got += r;
		if (got != (int)n || z_begin(&load_dec) < 0) {
			bad = 1, L->bad_pics++;
			continue;
		}
		load_dec.zs.next_in = packed;
		load_dec.zs.avail_in = n;
		load_dec.zs.next_out = load_pal;
		load_dec.zs.avail_out = 1024;
		int z = inflate(&load_dec.zs, Z_NO_FLUSH);
		if ((z != Z_OK && z != Z_STREAM_END) || load_dec.zs.avail_out != 0) {
			bad = 1, L->bad_pics++;
			continue;
		}
		unsigned out = 0;
		int ok = 0;
		while (!L->cancel) {
			unsigned c = px - out < VID_CHUNK ? px - out : VID_CHUNK;
			load_dec.zs.next_out = chunk;
			load_dec.zs.avail_out = c;
			z = inflate(&load_dec.zs, Z_NO_FLUSH);
			unsigned g = c - load_dec.zs.avail_out;
			sceClibMemcpy(L->pix[k] + out, chunk, g);
			out += g;
			if (z == Z_STREAM_END || out >= px) {
				ok = out == px;
				break;
			}
			if (z != Z_OK || g == 0)
				break;
		}
		if (ok && !L->cancel)
			sceClibMemcpy(L->pal[k], load_pal, 1024); /* last: the picture shows whole */
		else
			bad = 1, L->bad_pics++;
	}
	sceKernelFreeMemBlock(blk);
	sceIoClose(fd);
	L->decoded = bad || L->cancel ? -1 : 1;
	return bad || L->cancel ? -1 : 0;
}

/* Before its pictures' memory goes: the loader stopped, the pictures dropped, the set-up freed,
 * and (free_memory: no sprite shows them any more) the pictures' memory. */
void vta_layered_close(vta_layered *L, int free_memory) {
	if (!L || !L->used)
		return;
	L->cancel = 1;
	__sync_synchronize();
	if (L->own[0])
		vta_loader_forget(L->own[0]);
	for (int k = 0; L->tex && k < L->npic; k++)
		if (L->tex[k])
			vta_tex_release(L->tex[k]), L->tex[k] = NULL;
	for (int b = 0; free_memory && b < L->nown; b++)
		if (L->own[b])
			vta_own_free(L->own[b]);
	if (L->meta_blk >= 0) {
		sceKernelFreeMemBlock(L->meta_blk);
		vta_own_unreserve(L->meta_bytes);
	}
	sceClibMemset(L, 0, sizeof(*L));
}

/* Whether a sprite still shows one of its pictures (then its memory can't go yet). */
int vta_layered_shown(const vta_layered *L) {
	for (int k = 0; L && L->tex && k < L->npic; k++)
		if (L->tex[k] && vta_tex_refs(L->tex[k]) != 1)
			return 1;
	return 0;
}

void vta_layered_size(const vta_layered *L, int *w, int *h) {
	*w = L && L->w > 0 ? L->w : 960;
	*h = L && L->h > 0 ? L->h : 544;
}

void *vta_layered_first(const vta_layered *L) {
	return L && L->tex ? L->tex[0] : NULL;
}
int vta_layered_layers(const vta_layered *L) {
	return L ? L->nlay : 0;
}

/* Song sections, as a .vtv's (vta_video_section_*), on its steps. */
int vta_layered_sections(const vta_layered *L) {
	return L->nsec;
}
float vta_layered_own_len(const vta_layered *L) {
	return L->own_len;
}
int vta_layered_section_empty(const vta_layered *L, int sec) {
	return L->sec_frame[sec][1] <= L->sec_frame[sec][0];
}
int vta_layered_section_at(const vta_layered *L, float song) {
	if (!L->nsec)
		return -1;
	if (song < 0.0f) {
		for (int k = 0; k < L->nsec; k++)
			if (L->sec_frame[k][1] > L->sec_frame[k][0])
				return k;
		return -1;
	}
	for (int k = L->nsec - 1; k >= 0; k--)
		if (song >= L->sec_song[k][0] && song < L->sec_song[k][1])
			return k;
	return -1;
}
float vta_layered_section_start(const vta_layered *L, int sec) {
	return L->sec_song[sec][0];
}

/* The step (with its fraction: the layers move smoothly between keys) at `t` seconds: into song
 * section `sec` (its steps round and round), or (sec < 0) from the start, round from the loop
 * start after the first pass. */
float vta_layered_step(const vta_layered *L, int sec, float t) {
	float k = t * L->fps;
	k = k < 0.0f ? 0.0f : k;
	if (sec >= 0) {
		int a = L->sec_frame[sec][0], b = L->sec_frame[sec][1];
		b = b > L->count ? L->count : b;
		if (b <= a)
			return (float)a;
		float span = (float)(b - a);
		return (float)a + (k - span * (float)(int)(k / span));
	}
	if (k >= (float)L->count) {
		float span = (float)(L->count - L->loop_start);
		k = span > 0.0f ? (float)L->loop_start + (k - (float)L->count) - span * (float)(int)((k - (float)L->count) / span) : 0.0f;
	}
	return k;
}

/* Layer l at step s: 1 and its picture and place (centre, size; screen px of the 960 x 544 it was
 * made for) when it shows, else 0. Between two shown keys it moves in a straight line. */
int vta_layered_at(const vta_layered *L, int l, float s, void **tex, float *x, float *y, float *w, float *h) {
	if (!L || l < 0 || l >= L->nlay || !L->lnum[l])
		return 0;
	const unsigned char *k0 = L->keys + L->lfirst[l] * 16;
	int n = L->lnum[l], lo = 0, hi = n - 1, i = -1;
	while (lo <= hi) {
		int mid = (lo + hi) >> 1;
		if ((float)le32(k0 + mid * 16) <= s + 1e-4f)
			i = mid, lo = mid + 1;
		else
			hi = mid - 1;
	}
	if (i < 0)
		return 0;
	const unsigned char *k = k0 + i * 16;
	unsigned pic = le16(k + 4);
	if ((le16(k + 14) & 1) || pic >= (unsigned)L->npic)
		return 0;
	float kx = (float)(short)le16(k + 6), ky = (float)(short)le16(k + 8), kw = (float)le16(k + 10), kh = (float)le16(k + 12);
	if (i + 1 < n) {
		const unsigned char *nk = k + 16;
		unsigned s0 = le32(k), s1 = le32(nk);
		if (!(le16(nk + 14) & 1) && s1 > s0) {
			float f = (s - (float)s0) / (float)(s1 - s0);
			f = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
			kx += ((float)(short)le16(nk + 6) - kx) * f;
			ky += ((float)(short)le16(nk + 8) - ky) * f;
			if (le16(nk + 4) == pic) { /* towards another picture only its place moves */
				kw += ((float)le16(nk + 10) - kw) * f;
				kh += ((float)le16(nk + 12) - kh) * f;
			}
		}
	}
	*tex = L->tex[pic];
	*x = kx, *y = ky, *w = kw, *h = kh;
	return 1;
}

/* Whether a picture / video file is solid: 1 no see-through colour (an 8-bit PNG's tRNS all 255,
 * or a PNG without alpha or tRNS; a .vtv's first frame palette all opaque), 0 some see-through
 * colour, -1 can't tell (a PNG with an alpha channel, unreadable). Theme load only (reads the
 * file; a compressed .vtv frame is unpacked as far as its palette, in a borrowed 64 KB block). */
int vta_file_solid(const char *path) {
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return -1;
	unsigned char h[40];
	int r = -1;
	if (sceIoRead(fd, h, 8) != 8)
		goto done;
	if (!sceClibMemcmp(h, "\x89PNG", 4)) {
		int ctype = -1;
		for (int n = 0; n < 64; n++) {
			if (sceIoRead(fd, h, 8) != 8)
				break;
			unsigned len = be32(h);
			if (!sceClibMemcmp(h + 4, "IHDR", 4)) {
				unsigned char d[13];
				if (len != 13 || sceIoRead(fd, d, 13) != 13)
					break;
				ctype = d[9];
				sceIoLseek(fd, 4, SCE_SEEK_CUR);
			} else if (!sceClibMemcmp(h + 4, "tRNS", 4)) {
				if (ctype != 3) {
					r = 0; /* a colour-keyed grey / RGB PNG */
					goto done;
				}
				unsigned char a[256];
				if (len > 256 || sceIoRead(fd, a, len) != (int)len)
					break;
				for (unsigned i = 0; i < len; i++)
					if (a[i] != 255) {
						r = 0;
						goto done;
					}
				sceIoLseek(fd, 4, SCE_SEEK_CUR);
			} else if (!sceClibMemcmp(h + 4, "IDAT", 4) || !sceClibMemcmp(h + 4, "IEND", 4)) {
				r = ctype == 0 || ctype == 2 || ctype == 3 ? 1 : -1;
				goto done;
			} else {
				sceIoLseek(fd, (SceOff)len + 4, SCE_SEEK_CUR);
			}
		}
		goto done;
	}
	if (sceClibMemcmp(h, "VTV1", 4) || sceIoRead(fd, h + 8, 28) != 28)
		goto done;
	unsigned off = (unsigned)h[32] | (unsigned)h[33] << 8 | (unsigned)h[34] << 16 | (unsigned)h[35] << 24; /* offsets[0] */
	unsigned char k8[8];
	if (sceIoLseek(fd, off, SCE_SEEK_SET) < 0 || sceIoRead(fd, k8, 8) != 8)
		goto done;
	unsigned kind = k8[0] | k8[1] << 8 | k8[2] << 16 | (unsigned)k8[3] << 24;
	unsigned char pal[1024];
	if (kind == 0) {
		if (sceIoRead(fd, pal, 1024) != 1024)
			goto done;
	} else if (kind == 1) {
		SceUID blk = sceKernelAllocMemBlock("vta_solid", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 64 * 1024, NULL);
		void *mem = NULL;
		if (blk < 0 || sceKernelGetMemBlockBase(blk, &mem) < 0) {
			if (blk >= 0)
				sceKernelFreeMemBlock(blk);
			goto done;
		}
		png_dec d;
		sceClibMemset(&d, 0, sizeof d);
		d.zmem = (unsigned char *)mem;
		unsigned char *in = (unsigned char *)mem + VID_ZMEM;
		int ok = z_begin(&d) == 0;
		d.zs.next_out = pal;
		d.zs.avail_out = 1024;
		while (ok && d.zs.avail_out) {
			int n = sceIoRead(fd, in, 8192);
			if (n <= 0)
				break;
			d.zs.next_in = in;
			d.zs.avail_in = (unsigned)n;
			int z = inflate(&d.zs, Z_NO_FLUSH);
			if (z != Z_OK && z != Z_STREAM_END)
				break;
			if (z == Z_STREAM_END)
				break;
		}
		ok = ok && !d.zs.avail_out;
		sceKernelFreeMemBlock(blk);
		if (!ok)
			goto done;
	} else {
		goto done;
	}
	r = 1;
	for (int i = 0; i < 256; i++)
		if (pal[i * 4 + 3] != 255)
			r = 0;
done:
	sceIoClose(fd);
	return r;
}

/* A wave-list tile picture from a .vtv's first frame: scaled (nearest pixel) into tw x th, whole
 * and centred, the rest filled with its first pixel; palette copied last. 0 when drawn. Read on
 * SceShell's thread when the list opens (one frame: tens of ms at most), in a borrowed 64 KB block. */
int vta_vtv_thumb(const char *path, unsigned char *pix, int pitch, unsigned char *pal, int tw, int th) {
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return -1;
	unsigned char h[36], k8[8];
	int r = -1;
	SceUID blk = -1;
	if (sceIoRead(fd, h, 36) != 36 || sceClibMemcmp(h, "VTV1", 4))
		goto done;
	int w = h[4] | h[5] << 8, hh = h[6] | h[7] << 8;
	unsigned off = (unsigned)h[32] | (unsigned)h[33] << 8 | (unsigned)h[34] << 16 | (unsigned)h[35] << 24;
	if (w <= 0 || w > VID_MAX_W || hh <= 0 || hh > VID_MAX_H || tw <= 0 || th <= 0)
		goto done;
	if (sceIoLseek(fd, off, SCE_SEEK_SET) < 0 || sceIoRead(fd, k8, 8) != 8)
		goto done;
	unsigned kind = k8[0] | k8[1] << 8 | k8[2] << 16 | (unsigned)k8[3] << 24;
	if (kind > 1)
		goto done;
	void *mem = NULL;
	blk = sceKernelAllocMemBlock("vta_vthumb", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 64 * 1024, NULL);
	if (blk < 0 || sceKernelGetMemBlockBase(blk, &mem) < 0)
		goto done;
	png_dec d;
	sceClibMemset(&d, 0, sizeof d);
	d.zmem = (unsigned char *)mem;
	unsigned char *in = (unsigned char *)mem + VID_ZMEM;          /* 8 KB of packed input */
	unsigned char *row = (unsigned char *)mem + VID_ZMEM + 8192;  /* the palette, then one row */
	if (kind == 1 && z_begin(&d) < 0)
		goto done;
	/* the fit: whole and centred */
	int rw, rh;
	if (tw * hh <= th * w) {
		rw = tw;
		rh = hh * tw / w;
	} else {
		rh = th;
		rw = w * th / hh;
	}
	if (rw < 1)
		rw = 1;
	if (rh < 1)
		rh = 1;
	int rx = (tw - rw) / 2, ry = (th - rh) / 2;
	unsigned char palette[1024];
	int ty = 0, fill = -1;
	/* unpacked: palette (1024) then hh rows of w */
	for (int sy = -1; sy < hh && ty < rh; sy++) {
		unsigned need = sy < 0 ? 1024u : (unsigned)w;
		unsigned char *dst = sy < 0 ? palette : row;
		if (kind == 0) {
			if (sceIoRead(fd, dst, need) != (int)need)
				goto done;
		} else {
			d.zs.next_out = dst;
			d.zs.avail_out = need;
			while (d.zs.avail_out) {
				if (!d.zs.avail_in) {
					int n = sceIoRead(fd, in, 8192);
					if (n <= 0)
						goto done;
					d.zs.next_in = in;
					d.zs.avail_in = (unsigned)n;
				}
				int z = inflate(&d.zs, Z_NO_FLUSH);
				if (z != Z_OK && !(z == Z_STREAM_END && !d.zs.avail_out))
					goto done;
			}
		}
		if (sy < 0)
			continue;
		if (fill < 0)
			fill = row[0];
		while (ty < rh && ty * hh / rh == sy) {
			unsigned char *o = pix + (ry + ty) * pitch + rx;
			for (int tx = 0; tx < rw; tx++)
				o[tx] = row[tx * w / rw];
			ty++;
		}
	}
	if (ty < rh)
		goto done;
	for (int y = 0; y < th; y++) {
		unsigned char *o = pix + y * pitch;
		if (y < ry || y >= ry + rh) {
			sceClibMemset(o, fill, (unsigned)tw);
		} else {
			if (rx > 0)
				sceClibMemset(o, fill, (unsigned)rx);
			if (rx + rw < tw)
				sceClibMemset(o + rx + rw, fill, (unsigned)(tw - rx - rw));
		}
	}
	sceClibMemcpy(pal, palette, 1024);
	r = 0;
done:
	if (blk >= 0)
		sceKernelFreeMemBlock(blk);
	sceIoClose(fd);
	return r;
}

/* ---- wave-list tiles: a backdrop set drawn whole (0.17n, user: page 3's tile showed only its sky) ----
 * Loader thread. Each layer (picture / video first frame) is scaled to where its first key puts it
 * on the 960x544 screen, shrunk to the tile, and blended (its palette alpha x the key's alpha) into
 * an RGB tile, then put back into 8-bit: a 6 x 7 x 6 colour cube with 4x4 ordered dithering. */
int vta_vtv_thumb(const char *path, unsigned char *pix, int pitch, unsigned char *pal, int tw, int th);
static int is_vtv_path(const char *s) {
	int n = sceClibStrnlen(s, PATH_LEN + 80);
	return n > 4 && s[n - 4] == '.' && (s[n - 3] | 32) == 'v' && (s[n - 2] | 32) == 't' && (s[n - 1] | 32) == 'v';
}
static int layer_decode(const vta_thumb_layer *L, unsigned char *idx, unsigned char *lpal, int rw, int rh) {
	if (is_vtv_path(L->path))
		return vta_vtv_thumb(L->path, idx, rw, lpal, rw, rh);
	unsigned char *buf;
	int size, got, r = -1;
	SceUID fb = vta_read_file(L->path, LOAD_FILE_MAX, "vtatheme_lfile", 0, (void **)&buf, &size, &got);
	if (fb < 0)
		return -1;
	if (got == size) {
		load_dec.tw = rw;
		load_dec.th = rh;
		r = png_decode(&load_dec, buf, size, rw, rh, lpal, idx, rw);
		load_dec.tw = 0;
	}
	sceKernelFreeMemBlock(fb);
	return r;
}
static int set_thumb(load_job *j) {
	int tw = j->w, th = j->h;
	unsigned acc_n = (unsigned)(tw * th * 3);
	SceUID blk = sceKernelAllocMemBlock("vta_setthumb", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 64 * 1024, NULL);
	unsigned char *mem;
	if (blk < 0)
		return -1;
	sceKernelGetMemBlockBase(blk, (void **)&mem);
	unsigned char *acc = mem, *idx = mem + ((acc_n + 15) & ~15u), *lpal = idx + ((unsigned)(tw * th + 15) & ~15u);
	sceClibMemset(acc, 0, acc_n);
	int drawn = 0;
	float sx = (float)tw / 960.0f, sy = (float)th / 544.0f;
	for (int l = 0; l < j->nl; l++) {
		const vta_thumb_layer *L = &j->layers[l];
		int rw = (int)(L->w * sx + 0.5f), rh = (int)(L->h * sy + 0.5f);
		if (rw < 1)
			rw = 1;
		if (rh < 1)
			rh = 1;
		if (rw > tw * 2 || rh > th * 2 || rw * rh > tw * th)
			continue; /* bigger than the screen: not worth it in a tile */
		if (layer_decode(L, idx, lpal, rw, rh) != 0)
			continue;
		drawn++;
		int ox, oy;
		if (L->tile) { /* tiles from its offset, across the whole tile picture */
			ox = (int)(L->x * sx) % rw;
			oy = (int)(L->y * sy) % rh;
			if (ox > 0)
				ox -= rw;
			if (oy > 0)
				oy -= rh;
		} else {
			ox = (int)((L->x - L->w / 2.0f) * sx + 0.5f);
			oy = (int)((L->y - L->h / 2.0f) * sy + 0.5f);
		}
		int ka = (int)(L->alpha * 256.0f);
		for (int by = oy; by < th; by += rh) {
			for (int bx = ox; bx < tw; bx += rw) {
				for (int y = 0; y < rh; y++) {
					int ty = by + y;
					if (ty < 0 || ty >= th)
						continue;
					for (int x = 0; x < rw; x++) {
						int tx = bx + x;
						if (tx < 0 || tx >= tw)
							continue;
						const unsigned char *c = lpal + idx[y * rw + x] * 4;
						int a = c[3] * ka >> 8;
						unsigned char *o = acc + (ty * tw + tx) * 3;
						for (int k = 0; k < 3; k++)
							o[k] = (unsigned char)(o[k] + ((c[k] - o[k]) * a) / 255);
					}
				}
				if (!L->tile)
					break;
			}
			if (!L->tile)
				break;
		}
	}
	if (!drawn) {
		sceKernelFreeMemBlock(blk);
		return -1;
	}
	/* palette from the tile itself (0.17n: a fixed colour cube dithered the skies into a checker):
	 * colours counted in 16 x 16 x 16 boxes, the 256 most used kept (box centres), every other box
	 * mapped to the nearest kept one */
	unsigned short *cnt = (unsigned short *)(lpal + 1024);  /* 4096 counts */
	unsigned char *map = (unsigned char *)(cnt + 4096);      /* 4096 box -> palette index */
	sceClibMemset(cnt, 0, 4096 * 2);
	for (int i = 0; i < tw * th; i++) {
		const unsigned char *c = acc + i * 3;
		int box = (c[0] >> 4) << 8 | (c[1] >> 4) << 4 | c[2] >> 4;
		if (cnt[box] < 65535)
			cnt[box]++;
	}
	unsigned char *pal = load_pal;
	sceClibMemset(pal, 0, 1024);
	short keep[256];
	int nk = 0;
	for (; nk < 255; nk++) { /* 255: indices are stored + 1 in map */
		int best = -1;
		for (int b = 0; b < 4096; b++)
			if (cnt[b] && (best < 0 || cnt[b] > cnt[best]))
				best = b;
		if (best < 0)
			break;
		keep[nk] = (short)best;
		cnt[best] = 0;
		unsigned char *c = pal + nk * 4;
		c[0] = (unsigned char)((best >> 8) * 17);
		c[1] = (unsigned char)(((best >> 4) & 15) * 17);
		c[2] = (unsigned char)((best & 15) * 17);
		c[3] = 255;
	}
	if (!nk) {
		sceKernelFreeMemBlock(blk);
		return -1;
	}
	sceClibMemset(map, 0, 4096);
	for (int i = 0; i < tw * th; i++) {
		const unsigned char *c = acc + i * 3;
		int box = (c[0] >> 4) << 8 | (c[1] >> 4) << 4 | c[2] >> 4;
		if (!map[box]) { /* 0 = not found yet (indices stored + 1) */
			int bi = 0, bd = 1 << 30;
			for (int k = 0; k < nk; k++) {
				int dr = (keep[k] >> 8) - (box >> 8), dg = ((keep[k] >> 4) & 15) - ((box >> 4) & 15), db = (keep[k] & 15) - (box & 15);
				int dd = dr * dr * 3 + dg * dg * 4 + db * db * 2;
				if (dd < bd) {
					bd = dd;
					bi = k;
				}
			}
			map[box] = (unsigned char)(bi + 1);
		}
	}
	for (int y = 0; y < th; y++) {
		unsigned char *o = j->pix + y * j->pitch;
		for (int x = 0; x < tw; x++) {
			const unsigned char *c = acc + (y * tw + x) * 3;
			o[x] = (unsigned char)(map[(c[0] >> 4) << 8 | (c[1] >> 4) << 4 | c[2] >> 4] - 1);
		}
	}
	sceClibMemcpy(j->pal, pal, 1024); /* last: the picture shows whole */
	sceKernelFreeMemBlock(blk);
	return 0;
}

/* A wave-list tile for a custom wave (a recoloured stock wave): its own sky (zenith at the top,
 * horizon lower down) with a Vita-like wave in its material colour, drawn by our renderer
 * (0.17n, user: the flat two-colour tiles looked generic). */
void vta_custom_wave_thumb(const unsigned char *param, unsigned char *pix, int pitch, unsigned char *pal, int w, int h) {
	float zen[4], hor[4], mat[4];
	sceClibMemcpy(zen, param + 0x140 + 0x20, 16);
	sceClibMemcpy(hor, param + 0x140 + 0x30, 16);
	sceClibMemcpy(mat, param + 0x30, 16);
	vta_skyfx sky;
	sceClibMemset(&sky, 0, sizeof sky);
	sky.on = 1;
	for (int c = 0; c < 3; c++) {
		float z = zen[c], hz = hor[c], m = mat[c];
		sky.top[c] = clamp01(z);
		sky.horizon[c] = clamp01(hz);
		sky.bottom[c] = sky.horizon[c] * 0.55f;
		mat[c] = clamp01(m);
	}
	sky.at = 0.7f;
	vta_wavefx g;
	sceClibMemset(&g, 0, sizeof g);
	g.on = 1;
	g.pw = w;
	g.ph = h;
	g.layers = 2;
	for (int l = 0; l < 2; l++) {
		vta_wlayer *L = &g.layer[l];
		L->style = WR_RIBBON;
		L->count = 24;
		L->strand_k = 1.0f;
		L->twist = l == 0 ? 1.2f : 1.0f;
		for (int c = 0; c < 3; c++) {
			L->color[c] = mat[c];
			L->edge[c] = mat[c] + (1.0f - mat[c]) * (l == 0 ? 0.75f : 0.9f);
		}
		L->alpha = l == 0 ? 0.3f : 0.22f;
		L->glow = l == 0 ? 0.8f : 0.9f;
		L->thick = l == 0 ? 0.13f : 0.07f;
		L->height = l == 0 ? 0.16f : 0.12f;
		L->speed = l == 0 ? 0.5f : 0.7f;
		L->freq = l == 0 ? 0.7f : 0.9f;
		L->phase = l == 0 ? 0.0f : 2.0f;
		L->y = l == 0 ? 0.58f : 0.62f;
	}
	vta_wave_thumb(&g, &sky, pix, pitch, pal, w, h);
}
