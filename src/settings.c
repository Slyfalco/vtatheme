/*
 * The Settings app (NPXS10015 / NPXS10016) half of vtatheme: the same module, loaded there by its
 * own lines in ur0:tai/config.txt (main.c's module_start sends it here when SceSettings is loaded).
 *
 * Settings > Theme & Background > a theme > Information gets two rows for CUSTOM themes only:
 *   "vtatheme plugin: Yes/No" and "vtatheme features: <what of the plugin's the theme uses>" (deduped,
 *   no asset names; the features row only when there are some).
 * Official themes (ux0:theme/<content id>, the store entry, built-ins) get nothing and are never
 * looked at (user, 2026-12-10). The theme is identified by its id, which is its folder path
 * (ux0:customtheme/<folder>), never by its name.
 *
 * How (from SceSettings' own code, analysed locally):
 *  - the theme page's layout is loaded each time a theme's pages open; by then the page's theme
 *    manager points at that theme: mgr = *(data segment + 0x249C), entry = ((void **)*mgr)[0],
 *    theme = *(entry + 4). Its id (the folder path) is found as the string of that exact form held by
 *    the theme object or one pointer below it. Every pointer is checked before it's read.
 *  - for a custom theme, two <label>s are added after Version; their titles carry the whole text
 *    ("vtatheme plugin: Yes", "vtatheme features: ...") through scePafToplevelGetText like engram's.
 *    Official themes get no rows.
 *
 * Settings > Theme & Background also shows a custom theme's own pictures with the plugin's look
 * when the theme has them (<m_previews> in m_vtaExtensions, the same three tags as its
 * InfomationProperty): the thumbnail, the home screen and the lock screen. Settings reads the
 * stock names from the shell's theme table (SELECT id, packageImageFilePath, homePreviewFilePath,
 * startPreviewFilePath, ... FROM tbl_theme, through SceDbutil); its column reads are hooked
 * (SceSettings' imports only) and give the plugin's names instead. The table and the stock
 * pictures are never changed, so without the plugin (or with it switched off) Settings shows the
 * stock pictures as before.
 * Settings links SceDbutil a moment after it starts (sceSysmoduleLoadModuleInternal), after this
 * plugin is loaded; until then its import stubs are unlinked (sub ip, pc, #8; mov pc, #0), and
 * hooking an unlinked stub leaves a broken jump once it's linked (Settings then crashes on its
 * first query). So these two are hooked only once their stubs are linked (checked in Settings'
 * import table), from the first of the plugin's later chances.
 *
 * The recipe is engram-vita's for Settings > System > Engram (MIT, Copyright (c) 2026
 * badmanwazzy37), itself after HENkaku's settings page and Turbo Storage's: hook SceSettings'
 * sceKernelLoadStartModule to wait for system_settings_core, then its imports.
 */
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/sysmem.h>
#include <taihen.h>

#include "vta_mod.h"

#define LIB_SCELIBKERNEL      0xCAE9ACE6
#define NID_LOAD_START_MODULE 0x2DCC4AFA
#define LIB_SCEPAFMISC        0x3D643CE8
#define NID_LOAD_XML_LAYOUT   0x19FE55A8
#define LIB_SCEPAFTOPLEVEL    0x4D9A9DD0
#define NID_GET_TEXT          0x19CEFDA7
/* SceDbutil, as SceSettings imports it: prepare (db, {sql, len} *, statement *out) and column
 * (statement, column, value *out); a text value is type 3 with its length at +8, its text at +16 */
#define LIB_SCEDBUTIL         0x36F82E95
#define NID_DB_PREPARE        0x0E387A6B
#define NID_DB_COLUMN         0xBFA19C63

/* SceSettings, from the dump: the Information page's theme manager in its data segment */
#define OFF_MGR      0x0000249C
/* the Information page's label value callback (0x8117DEA4 in the dump: ?, const char *label id,
 * value *out) and its value setter (0x81082DE0: value *out, const char *utf8) */
#define OFF_VALUE    0x001114E4
#define OFF_SET_TEXT 0x00016420
static const unsigned char CODE_VALUE[4] = {0xf0, 0xb5, 0x9f, 0xb0};
static const unsigned char CODE_SET_TEXT[12] = {0x70, 0xb5, 0x0c, 0x1c, 0x05, 0x46, 0x4f, 0xf0, 0x00, 0x00, 0x02, 0xd0};

#define ANCHOR "<label id=\"label_custom_theme_information_version\" title=\"msg_version\" />"

static int s_len(const char *s) { return s ? sceClibStrnlen(s, 1024) : 0; }
static int s_eq(const char *a, const char *b) { return a && b && sceClibStrncmp(a, b, 1024) == 0; }

static int find(const char *s, int n, const char *w) {
	int wl = s_len(w);
	for (int i = 0; i + wl <= n; i++)
		if (sceClibMemcmp(s + i, w, wl) == 0)
			return i;
	return -1;
}

/* like page.cpp's: the block lookup with size 0, at both ends (a real size makes it fail). It can't
 * see Settings' own segments or thread stacks, so those are checked by range / not at all (the
 * callbacks' own arguments are trusted, as the functions themselves do). */
static uintptr_t seg0, seg1, seg0_size, seg1_size;
static int in_seg(uintptr_t p, unsigned n) {
	return (seg0 && p >= seg0 && p + n <= seg0 + seg0_size) || (seg1 && p >= seg1 && p + n <= seg1 + seg1_size);
}
static int readable(uintptr_t p, unsigned n) {
	if (in_seg(p, n))
		return 1;
	if (p < 0x60000000u || p >= 0xF0000000u || !n)
		return 0;
	return sceKernelFindMemBlockByAddr((const void *)p, 0) >= 0 &&
	       sceKernelFindMemBlockByAddr((const void *)(p + n - 1), 0) >= 0;
}

/* ---- texts (row titles) ---- */
typedef unsigned short u16;
static u16 text_ring[4][208];
static int text_next;

static const u16 *to_u16(const char *text) {
	u16 *out = text_ring[text_next];
	text_next = (text_next + 1) % 4;
	int i = 0;
	for (; text[i] && i < 207; i++)
		out[i] = text[i] == '\x07' ? 0x2022 : (unsigned char)text[i]; /* '\x07': a bullet */
	out[i] = 0;
	return out;
}

/* ---- the shown theme ---- */

/* the shown theme's id into out; 1 if it's a custom theme (ux0:customtheme/...) */
static int chain_logs;

/* a theme id string at p (checked to be readable as it's read), copied into out */
static int id_text(uintptr_t p, char *out, int max) {
	out[0] = 0;
	if (p < 0x81000000u || p >= 0xF0000000u || !readable(p, 16))
		return 0;
	const char *s = (const char *)p;
	if (sceClibMemcmp(s, "ux0:customtheme/", 16) && sceClibMemcmp(s, "ux0:theme/", 10) && sceClibMemcmp(s, "ps_store", 8))
		return 0;
	int i = 0;
	for (; i < max - 1; i++) {
		if ((i & 15) == 0 && i && !readable(p + i, 16) && !readable(p + i, 1))
			break;
		char c = s[i];
		if (!c)
			break;
		if (c < 0x20 || c > 0x7E) {
			out[0] = 0;
			return 0;
		}
		out[i] = c;
	}
	if (i >= max - 1) {
		out[0] = 0;
		return 0;
	}
	out[i] = 0;
	return 1;
}
static int shown_custom_theme(char *out, int max, const char *why) {
	out[0] = 0;
	uintptr_t g = seg1 + OFF_MGR, mgr = 0, arr = 0, cnt = 0, entry = 0, theme = 0, sp = 0;
	int step = 0, len = 0;
	if (seg1 && readable(g, 4)) {
		step = 1;
		mgr = *(uintptr_t *)g;
		if (readable(mgr, 8)) {
			step = 2;
			arr = *(uintptr_t *)mgr;
			cnt = *(uintptr_t *)(mgr + 4);
			if (cnt > 0 && readable(arr, 8)) {
				step = 3;
				entry = *(uintptr_t *)arr;
				if (readable(entry, 12)) {
					step = 4;
					theme = *(uintptr_t *)(entry + 4);
					if (readable(theme, 12)) {
						step = 5;
						sp = *(uintptr_t *)(theme + 4);
						len = *(int *)(theme + 8);
						if (len > 0 && len < max && readable(sp, (unsigned)len))
							step = 6;
					}
				}
			}
		}
	}
	if (chain_logs < 60) {
		chain_logs++;
	}
	if (step < 5)
		return 0;
	/* 0.19f: the id isn't at theme + 4 (that's shared by all themes), so look for it: a string that
	 * IS a theme id (ux0:customtheme/..., ux0:theme/..., ps_store), held by the theme object or by
	 * something it points to. Nothing else has that form. */
	int o1, o2 = -1;
	for (o1 = 0; o1 < 0x180; o1 += 4) {
		if (!readable(theme + o1, 4))
			break;
		uintptr_t w = *(uintptr_t *)(theme + o1);
		if (w == theme)
			continue;
		if (id_text(w, out, max))
			break;
		if (w >= 0x81000000u && w < 0xF0000000u && !(w & 3) && readable(w, 0x40)) {
			for (o2 = 0; o2 < 0x40; o2 += 4) {
				uintptr_t w2 = *(uintptr_t *)(w + o2);
				if (w2 != w && id_text(w2, out, max))
					break;
			}
			if (o2 < 0x40)
				break;
			o2 = -1;
		}
	}
	if (!out[0]) {
		if (chain_logs < 60) {
			chain_logs++;
		}
		return 0;
	}
	if (chain_logs < 60) {
		chain_logs++;
	}
	return sceClibStrncmp(out, "ux0:customtheme/", 16) == 0;
}

/* what the theme uses, from its theme.xml (read in pieces; markers are the plugin's own sections).
 * User, 2026-12-10: one row per feature, no "hidden page pictures"; "extra unused waves" = CustomWaves
 * no page's m_customWave uses (the wave picker's unused section). */
enum { F_WAVES, F_UNUSED, F_RENDERS, F_SKY, F_EFFECTS, F_ANIMS, F_MUSIC, F_DEPTH, F_LAYOUT, F_APP, F_SYSICONS, FEATURES };
static const char *const FEATURE_NAME[FEATURES] = {
	"Custom waves", "Extra unused waves", "Wave renders", "Sky", "Effects", "Scroll animations", "Music-reactive UI",
	"Motion depth", "Icon layout", "App page animation", "System icons",
};
static const char *const FEATURE_MARK[FEATURES] = {
	"<CustomWave", NULL, "<WaveRender", "<Sky", "<Effect", "<ScrollAnimation", "<MusicUI",
	"<MotionDepth", "<IconLayout", "<AppPageAnimation", "<m_systemIcons",
};

static char cached_id[160];
static int cached_ok, cached_uses, cached_found, cached_unused;

static int parse_uint(const char *s, const char *end) {
	int v = -1;
	for (; s < end && *s >= '0' && *s <= '9'; s++)
		v = (v < 0 ? 0 : v * 10) + (*s - '0');
	return v;
}

/* wave ids: defined (<CustomWave ... id="N">) and used (<m_customWave>N<); ids under 1024 */
static unsigned int wave_def[32], wave_use[32];
static void note_waves(const char *b, int n) {
	for (int i = 0; i < n; i++) {
		if (b[i] != '<')
			continue;
		if (i + 14 <= n && sceClibMemcmp(b + i, "<m_customWave>", 14) == 0) {
			int v = parse_uint(b + i + 14, b + n);
			if (v > 0 && v < 1024)
				wave_use[v >> 5] |= 1u << (v & 31);
		} else if (i + 12 <= n && sceClibMemcmp(b + i, "<CustomWave", 11) == 0 && (b[i + 11] == ' ' || b[i + 11] == '\t' ||
		                                                                        b[i + 11] == '\r' || b[i + 11] == '\n')) {
			int e = i + 11;
			while (e < n && b[e] != '>')
				e++;
			if (e >= n)
				continue; /* the tag goes on in the next piece; it's read again from the kept tail */
			int at = find(b + i, e - i, " id=\"");
			if (at < 0)
				at = find(b + i, e - i, "\nid=\"");
			if (at >= 0) {
				int v = parse_uint(b + i + at + 5, b + e);
				if (v >= 0 && v < 1024)
					wave_def[v >> 5] |= 1u << (v & 31);
			}
		}
	}
}

/* Reads theme `id`'s theme.xml in pieces, calling piece(b, n) for each until it returns 1. Each
 * piece starts with the last KEEP bytes of the one before, so anything up to KEEP bytes long is
 * whole in one of them. 0 if there's no theme.xml. */
#define KEEP 512
__attribute__((noinline)) static int read_theme(const char *id, int (*piece)(const char *b, int n)) {
	char path[200];
	sceClibSnprintf(path, sizeof(path), "%s/theme.xml", id);
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return 0;
	static char buf[4096 + KEEP];
	int keep = 0, total = 0;
	for (;;) {
		int n = sceIoRead(fd, buf + keep, 4096);
		if (n <= 0)
			break;
		total += n;
		n += keep;
		if (piece(buf, n) || total > 4 * 1024 * 1024)
			break;
		keep = n < KEEP ? n : KEEP;
		sceClibMemmove(buf, buf + n - keep, keep);
	}
	sceIoClose(fd);
	return 1;
}

static int scan_found, scan_ext;
static int scan_piece(const char *b, int n) {
	if (find(b, n, "<m_vtaExtensions") >= 0)
		scan_ext = 1;
	for (int k = 0; k < FEATURES; k++)
		if (FEATURE_MARK[k] && !(scan_found & (1 << k)) && find(b, n, FEATURE_MARK[k]) >= 0)
			scan_found |= 1 << k;
	note_waves(b, n);
	return 0;
}

static void scan_theme(const char *id) {
	if (s_eq(id, cached_id))
		return;
	sceClibStrncpy(cached_id, id, sizeof(cached_id) - 1);
	cached_ok = cached_uses = cached_found = cached_unused = 0;
	sceClibMemset(wave_def, 0, sizeof(wave_def));
	sceClibMemset(wave_use, 0, sizeof(wave_use));
	scan_found = scan_ext = 0;
	if (!read_theme(id, scan_piece))
		return;
	int found = scan_found, ext = scan_ext;
	for (int k = 0; k < 32; k++)
		for (unsigned int u = wave_def[k] & ~wave_use[k]; u; u &= u - 1)
			cached_unused++;
	if (cached_unused)
		found |= 1 << F_UNUSED;
	cached_ok = 1;
	cached_found = found;
	cached_uses = ext || found;
}

/* the rows, from the theme the layout was made for (user, 2026-12-10): titles on the left, values on
 * the right like the Vita's own rows: "vtatheme plugin | Yes", then (only for Yes) "Theme includes: |
 * Custom waves", " | Wave renders", ... If the value callback can't be hooked, each title carries its
 * whole text instead (0.19g style). */
#define ROWS_MAX (1 + FEATURES)
static char row_title[ROWS_MAX][64], row_value[ROWS_MAX][48];
static int columns; /* values in the right column */

static const char *text_for(const char *id) {
	if (sceClibStrncmp(id, "msg_vtatheme_row", 16) == 0 && id[16] >= '0' && id[16] < '0' + ROWS_MAX && !id[17])
		return row_title[id[16] - '0'];
	return NULL;
}

/* ---- hooks ---- */
static SceUID load_hook = -1, xml_hook = -1, text_hook = -1, val_hook = -1;
static tai_hook_ref_t load_ref, xml_ref, text_ref, val_ref;
static int ui_hooked;

static void hook_db(void);

static int xml_patched(void *out, void *buf, int size, void *a4) {
	static char patched[4096];
	hook_db(); /* (the theme page's layout comes before its theme query) */
	const char *s = (const char *)buf;
	if (seg1 && s && size > 0 && size + ROWS_MAX * 80 < (int)sizeof(patched) &&
	    find(s, size, "plugin=\"theme_settings_plugin\"") >= 0) {
		int at = find(s, size, ANCHOR);
		/* the rows exist only for a custom theme (official ones are never looked at) */
		char tid[160];
		tid[0] = 0;
		int custom = at >= 0 && shown_custom_theme(tid, sizeof(tid), "layout");
		if (custom)
			scan_theme(tid);
		if (custom && cached_ok) {
			int rows = 0;
			columns = val_hook >= 0;
			sceClibMemset(row_title, 0, sizeof(row_title));
			sceClibMemset(row_value, 0, sizeof(row_value));
			/* user, 2026-12-10: "Uses vtatheme plugin | Yes", then "Theme includes:" on its own row, then the
			 * features two to a row, left and right ("Custom waves | Wave renders"). A title is never ""
			 * (an empty text shows the id). Without the value hook: one feature per row, in the title. */
			sceClibSnprintf(row_value[rows], sizeof(row_value[0]), "%s", cached_uses ? "Yes" : "No");
			sceClibSnprintf(row_title[rows++], sizeof(row_title[0]),
			                columns ? "Uses vtatheme plugin:" : "Uses vtatheme plugin: %s", row_value[0]);
			if (cached_uses) {
				char names[FEATURES][48];
				int count = 0;
				for (int k = 0; k < FEATURES; k++)
					if (cached_found & (1 << k)) {
						if (k == F_UNUSED)
							sceClibSnprintf(names[count++], sizeof(names[0]), "%s (%d)", FEATURE_NAME[k], cached_unused);
						else
							sceClibSnprintf(names[count++], sizeof(names[0]), "%s", FEATURE_NAME[k]);
					}
				if (count && columns) {
					sceClibSnprintf(row_title[rows++], sizeof(row_title[0]), "Theme includes:");
					for (int i = 0; i < count && rows < ROWS_MAX; i += 2, rows++) {
						sceClibSnprintf(row_title[rows], sizeof(row_title[0]), "%s", names[i]);
						if (i + 1 < count)
							sceClibSnprintf(row_value[rows], sizeof(row_value[0]), "%s", names[i + 1]);
					}
				} else
					for (int i = 0; i < count && rows < ROWS_MAX; i++, rows++)
						sceClibSnprintf(row_title[rows], sizeof(row_title[0]), "\x07 %s", names[i]);
			}
			at += sizeof(ANCHOR) - 1;
			sceClibMemcpy(patched, s, at);
			int l = at;
			/* a divider under Version, like Settings' own (<spacer line="on"/>, e.g. am_line2) */
			l += sceClibSnprintf(patched + l, sizeof(patched) - l, "\n    <spacer id=\"vtatheme_line\" line=\"on\"/>");
			for (int r = 0; r < rows; r++) {
				/* user: a gap (no line) between "Uses vtatheme plugin:" and "Theme includes:" */
				if (r == 1)
					l += sceClibSnprintf(patched + l, sizeof(patched) - l, "\n    <spacer id=\"vtatheme_gap\" height=\"20\"/>");
				l += sceClibSnprintf(patched + l, sizeof(patched) - l,
				                     "\n    <label id=\"label_vtatheme_row%d\" title=\"msg_vtatheme_row%d\" />", r, r);
			}
			sceClibMemcpy(patched + l, s + at, size - at);
			return TAI_CONTINUE(int, xml_ref, out, patched, size + (l - at), a4);
		}
	}
	return TAI_CONTINUE(int, xml_ref, out, buf, size, a4);
}

static void *get_text_patched(void *arg, char **id) {
	if (id && *id) {
		const char *text = text_for(*id);
		if (text)
			return (void *)to_u16(text);
	}
	return TAI_CONTINUE(void *, text_ref, arg, id);
}

static int value_patched(void *a0, const char *id, void *out, void *a3) {
	int r = TAI_CONTINUE(int, val_ref, a0, id, out, a3);
	if (columns && id && out && sceClibStrncmp(id, "label_vtatheme_row", 18) == 0 && id[18] >= '0' &&
	    id[18] < '0' + ROWS_MAX && !id[19]) {
		const char *v = row_value[id[18] - '0'];
		void (*set_text)(void *, const char *) = (void (*)(void *, const char *))(seg0 + OFF_SET_TEXT + 1);
		set_text(out, v);
		static int vlogs;
		if (vlogs < 20) {
			vlogs++;
		}
	}
	return r;
}

static int code_is(uintptr_t at, const unsigned char *want, int n) {
	return at >= seg0 && at + 12 <= seg0 + seg0_size && sceClibMemcmp((const void *)at, want, n) == 0;
}

static void find_settings(void) {
	tai_module_info_t ti;
	SceKernelModuleInfo mi;
	if (vta_module_info("SceSettings", &ti, &mi) < 0)
		return;
	seg0 = (uintptr_t)mi.segments[0].vaddr;
	seg1 = (uintptr_t)mi.segments[1].vaddr;
	seg0_size = mi.segments[0].memsz;
	seg1_size = mi.segments[1].memsz;
	if (code_is(seg0 + OFF_VALUE, CODE_VALUE, 4) && code_is(seg0 + OFF_SET_TEXT, CODE_SET_TEXT, 12))
		val_hook = taiHookFunctionOffset(&val_ref, ti.modid, 0, OFF_VALUE, 1, value_patched);
}

/* ---- the theme's pictures with the plugin's look ---- */

#define DISABLED_PATH "ur0:data/vtatheme/disabled"
#define PREVIEWS 3 /* the theme table's columns 1..3, in this order */
static const char *const PREVIEW_TAG[PREVIEWS] = {"<m_packageImageFilePath>", "<m_homePreviewFilePath>", "<m_startPreviewFilePath>"};

/* the theme of the row being read (one row at a time) and its plugin pictures ("" = stock) */
static uintptr_t query; /* the theme query's statement */
static char row_id[160], prev_id[160];
static char prev_name[PREVIEWS][64];

static int file_there(const char *path) {
	SceIoStat st;
	return sceIoGetstat(path, &st) >= 0;
}

static int previews_piece(const char *b, int n) {
	int at = find(b, n, "<m_previews>");
	int end = at >= 0 ? find(b + at, n - at, "</m_previews>") : -1;
	if (end < 0)
		return 0;
	b += at;
	for (int c = 0; c < PREVIEWS; c++) {
		int t = find(b, end, PREVIEW_TAG[c]);
		if (t < 0)
			continue;
		const char *p = b + t + s_len(PREVIEW_TAG[c]);
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			p++;
		int i = 0;
		while (p[i] > ' ' && p[i] != '<' && p[i] != '/' && p[i] != '\\' && p[i] != ':' && i < 63)
			i++;
		/* only a plain file name, nothing after it but spaces */
		const char *q = p + i;
		while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')
			q++;
		if (*q == '<') {
			sceClibMemcpy(prev_name[c], p, i);
			prev_name[c][i] = 0;
		}
	}
	return 1;
}

/* theme `id`'s plugin picture for column `col` (1..3), or NULL for the stock one */
static const char *preview_for(const char *id, int col) {
	if (!s_eq(prev_id, id)) {
		sceClibStrncpy(prev_id, id, sizeof(prev_id) - 1);
		sceClibMemset(prev_name, 0, sizeof(prev_name));
		read_theme(id, previews_piece);
		char path[240];
		for (int c = 0; c < PREVIEWS; c++) {
			sceClibSnprintf(path, sizeof(path), "%s/%s", id, prev_name[c]);
			if (prev_name[c][0] && !file_there(path))
				prev_name[c][0] = 0;
		}
	}
	return prev_name[col - 1][0] ? prev_name[col - 1] : NULL;
}

static SceUID prep_hook = -1, col_hook = -1;
static tai_hook_ref_t prep_ref, col_ref;

typedef struct {
	const char *p;
	int len;
} db_text;
typedef struct {
	int type; /* 3: text */
	int pad;
	int len, len_hi;
	const char *p;
	int pad2;
} db_value;

static int prep_patched(void *db, const db_text *sql, uintptr_t *out, int a3) {
	int ret = TAI_CONTINUE(int, prep_ref, db, sql, out, a3);
	if (ret != 0 || !out)
		return ret;
	if (*out == query)
		query = 0; /* the handle is used again for another query */
	if (sql && sql->p && sql->len > 0 && sql->len < 4096 && find(sql->p, sql->len, "SELECT id, packageImageFilePath") == 0 &&
	    find(sql->p, sql->len, "tbl_theme") >= 0) {
		query = *out;
		row_id[0] = 0;
	}
	return ret;
}

static int col_patched(uintptr_t stmt, int col, db_value *v, int a3) {
	int ret = TAI_CONTINUE(int, col_ref, stmt, col, v, a3);
	if (ret != 0 || !stmt || stmt != query || !v || v->type != 3 || col < 0 || col > PREVIEWS)
		return ret;
	if (col == 0) {
		int n = v->len;
		row_id[0] = 0;
		if (v->p && n > 16 && n < (int)sizeof(row_id) && sceClibMemcmp(v->p, "ux0:customtheme/", 16) == 0 &&
		    !file_there(DISABLED_PATH)) {
			sceClibMemcpy(row_id, v->p, n);
			row_id[n] = 0;
		}
		return ret;
	}
	const char *name = row_id[0] ? preview_for(row_id, col) : NULL;
	if (name) {
		v->p = name;
		v->len = s_len(name);
		v->len_hi = 0;
	}
	return ret;
}

/* The stub SceSettings calls for function `nid` of library `lib` (0: not imported) */
static const unsigned *import_stub(unsigned lib, unsigned nid) {
	tai_module_info_t ti;
	ti.size = sizeof(ti);
	if (taiGetModuleInfo("SceSettings", &ti) < 0)
		return NULL;
	/* (system modules' import entries are 0x34 bytes: count at +6, library at +0x10, function
	 * NIDs at +0x1C, stubs at +0x20) */
	for (uintptr_t p = ti.imports_start; p + 0x34 <= ti.imports_end && *(const unsigned short *)p == 0x34; p += 0x34) {
		const unsigned *nids = *(const unsigned *const *)(p + 0x1C), *stubs = *(const unsigned *const *)(p + 0x20);
		if (*(const unsigned *)(p + 0x10) == lib && nids && stubs)
			for (int i = 0; i < *(const unsigned short *)(p + 6); i++)
				if (nids[i] == nid)
					return (const unsigned *)stubs[i];
	}
	return NULL;
}

/* linked: no longer the loader's placeholder (sub ip, pc, #8) */
static int linked(const unsigned *stub) {
	return stub && stub[0] != 0xE24FC008;
}

static void hook_db(void) {
	if (prep_hook >= 0 && col_hook >= 0)
		return;
	if (!linked(import_stub(LIB_SCEDBUTIL, NID_DB_PREPARE)) || !linked(import_stub(LIB_SCEDBUTIL, NID_DB_COLUMN)))
		return;
	prep_hook = taiHookFunctionImport(&prep_ref, "SceSettings", LIB_SCEDBUTIL, NID_DB_PREPARE, prep_patched);
	col_hook = taiHookFunctionImport(&col_ref, "SceSettings", LIB_SCEDBUTIL, NID_DB_COLUMN, col_patched);
	if (prep_hook < 0 || col_hook < 0) {
		/* both or neither */
		if (col_hook >= 0)
			taiHookRelease(col_hook, col_ref);
		if (prep_hook >= 0)
			taiHookRelease(prep_hook, prep_ref);
		col_hook = prep_hook = -1;
	}
}

static SceUID load_patched(const char *path, SceSize args, void *argp, int flags, void *option, int *status) {
	SceUID ret = TAI_CONTINUE(SceUID, load_ref, path, args, argp, flags, option, status);
	hook_db();
	if (!ui_hooked && path && find(path, s_len(path), "system_settings_core") >= 0) {
		ui_hooked = 1;
		find_settings();
		xml_hook = taiHookFunctionImport(&xml_ref, "SceSettings", LIB_SCEPAFMISC, NID_LOAD_XML_LAYOUT, xml_patched);
		text_hook = taiHookFunctionImport(&text_ref, "SceSystemSettingsCore", LIB_SCEPAFTOPLEVEL, NID_GET_TEXT,
		                                  get_text_patched);
	}
	return ret;
}

static void release(SceUID *uid, tai_hook_ref_t ref) {
	if (*uid >= 0)
		taiHookRelease(*uid, ref);
	*uid = -1;
}

void settings_start(void) {
	load_hook = taiHookFunctionImport(&load_ref, "SceSettings", LIB_SCELIBKERNEL, NID_LOAD_START_MODULE, load_patched);
	hook_db();
}

void settings_stop(void) {
	release(&val_hook, val_ref);
	release(&text_hook, text_ref);
	release(&xml_hook, xml_ref);
	release(&load_hook, load_ref);
	release(&col_hook, col_ref);
	release(&prep_hook, prep_ref);
}

