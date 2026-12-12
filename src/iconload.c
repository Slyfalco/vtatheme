/*
 * System icons (0.20o): the theme's own icon for stock system apps a stock theme can't change
 * (m_systemIcons; only the fixed list below, never games or downloaded apps).
 *
 * How the shell gets an app icon (3.60 SceShell):
 * SceShell keeps an "IconCacheManager" (a paf::cache::CacheManager on its own 2 MB
 * "SceShellIconSruface" surface pool). Every icon picture is asked for through ONE SceShell
 * function, request(paf::string const &path, intrusive_ptr &out, option *, queue *, bool), which
 * calls the cache's virtual CreateCache with the icon FILE PATH as the key; the cache then reads
 * and decodes the file on Paf's own job threads (why no SceShell import ever saw an icon, 0.20h-n).
 * Callers include the home bubbles, the parental-lock icon and the LiveArea.
 *
 * So this hooks that one function and, when the path is one of these apps' icon0, gives the
 * cache the theme's file instead. The cache keeps the picture under the theme file's own key, so
 * it is the shell's own picture everywhere it shows (home, folders, the open animation, the
 * LiveArea, the top bar), never a stock picture changed afterwards (0.20g did that and icons
 * swapped around as the shell reused them: never again). Nothing is written anywhere: without the
 * plugin, or with a theme that has no m_systemIcons, the shell asks for the stock path as always.
 *
 * The hook is on a SceShell code offset, so it is only made if the code there is byte for byte
 * what the 3.60 dump has. It runs on whatever thread asks, so it never waits on a lock.
 */
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/io/stat.h>
#include <psp2/io/fcntl.h>
#include <taihen.h>
#include "vta.h"
#include "vta_mod.h"

#define ICON_SIZE     128
#define ICON_FILE_MAX (64 * 1024)

/* the request function: SceShell segment 0 + 0xBD34E (dump 810E64CE), Thumb */
#define REQ_OFFSET 0xBD34E
static const unsigned char REQ_CODE[8] = {0x2D, 0xE9, 0xF0, 0x43, 0x99, 0xB0, 0x0F, 0x1C};

/* The stock system apps (SYSICON_* order). */
static const char *const TITLE[SYSICONS] = {"NPXS10002", "NPXS10007", "NPXS10095", "NPXS10031"};

typedef struct {
	const char *ptr;
	unsigned count;
	unsigned alloc;
} paf_string; /* characters, count, allocator (the shell's own strings) */

static SceUID hook = -1;
static tai_hook_ref_t ref;

static char repl[SYSICONS][PATH_LEN + 80]; /* the theme's file */
static volatile int repl_on[SYSICONS];
static paf_string repl_str[SYSICONS];

static const char *find(const char *s, const char *what) {
	for (; *s; s++) {
		int i = 0;
		while (what[i] && s[i] == what[i])
			i++;
		if (!what[i])
			return s;
	}
	return 0;
}

static int ok_ptr(const void *p) {
	return (unsigned)p >= 0x80000000u && (unsigned)p < 0xF0000000u;
}

/* The stock icon format only (user): PNG, 128 x 128, 8-bit indexed (IHDR bit depth 8, colour
 * type 3). Reads just the header. */
static int png_file_ok(const char *path) {
	SceIoStat st;
	if (sceIoGetstat(path, &st) < 0 || st.st_size <= 26 || st.st_size > ICON_FILE_MAX)
		return 0;
	unsigned char b[26];
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return 0;
	int n = sceIoRead(fd, b, sizeof(b));
	sceIoClose(fd);
	if (n != (int)sizeof(b) || sceClibMemcmp(b, "\x89PNG", 4) != 0 || sceClibMemcmp(b + 12, "IHDR", 4) != 0)
		return 0;
	unsigned w = (unsigned)b[16] << 24 | b[17] << 16 | b[18] << 8 | b[19];
	unsigned h = (unsigned)b[20] << 24 | b[21] << 16 | b[22] << 8 | b[23];
	return w == ICON_SIZE && h == ICON_SIZE && b[24] == 8 && b[25] == 3;
}

/* The theme folder the swaps are for ("" = none), and a lock so the hook (any thread) and the main
 * thread never set them up at the same time (whoever finds it taken leaves it to the other). */
static char swap_dir[PATH_LEN];
static volatile int busy;
static int lock(void) {
	return __atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE) == 0;
}
static void unlock(void) {
	__atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
}

/* The active theme as the shell records it (registry /CONFIG/THEME current_theme, set on a theme
 * switch before the home screen is rebuilt), noted whenever swap_dir is set. A system icon is
 * only swapped while it is still the same: a switch to a stock theme asks for the icons again with
 * no custom theme pictures first (0.20q log), so this is what tells the hook the theme changed. */
int vta_reg_get_str(const char *category, const char *name, char *buf, int size);
#define KEY_LEN 256 /* the shell reads it with 256 (0.20r used 64: the read failed, always "") */
static char theme_key[KEY_LEN];
static void read_key(char *b) {
	b[0] = 0;
	if (vta_reg_get_str("/CONFIG/THEME", "current_theme", b, KEY_LEN) < 0)
		b[0] = 0;
	b[KEY_LEN - 1] = 0;
}

static int set_repl(int k, const char *dir, const char *file, int n) {
	sceClibSnprintf(repl[k], sizeof(repl[k]), "%s/%.*s", dir, n, file);
	if (!png_file_ok(repl[k]))
		return 0;
	repl_str[k].ptr = repl[k];
	repl_str[k].count = (unsigned)sceClibStrnlen(repl[k], sizeof(repl[k]));
	repl_str[k].alloc = 0;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	repl_on[k] = 1;
	return 1;
}

static void all_off(void) {
	for (int k = 0; k < SYSICONS; k++)
		repl_on[k] = 0; /* off before any text changes: the hook never sees half of it */
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

/* m_systemIcons from `dir`/theme.xml, plain text search (no full theme read). Caller holds the
 * lock. Returns how many icons are on. */
static int load_theme(const char *dir) {
	all_off();
	sceClibStrncpy(swap_dir, dir, sizeof(swap_dir) - 1);
	read_key(theme_key);
	char xml[PATH_LEN + 16];
	sceClibSnprintf(xml, sizeof(xml), "%s/theme.xml", dir);
	char *b;
	int size, got, on = 0;
	SceUID blk = vta_read_file(xml, 1024 * 1024, "vtatheme_sysicon_xml", 1, (void **)&b, &size, &got);
	if (blk < 0)
		return 0;
	{
		b[got] = 0;
		char *sys = got == size ? (char *)find(b, "<m_systemIcons>") : 0;
		char *sys_end = sys ? (char *)find(sys, "</m_systemIcons>") : 0;
		if (sys_end) {
			*sys_end = 0; /* searches stay inside the block */
			static const char *const OPEN[SYSICONS] = {"<m_store>", "<m_welcomePark>", "<m_panoramicCamera>",
			                                           "<m_packageInstaller>"};
			static const char *const CLOSE[SYSICONS] = {"</m_store>", "</m_welcomePark>", "</m_panoramicCamera>",
			                                            "</m_packageInstaller>"};
			for (int k = 0; k < SYSICONS; k++) {
				char *a = (char *)find(sys, OPEN[k]);
				char *a_end = a ? (char *)find(a, CLOSE[k]) : 0;
				const char *p = a ? find(a, "<m_iconFilePath>") : 0;
				if (!a_end || !p || p > a_end)
					continue;
				p += 16;
				while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
					p++;
				int n = 0;
				while (p[n] && p[n] != '<')
					n++;
				while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r' || p[n - 1] == '\n'))
					n--;
				if (n > 0 && n < 64)
					on += set_repl(k, dir, p, n);
			}
		}
	}
	sceKernelFreeMemBlock(blk);
	return on;
}

/* At plugin start, before the home screen asks for any icon (0.20o: the shell asks for each icon
 * ONCE as the home screen is built, ~2 s before the full theme read, so the swap came too late). */
void iconload_boot_theme(const char *dir) {
	if (lock()) {
		load_theme(dir);
		unlock();
	}
}

/* Theme switch: the shell rebuilds the home screen and asks for every icon again at once, before
 * the plugin's own theme read sees the change. But it asks for the theme's own pictures
 * (screen_current/screen_other.png, icon_*.png) FIRST (0.20o log), so their folder says which
 * theme is now on: another folder -> that theme's m_systemIcons (or none) right here, before the
 * shell gets to the system apps. A stock theme's pictures are not in ux0:customtheme -> all off, so
 * the stock icons show. */
static void follow_theme(const char *key) {
	const char *slash = 0;
	for (const char *s = key; *s; s++)
		if (*s == '/')
			slash = s;
	if (!slash || !(find(slash, "/screen_current.png") || find(slash, "/screen_other.png") ||
	                (find(slash, "/icon_") && !find(slash, "icon0"))))
		return;
	int n = (int)(slash - key);
	if (n <= 0 || n >= PATH_LEN)
		return;
	if (sceClibStrncmp(swap_dir, key, n) == 0 && swap_dir[n] == 0)
		return; /* the same theme */
	/* only another CUSTOM theme's folder loads its icons. Stock pictures (ur0:shell/theme/...) change
	 * nothing: the request order is not fixed (0.20r: back on Honkai, the store icon came before
	 * Honkai's own pictures), so the registry check, not this, tells a stock theme is on. */
	char dir[PATH_LEN];
	sceClibMemcpy(dir, key, n);
	dir[n] = 0;
	if (!find(dir, ":customtheme/") || !lock())
		return;
	load_theme(dir);
	unlock();
}

static int request_patched(const paf_string *path, void *out, void *opt, void *queue, unsigned flag) {
	if (ok_ptr(path) && ok_ptr(path->ptr) && path->count < 512) {
		follow_theme(path->ptr);
		int sys = -1, swap = -1;
		if (find(path->ptr, "icon0"))
			for (int k = 0; k < SYSICONS; k++)
				if (find(path->ptr, TITLE[k])) {
					sys = k;
					break;
				}
		if (sys >= 0) {
			/* current_theme is the active theme's folder (0.20s log): if it changed since the icons
			 * were set up, set them up for it now, whatever the shell asked for first (the order in a
			 * switch is not fixed) and whichever theme the Vita booted with */
			char now[KEY_LEN];
			read_key(now);
			if (sceClibStrncmp(now, theme_key, KEY_LEN) != 0 && lock()) {
				if (find(now, ":customtheme/") && sceClibStrnlen(now, KEY_LEN) < PATH_LEN)
					load_theme(now);
				else {
					all_off(); /* an official or stock theme: the stock icons */
					sceClibStrncpy(swap_dir, now, sizeof(swap_dir) - 1);
					sceClibStrncpy(theme_key, now, KEY_LEN - 1);
				}
				unlock();
			}
			/* still being set up on another thread: the stock icon this once */
			if (repl_on[sys] && sceClibStrncmp(now, theme_key, KEY_LEN) == 0)
				swap = sys;
		}
		if (swap >= 0)
			path = &repl_str[swap];
	}
	return TAI_CONTINUE(int, ref, path, out, opt, queue, flag);
}

void iconload_start(void) {
	tai_module_info_t ti;
	SceKernelModuleInfo mi;
	if (vta_module_info("SceShell", &ti, &mi) < 0 || mi.segments[0].memsz <= REQ_OFFSET + 8)
		return;
	const unsigned char *code = (const unsigned char *)mi.segments[0].vaddr + REQ_OFFSET;
	if (sceClibMemcmp(code, REQ_CODE, sizeof(REQ_CODE)) != 0)
		return;
	hook = taiHookFunctionOffset(&ref, ti.modid, 0, REQ_OFFSET, 1, request_patched);
}

void iconload_stop(void) {
	all_off();
	if (hook >= 0) {
		taiHookRelease(hook, ref);
		hook = -1;
	}
}

/* Each frame from fx.c (main thread), and with the new theme when it changes: the full read
 * confirms what the hook set up. NULL (a stock theme, or a theme with no custom waves, which has no
 * full read) changes nothing: the hook already followed the switch from the shell's own requests. */
static const vta_theme *cur;
void vta_sysicons_frame(const vta_theme *t, const char *dir) {
	if (t != cur && (!t || !dir))
		cur = t;
	else if (t != cur && lock()) { /* taken: the hook is setting up, so try again next frame */
		cur = t;
		all_off();
		sceClibStrncpy(swap_dir, dir, sizeof(swap_dir) - 1);
		read_key(theme_key);
		for (int k = 0; k < SYSICONS; k++)
			if (t->sysicon[k][0])
				set_repl(k, dir, t->sysicon[k], (int)sceClibStrnlen(t->sysicon[k], sizeof(t->sysicon[k])));
		unlock();
	}
}
