/*
 * vtatheme: what a custom theme's theme.xml can add to the Vita's home screen, through the
 * Vita's own systems. All of it lives in HomeProperty/m_vtaExtensions plus a few extra
 * children of each BackgroundParam; a theme without them, or the Vita without this plugin,
 * shows the theme exactly as stock.
 *
 * What a theme can use
 *   - Custom waves: stock waves with changed values (m_customWaves), given to a background
 *     entry (m_customWave). The Vita draws them and blends to them with its own morph.
 *   - Effects (fx.c, video.c): particles, pictures, animations and videos on the page or on
 *     the wave layer, the plugin's own wave renders and skies, backdrops that replace the wave
 *     (hideWave), and a background picture made see-through (m_hideImage).
 *   - Music (music.c): the effects, waves, icons and status bar following the BGM.
 *   - Home screen animations (anim.cpp): icon scroll effects, motion depth, icon layouts and
 *     the LiveArea page swipe.
 *   - System icons (iconload.c): the theme's icons for stock system apps a stock theme can't
 *     change.
 *   - Pickers (picker.c): the theme's waves, effects and backdrops as tiles in the home
 *     screen's own background picker.
 *   - Settings (settings.c): a custom theme's Information page says whether the plugin runs
 *     and which of its features the theme uses.
 *
 * How
 *   - The wave switch: Paf has 32 wave slots. Custom waves go into the spare slot 31 and, for
 *     custom -> custom morphs, one borrowed stock slot that no page uses and isn't on screen. A
 *     borrowed slot gets its stock values back (read from the Vita at first use) before
 *     anything asks for that stock wave, and when the theme changes.
 *   - The page rows are read straight from app.db's file (read-only, appdb.c), only when
 *     app.db changes; the theme is the custom-theme folder the page images are in.
 *     theme.xml is read once per theme.
 *   - Nothing slow runs on SceShell's thread: files are read and pictures decoded on the
 *     plugin's own threads.
 *
 * Never writes the registry, app.db, ur0:shell, the theme's files or anything the Vita
 * needs: without the plugin every page shows its normal stock wave. Unknown firmware,
 * a theme without m_vtaExtensions, unreadable files: the plugin stays idle. A crash at
 * boot turns it off for the next boot (the markers in ur0:data/vtatheme).
 *
 * Wave slot calls and the read-back are from psp2wpp / psp2waveviewer
 * (Princess-of-Sleeping, MIT); home screen probing and animations after engram-vita
 * (alanpoulain/engram-vita, MIT). See THIRD-PARTY-NOTICES.md.
 */

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <taihen.h>

#include "vta.h"
#include "vta_mod.h"

/* build.sh sets VTA_PAD when the code ends too close to a page edge: vita-elf-create needs room
 * after it ("Cannot allocate ... segment 1 overlaps"), and the filler moves the data a page on. */
#ifdef VTA_PAD
__attribute__((used)) static const unsigned char vta_pad[VTA_PAD] = {1};
#endif

static void wave_restore(void);

#define DATA_DIR      "ur0:data/vtatheme"
#define DISABLED_PATH DATA_DIR "/disabled"
/* Development builds (VTA_DEV) only: crash markers. A shell that dies while one is there (the
 * first minute after boot, a risky step, the first custom wave) leaves it behind, and the next
 * boot switches the plugin off. Releases are tested, so they have none of this. */
#ifdef VTA_DEV
#define BOOTING_PATH  DATA_DIR "/booting"
#define BUSY_PATH     DATA_DIR "/busy"
#define SHOWING_PATH  DATA_DIR "/showing"
#endif
#define APP_DB        "ur0:shell/db/app.db"

#define LIB_SCEPAFGRAPHICS 0xA070D6A7
#define NID_WAVE_SWITCH    0x2E30F1B5 /* (float interval, SceUInt32 index) */

#define BUSY_MARKS    4 /* the first few risky steps are bracketed by the busy marker */

/* taiHEN's TAI_CONTINUE calls through an unprototyped pointer, which promotes a float
 * argument to double; on the hard-float ABI the next function then reads garbage.
 * Hooks with float arguments use this typed version. */
#define TAI_NEXT_TYPED(fntype, hook, ...) ({ \
	struct _tai_hook_user *cur_ = (struct _tai_hook_user *)(hook); \
	struct _tai_hook_user *next_ = (struct _tai_hook_user *)cur_->next; \
	(next_ == NULL) ? ((fntype)cur_->old)(__VA_ARGS__) : ((fntype)next_->func)(__VA_ARGS__); \
})
typedef int (*wave_switch_fn)(float interval, SceUInt32 index);

void *memset(void *d, int v, unsigned int n) { return sceClibMemset(d, v, n); }
void *memcpy(void *d, const void *s, unsigned int n) { return sceClibMemcpy(d, s, n); }
void *vta_memchr(const void *s, int c, unsigned int n) {
	const unsigned char *p = s;
	for (unsigned int i = 0; i < n; i++)
		if (p[i] == (unsigned char)c)
			return (void *)(p + i);
	return NULL;
}

static int file_exists(const char *path) {
	SceIoStat st;
	return sceIoGetstat(path, &st) >= 0;
}

void vta_touch(const char *path) {
	SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
	if (fd >= 0)
		sceIoClose(fd);
}

int vta_read_head(const char *path, void *buf, int n) {
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return -1;
	int got = sceIoRead(fd, buf, n);
	sceIoClose(fd);
	return got;
}

int vta_ends_with(const char *s, const char *ext) {
	int n = sceClibStrnlen(s, PATH_LEN + 80);
	if (n <= 4)
		return 0;
	for (int i = 0; i < 4; i++)
		if ((s[n - 4 + i] | 32) != ext[i])
			return 0;
	return 1;
}

int vta_png_size(const unsigned char *b, int n, unsigned *w, unsigned *h) {
	if (n < 26 || sceClibMemcmp(b, "\x89PNG", 4) != 0 || sceClibMemcmp(b + 12, "IHDR", 4) != 0)
		return 0;
	*w = (unsigned)b[16] << 24 | b[17] << 16 | b[18] << 8 | b[19];
	*h = (unsigned)b[20] << 24 | b[21] << 16 | b[22] << 8 | b[23];
	return 1;
}

SceUID vta_read_file(const char *path, int max, const char *name, int extra, void **buf, int *size, int *got) {
	SceIoStat st;
	if (sceIoGetstat(path, &st) < 0 || st.st_size <= 0 || st.st_size > max)
		return -1;
	*size = (int)st.st_size;
	SceUID blk = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (*size + extra + 0xFFF) & ~0xFFF, NULL);
	if (blk < 0) {
		vta_own_note_short(); /* SceShell short of memory for a moment: the caller tries again */
		return -1;
	}
	*buf = NULL;
	if (sceKernelGetMemBlockBase(blk, buf) < 0) {
		sceKernelFreeMemBlock(blk);
		return -1;
	}
	*got = 0;
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd >= 0) {
		int n;
		while (*got < *size && (n = sceIoRead(fd, (char *)*buf + *got, *size - *got)) > 0)
			*got += n;
		sceIoClose(fd);
	}
	return blk;
}

int vta_module_info(const char *name, tai_module_info_t *ti, SceKernelModuleInfo *mi) {
	ti->size = sizeof(*ti);
	if (taiGetModuleInfo(name, ti) < 0)
		return -1;
	sceClibMemset(mi, 0, sizeof(*mi));
	mi->size = sizeof(*mi);
	return sceKernelGetModuleInfo(ti->modid, mi) < 0 ? -1 : 0;
}

int ptr_ok(const void *p) {
	unsigned int a = (unsigned int)p;
	return a >= 0x40000000 && a < 0xF0000000 && (a & 3) == 0;
}

/* The busy marker brackets the first few risky steps (theme load, Paf reads/writes).
 * If the shell dies inside one, the next boot finds it and the plugin stays off. */
#ifdef VTA_DEV
static int busy_marks;
static int busy_begin(void) {
	if (busy_marks >= BUSY_MARKS)
		return 0;
	busy_marks++;
	vta_touch(BUSY_PATH);
	return 1;
}
static void busy_end(int marked) {
	if (marked)
		sceIoRemove(BUSY_PATH);
}
#else
static inline int busy_begin(void) { return 0; }
static inline void busy_end(int marked) { (void)marked; }
#endif

/* ----------------------------------------------------- app.db (read) */

/* Home page rows: which background image + stock wave each page shows. */
static page_row rows[MAX_PAGES];

static unsigned rows_hash(void) {
	const unsigned char *p = (const unsigned char *)rows;
	unsigned h = 2166136261u;
	for (unsigned i = 0; i < sizeof(rows); i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}
static int rows_known;
static int rows_gen; /* counts page row changes: fx.c shows the pages' effects again */
int vta_rows_gen(void) {
	return rows_gen;
}

static int read_rows(int retries) {
	/* A write in progress usually takes a few ms: retry briefly so the switch gets current
	 * rows. The first read of a boot (nothing known yet) may wait up to ~100 ms, so the
	 * first wave drawn is already right; later reads keep the last rows if still busy. */
	int n = appdb_read_rows(rows);
	for (int tries = 0; n == -2 && tries < retries; tries++) {
		sceKernelDelayThread(5 * 1000);
		n = appdb_read_rows(rows);
	}
	return n;
}

/* ------------------------------------------------------------- state */

/* Only allocated while a theme with custom waves is active. */
typedef struct {
	vta_theme theme;
} vta_state;

static SceUID state_blk = -1;
static vta_state *S;
static char theme_dir[PATH_LEN];      /* active theme folder ("" = none) */
static SceDateTime theme_xml_mtime;
static unsigned int dirty;            /* bit per slot: holds a custom wave */
static int pool[2] = {-1, -1};        /* slots custom waves may use */
static int pool_wave[2];              /* custom wave id each one holds (0 = stock) */
static int showing = -1;              /* the index last handed to the Vita */
static int spare_ok;                  /* slot 31 is ours to use */

/* Stock values of every slot the plugin writes, captured once per boot before that slot's
 * very first write and kept for the whole boot. Restores and later theme loads always use
 * these originals, never a re-read of a slot the plugin has touched. */
#define STOCK_KEEP 16 /* shared borrows (all waves in use) can move between many slots */
static struct {
	int slot_plus1; /* 0 = unused */
	unsigned char v[WAVE_SIZE] __attribute__((aligned(16)));
} kept[STOCK_KEEP];
static unsigned int ever_written; /* bit per slot: written by the plugin this boot */

static const unsigned char *kept_stock(int slot) {
	for (int i = 0; i < STOCK_KEEP; i++)
		if (kept[i].slot_plus1 == slot + 1)
			return kept[i].v;
	return NULL;
}

/* Stock values of a slot: the kept original, or read from the Vita if never written. */
static int get_pristine(int slot, void *out) {
	if (slot < 0 || slot >= SLOT_COUNT)
		return -1;
	const unsigned char *k = kept_stock(slot);
	if (k) {
		if (out)
			sceClibMemcpy(out, k, WAVE_SIZE);
		return 0;
	}
	if (ever_written & (1u << slot))
		return -1; /* ours, and its original wasn't kept */
	static unsigned char tmp[WAVE_SIZE] __attribute__((aligned(16)));
	int m = busy_begin();
	int r = paf_wave_read(slot, tmp);
	busy_end(m);
	if (r < 0) {
		return -1;
	}
	if (out)
		sceClibMemcpy(out, tmp, WAVE_SIZE);
	return 0;
}

/* Called before a slot's first write: keeps its original. 0 if it may be written. */
static int keep_stock(int slot) {
	if (kept_stock(slot))
		return 0;
	if (ever_written & (1u << slot))
		return -1;
	for (int i = 0; i < STOCK_KEEP; i++)
		if (!kept[i].slot_plus1) {
			if (get_pristine(slot, kept[i].v) < 0)
				return -1;
			kept[i].slot_plus1 = slot + 1;
			return 0;
		}
	return -1;
}

/* 1 if a first write to this slot couldn't keep its stock values (no room left). */
static int kept_full_for(int slot) {
	if (kept_stock(slot))
		return 0;
	for (int i = 0; i < STOCK_KEEP; i++)
		if (!kept[i].slot_plus1)
			return 0;
	return 1;
}

static void restore_slot(int slot) {
	if (!(dirty & (1u << slot)))
		return;
	const unsigned char *k = kept_stock(slot);
	if (k) {
		static unsigned char tmp[WAVE_SIZE] __attribute__((aligned(16)));
		sceClibMemcpy(tmp, k, WAVE_SIZE);
		int m = busy_begin();
		paf_wave_write(slot, tmp);
		busy_end(m);
	}
	dirty &= ~(1u << slot);
	for (int k2 = 0; k2 < 2; k2++)
		if (pool[k2] == slot)
			pool_wave[k2] = 0;
}

/* Bit per slot: the Vita asked for this borrowed slot as a stock wave while a theme was
 * active. Never borrowed again until the theme changes. */
static unsigned int stock_used;
/* Bit per slot: holds a custom wave but was on screen when it had to go back to stock.
 * Restored at the first switch where it is no longer on screen (restoring it while shown
 * would change the picture instantly instead of fading). */
static unsigned int restore_later;
/* The home page on screen (1-based), as last seen by decide(). */
static int cur_page = 1;
/* Per pool slot: 1 = shared, i.e. also a stock wave of some page (only when every free
 * stock wave is in use, e.g. 26 pages with a page-limit plugin). */
static int pool_shared[2];

static void unload_theme(void) {
	if (!S)
		return;
	wave_restore();
	fx_theme_changed(NULL); /* before the theme's memory goes */
	for (int s = 0; s < SLOT_COUNT; s++)
		restore_slot(s);
	sceKernelFreeMemBlock(state_blk);
	state_blk = -1;
	S = NULL;
	pool[0] = pool[1] = -1;
	pool_shared[0] = pool_shared[1] = 0;
	restore_later = 0; /* every slot was just put back above */
	pool_wave[0] = pool_wave[1] = 0;
	stock_used = 0;
}

static int wave_used_by_theme(int w) {
	if (w >= 0 && w < SLOT_COUNT && (stock_used & (1u << w)))
		return 1;
	for (int p = 0; p < MAX_PAGES; p++)
		if (rows[p].valid && rows[p].wave == w)
			return 1;
	for (int i = 0; i < S->theme.entry_count; i++)
		if (S->theme.entries[i].wave_type == w)
			return 1;
	return 0;
}


/* Whether a page on or next to the current one shows stock wave w. Such a slot can't be
 * shared: the next swipe may ask for it while it holds a custom wave. */
static int used_near(int w) {
	for (int p = cur_page - 2; p <= cur_page; p++)
		if (p >= 0 && p < MAX_PAGES && rows[p].valid && rows[p].wave == w)
			return 1;
	return 0;
}

/* Picks the borrowed stock slot: not on screen, not the boot (1) or black (11) waves, the
 * highest index not used by any page or background of the theme. If there is none, a slot
 * whose pages are all away from the current one is shared (*shared = 1): it's put back to
 * stock before the Vita draws it for one of its own pages, then another slot is used. */
static int pick_borrow(int avoid, int *shared) {
	*shared = 0;
	if (!paf_wave_can_read())
		return -1;
	for (int w = 30; w >= 2; w--) {
		if (w == 11 || w == avoid || w == showing || w == pool[0] || wave_used_by_theme(w))
			continue;
		return w;
	}
	for (int w = 30; w >= 2; w--) {
		if (w == 11 || w == avoid || w == showing || w == pool[0] || used_near(w) || kept_full_for(w))
			continue;
		*shared = 1;
		return w;
	}
	return -1;
}

static int pool_ok(int k) {
	int s = pool[k];
	if (s < 0 || (k == 1 && s == pool[0]))
		return 0;
	if (s == SPARE_SLOT)
		return spare_ok;
	return pool_shared[k] ? !used_near(s) || s == showing : !wave_used_by_theme(s);
}

static void restore_or_defer(int slot) {
	if (slot == showing && (dirty & (1u << slot))) {
		restore_later |= 1u << slot;
		return;
	}
	restore_slot(slot);
}

static void set_pool(void) {
	int before0 = pool[0];
	for (int k = 0; k < 2; k++) {
		if (k == 0 && spare_ok) {
			pool[0] = SPARE_SLOT;
			pool_shared[0] = 0;
			continue;
		}
		if (pool_ok(k))
			continue;
		if (pool[k] >= 0 && pool[k] != SPARE_SLOT)
			restore_or_defer(pool[k]); /* stock values back before another slot is borrowed */
		pool[k] = -1;
		pool_wave[k] = 0;
		pool[k] = pick_borrow(k ? pool[0] : -1, &pool_shared[k]);
	}
	if (before0 >= 0 && before0 != pool[0] && before0 != pool[1])
		restore_or_defer(before0);
}

/* The theme the home pages show: the custom-theme folder most page images are in (the Vita
 * writes every page row when a theme is applied, and again after a db rebuild). No page
 * showing a theme image means no background can carry a custom wave, so "" (idle). */
static int dir_len(const char *f) {
	int slash = -1;
	for (int i = 0; f[i]; i++)
		if (f[i] == '/')
			slash = i;
	return slash;
}

static void active_theme_dir(char *out) {
	out[0] = 0;
	int best = -1, best_votes = 0;
	for (int p = 0; p < MAX_PAGES; p++) {
		int n = dir_len(rows[p].file);
		if (!rows[p].valid || n <= 0 || !sceClibStrstr(rows[p].file, "customtheme/"))
			continue;
		int votes = 0;
		for (int q = 0; q < MAX_PAGES; q++)
			if (rows[q].valid && dir_len(rows[q].file) == n && sceClibStrncmp(rows[q].file, rows[p].file, n) == 0)
				votes++;
		if (votes > best_votes)
			best = p, best_votes = votes;
	}
	if (best >= 0) {
		int n = dir_len(rows[best].file);
		sceClibMemcpy(out, rows[best].file, n);
		out[n] = 0;
	}
}

static int is_custom_theme_dir(const char *d) {
	/* Official themes (ux0:theme/...) are encrypted; the default theme has no folder. */
	return d[0] && sceClibStrstr(d, ":theme/") == NULL && sceClibStrncmp(d, "ur0:shell", 9) != 0;
}

static SceDateTime db_mtime;
static int db_seen;

/* Called from the wave switch (and the short watch after it). Cheap unless app.db changed
 * (theme apply, page edit, db rebuild) or this is the first switch of the boot. Returns 1
 * when the page rows or the theme changed. From the watch it never waits: a busy app.db is
 * simply checked again a few frames later. */
const char *vta_page_file(int page) {
	if (!rows_known || page < 1 || page > MAX_PAGES || !rows[page - 1].valid)
		return NULL;
	return rows[page - 1].file;
}

static int refresh(int from_watch) {
	SceIoStat st;
	if (sceIoGetstat(APP_DB, &st) < 0)
		return 0;
	if (db_seen && sceClibMemcmp(&st.st_mtime, &db_mtime, sizeof(db_mtime)) == 0)
		return 0;
	db_mtime = st.st_mtime;
	int first = !db_seen;
	db_seen = 1;

	/* The shell also saves other things to app.db; only a change to the page rows matters. */
	unsigned before = rows_hash(); /* a hash of the rows, not a second copy of them (8 KB) */
	int n = read_rows(from_watch ? 0 : first ? 20 : 3);
	if (n == -2) {
		sceClibMemset(&db_mtime, 0, sizeof(db_mtime)); /* being written: keep everything as is, retry */
		return 0;
	}
	if (n < 0)
		sceClibMemset(rows, 0, sizeof(rows)); /* unreadable: nothing is known, so idle */
	rows_known = n > 0;
	/* A page now showing another of the active theme's own backgrounds drops its picked
	 * custom wave (picker.c compares with the image saved with the choice). */
	if (n > 0 && is_custom_theme_dir(theme_dir))
		picker_rows_seen(rows, theme_dir);
	if (rows_hash() != before)
		rows_gen++; /* e.g. a page set to a stock wave in edit mode: its effects go */
	if (!first && rows_hash() == before) {
		/* Same rows. Re-applying the same theme after editing its theme.xml also writes
		 * identical rows, so check that file's date too (one stat). */
		SceIoStat xs0;
		char xml0[PATH_LEN + 16];
		sceClibSnprintf(xml0, sizeof(xml0), "%s/theme.xml", theme_dir);
		if (!is_custom_theme_dir(theme_dir) || sceIoGetstat(xml0, &xs0) < 0 ||
		    sceClibMemcmp(&xs0.st_mtime, &theme_xml_mtime, sizeof(theme_xml_mtime)) == 0)
			return 0; /* nothing to redo */
	}

	char dir[PATH_LEN];
	active_theme_dir(dir);
	SceIoStat xs;
	char xml[PATH_LEN + 16];
	sceClibSnprintf(xml, sizeof(xml), "%s/theme.xml", dir);
	int xml_ok = is_custom_theme_dir(dir) && sceIoGetstat(xml, &xs) >= 0;
	int same = sceClibStrncmp(dir, theme_dir, PATH_LEN) == 0 &&
	           (!xml_ok || sceClibMemcmp(&xs.st_mtime, &theme_xml_mtime, sizeof(theme_xml_mtime)) == 0);

	if (!same) {
		unload_theme();
		/* Picker choices survive a boot or a theme.xml edit, not a theme change (applying a
		 * theme resets every page to the theme's own settings). */
		choices_load(dir, first || sceClibStrncmp(dir, theme_dir, PATH_LEN) == 0);
		sceClibStrncpy(theme_dir, dir, PATH_LEN - 1);
		if (n > 0 && xml_ok)
			picker_rows_seen(rows, theme_dir); /* first read after a boot: catch picks made before it */
		if (xml_ok) {
			theme_xml_mtime = xs.st_mtime;
			int size = (sizeof(vta_state) + 0xFFF) & ~0xFFF;
			state_blk = sceKernelAllocMemBlock("vtatheme", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, NULL);
			if (state_blk >= 0 && sceKernelGetMemBlockBase(state_blk, (void **)&S) >= 0) {
				sceClibMemset(S, 0, sizeof(*S));
				int m = busy_begin();
				int r = theme_load(dir, &S->theme, get_pristine);
				busy_end(m);
				if (r <= 0) {
					sceKernelFreeMemBlock(state_blk);
					state_blk = -1;
					S = NULL;
				} else {
					sceClibStrncpy(theme_dir, dir, PATH_LEN - 1); /* fx reads pictures from it */
					picker_choices_check(&S->theme);
					fx_theme_changed(&S->theme);
				}
			} else {
				state_blk = -1;
				S = NULL;
			}
		}
	}
	if (S)
		set_pool();
	return 1;
}

/* The active theme's background shown on this page (NULL when unknown or not one of its own). */
const vta_entry *vta_page_entry(int page) {
	if (!S || page < 1 || page > MAX_PAGES)
		return NULL;
	const vta_theme *t = &S->theme;
	if (!rows_known)
		return t->entry_count > 0 ? &t->entries[(page - 1) % t->entry_count] : NULL;
	const page_row *r = &rows[page - 1];
	if (!r->valid || !r->file[0])
		return NULL;
	int n = sceClibStrnlen(theme_dir, PATH_LEN);
	if (sceClibStrncmp(r->file, theme_dir, n) != 0 || r->file[n] != '/')
		return NULL;
	const char *name = r->file + n + 1;
	for (int i = 0; i < t->entry_count; i++)
		if (sceClibStrncasecmp(t->entries[i].image, name, 64) == 0)
			return &t->entries[i];
	return NULL;
}

const char *vta_theme_dir(void) {
	return S ? theme_dir : "";
}

/* The effects shown on a page (ids). From its background entry; the wave picker can change that:
 * a picked replacement (an effect that takes the stock wave's place: hideWave backdrops, our own
 * WaveRender) is added and the entry's own replacements dropped; a picked custom wave drops the
 * entry's replacements too (a wave was chosen). Returns the count. */
static const vta_effect *effect_id(int id) {
	return vta_effect_by_id(S ? &S->theme : NULL, id);
}

/* The page shows its theme background (not a Gallery photo) flagged m_hideImage, and has
 * wave-layer effects to show instead of it (otherwise the image stays). */
int vta_page_hides_image(int page) {
	const vta_entry *en = vta_page_entry(page);
	if (!en || !en->hide_image)
		return 0;
	int ids[FX_PER_ENTRY], n = vta_page_effect_ids(page, ids);
	for (int j = 0; j < n; j++) {
		const vta_effect *e = effect_id(ids[j]);
		if (e && e->attach == 2)
			return 1;
	}
	return 0;
}

int vta_page_effect_ids(int page, int out[FX_PER_ENTRY]) {
	const vta_entry *en = vta_page_entry(page);
	int picked = picker_choice(page), n = 0;
	const vta_effect *pe = picked >= PICK_EFFECT && picked < PICK_SET ? effect_id(picked - PICK_EFFECT) : NULL;
	/* a picked backdrop set: another background's wave-layer effects first (they replace the page's
	 * own wave-layer ones), then the page's own page-attached ones in what room is left */
	int set = picked >= PICK_SET && S && picked - PICK_SET < S->theme.entry_count ? picked - PICK_SET : -1;
	if (set >= 0) {
		const vta_entry *se = &S->theme.entries[set];
		for (int j = 0; j < se->effect_count && n < FX_PER_ENTRY; j++) {
			const vta_effect *e = effect_id(se->effects[j]);
			if (e && e->attach >= 1)
				out[n++] = e->id;
		}
	}
	for (int j = 0; en && j < en->effect_count && n < FX_PER_ENTRY; j++) {
		const vta_effect *e = effect_id(en->effects[j]);
		if (!e || (picked && e->hide_wave) || (set >= 0 && e->attach >= 1))
			continue;
		out[n++] = e->id;
	}
	if (pe) {
		if (n == FX_PER_ENTRY)
			n--;
		out[n++] = pe->id;
	}
	/* a WaveRender's sky goes first: behind everything else on the wave layer */
	int sky[FX_PER_ENTRY], ns = 0;
	for (int j = 0; j < n; j++) {
		const vta_effect *e = effect_id(out[j]);
		if (e && e->sky_id && effect_id(e->sky_id))
			sky[ns++] = e->sky_id;
	}
	if (ns) {
		int rest[FX_PER_ENTRY], nr = n;
		sceClibMemcpy(rest, out, sizeof(rest));
		/* no room: other effects make way (from the end), never a wave with a sky */
		for (int j = nr - 1; j >= 0 && nr + ns > FX_PER_ENTRY; j--) {
			const vta_effect *e = effect_id(rest[j]);
			if (e && e->sky_id)
				continue;
			for (int m = j; m < nr - 1; m++)
				rest[m] = rest[m + 1];
			nr--;
		}
		n = 0;
		for (int j = 0; j < ns; j++)
			out[n++] = sky[j];
		for (int j = 0; j < nr && n < FX_PER_ENTRY; j++)
			out[n++] = rest[j];
	}
	return n;
}

/* The custom wave for this page, if the page shows a background entry that has one. */
static const vta_wave *wave_for(int page, unsigned int index) {
	const vta_theme *t = &S->theme;
	const vta_entry *en = NULL;
	if (page < 1 || page > MAX_PAGES)
		return NULL;
	/* Picked in the background picker: that wave, whatever image the page shows. */
	int picked = picker_choice(page);
	const vta_wave *pw = picked ? vta_wave_by_id(t, picked) : NULL;
	if (pw)
		return pw; /* (a picked effect or set isn't a wave: the page's own wave below) */
	if (rows_known) {
		const page_row *r = &rows[page - 1];
		if (!r->valid || r->wave != (int)index || !r->file[0])
			return NULL; /* another wave, or a wave-only page */
		int n = sceClibStrnlen(theme_dir, PATH_LEN);
		if (sceClibStrncmp(r->file, theme_dir, n) != 0 || r->file[n] != '/')
			return NULL;
		const char *name = r->file + n + 1;
		for (int i = 0; i < t->entry_count; i++)
			if (t->entries[i].wave_type == (int)index && sceClibStrncasecmp(t->entries[i].image, name, 64) == 0) {
				en = &t->entries[i];
				break;
			}
	} else if (t->entry_count > 0) {
		/* No page rows: stock cycles the backgrounds (page k -> entry (k-1) mod N). */
		en = &t->entries[(page - 1) % t->entry_count];
		if (en->wave_type != (int)index)
			en = NULL;
	}
	if (!en || !en->custom)
		return NULL;
	return vta_wave_by_id(t, en->custom);
}

/* hideWave: an effect on the page's background takes the wave's place. The Vita fades
 * to its own black stock wave, then the wave isn't drawn at all (wave_after_switch). */
#define BLACK_WAVE 11 /* stock effects_black */

static int page_hides_wave(int page) {
	if (picker_choice(page) >= PICK_SET)
		return 1; /* a picked backdrop set replaces the wave */
	int ids[FX_PER_ENTRY], n = vta_page_effect_ids(page, ids);
	for (int j = 0; j < n; j++) {
		const vta_effect *e = effect_id(ids[j]);
		if (e && e->hide_wave)
			return 1;
	}
	return 0;
}

/* Music waves (step 4, from fx.c every frame). 0.12c showed the Vita does NOT read a slot live:
 * 3525 rewrites of the slot on screen changed nothing (the renderer keeps its own copy and only
 * moves towards a wave's values when a switch to it starts). So the two pool slots take turns:
 * every MUSIC_EVERY frames the music-moved wave goes into the pool slot NOT on screen and the Vita
 * is switched to it with a short blend (MUSIC_BLEND), like any wave change, only small. Starts
 * once the page's own fade is done; the slots get the plain wave back when it leaves the screen.
 * Writes skip write_pool (its busy marker touches the card). */
#define MUSIC_EVERY 2         /* frames between switches (~30 a second) */
#define MUSIC_BLEND 0.1f      /* seconds each blend takes */
#define MUSIC_SETTLE_US 1300000
static tai_hook_ref_t switch_ref;
void vta_wave_music(const vta_music *m) {
	static int active_id, frame;
	static unsigned since;
	static unsigned char tmp[WAVE_SIZE] __attribute__((aligned(16)));
	if (!S) {
		active_id = 0;
		return;
	}
	const vta_wave *w = NULL;
	int k_show = -1;
	for (int k = 0; k < 2 && m; k++)
		if (pool[k] >= 0 && pool[k] == showing && pool_wave[k] > 0)
			for (int i = 0; i < S->theme.wave_count; i++)
				if (S->theme.waves[i].id == pool_wave[k] && S->theme.waves[i].music_count > 0) {
					w = &S->theme.waves[i];
					k_show = k;
				}
	unsigned now = sceKernelGetProcessTimeLow();
	if (active_id && (!w || w->id != active_id)) {
		/* left the screen: pool slots still holding it get its plain values (not the one shown) */
		for (int i = 0; i < S->theme.wave_count; i++)
			if (S->theme.waves[i].id == active_id)
				for (int k = 0; k < 2; k++)
					if (pool[k] >= 0 && pool[k] != showing && pool_wave[k] == active_id) {
						sceClibMemcpy(tmp, S->theme.waves[i].param, WAVE_SIZE);
						paf_wave_write(pool[k], tmp);
					}
		active_id = 0;
	}
	if (!w)
		return;
	if (!active_id) {
		active_id = w->id;
		since = now;
		frame = 0;
	}
	if (now - since < MUSIC_SETTLE_US || ++frame % MUSIC_EVERY)
		return; /* the page's own fade first */
	int kb = 1 - k_show, s = pool[kb];
	if (s < 0 || s == showing || pool_shared[kb] || keep_stock(s) < 0)
		return;
	sceClibMemcpy(tmp, w->param, WAVE_SIZE);
	for (int b = 0; b < w->music_count; b++) {
		const vta_wave_bind *wm = &w->music[b];
		float v = music_band(m, wm->band - 1), f[4];
		sceClibMemcpy(f, tmp + wm->off, 4 * wm->n);
		for (int i = 0; i < wm->n; i++)
			f[i] += wm->add[i] * v;
		sceClibMemcpy(tmp + wm->off, f, 4 * wm->n);
	}
	dirty |= 1u << s;
	ever_written |= 1u << s;
	restore_later &= ~(1u << s);
	pool_wave[kb] = 0;
	if (paf_wave_write(s, tmp) < 0)
		return;
	pool_wave[kb] = w->id;
	showing = s;
	TAI_NEXT_TYPED(wave_switch_fn, switch_ref, MUSIC_BLEND, (SceUInt32)s);
}
/* Writes wave values into pool slot k. `id` is the custom wave id, or -1-slot for a copy
 * of that slot's stock values. 0 on success. */
static int write_pool(int k, const unsigned char *values, int id) {
	int s = pool[k];
	if (keep_stock(s) < 0)
		return -1; /* never overwrite a slot whose stock values we can't put back */
	restore_later &= ~(1u << s);
	static unsigned char tmp[WAVE_SIZE] __attribute__((aligned(16)));
	sceClibMemcpy(tmp, values, WAVE_SIZE);
	/* Marked first: even a failed write may have changed part of the slot. */
	dirty |= 1u << s;
	ever_written |= 1u << s;
	pool_wave[k] = 0;
	int m = busy_begin();
	int r = paf_wave_write(s, tmp);
	busy_end(m);
	if (r < 0)
		return -1;
	pool_wave[k] = id;
	return 0;
}

/* Puts the wave into a pool slot that isn't on screen (or finds it already there). */
static int slot_for(const vta_wave *w) {
	for (int k = 0; k < 2; k++)
		if (pool[k] >= 0 && pool_wave[k] == w->id && (dirty & (1u << pool[k])))
			return pool[k];
	for (int pass = 0; pass < 2; pass++)
		for (int k = 0; k < 2; k++) {
			int s = pool[k];
			if (s < 0 || s == showing || (pool_shared[k] && used_near(s)))
				continue; /* on screen, or a shared slot the next swipe may need as stock */
			if (pass == 0 && pool_wave[k] && pool_wave[1 - k] == 0)
				continue; /* prefer an empty slot first */
			if (write_pool(k, w->param, w->id) < 0)
				continue;
			return s;
		}
	return -1;
}

/* Puts the stock values of slot `from` into a pool slot that isn't on screen, so the Vita
 * can fade to them while `from` itself is still showing a custom wave. */
static int stock_copy(int from) {
	const unsigned char *k = kept_stock(from);
	if (!k)
		return -1;
	for (int i = 0; i < 2; i++) {
		int s = pool[i];
		if (s < 0 || s == from || s == showing || (pool_shared[i] && used_near(s)))
			continue;
		if (write_pool(i, k, -1 - from) == 0)
			return s;
	}
	return -1;
}

/* --------------------------------------------------------- the hook */

static SceUID switch_hook = -1;
#ifdef VTA_DEV
static SceUID shown_sema = -1;
static int shown_signalled;
#endif
static int active_ok; /* fingerprints matched, not disabled */

/* What to hand the Vita for its requested stock wave `index` on the page on screen. */
static SceUInt32 decide(SceUInt32 index, int *page_out, int *guessed_out, int *custom_out) {
	*custom_out = 0;
	if (!S)
		return index;
	/* At boot the home scroller may not exist yet at the first switch: use the last known
	 * page (page 1 after boot), so the first wave drawn is already the right one. */
	int page = vta_current_page();
	*guessed_out = page < 1;
	if (page < 1)
		page = cur_page;
	else
		cur_page = page;
	*page_out = page;
	/* Slots that had to go back to stock while on screen: now that they're off screen
	 * (`showing` is the one about to fade out), put them back. */
	for (int s = 0; s < SLOT_COUNT && restore_later; s++)
		if ((restore_later & (1u << s)) && s != showing && s != (int)index) {
			restore_later &= ~(1u << s);
			restore_slot(s);
		}
	/* Stock use of a borrowed slot: give it its stock values back before the Vita draws it,
	 * and borrow a different slot (restore first, then the new slot is picked; custom values
	 * are only written into it when a custom page needs them). A slot borrowed only because
	 * no free one existed (shared) may be borrowed again later, away from its pages. */
	int k_hit = (int)index == pool[0] ? 0 : (int)index == pool[1] ? 1 : -1;
	if (index != SPARE_SLOT && (int)index == showing && (dirty & (1u << index))) {
		/* The stock wave asked for is the slot on screen with a custom wave in it (a page
		 * edit or picker preview). Restoring it now would change the picture instantly, so
		 * its stock values go into another pool slot and the Vita fades to that one; the
		 * slot itself is put back at the next switch, once it's off screen. */
		int shared = k_hit >= 0 && pool_shared[k_hit];
		if (!shared)
			stock_used |= 1u << index;
		restore_later |= 1u << index;
		if (k_hit >= 0) {
			pool[k_hit] = -1;
			pool_wave[k_hit] = 0;
		}
		set_pool();
		int o = stock_copy(index);
		if (o >= 0)
			return o;
		restore_later &= ~(1u << index);
		restore_slot(index);
		return index;
	}
	if (index != SPARE_SLOT && ((dirty & (1u << index)) || k_hit >= 0)) {
		int shared = k_hit >= 0 && pool_shared[k_hit];
		restore_later &= ~(1u << index);
		if (!shared)
			stock_used |= 1u << index;
		restore_slot(index);
		if (k_hit >= 0) {
			pool[k_hit] = -1; /* already restored: pick another */
			pool_wave[k_hit] = 0;
		}
		set_pool();
	} else if ((pool_shared[0] && !pool_ok(0)) || (pool_shared[1] && !pool_ok(1))) {
		set_pool(); /* a shared slot is now next to the current page: move it away first */
	}
	const vta_wave *w = wave_for(page, index);
	if (page_hides_wave(page))
		return BLACK_WAVE; /* the Vita's own all-black stock wave (effects_black, slot 11) */
	if (!w)
		return index;
	*custom_out = 1;
	int s = slot_for(w);
	if (s < 0)
		return index;
#ifdef VTA_DEV
	if (!shown_signalled && shown_sema >= 0) {
		shown_signalled = 1;
		vta_touch(SHOWING_PATH); /* cleared 5 s later if drawing it is fine */
		sceKernelSignalSema(shown_sema, 1);
	}
#endif
	return s;
}

/* hideWave (user, 2026-12-09 / 12-12): on a hideWave page the Vita fades to the black stock wave
 * as usual; once that fade is done the wave isn't drawn at all (paf_wave_set_enabled: its draw
 * swapped for just the screen clear, so no wave work at all). Leaving the page switches drawing
 * back on (still the black wave) at the moment of the switch, so the next wave fades in from
 * black as normal.
 * The off step runs from the effects frame callback (vta_wave_tick). */
#define WAVE_OFF_MARGIN_US 150000
static SceUInt64 wave_off_due; /* process time to switch off at, 0 = nothing pending */
static int wave_is_off;

/* The speed of the wave switched to: a custom wave's own (when it has one), else built-in. */
static void wave_speed_for(SceUInt32 out) {
	float speed = -1.0f;
	for (int k = 0; k < 2 && S; k++)
		if (pool[k] >= 0 && pool[k] == (int)out && pool_wave[k] > 0)
			for (int i = 0; i < S->theme.wave_count; i++)
				if (S->theme.waves[i].id == pool_wave[k])
					speed = S->theme.waves[i].speed;
	paf_wave_set_speed(speed);
}

static void wave_after_switch(int page, SceUInt32 out, float interval) {
	wave_speed_for(out);
	if ((int)out == BLACK_WAVE && page_hides_wave(page)) {
		if (!wave_is_off && !wave_off_due) {
			float f = interval > 0.0f ? interval : 0.0f;
			wave_off_due = sceKernelGetProcessTimeWide() + (SceUInt64)(f * 1000000.0f) + WAVE_OFF_MARGIN_US;
		}
		return;
	}
	wave_off_due = 0;
	if (wave_is_off) {
		paf_wave_set_enabled(1);
		wave_is_off = 0;
	}
}

void vta_wave_tick(void) {
	if (!wave_off_due || sceKernelGetProcessTimeWide() < wave_off_due)
		return;
	wave_off_due = 0;
	if (paf_wave_set_enabled(0) == 0)
		wave_is_off = 1;
}

/* Theme gone / plugin off: the wave always comes back. */
static void wave_restore(void) {
	paf_wave_set_speed(-1.0f);
	wave_off_due = 0;
	if (wave_is_off) {
		paf_wave_set_enabled(1);
		wave_is_off = 0;
	}
}

/* After each switch, app.db is watched for a short while from Paf's per-frame list (on
 * SceShell's main thread): a page edit switches the wave first and saves the page a moment
 * later. If the page rows change in that window, the page is decided again at once and the
 * Vita fades to the right wave, so a change shows straight away instead of on the next
 * swipe. Not registered at all otherwise. */
void mtcl_register(void (*cb)(void *), void *arg) __asm__("_ZN3paf6common18MainThreadCallList8RegisterEPFvPvES2_");
void mtcl_unregister(void (*cb)(void *), void *arg) __asm__("_ZN3paf6common18MainThreadCallList10UnregisterEPFvPvES2_");

#define WATCH_FRAMES 180 /* ~3 s */
#define WATCH_EVERY  4   /* frames between app.db date checks */
static int watching, watch_frame;
static SceUInt32 requested = 0xFFFFFFFF; /* the stock wave the Vita last asked for */

/* Decides the page again and fades to its wave if that's another one. */
static void switch_again(void) {
	int page = 0, guessed = 0, custom = 0;
	SceUInt32 out = decide(requested, &page, &guessed, &custom);
	if ((int)out == showing)
		return;
	showing = out;
	fx_page_current(page, 1.0f);
	wave_after_switch(page, out, 1.0f);
	TAI_NEXT_TYPED(wave_switch_fn, switch_ref, 1.0f, out);
}

static void watch_cb(void *arg) {
	if (++watch_frame > WATCH_FRAMES || !active_ok) {
		watching = 0;
		mtcl_unregister(watch_cb, NULL);
		return;
	}
	if (watch_frame % WATCH_EVERY || requested >= SLOT_COUNT)
		return;
	if (refresh(1))
		switch_again();
}

/* After a picker choice changed: SceShell only switches the wave when the saved stock wave
 * changes, so custom 1 -> custom 2 on the same base (or custom -> its own base stock tile)
 * would keep the old wave on screen. Decide again and fade to the right one now. */
void vta_reapply(void) {
	if (active_ok && requested < SLOT_COUNT)
		switch_again();
}

static void watch_start(void) {
	watch_frame = 0;
	if (!watching) {
		mtcl_register(watch_cb, NULL); /* returns nothing */
		watching = 1;
	}
}

static int switch_patched(float interval, SceUInt32 index) {
	fx_main_thread();
	if (!active_ok || index >= SLOT_COUNT)
		return TAI_NEXT_TYPED(wave_switch_fn, switch_ref, interval, index);
	refresh(0);
	/* The boot's first switch (0.17u): no fades. Behind a lock screen nobody sees them, but
	 * with no lock screen (turned off, or a plugin skips it) the home screen shows at once and
	 * the stock wave would be seen fading out and our layer fading in. */
	static int boot_switch = 1;
	int boot_now = boot_switch && S;
	if (boot_now) {
		boot_switch = 0;
		interval = 0.0f;
	}
	requested = index;
	int page = 0, guessed = 0, custom = 0;
	SceUInt32 out = decide(index, &page, &guessed, &custom);
	showing = out;
	fx_page_current(page, boot_now ? -1.0f : interval);
	wave_after_switch(page, out, interval);
	if (S)
		watch_start(); /* only while a theme with custom waves is active */
	return TAI_NEXT_TYPED(wave_switch_fn, switch_ref, interval, out);
}

/* ------------------------------------------------------------ start */

static unsigned int shell_nid;

const vta_theme *vta_active_theme(void) {
	return S ? &S->theme : NULL;
}

static int is_known_shell(unsigned int nid) {
	switch (nid) {
	case 0x0552F692: case 0x532155E5: case 0xBB4B0A3E: case 0x5549BF1F: case 0x34B4D82E: case 0x12DAC0F3:
	case 0x0703C828: case 0x2053B5A5: case 0xF476E785: case 0x939FFBE9: case 0x734D476A: case 0x51CB6207:
		return 1;
	}
	return 0;
}

static int late_thread(SceSize args, void *argp) {
	int waited = 0;
	tai_module_info_t ti;
	ti.size = sizeof(ti);
	while (taiGetModuleInfo("ScePaf", &ti) < 0 && waited < 30000) {
		sceKernelDelayThread(100 * 1000);
		waited += 100;
	}
	if (paf_wave_resolve() == 0) {
		ti.size = sizeof(ti);
		spare_ok = taiGetModuleInfo("psp2wpp", &ti) < 0;
		/* System icons first: the shell asks its icon cache for every icon once, as the home screen
		 * is built, long before the first wave switch reads the theme. So the theme folder (from
		 * app.db's page rows) and its m_systemIcons are read now; nothing else reads the rows yet
		 * (no switch hook), and they are cleared after so the first switch does its full read. */
		iconload_start();
		if (read_rows(20) > 0) {
			char dir[PATH_LEN];
			active_theme_dir(dir);
			if (is_custom_theme_dir(dir))
				iconload_boot_theme(dir);
		}
		sceClibMemset(rows, 0, sizeof(rows));
		active_ok = 1;
		switch_hook = taiHookFunctionExport(&switch_ref, "ScePaf", LIB_SCEPAFGRAPHICS, NID_WAVE_SWITCH, switch_patched);
		picker_start(shell_nid);
		music_start(); /* effects can follow the theme music */
		/* m_hideImage pictures are hidden by a cover (page.cpp). Never hook ScePaf's sceIoOpen:
		 * it hung (0.16g) and crashed (0.16h) the boot, Paf opens files on several threads. */
	}
#ifdef VTA_DEV
	/* Boot marker: cleared at 60 s. Show marker: cleared 5 s after the first custom wave. */
	unsigned int now = sceKernelGetProcessTimeLow() / 1000;
	if (now < 60000)
		sceKernelDelayThread((60000 - now) * 1000);
	sceIoRemove(BOOTING_PATH);
	if (switch_hook >= 0 && sceKernelWaitSema(shown_sema, 1, NULL) >= 0) {
		sceKernelDelayThread(5 * 1000 * 1000);
		sceIoRemove(SHOWING_PATH);
	}
#endif
	return sceKernelExitDeleteThread(0);
}

void settings_start(void);
void settings_stop(void);
static int in_settings;
int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));
int module_start(SceSize args, void *argp) {
	tai_module_info_t ti;
	ti.size = sizeof(ti);
	if (taiGetModuleInfo("SceShell", &ti) < 0) {
		/* the Settings app (its own lines in ur0:tai/config.txt): settings.c only */
		if (taiGetModuleInfo("SceSettings", &ti) >= 0) {
			in_settings = 1;
			settings_start();
		}
		return SCE_KERNEL_START_SUCCESS;
	}
	sceIoMkdir(DATA_DIR, 0777);
	if (file_exists(DISABLED_PATH))
		return SCE_KERNEL_START_SUCCESS;
#ifdef VTA_DEV
	if (file_exists(BOOTING_PATH) || file_exists(BUSY_PATH) || file_exists(SHOWING_PATH)) {
		vta_touch(DISABLED_PATH);
		sceIoRemove(BOOTING_PATH);
		sceIoRemove(BUSY_PATH);
		sceIoRemove(SHOWING_PATH);
		return SCE_KERNEL_START_SUCCESS;
	}
	vta_touch(BOOTING_PATH);
	if (!is_known_shell(ti.module_nid)) {
		sceIoRemove(BOOTING_PATH);
		return SCE_KERNEL_START_SUCCESS;
	}
	shown_sema = sceKernelCreateSema("vtatheme_shown", 0, 0, 1, NULL);
#else
	if (!is_known_shell(ti.module_nid))
		return SCE_KERNEL_START_SUCCESS;
#endif
	shell_nid = ti.module_nid;
	SceUID th = sceKernelCreateThread("vtatheme_late", late_thread, 0x10000100, 0x4000, 0, 0, NULL);
	if (th >= 0)
		sceKernelStartThread(th, 0, NULL);
	return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp) {
	if (in_settings) {
		settings_stop();
		return SCE_KERNEL_STOP_SUCCESS;
	}
	if (switch_hook >= 0)
		taiHookRelease(switch_hook, switch_ref);
	picker_stop();
	fx_stop();
	music_stop();
	iconload_stop();
	active_ok = 0;
	if (watching) /* the module's code is about to go away: no callback may stay registered */
		mtcl_unregister(watch_cb, NULL);
	unload_theme(); /* every borrowed slot back to stock */
	return SCE_KERNEL_STOP_SUCCESS;
}
