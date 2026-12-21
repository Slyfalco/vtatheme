/*
 * Custom wave tiles in the home screen's "Choose the background for the page." list
 * (topmenu list_view D48B78DC), right after the theme-backgrounds tile:
 *
 *   Gallery | theme backgrounds | the theme's custom waves | the 31 stock waves
 *
 * SceShell builds that list itself (one segment, 32-34 cells, all created at once by its
 * item factory; each tile is named "chipItem<cell>" and gets a press listener whose data is
 * that cell). The plugin:
 *   - wraps the factory in a pass-through proxy and inserts N more cells after the theme tile;
 *     SceShell keeps its own cell numbers (stock cells are passed through shifted back by N),
 *   - makes each custom tile with SceShell's own factory as its base wave's tile, then renames
 *     it "chipItem<0x100+k>", tints it, and points its press listener at 0x100+k,
 *   - on a custom tile press: remembers the choice for that page, then lets SceShell handle it
 *     as its base wave's tile (so the Vita saves a normal wave-only page with the base wave:
 *     without the plugin the page simply shows that stock wave),
 *   - on a stock wave tile press: forgets the page's custom choice (image picks - Gallery or
 *     theme backgrounds - have their own handlers and keep it),
 *   - moves SceShell's tick to the custom tile when the page's choice is a custom wave.
 * SceShell internals (handler, tick routine, globals, wave table) are only used on the
 * build they were read from (CEX 3.60, SceShell 0x0552F692); elsewhere no tiles are added.
 */

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <taihen.h>

#include "vta.h"
#include "vta_mod.h"
#include "tileart.h"

#define SHELL_360          0x0552F692
#define LIB_WIDGET         0x073F8C68
#define NID_SET_FACTORY    0x1316E7E8 /* ListView::SetItemFactory(ItemFactory*) */
#define NID_INSERT_CELL    0x82515E71 /* ListView::InsertCell(int seg, int cell, size_t num) */
#define NID_ADD_LISTENER   0xFB7FE189 /* Handler::AddEventListener(int type, EventListener*, bool) */
#define NID_INSERT_SEGMENT 0x6381B5FA /* ListView::InsertSegment(int seg, size_t num) */
#define NID_LAYOUT_TYPE    0xB3FA381F /* ListView::SetSegmentLayoutType(int seg, LayoutType) */
#define NID_SEG_COLUMNS    0x27EB2AEB /* ListView::?(int seg, int) - SceShell passes (0, 4): the columns */
#define NID_CELL_SIZE      0xA2061BF4 /* ListView::SetCellSizeDefault(int seg, const math::v4&) */
#define STYLE_HEADING      0x9DF1A73E /* topmenu_plugin style_text: 26 px, white, left margin 20 */
#define SEG_CUSTOM         1
/* with unused tiles (0.17r): [2] "Unused Theme Waves", stock moves to [3] */
static int seg_stock = 2, seg_unused = -1, segs_made = 3;
#define PICKER_LIST        0xD48B78DC
#define EV_PRESSED         0x10000008

/* SceShell 0x0552F692 (CEX 3.60): segment 0 / segment 1 offsets. */
#define OFF_PRESS          0xC6DD2  /* stock wave tile press handler (type, self, event, data=cell) */
#define OFF_TICK           0xC6184  /* places the tick on "chipItem<cell>" */
#define OFF_WAVE_TABLE     0x5074F8 /* 31 x int: stock tile position -> wave */
#define OFF_FIRST_STOCK    0x12A4   /* segment 1: cell of the first stock tile */
#define WAVE_TABLE_LEN     31

#define CUSTOM_CELL        0x100    /* SceShell-side cell numbers of custom tiles: 0x100 + k */
#define CHOICES_PATH       "ur0:data/vtatheme/choices.txt"
#ifdef VTA_DEV /* development builds only: a crash while building the picker switches it off */
#define BUILDING_PATH      "ur0:data/vtatheme/picker_building" /* left behind by a crash mid-build */
#define PICKER_OFF_PATH    "ur0:data/vtatheme/picker_off"
#endif
#define CONFIG_PATH        "ur0:data/vtatheme/config.txt" /* the plugin's own settings */

unsigned int vta_widget_id(void *w);
void vta_widget_set_name(void *w, unsigned int hash);
void vta_widget_tint(void *w, float r, float g, float b, float a);
void *vta_make_text(void *parent, unsigned int name, unsigned int style, const unsigned short *text, int len, float w,
                    float h);
void vta_set_segment_header(void *list, int segment, void *header);
void *vta_widget_parent(void *w);

typedef struct {
	const char *s;
	unsigned int len;
	unsigned int alloc;
} paf_str;
unsigned int id2hash(void *self, const paf_str *s) __asm__("_ZN3paf7IDParam9ID2IDHashERKNS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE");
int lv_segment_num(void *lv) __asm__("_ZN3paf2ui8ListView13GetSegmentNumEv");

static int enabled;
static unsigned int seg0, seg1;

/* ----------------------------------------------------------- choices */

static int choice[MAX_PAGES];        /* custom wave id per page (0 = none) */
static char choice_theme[PATH_LEN];  /* theme folder the choices belong to */
/* The page's image when the choice was made / last seen ("" = wave only). Comparing it with
 * app.db (at every read, including the first after a boot) finds a theme background picked
 * since, even one missed while the plugin wasn't watching. */
static char choice_file[MAX_PAGES][PATH_LEN];
static char choice_file_known[MAX_PAGES];

static void choices_save(void) {
	SceUID fd = sceIoOpen(CHOICES_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd < 0)
		return;
	char line[PATH_LEN * 2 + 32];
	int n = sceClibSnprintf(line, sizeof(line), "theme %s\n", choice_theme);
	sceIoWrite(fd, line, n);
	for (int p = 0; p < MAX_PAGES; p++)
		if (choice[p]) {
			if (choice_file_known[p])
				n = sceClibSnprintf(line, sizeof(line), "page %d wave %d file %s\n", p + 1, choice[p], choice_file[p]);
			else
				n = sceClibSnprintf(line, sizeof(line), "page %d wave %d\n", p + 1, choice[p]);
			sceIoWrite(fd, line, n);
		}
	sceIoClose(fd);
}

static int choices_gen; /* counts choice changes: fx.c shows the page's effects again */
int picker_gen(void) {
	return choices_gen;
}

static void set_choice(int p, int wave) {
	choices_gen++;
	choice[p] = wave;
	choice_file_known[p] = 0;
	const char *f = wave ? vta_page_file(p + 1) : NULL;
	if (f) {
		sceClibStrncpy(choice_file[p], f, PATH_LEN - 1);
		choice_file[p][PATH_LEN - 1] = 0;
		choice_file_known[p] = 1;
	}
	choices_save();
}

/* After the theme loads: a saved pick of a wave / effect it no longer has (removed, or not used
 * by any page so not read) is dropped. */
void picker_choices_check(const vta_theme *t) {
	int dropped = 0;
	for (int p = 0; p < MAX_PAGES; p++) {
		int c = choice[p], ok = 0;
		if (!c)
			continue;
		if (c >= PICK_SET)
			ok = c - PICK_SET < t->entry_count;
		else if (c >= PICK_EFFECT)
			ok = vta_effect_by_id(t, c - PICK_EFFECT) != NULL;
		else
			ok = vta_wave_by_id(t, c) != NULL;
		if (!ok) {
			choice[p] = 0;
			dropped++;
		}
	}
	if (dropped) {
		choices_gen++;
		choices_save();
	}
}

/* At a theme (re)load: keep the saved choices only if they belong to this theme folder and
 * the theme wasn't just applied (keep_saved = 0 after a theme change: applying a theme
 * resets every page to the theme's own settings). */
void choices_load(const char *dir, int keep_saved) {
	choices_gen++;
	sceClibMemset(choice, 0, sizeof(choice));
	sceClibMemset(choice_file_known, 0, sizeof(choice_file_known));
	sceClibStrncpy(choice_theme, dir, PATH_LEN - 1);
	choice_theme[PATH_LEN - 1] = 0;
	static char buf[2048];
	int n = 0;
	SceUID fd = keep_saved ? sceIoOpen(CHOICES_PATH, SCE_O_RDONLY, 0) : -1;
	if (fd >= 0) {
		n = sceIoRead(fd, buf, sizeof(buf) - 1);
		sceIoClose(fd);
	}
	if (n <= 0) {
		if (!keep_saved)
			sceIoRemove(CHOICES_PATH);
		return;
	}
	buf[n] = 0;
	char *line = buf, *end = buf + n;
	int same_theme = 0, count = 0;
	while (line < end) {
		char *nl = vta_memchr(line, '\n', end - line);
		if (nl)
			*nl = 0;
		if (sceClibStrncmp(line, "theme ", 6) == 0) {
			same_theme = sceClibStrncmp(line + 6, dir, PATH_LEN) == 0;
		} else if (same_theme && sceClibStrncmp(line, "page ", 5) == 0) {
			int page = 0, wave = 0;
			const char *p = line + 5;
			while (*p >= '0' && *p <= '9')
				page = page * 10 + (*p++ - '0');
			if (sceClibStrncmp(p, " wave ", 6) == 0)
				for (p += 6; *p >= '0' && *p <= '9';)
					wave = wave * 10 + (*p++ - '0');
			if (page >= 1 && page <= MAX_PAGES && wave > 0 && wave < PICK_SET + MAX_ENTRIES) {
				choice[page - 1] = wave;
				if (sceClibStrncmp(p, " file ", 6) == 0) {
					sceClibStrncpy(choice_file[page - 1], p + 6, PATH_LEN - 1);
					choice_file[page - 1][PATH_LEN - 1] = 0;
					choice_file_known[page - 1] = 1;
				}
				count++;
			}
		}
		line = nl ? nl + 1 : end;
	}
}

/* Called with the page rows at every app.db read (and right after the theme loads). A page
 * whose image is now another of the theme's own backgrounds: that background brings its own
 * wave (stock or its m_customWave), so the picked custom wave no longer applies. Another image
 * (a Gallery photo) keeps it. Works on state, not on "just changed", so a pick made just
 * before a reboot (or while the plugin wasn't watching) is still found. */
void picker_rows_seen(const page_row *rows, const char *theme_dir) {
	int dn = sceClibStrnlen(theme_dir, PATH_LEN), changed = 0;
	for (int p = 0; p < MAX_PAGES; p++) {
		if (!choice[p] || !rows[p].valid)
			continue;
		if (!choice_file_known[p] || sceClibStrncmp(rows[p].file, choice_file[p], PATH_LEN) != 0) {
			int theme_bg = choice_file_known[p] && dn > 0 && sceClibStrncmp(rows[p].file, theme_dir, dn) == 0 &&
			               rows[p].file[dn] == '/';
			if (theme_bg) {
				choice[p] = 0;
			} else {
				sceClibStrncpy(choice_file[p], rows[p].file, PATH_LEN - 1);
				choice_file[p][PATH_LEN - 1] = 0;
				choice_file_known[p] = 1;
			}
			changed = 1;
		}
	}
	if (changed)
		choices_save();
}

/* The custom wave id the user picked for this page (0 = none). */
int picker_choice(int page) {
	return page >= 1 && page <= MAX_PAGES ? choice[page - 1] : 0;
}

/* -------------------------------------------------------- the picker */

typedef struct {
	void *list_view;
	int segment;
	int cell;
	void *other;
} cell_param;

typedef struct {
	void **vt;
	void *orig;
} proxy_t;

static proxy_t proxy;
static void *proxy_vt[6];
static void **orig_vt;
static int open_now;        /* the picker list is built with our tiles */
int picker_is_open(void) { return open_now; }
static int first_stock;     /* SceShell's first stock cell for this open */
static int tiles;           /* custom tiles in this open */
static int used_tiles;      /* the first used_tiles are used by pages; the rest go in the unused section */
static int page_of_picker;  /* the home page being edited */
/* Tiles: the theme's custom waves, then the effects that take the stock wave's place (hideWave
 * backdrops and our own WaveRender), saved for the page as PICK_EFFECT + id on the black stock
 * wave (so the stock wave goes off as for any hideWave page; without the plugin: plain black). */
#define TILE_MAX (MAX_WAVES + 8)
#define BLACK_WAVE_TILE 11
static int wave_id[TILE_MAX];
static int base_cell[TILE_MAX];
static int making = -1;     /* custom tile being made (its listener gets our data) */
static void *made_listener;
static int split;           /* the list has our 3 segments (else custom cells sit in segment 0) */

/* Already a tile in this open? */
static int tile_listed(int id) {
	for (int k = 0; k < tiles; k++)
		if (wave_id[k] == id)
			return 1;
	return 0;
}

/* Background i's wave-layer effect ids (attach >= 1), sorted: what a backdrop set shows. */
static int set_ids(const vta_theme *t, int i, int out[FX_PER_ENTRY]) {
	int n = 0;
	for (int j = 0; j < t->entries[i].effect_count && n < FX_PER_ENTRY; j++)
		for (int k = 0; k < t->effect_count; k++)
			if (t->effects[k].id == t->entries[i].effects[j] && t->effects[k].attach >= 1) {
				int v = t->effects[k].id, p = n++;
				while (p > 0 && out[p - 1] > v) {
					out[p] = out[p - 1];
					p--;
				}
				out[p] = v;
				break;
			}
	return n;
}

static const int *wave_table(void) {
	return (const int *)(seg0 + OFF_WAVE_TABLE);
}

static int cell_of_wave(int wave) {
	const int *t = wave_table();
	for (int i = 0; i < WAVE_TABLE_LEN; i++)
		if (t[i] == wave)
			return first_stock + i;
	return first_stock; /* no tile for it (31): look like the first stock tile */
}

static unsigned int tile_hash(int cell) {
	char name[24];
	int n = sceClibSnprintf(name, sizeof(name), "chipItem%d", cell);
	paf_str s = {name, (unsigned int)n, 0};
	unsigned int self[4] = {0, 0, 0, 0};
	return id2hash(self, &s);
}

/* SceShell's cell (always segment 0) for a list cell (custom tiles -> their base wave's tile). */
static int shell_cell(int seg, int c, int *custom) {
	*custom = -1;
	if (split) {
		if (seg == SEG_CUSTOM && c >= 0 && c < used_tiles) {
			*custom = c;
			return base_cell[c];
		}
		if (seg == seg_unused && c >= 0 && used_tiles + c < tiles) {
			*custom = used_tiles + c;
			return base_cell[used_tiles + c];
		}
		return seg == seg_stock ? first_stock + c : c;
	}
	if (c < first_stock)
		return c;
	if (c < first_stock + tiles) {
		*custom = c - first_stock;
		return base_cell[c - first_stock];
	}
	return c - tiles;
}

static void art_closed(void);
static void *pf_dtor(proxy_t *p) {
	open_now = 0;
	art_closed();
	return ((void *(*)(void *))orig_vt[0])(p->orig);
}
static void *pf_ddtor(proxy_t *p) {
	open_now = 0;
	art_closed();
	return ((void *(*)(void *))orig_vt[1])(p->orig);
}

/* A stock tile is a plane 211BED7E in the wave's first picker colour with a plane_button
 * 1F824A17 in its second (e.g. wave 12: A21231 / D97481; seen 2026-12-08), both drawn over a
 * white wave picture. A custom tile is made as its base wave's tile, so it gets the custom
 * wave's own pair here: <selecter color0/color1> from theme.xml (param 0x10 / 0x20, RGBA floats).
 * A colour the theme leaves unset (all zero) keeps the base wave's. */
#define TILE_PLANE  0x211BED7E
#define TILE_BUTTON 0x1F824A17
void *vta_widget_child_by_id(void *w, unsigned int id);

static void tile_colours(void *item, int custom) {
	const vta_theme *t = vta_active_theme();
	if (!t || custom < 0 || custom >= tiles)
		return;
	if (wave_id[custom] >= PICK_EFFECT) {
		/* a replacement effect: our wave in its own colours; a backdrop keeps the black tile */
		for (int i = 0; i < t->effect_count; i++) {
			const vta_effect *e = &t->effects[i];
			if (e->id != wave_id[custom] - PICK_EFFECT || !e->wr.on)
				continue;
			void *w0 = vta_widget_child_by_id(item, TILE_PLANE), *w1 = vta_widget_child_by_id(item, TILE_BUTTON);
			if (w0)
				vta_widget_tint(w0, e->wr.layer[0].color[0], e->wr.layer[0].color[1], e->wr.layer[0].color[2], 1.0f);
			if (w1)
				vta_widget_tint(w1, e->wr.layer[0].edge[0], e->wr.layer[0].edge[1], e->wr.layer[0].edge[2], 1.0f);
		}
		return;
	}
	for (int i = 0; i < t->wave_count; i++) {
		if (t->waves[i].id != wave_id[custom])
			continue;
		static const unsigned int parts[2] = {TILE_PLANE, TILE_BUTTON};
		for (int k = 0; k < 2; k++) {
			float c[4];
			sceClibMemcpy(c, t->waves[i].param + 0x10 + 0x10 * k, sizeof(c));
			if (c[0] + c[1] + c[2] <= 0.0f)
				continue;
			void *w = vta_widget_child_by_id(item, parts[k]);
			if (w)
				vta_widget_tint(w, c[0], c[1], c[2], 1.0f);
		}
		return;
	}
}

/* The tile's own picture (tileart.c), drawn from the custom wave's values, on the plane (shown
 * untinted); the plane_button on top (SceShell's press target, with the stock wave picture)
 * stays where it is but is made see-through. Without a picture the tile keeps the colour pair.
 *
 * Memory (2026-12-08): the pictures come from topmenu's surface pool, which is small (256 KB,
 * ~90 KB free after boot). Keeping three 96x54 pictures for good (rounded up, ~32 KB each) left
 * SceShell too little to launch Settings. So now: 64x32 (8 KB each), only made when the pool
 * keeps ART_POOL_SPARE free afterwards, and destroyed once the picker has closed and nothing
 * else holds them (the block is kept and reused next time). */
#define ART_MAX        8
#define ART_POOL_SPARE (64 * 1024)
#define ART_BYTES      (TILE_ART_W * TILE_ART_H * 4)
void *vta_tex_create(int width, int height, void *mem);
int vta_tex_copy(void *tex, const void *pixels, int width);
int vta_tex_refs(void *tex);
int vta_tex_destroy(void *tex);
long vta_pool_free(void);
int vta_plane_set_texture(void *plane, void *tex);
void mtcl_register(void (*cb)(void *), void *arg) __asm__("_ZN3paf6common18MainThreadCallList8RegisterEPFvPvES2_");
void mtcl_unregister(void (*cb)(void *), void *arg) __asm__("_ZN3paf6common18MainThreadCallList10UnregisterEPFvPvES2_");
static void *art_mem[ART_MAX];  /* our blocks (kept for reuse) */
static int art_live[ART_MAX];   /* 1 while the block holds a picture */
static unsigned int art_key[ART_MAX];
static int art_failed;
static unsigned int art_px[TILE_ART_W * TILE_ART_H];

static unsigned int param_key(const vta_wave *w) {
	unsigned int h = 2166136261u ^ (unsigned int)w->id;
	for (int i = 0; i < WAVE_SIZE; i++)
		h = (h ^ w->param[i]) * 16777619u;
	return h | 1; /* never 0 (= not drawn) */
}

static const vta_wave *custom_wave(int custom) {
	const vta_theme *t = vta_active_theme();
	if (!t || custom < 0 || custom >= tiles)
		return NULL;
	return vta_wave_by_id(t, wave_id[custom]);
}

/* 0 when the tile shows its picture. */
static int tile_art(void *item, int custom) {
	const vta_wave *w = custom_wave(custom);
	if (!w || custom >= ART_MAX || art_failed)
		return -1;
	void *plane = vta_widget_child_by_id(item, TILE_PLANE);
	void *button = vta_widget_child_by_id(item, TILE_BUTTON);
	if (!plane || !button)
		return -1;
	if (!art_live[custom]) {
		long before = vta_pool_free();
		if (before >= 0 && before < ART_BYTES + ART_POOL_SPARE) {
			return -1;
		}
		void *t = vta_tex_create(TILE_ART_W, TILE_ART_H, art_mem[custom]);
		if (!t) {
			art_failed = 1;
			return -1;
		}
		art_mem[custom] = t;
		art_live[custom] = 1;
		art_key[custom] = 0;
	}
	unsigned int key = param_key(w);
	if (art_key[custom] != key) {
		if (tileart_draw(TILE_ART_WAVE, w->param, art_px) < 0)
			return -1;
		int r = vta_tex_copy(art_mem[custom], art_px, TILE_ART_W);
		if (r < 0) {
			return -1;
		}
		art_key[custom] = key;
	}
	int r = vta_plane_set_texture(plane, art_mem[custom]);
	if (r < 0) {
		return -1;
	}
	vta_widget_tint(plane, 1.0f, 1.0f, 1.0f, 1.0f);
	vta_widget_tint(button, 1.0f, 1.0f, 1.0f, 0.0f);
	return 0;
}

/* ---- pictures of the replacement tiles (WaveRender, hideWave effects, backdrop sets) ----
 * In the plugin's own memory (topmenu's pool fits one tile picture): 8-bit pictures, made when the
 * picker opens. A WaveRender's is drawn here (small); an effect's or backdrop's is its own PNG
 * scaled down by the background loader (palette last, so it appears whole; clear until then). */
#define THUMB_W 128
#define THUMB_H 72
int vta_video_pictures(int w, int h, int count, void **handle, void **texs, void **pals);
unsigned char *vta_tex_pixels(void *tex);
int vta_tex_release(void *tex);
void vta_own_free(void *handle);
int vta_loader_thumb(void *owner, int tag, const char *path, unsigned char *pix, int pitch, unsigned char *pal, int tw, int th);
void vta_wave_thumb(const vta_wavefx *g, const vta_skyfx *sky, unsigned char *pix, int pitch, unsigned char *pal, int w, int h);
static void *th_own;             /* their memory (NULL = none) */
static void *th_tex[TILE_MAX], *th_pal[TILE_MAX];
static int th_count;             /* pictures in th_own */
static int th_of[TILE_MAX];      /* tile -> its picture, -1 none */

int vta_vtv_thumb(const char *path, unsigned char *pix, int pitch, unsigned char *pal, int tw, int th);
static int ends_with(const char *s, const char *ext) {
	int n = sceClibStrnlen(s, 64);
	if (n < 4)
		return 0;
	for (int i = 0; i < 4; i++)
		if ((s[n - 4 + i] | 32) != ext[i])
			return 0;
	return 1;
}
static int is_vtv(const char *s) { return ends_with(s, ".vtv"); }
static int is_png(const char *s) {
	int n = sceClibStrnlen(s, 64);
	return n > 4 && s[n - 4] == '.' && (s[n - 3] | 32) == 'p' && (s[n - 2] | 32) == 'n' && (s[n - 1] | 32) == 'g';
}

/* What a replacement tile shows: a WaveRender (drawn) or a PNG (scaled down). */
static const vta_effect *tile_source(const vta_theme *t, int code) {
	if (code < PICK_SET)
		return vta_effect_by_id(t, code - PICK_EFFECT);
	if (code - PICK_SET >= t->entry_count)
		return NULL;
	const vta_entry *en = &t->entries[code - PICK_SET];
	const vta_effect *png = NULL;
	for (int j = 0; j < en->effect_count; j++) {
		const vta_effect *e = vta_effect_by_id(t, en->effects[j]);
		if (!e || e->attach < 1)
			continue;
		if (e->wr.on)
			return e; /* a set with our wave: show the wave */
		if (!png && (is_png(e->image) || is_vtv(e->image)))
			png = e; /* else its first picture or video (the sky, usually) */
	}
	return png;
}

/* A backdrop set's layers for its tile (wave-layer picture / video effects in the page's order,
 * first key's place), into out (NULL: just count). */
#define SET_THUMBS 8 /* backdrop-set tiles drawn whole (the rest show their first picture) */
static vta_thumb_layer th_layers[SET_THUMBS][FX_PER_ENTRY];
static int th_sets;
static int set_layers(const vta_theme *t, int code, vta_thumb_layer *out) {
	if (code < PICK_SET || code - PICK_SET >= t->entry_count)
		return 0;
	const vta_entry *en = &t->entries[code - PICK_SET];
	int n = 0;
	for (int j = 0; j < en->effect_count; j++) {
		const vta_effect *e = vta_effect_by_id(t, en->effects[j]);
		if (!e || e->attach < 1 || e->wr.on || e->sky.on || e->kind != 1 || e->track_count < 1 ||
		    e->tracks[0].key_count < 1 || !(is_png(e->image) || is_vtv(e->image)))
			continue;
		if (out) {
			const vta_key *q = &e->tracks[0].keys[0];
			vta_thumb_layer *L = &out[n];
			sceClibSnprintf(L->path, sizeof(L->path), "%s/%s", vta_theme_dir(), e->image);
			L->x = q->x;
			L->y = q->y;
			L->w = q->w;
			L->h = q->h;
			L->alpha = q->alpha;
			L->tile = e->tile;
		}
		n++;
	}
	return n;
}

/* A background's custom wave tile (once per id). */
static void add_custom_tile(const vta_theme *t, const vta_entry *en) {
	for (int k = 0; k < t->wave_count && tiles < TILE_MAX; k++)
		if (en->custom && t->waves[k].id == en->custom && !tile_listed(t->waves[k].id)) {
			wave_id[tiles] = t->waves[k].id;
			base_cell[tiles++] = cell_of_wave(t->waves[k].base);
		}
}

/* Background i's backdrop-set tile: once per distinct set, not when it's just one effect that has
 * its own tile. 1 if added. */
static int add_set_tile(const vta_theme *t, int i) {
	int ids[FX_PER_ENTRY], n = set_ids(t, i, ids);
	if (!n || tiles >= TILE_MAX || (n == 1 && tile_listed(PICK_EFFECT + ids[0])))
		return 0;
	for (int k = 0; k < tiles; k++)
		if (wave_id[k] >= PICK_SET) {
			int o[FX_PER_ENTRY], m = set_ids(t, wave_id[k] - PICK_SET, o);
			if (m == n && !sceClibMemcmp(o, ids, sizeof(int) * (unsigned)n))
				return 0;
		}
	wave_id[tiles] = PICK_SET + i;
	base_cell[tiles++] = cell_of_wave(BLACK_WAVE_TILE);
	return 1;
}

static void thumbs_make(const vta_theme *t) {
	int n = 0;
	for (int k = 0; k < tiles; k++) {
		th_of[k] = -1;
		if (wave_id[k] < PICK_EFFECT || tile_source(t, wave_id[k]) || set_layers(t, wave_id[k], NULL) > 0)
			th_of[k] = n++; /* custom waves too (0.17n): a drawn preview, not the flat two colours */
	}
	if (!n)
		return;
	if (th_own && th_count < n) {
		for (int k = 0; k < tiles; k++)
			th_of[k] = -1;
		return;
	}
	if (!th_own) {
		sceClibMemset(th_tex, 0, sizeof(th_tex));
		if (vta_video_pictures(THUMB_W, THUMB_H, n, &th_own, th_tex, th_pal) != 0) {
			th_own = NULL;
			for (int k = 0; k < tiles; k++)
				th_of[k] = -1;
			return;
		}
		th_count = n;
	}
	char path[PATH_LEN + 80];
	th_sets = 0;
	for (int k = 0; k < tiles; k++) {
		int i = th_of[k];
		if (i < 0)
			continue;
		const vta_effect *e = wave_id[k] >= PICK_EFFECT ? tile_source(t, wave_id[k]) : NULL;
		unsigned char *pix = vta_tex_pixels(th_tex[i]);
		sceClibMemset(th_pal[i], 0, 1024); /* clear until drawn */
		if (!pix) {
			th_of[k] = -1;
			continue;
		}
		if (wave_id[k] < PICK_EFFECT) {
			const vta_wave *w = NULL;
			for (int q = 0; q < t->wave_count; q++)
				if (t->waves[q].id == wave_id[k])
					w = &t->waves[q];
			if (w)
				vta_custom_wave_thumb(w->param, pix, THUMB_W, th_pal[i], THUMB_W, THUMB_H);
			else
				th_of[k] = -1;
		} else if ((!e || !e->wr.on) && wave_id[k] >= PICK_SET && th_sets < SET_THUMBS) {
			/* a backdrop set without our wave: all its layers, as the page shows them */
			vta_thumb_layer *ls = th_layers[th_sets++];
			int nl = set_layers(t, wave_id[k], ls);
			if (nl <= 0 || vta_loader_set_thumb(th_own, i, ls, nl, pix, THUMB_W, th_pal[i], THUMB_W, THUMB_H) < 0)
				th_of[k] = -1;
		} else if (!e) {
			th_of[k] = -1;
		} else if (e->wr.on) {
			const vta_effect *se = vta_effect_by_id(t, SKY_ID + e->id);
			vta_wave_thumb(&e->wr, se ? &se->sky : NULL, pix, THUMB_W, th_pal[i], THUMB_W, THUMB_H);
		} else {
			sceClibSnprintf(path, sizeof(path), "%s/%s", vta_theme_dir(), e->image);
			if (is_vtv(e->image) ? vta_vtv_thumb(path, pix, THUMB_W, th_pal[i], THUMB_W, THUMB_H) < 0 /* its first frame */
			                     : vta_loader_thumb(th_own, i, path, pix, THUMB_W, th_pal[i], THUMB_W, THUMB_H) < 0)
				th_of[k] = -1;
		}
	}
}

/* 0 when the tile shows its picture. */
static int thumb_show(void *item, int custom) {
	int i = custom >= 0 && custom < tiles ? th_of[custom] : -1;
	if (i < 0 || !th_own)
		return -1;
	void *plane = vta_widget_child_by_id(item, TILE_PLANE);
	void *button = vta_widget_child_by_id(item, TILE_BUTTON);
	if (!plane || !button || vta_plane_set_texture(plane, th_tex[i]) < 0)
		return -1;
	vta_widget_tint(plane, 1.0f, 1.0f, 1.0f, 1.0f);
	vta_widget_tint(button, 1.0f, 1.0f, 1.0f, 0.0f);
	return 0;
}

/* Once nothing but us holds them (their tiles are gone): freed. 1 when freed (or none). */
static int thumbs_free(void) {
	if (!th_own)
		return 1;
	for (int i = 0; i < th_count; i++)
		if (th_tex[i] && vta_tex_refs(th_tex[i]) > 1)
			return 0;
	for (int i = 0; i < th_count; i++)
		if (th_tex[i]) {
			vta_tex_release(th_tex[i]);
			th_tex[i] = NULL;
		}
	vta_own_free(th_own); /* waits for a decode into it to finish */
	th_own = NULL;
	th_count = 0;
	return 1;
}

/* After the picker closes: each frame, destroy every picture nothing else holds any more (its
 * tile is gone), for up to ART_WAIT frames. A picture still held then is left for next time. */
#define ART_WAIT 600
static int art_waiting, art_wait_frames;

static void art_release_cb(void *arg) {
	int left = 0;
	for (int k = 0; k < ART_MAX; k++) {
		if (!art_live[k])
			continue;
		if (vta_tex_destroy(art_mem[k]) == 0) {
			art_live[k] = 0;
		} else {
			left++;
		}
	}
	if (!open_now && !thumbs_free())
		left++;
	if (!left || ++art_wait_frames >= ART_WAIT || open_now) {
		mtcl_unregister(art_release_cb, NULL);
		art_waiting = 0;
	}
}

static void art_closed(void) {
	int any = 0;
	for (int k = 0; k < ART_MAX; k++)
		any |= art_live[k];
	any |= th_own != NULL;
	if (!any || art_waiting)
		return;
	art_wait_frames = 0;
	mtcl_register(art_release_cb, NULL); /* returns nothing */
	art_waiting = 1;
}

static void *pf_create(proxy_t *p, cell_param *c) {
	int custom;
	cell_param q = *c;
	q.cell = shell_cell(c->segment, c->cell, &custom);
	q.segment = 0;
	if (custom < 0)
		return ((void *(*)(void *, void *))orig_vt[2])(p->orig, &q);
	making = custom;
	made_listener = NULL;
	void *item = ((void *(*)(void *, void *))orig_vt[2])(p->orig, &q);
	making = -1;
	if (!ptr_ok(item))
		return item;
	int mine = CUSTOM_CELL + custom;
	vta_widget_set_name(item, tile_hash(mine));
	if (made_listener)
		((unsigned int *)made_listener)[2] = mine;
	if (thumb_show(item, custom) < 0 && tile_art(item, custom) < 0)
		tile_colours(item, custom);
	/* The tick: SceShell places it after the list is built (tick_patched moves it here). */
	return item;
}

static void pf_forward(proxy_t *p, cell_param *c, int slot) {
	int custom;
	cell_param q = *c;
	q.cell = shell_cell(c->segment, c->cell, &custom);
	q.segment = 0;
	((void (*)(void *, void *))orig_vt[slot])(p->orig, &q);
}
static void pf_start(proxy_t *p, cell_param *c) {
	pf_forward(p, c, 3);
	int custom;
	shell_cell(c->segment, c->cell, &custom);
	if (custom >= 0 && ptr_ok(c->other) && thumb_show(c->other, custom) < 0 && tile_art(c->other, custom) < 0) /* in case SceShell sets the tile up again when it starts */
		tile_colours(c->other, custom);
}
static void pf_stop(proxy_t *p, cell_param *c) { pf_forward(p, c, 4); }
static void pf_dispose(proxy_t *p, cell_param *c) { pf_forward(p, c, 5); }

/* --------------------------------------------------------------- hooks */

#define HOOKS 9
static tai_hook_ref_t set_factory_ref, insert_cell_ref, add_listener_ref, press_ref, tick_ref;
static tai_hook_ref_t insert_segment_ref, layout_type_ref, seg_columns_ref, cell_size_ref;
static SceUID hooks[HOOKS] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};

static int is_picker(void *lv) {
	return open_now && vta_widget_id(lv) == PICKER_LIST;
}

/* SceShell makes one segment; with custom tiles the list gets three: [0] Gallery + theme
 * backgrounds, [1] "Custom Theme Waves" (custom tiles), [2] "Stock Waves". Per-segment settings
 * SceShell gives segment 0 are given to all three. */
static int insert_segment_patched(void *lv, int seg, unsigned int num) {
	if (is_picker(lv) && seg == 0 && num == 1) {
		int want = tiles > used_tiles ? 4 : 3;
		int r = TAI_CONTINUE(int, insert_segment_ref, lv, seg, want);
		/* It returns a pointer (negative as an int), so check the count instead. */
		int segs = lv_segment_num(lv);
		split = segs == want;
		segs_made = want;
		seg_unused = want == 4 ? 2 : -1;
		seg_stock = want == 4 ? 3 : 2;
		return r;
	}
	return TAI_CONTINUE(int, insert_segment_ref, lv, seg, num);
}

static int layout_type_patched(void *lv, int seg, int type) {
	int r = TAI_CONTINUE(int, layout_type_ref, lv, seg, type);
	if (split && seg == 0 && is_picker(lv))
		for (int s = 1; s < segs_made; s++)
			TAI_CONTINUE(int, layout_type_ref, lv, s, type);
	return r;
}

static int seg_columns_patched(void *lv, int seg, int value) {
	int r = TAI_CONTINUE(int, seg_columns_ref, lv, seg, value);
	if (split && seg == 0 && is_picker(lv))
		for (int s = 1; s < segs_made; s++)
			TAI_CONTINUE(int, seg_columns_ref, lv, s, value);
	return r;
}

static int cell_size_patched(void *lv, int seg, const void *size) {
	int r = TAI_CONTINUE(int, cell_size_ref, lv, seg, size);
	if (split && seg == 0 && is_picker(lv))
		for (int s = 1; s < segs_made; s++)
			TAI_CONTINUE(int, cell_size_ref, lv, s, size);
	return r;
}

static void *heading(void *lv, unsigned int name, const char *ascii) {
	unsigned short w[32];
	int n = 0;
	while (ascii[n] && n < 31) {
		w[n] = (unsigned char)ascii[n];
		n++;
	}
	w[n] = 0;
	return vta_make_text(lv, name, STYLE_HEADING, w, n, 816.0f, 48.0f);
}

static int set_factory_patched(void *lv, void *factory) {
	if (!enabled || vta_widget_id(lv) != PICKER_LIST || !ptr_ok(factory) || !ptr_ok(*(void **)factory))
		return TAI_CONTINUE(int, set_factory_ref, lv, factory);
	open_now = 0;
	split = 0;
	const vta_theme *t = vta_active_theme();
	int page = vta_current_page();
	if (!t || page < 1)
		return TAI_CONTINUE(int, set_factory_ref, lv, factory);
	first_stock = *(int *)(seg1 + OFF_FIRST_STOCK);
	if (first_stock < 1 || first_stock > 3)
		return TAI_CONTINUE(int, set_factory_ref, lv, factory);
	/* In page order (user, 0.17n): each background's custom wave, then the effects that take the
	 * stock wave's place (hideWave / WaveRender; a screen-covering backdrop isn't a wave of its own:
	 * it comes with its set), then its backdrop set. Once per custom wave id / effect id /
	 * distinct set (pages may share them); a set that is just one effect with its own tile is
	 * skipped. What no page uses follows in its own "Unused Theme Waves" section (0.17r). */
	tiles = 0;
	int replacements = 0;
	for (int i = 0; i < t->entry_count && tiles < TILE_MAX; i++) {
		const vta_entry *en = &t->entries[i];
		/* a background naming a custom wave AND a wave render / backdrop breaks the one-wave rule:
		 * theme_load already cleared the custom wave from it (it lands in the unused section) */
		add_custom_tile(t, en);
		for (int j = 0; j < en->effect_count && tiles < TILE_MAX; j++) {
			const vta_effect *e = vta_effect_by_id(t, en->effects[j]);
			/* only our own waves: a hideWave effect that's just particles isn't a wave (it's effects on
			 * black: it comes with its background's set); a backdrop comes with its set too (0.17s) */
			if (e && e->wr.on && e->attach >= 1 && e->id < SKY_ID && /* a sky comes with its wave */
			    !tile_listed(PICK_EFFECT + e->id)) {
				wave_id[tiles] = PICK_EFFECT + e->id;
				base_cell[tiles++] = cell_of_wave(BLACK_WAVE_TILE);
				replacements++;
			}
		}
		replacements += add_set_tile(t, i);
	}
	/* everything the theme defines that no page uses: its own section (user, 0.17r) - custom
	 * waves, and wave renders / hideWave effects / backdrops no background lists */
	used_tiles = tiles;
	for (int k = 0; k < t->wave_count && tiles < TILE_MAX; k++)
		if (!tile_listed(t->waves[k].id)) {
			wave_id[tiles] = t->waves[k].id;
			base_cell[tiles++] = cell_of_wave(t->waves[k].base);
		}
	for (int q = 0; q < t->effect_count && tiles < TILE_MAX; q++) {
		const vta_effect *e = &t->effects[q];
		int listed = 0;
		for (int i = 0; i < t->entry_count && !listed; i++)
			for (int j = 0; j < t->entries[i].effect_count; j++)
				if (t->entries[i].effects[j] == e->id)
					listed = 1;
		/* wave renders and backdrops only: an unused hideWave particle effect is just effects (0.17s) */
		if (!listed && (e->wr.on || e->covers) && e->attach >= 1 && e->id < SKY_ID && !tile_listed(PICK_EFFECT + e->id)) {
			wave_id[tiles] = PICK_EFFECT + e->id;
			base_cell[tiles++] = cell_of_wave(BLACK_WAVE_TILE);
		}
	}
	if (tiles == 0)
		return TAI_CONTINUE(int, set_factory_ref, lv, factory);
	thumbs_make(t);
	page_of_picker = page;
	orig_vt = *(void ***)factory;
	proxy.orig = factory;
	proxy.vt = proxy_vt;
	proxy_vt[0] = pf_dtor;
	proxy_vt[1] = pf_ddtor;
	proxy_vt[2] = pf_create;
	proxy_vt[3] = pf_start;
	proxy_vt[4] = pf_stop;
	proxy_vt[5] = pf_dispose;
	open_now = 1;
#ifdef VTA_DEV
	vta_touch(BUILDING_PATH);
#endif
	return TAI_CONTINUE(int, set_factory_ref, lv, &proxy);
}

/* The dark full-screen plane behind each picker. Both widgets start at colour B2000000, but
 * the theme-background picker's plane also has a 70% black style (theme_plugin.rco
 * style_plane 0,0,0,0.7) that multiplies with it, so stock it is 49% dark and the wave picker
 * 70% (user saw: theme panel lighter at stock and at an equal setting; both clear at 0).
 * picker_dim is the darkness of both, in percent: the wave plane gets it as its alpha, the
 * theme plane it divided by its own 70%.
 * Max (and default) 40: at 49 the area behind the wave picker went black ~2 s after opening (at
 * 40 and below it stays see-through; user test, 2026-12-08) - probably the shell treating a
 * dark enough full-screen plane in the home scene as opaque and no longer drawing behind it,
 * which is also why the stock 70% wave picker looks solid. The limit is between 40 and 49. */
#define DIM_PLANE       0xCAD4D4A8 /* wave list -> E09DDA68 -> this full-screen plane */
#define THEME_LIST      0x705146E9 /* the theme-background picker (theme_plugin scene 42AD35CF) */
#define THEME_DIM_PLANE 0x7C40DCBD /* theme list -> E09DDA68 -> its full-screen plane */
#define THEME_STYLE_DIM 70         /* the theme plane's own style alpha, percent */
#define DIM_DEFAULT     40
#define DIM_MAX         40         /* darker goes black behind the wave picker (see above) */
static int picker_dim = DIM_DEFAULT;
/* the user's music switches (1 on, 0 off): everything, then each part */
static int music_all = 1, music_icons = 1, music_status = 1, music_waves = 1, music_effects = 1;

int vta_music_on(int what) {
	if (!music_all)
		return 0;
	switch (what) {
	case VTA_MUSIC_ICONS: return music_icons;
	case VTA_MUSIC_STATUS: return music_status;
	case VTA_MUSIC_WAVES: return music_waves;
	case VTA_MUSIC_EFFECTS: return music_effects;
	default: return 1;
	}
}

static void config_load(void);

/* Re-reads the config when the file changed (by mtime), so a switch takes effect without a
 * reboot. Cheap: one stat. Main thread (fx.c calls it every ~2 s). */
void vta_config_poll(void) {
	static SceDateTime last;
	static int have;
	SceIoStat st;
	if (sceIoGetstat(CONFIG_PATH, &st) < 0)
		return;
	if (have && sceClibMemcmp(&st.st_mtime, &last, sizeof(last)) == 0)
		return;
	int first = !have;
	last = st.st_mtime;
	have = 1;
	if (!first) {
		config_load();
	}
}

static void config_load(void) {
	static char buf[2048];
	SceUID fd = sceIoOpen(CONFIG_PATH, SCE_O_RDONLY, 0);
	if (fd < 0)
		return;
	int n = sceIoRead(fd, buf, sizeof(buf) - 1);
	sceIoClose(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	for (char *line = buf; line && *line;) {
		char *nl = vta_memchr(line, '\n', buf + n - line);
		if (nl)
			*nl = 0;
		while (*line == ' ' || *line == '\t')
			line++;
		static const struct {
			const char *key;
			int *value;
			int max;
		} keys[] = {{"picker_dim", &picker_dim, DIM_MAX},      {"music_icons", &music_icons, 1},
		             {"music_status", &music_status, 1},      {"music_waves", &music_waves, 1},
		             {"music_effects", &music_effects, 1},    {"music", &music_all, 1}};
		for (unsigned int k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
			int kl = sceClibStrnlen(keys[k].key, 32);
			if (sceClibStrncmp(line, keys[k].key, kl) != 0 || (line[kl] != ' ' && line[kl] != '='))
				continue;
			const char *p = line + kl;
			while (*p == ' ' || *p == '=')
				p++;
			int v = -1;
			if (*p >= '0' && *p <= '9')
				for (v = 0; *p >= '0' && *p <= '9'; p++)
					v = v * 10 + (*p - '0');
			if (v >= 0) {
				if (v > keys[k].max)
					v = keys[k].max;
				*keys[k].value = v;
			}
		}
		line = nl ? nl + 1 : NULL;
	}
}

/* Set once, when the list is built: this is exactly what the build that showed the LiveArea
 * behind the wave picker did (user, 2026-12-08). Later builds that kept re-applying it, or forced
 * the home layer shown, every frame went black after ~2 s. */
static float panel_alpha(unsigned int plane_id) {
	if (plane_id == THEME_DIM_PLANE)
		return picker_dim >= THEME_STYLE_DIM ? 1.0f : (float)picker_dim / THEME_STYLE_DIM;
	return picker_dim / 100.0f;
}

static void panel_opened(void *lv, unsigned int plane_id) {
	void *plane = vta_widget_parent(vta_widget_parent(lv));
	if (vta_widget_id(plane) != plane_id)
		return; /* not the layout this was made for: leave it */
	vta_widget_tint(plane, 0.0f, 0.0f, 0.0f, panel_alpha(plane_id));
}

static int insert_cell_patched(void *lv, int seg, int cell, unsigned int num) {
	if (seg == 0 && cell == 0) {
		unsigned int id = vta_widget_id(lv);
		if (id == PICKER_LIST)
			panel_opened(lv, DIM_PLANE);
		else if (id == THEME_LIST)
			panel_opened(lv, THEME_DIM_PLANE);
	}
	if (seg != 0 || cell != 0 || num < 30 || num > 40 || !is_picker(lv))
		return TAI_CONTINUE(int, insert_cell_ref, lv, seg, cell, num);
	if (!split) {
		int r0 = TAI_CONTINUE(int, insert_cell_ref, lv, seg, cell, num + tiles);
#ifdef VTA_DEV
		sceIoRemove(BUILDING_PATH);
#endif
		return r0;
	}
	int r = TAI_CONTINUE(int, insert_cell_ref, lv, 0, 0, first_stock);
	TAI_CONTINUE(int, insert_cell_ref, lv, SEG_CUSTOM, 0, used_tiles);
	if (seg_unused > 0)
		TAI_CONTINUE(int, insert_cell_ref, lv, seg_unused, 0, tiles - used_tiles);
	TAI_CONTINUE(int, insert_cell_ref, lv, seg_stock, 0, num - first_stock);
	void *h1 = used_tiles ? heading(lv, 0x7674A001, "Custom Theme Waves") : NULL;
	void *h3 = seg_unused > 0 ? heading(lv, 0x7674A003, "Unused Theme Waves") : NULL;
	void *h2 = heading(lv, 0x7674A002, "Stock Waves");
	if (h1)
		vta_set_segment_header(lv, SEG_CUSTOM, h1);
	if (h3)
		vta_set_segment_header(lv, seg_unused, h3);
	if (h2)
		vta_set_segment_header(lv, seg_stock, h2);
#ifdef VTA_DEV
	sceIoRemove(BUILDING_PATH); /* built without a crash */
#endif
	return r;
}

static int add_listener_patched(void *h, int type, void *listener, int del_prev) {
	if (making >= 0 && type == EV_PRESSED && ptr_ok(listener) &&
	    ((unsigned int *)listener)[3] == ((seg0 + OFF_PRESS) | 1))
		made_listener = listener;
	return TAI_CONTINUE(int, add_listener_ref, h, type, listener, del_prev);
}

static int press_patched(int type, void *self, void *event, int data) {
	if (open_now && page_of_picker >= 1) {
		int *c = &choice[page_of_picker - 1];
		if (data >= CUSTOM_CELL && data < CUSTOM_CELL + tiles) {
			int k = data - CUSTOM_CELL;
			set_choice(page_of_picker - 1, wave_id[k]);
			int r = TAI_CONTINUE(int, press_ref, type, self, event, base_cell[k]);
			vta_reapply();
			return r;
		}
		if (*c) {
			set_choice(page_of_picker - 1, 0);
			int r = TAI_CONTINUE(int, press_ref, type, self, event, data);
			vta_reapply();
			return r;
		}
	}
	return TAI_CONTINUE(int, press_ref, type, self, event, data);
}

/* A saved choice shown by tile `id` (a backdrop set picked before the list dropped it as a copy
 * of another set, or of a single effect's tile). */
static int same_tile(int id, int choice) {
	if (id == choice)
		return 1;
	const vta_theme *t = vta_active_theme();
	if (!t || choice < PICK_SET || choice - PICK_SET >= t->entry_count)
		return 0;
	int a[FX_PER_ENTRY], n = set_ids(t, choice - PICK_SET, a);
	if (id >= PICK_SET && id - PICK_SET < t->entry_count) {
		int b[FX_PER_ENTRY], m = set_ids(t, id - PICK_SET, b);
		return n && m == n && !sceClibMemcmp(a, b, sizeof(int) * (unsigned)n);
	}
	return n == 1 && id == PICK_EFFECT + a[0];
}

/* No choice made for the page: what the theme gives it. Its wave-layer set when that set turns
 * the wave off (a WaveRender, a hideWave effect or a screen-covering backdrop: the custom / stock
 * wave isn't seen then, 0.17n), else its custom wave; 0 = the stock tile SceShell marks. */
static int default_code(int page) {
	const vta_theme *t = vta_active_theme();
	const vta_entry *en = vta_page_entry(page);
	if (!t || !en || en < t->entries || en >= t->entries + t->entry_count)
		return 0;
	for (int j = 0; j < en->effect_count; j++) {
		const vta_effect *e = vta_effect_by_id(t, en->effects[j]);
		if (e && e->hide_wave && e->attach >= 1)
			return PICK_SET + (int)(en - t->entries);
	}
	return en->custom;
}

static int tick_patched(int cell) {
	if (open_now && page_of_picker >= 1) {
		int code = choice[page_of_picker - 1];
		int def = 0;
		if (!code) {
			/* only while SceShell marks the theme's own stock wave for the page (a stock pick
			 * changes that, and then it stays) */
			const vta_entry *en = vta_page_entry(page_of_picker);
			def = en && cell == cell_of_wave(en->wave_type) ? default_code(page_of_picker) : 0;
		}
		int want = code ? code : def;
		if (want)
			for (int k = 0; k < tiles; k++)
				if (same_tile(wave_id[k], want) && (def || cell == base_cell[k])) {
					cell = CUSTOM_CELL + k;
					break;
				}
	}
	return TAI_CONTINUE(int, tick_ref, cell);
}

/* Called once ScePaf is loaded. */
void picker_start(unsigned int shell_nid) {
	if (shell_nid != SHELL_360) {
		return;
	}
	config_load();
#ifdef VTA_DEV
	SceIoStat st;
	if (sceIoGetstat(BUILDING_PATH, &st) >= 0) {
		sceIoRemove(BUILDING_PATH);
		vta_touch(PICKER_OFF_PATH);
	}
	if (sceIoGetstat(PICKER_OFF_PATH, &st) >= 0) {
		return;
	}
#endif
	tai_module_info_t ti;
	SceKernelModuleInfo mi;
	if (vta_module_info("SceShell", &ti, &mi) < 0)
		return;
	seg0 = (unsigned int)mi.segments[0].vaddr;
	seg1 = (unsigned int)mi.segments[1].vaddr;
	if (mi.segments[0].memsz <= OFF_WAVE_TABLE + 4 * WAVE_TABLE_LEN || mi.segments[1].memsz <= OFF_FIRST_STOCK + 4)
		return;
	/* The wave table must look like SceShell 3.60's (waves 0-30, each once). */
	unsigned int seen = 0;
	for (int i = 0; i < WAVE_TABLE_LEN; i++) {
		int w = wave_table()[i];
		if (w < 0 || w > 30 || (seen & (1u << w)))
			return;
		seen |= 1u << w;
	}
	/* SceShell's own imports, not ScePaf's exports: with export hooks, Settings crashed
	 * (C2-12828-1) whenever the picker was on (2026-12-08). */
	hooks[0] = taiHookFunctionImport(&set_factory_ref, "SceShell", LIB_WIDGET, NID_SET_FACTORY, set_factory_patched);
	hooks[1] = taiHookFunctionImport(&insert_cell_ref, "SceShell", LIB_WIDGET, NID_INSERT_CELL, insert_cell_patched);
	hooks[2] = taiHookFunctionImport(&add_listener_ref, "SceShell", LIB_WIDGET, NID_ADD_LISTENER, add_listener_patched);
	hooks[3] = taiHookFunctionOffset(&press_ref, ti.modid, 0, OFF_PRESS, 1, press_patched);
	hooks[4] = taiHookFunctionOffset(&tick_ref, ti.modid, 0, OFF_TICK, 1, tick_patched);
	hooks[5] = taiHookFunctionImport(&insert_segment_ref, "SceShell", LIB_WIDGET, NID_INSERT_SEGMENT, insert_segment_patched);
	hooks[6] = taiHookFunctionImport(&layout_type_ref, "SceShell", LIB_WIDGET, NID_LAYOUT_TYPE, layout_type_patched);
	hooks[7] = taiHookFunctionImport(&seg_columns_ref, "SceShell", LIB_WIDGET, NID_SEG_COLUMNS, seg_columns_patched);
	hooks[8] = taiHookFunctionImport(&cell_size_ref, "SceShell", LIB_WIDGET, NID_CELL_SIZE, cell_size_patched);
	for (int i = 0; i < HOOKS; i++)
		if (hooks[i] < 0) {
			picker_stop();
			return;
		}
	enabled = 1;
}

void picker_stop(void) {
	enabled = 0;
	open_now = 0;
	if (art_waiting) { /* the module's code is going away: no callback may stay registered */
		mtcl_unregister(art_release_cb, NULL);
		art_waiting = 0;
	}
	tai_hook_ref_t refs[HOOKS] = {set_factory_ref,    insert_cell_ref, add_listener_ref, press_ref,    tick_ref,
	                              insert_segment_ref, layout_type_ref, seg_columns_ref,  cell_size_ref};
	for (int i = 0; i < HOOKS; i++)
		if (hooks[i] >= 0) {
			taiHookRelease(hooks[i], refs[i]);
			hooks[i] = -1;
		}
}
