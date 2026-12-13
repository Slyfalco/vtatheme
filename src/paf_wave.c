/*
 * The Vita's own wave context in ScePaf: write a slot (as psp2wpp does) and read a slot's
 * current values back (as psp2waveviewer's dump does), so the plugin never ships wave data:
 * stock values are read from the Vita itself.
 *
 * Offsets, the wave name list and the read-back field map are from psp2wpp and
 * psp2waveviewer (Princess-of-Sleeping, MIT). The read-back adds WaveRenderer.pitch_max
 * (store + 0x5C, the field before pitch_rest in the same 0xC stride), which the original
 * dump leaves at 0. Checked on CEX 3.60: all 139 values of all 32 slots equal psp2wpp's
 * published stock values, except that those files swap the two fogs (see below).
 */

#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <taihen.h>

#include "vta.h"
#include "vta_mod.h"
#include "vmath.h"

static void *(*get_graphics)(void);
static void **(*get_wave_info)(void *graphics, int init);
static int (*set_named_wave)(void *ctx, const char *name, const void *param);

typedef struct {
	char *s;
	unsigned int length;
} paf_string;
typedef void *(*store_fn)(void *node, paf_string *name, int create);
static store_fn st_material, st_light, st_fog, st_sky, st_fft, st_instance, st_renderer;

static const char *const NAMES[SLOT_COUNT] = {
	"effects_default_0512_01", "iboot", "effects_0406_ruby", "effects_0407_purple_01",
	"effects_0408_01_orange", "effects_0411_purple_02", "effects_0415_A5", "effects_0518_dalia",
	"effects_0518_gray_FLAT", "effects_0518_ruby", "effects_A1", "effects_black",
	"effects_blue_FLAT", "effects_blueTB_0513_01", "effects_bluewhite_05", "effects_casis",
	"effects_green_0512_01", "effects_koiao_0512_01", "effects_maintosh", "effects_marrygold",
	"effects_peach_0512_001", "effects_purple_01", "effects_purplered", "effects_yellow_0512_01",
	"effects_redTB_0513_01", "effects_limegreen_0513_02", "effects_turquoise_0513_01",
	"effects_color_vari_2g_01", "effects_color_vari_2g_02", "effects_color_vari_2g_03",
	"effects_color_vari_2g_04", "effects_original_01",
};

static void wave_switch_resolve(char *text);
static void *wave_ctx(void);

int paf_wave_resolve(void) {
	tai_module_info_t ti;
	SceKernelModuleInfo mi;
	if (vta_module_info("ScePaf", &ti, &mi) < 0)
		return -1;
	int readable = 0;
	switch (ti.module_nid) {
	case 0xCD679177: /* CEX 3.60 */
	case 0x73F90499: /* CEX 3.65 */
		readable = 1;
		break;
	case 0x0305714C: case 0xE15A86ED: case 0xE7A89CA9: case 0x66EC0C5D: case 0x52A49770:
	case 0x78DF8738: case 0x09111E96: case 0xD5A425AF: case 0x9CE470B4: case 0x0DBFBA9B:
		break; /* CEX 3.61-3.74: writing is known, reading back isn't */
	default:
		return -1;
	}
	char *text = (char *)mi.segments[0].vaddr;
	get_graphics = (void *)(text + (0x7f7b8 | 1));
	get_wave_info = (void *)(text + (0x9d40e | 1));
	set_named_wave = (void *)(text + (0xa7590 | 1));
	if (readable) {
		st_material = (store_fn)(text + (0x1f9c3c | 1));
		st_light = (store_fn)(text + (0x1fa2a8 | 1));
		st_fog = (store_fn)(text + (0x1fa850 | 1));
		st_sky = (store_fn)(text + (0x1fb030 | 1));
		st_fft = (store_fn)(text + (0x1fb560 | 1));
		st_instance = (store_fn)(text + (0x1fc110 | 1));
		st_renderer = (store_fn)(text + (0x1fc7cc | 1));
		if (ti.module_nid == 0xCD679177) /* analysed on 3.60 only */
			wave_switch_resolve(text);
	}
	return 0;
}

/* ----------------------------------------------------------- wave on/off */
/* Where the home wave is drawn (3.60 analysis, local only): the WaveRenderer (= wave_ctx) keeps
 * its render list "m_rs_wave" at +0x2070. That list runs every frame and holds one command,
 * added once at start-up, that calls WaveRenderer::draw (E02B3AC9). That draw also does the
 * frame's colour/depth clear: emptying the list left old frames on screen (ghosting, 0.7f).
 * List: +0x44 entries (12 bytes: key0, key1, cmd), +0x48 count. Command: +8 function, +0xC
 * adjust (0), +0x10 object (the renderer).
 * Off = the command's function swapped for wave_clear_only (the same clear the draw does before
 * the wave, nothing else); on = the original back. Only after checking the command really is the
 * wave draw on this renderer. One word, read by the render thread each frame. */
static char *paf_text; /* set on 3.60 only */
#define WAVE_DRAW_OFS 0xA6689 /* E02B3AC9 - E020D440 */

void *vta_arl_gl(void);
void vta_arl_state2(void *gl, int mode);
void vta_arl_disable(void *gl, int cap);
void vta_arl_depth_mask(void *gl, int on, int face);
void vta_arl_clear_color(void *gl, const float *rgba);
void vta_arl_clear(void *gl, unsigned int bits);

static float clear_rgba[4] __attribute__((aligned(16))) = {0.0f, 0.0f, 0.0f, 1.0f};

/* E02B3AEA..E02B3C48 without the wave: Gl(); (gl,2); Disable(3); DepthMask(1,3); ClearColor; Clear(5) */
static void wave_clear_only(void *renderer) {
	(void)renderer;
	void *gl = vta_arl_gl();
	if (!gl)
		return;
	vta_arl_state2(gl, 2);
	vta_arl_disable(gl, 3);
	vta_arl_depth_mask(gl, 1, 3);
	vta_arl_clear_color(gl, clear_rgba);
	vta_arl_clear(gl, 5);
}

static void wave_switch_resolve(char *text) {
	paf_text = text;
}

/* the wave draw command, or NULL if anything doesn't look as expected */
static char *wave_cmd(void) {
	char *ctx = paf_text ? wave_ctx() : NULL;
	if (!ctx)
		return NULL;
	char *list = *(char **)(ctx + 0x2070);
	if (!ptr_ok(list) || *(int *)(list + 0x48) != 1)
		return NULL;
	unsigned int *entries = *(unsigned int **)(list + 0x44);
	if (!ptr_ok(entries))
		return NULL;
	char *cmd = (char *)entries[2];
	if (!ptr_ok(cmd) || *(int *)(cmd + 0xC) != 0 || *(char **)(cmd + 0x10) != ctx)
		return NULL;
	void *fn = *(void **)(cmd + 8);
	if (fn != (void *)(paf_text + WAVE_DRAW_OFS) && fn != (void *)wave_clear_only)
		return NULL;
	return cmd;
}

/* 1 drawn, 0 off, -1 unknown */
int paf_wave_enabled(void) {
	char *cmd = wave_cmd();
	if (!cmd)
		return -1;
	return *(void **)(cmd + 8) != (void *)wave_clear_only;
}

int paf_wave_set_enabled(int on) {
	char *cmd = wave_cmd();
	if (!cmd)
		return -1;
	*(void **)(cmd + 8) = on ? (void *)(paf_text + WAVE_DRAW_OFS) : (void *)wave_clear_only;
	return 0;
}
/* ----------------------------------------------------------- wave speed */
/* How fast the wave moves (3.60 analysis, local only): each ocean (the renderer's instance list,
 * head +0x920, first +0x924; the ocean at instance +0x48) keeps a grid of 16-byte entries at
 * ocean +0xB8: the frequency's phase (re, im), then its turn per frame (cos w, sin w), with
 * w = sqrt(g * |k|) * time_step * 0.15 and k = (pi / patch * row, 2 pi / patch * column);
 * columns at ocean +0x18, rows at +0x1C. Paf fills the turns once, when the renderer is made,
 * from its built-in values (g 9.81, patch 100, time_step 0.025); a wave's own values reach the
 * ocean later and only rebuild its shape. So every wave moves at that speed, whatever its
 * time_step says. Here the turns are filled again for another time_step (with the same built-in
 * g and patch, so 0.025 is exactly the stock motion); the phases carry on, so nothing jumps. */
#define BUILTIN_TIME_STEP 0.025f
static float speed_now = BUILTIN_TIME_STEP; /* what the turns were last filled for */

int paf_wave_set_speed(float time_step) {
	float ts = time_step < 0.0f ? BUILTIN_TIME_STEP : time_step;
	if (ts == speed_now)
		return 0;
	char *ctx = paf_text ? wave_ctx() : NULL;
	if (!ctx)
		return -1;
	char *head = ctx + 0x920;
	char *inst = *(char **)(ctx + 0x924);
	int done = 0;
	for (int guard = 0; inst != head && guard < 8; guard++) {
		if (!ptr_ok(inst))
			return -1;
		char *ocean = inst + 0x48;
		int cols = *(int *)(ocean + 0x18), rows = *(int *)(ocean + 0x1C);
		float *e = *(float **)(ocean + 0xB8);
		/* frequency (0,0) never turns: its turn must read (1, 0) if this is the grid */
		if (cols < 1 || cols > 256 || rows < 1 || rows > 256 || !ptr_ok(e) || e[2] != 1.0f || e[3] != 0.0f)
			return -1;
		const float pi = 3.14159265f, g = 9.81f, patch = 100.0f;
		for (int r = 0; r < rows; r++)
			for (int c = 0; c < cols; c++) {
				float kx = pi / patch * (float)r, ky = 2.0f * pi / patch * (float)c;
				float kk = kx * kx + ky * ky;
				float len = kk > 1.17549435e-38f ? vsqrtf(kk) : 0.0f;
				float w = vsqrtf(g * len) * ts * 0.15f;
				float *t = e + 4 * (r * cols + c) + 2;
				t[0] = w == 0.0f ? 1.0f : vta_cosf(w);
				t[1] = w == 0.0f ? 0.0f : vta_sinf(w);
			}
		done++;
		inst = *(char **)(inst + 4);
	}
	if (!done)
		return -1;
	speed_now = ts;
	return 0;
}

int paf_wave_can_read(void) {
	return st_material != NULL;
}

static void *wave_ctx(void) {
	if (!get_graphics)
		return NULL;
	void **g = get_graphics();
	if (!ptr_ok(g) || !ptr_ok(*g))
		return NULL;
	void **wi = get_wave_info(*g, 0);
	if (!ptr_ok(wi) || !ptr_ok(*wi))
		return NULL;
	return *wi;
}

int paf_wave_write(unsigned int slot, void *param) {
	void *ctx = wave_ctx();
	if (!ctx || slot >= SLOT_COUNT)
		return -1;
	unsigned int *h = (unsigned int *)param;
	h[0] = WAVE_MAGIC;
	h[1] = 1;
	h[2] = slot;
	h[3] = 0;
	set_named_wave(ctx, NAMES[slot], param);
	return 0;
}

#define CP(dst, src, n) sceClibMemcpy(out + (dst), (char *)store + (src), (n))

int paf_wave_read(unsigned int slot, void *outp) {
	char *out = (char *)outp;
	if (!paf_wave_can_read() || slot >= SLOT_COUNT)
		return -1;
	char *ctx = wave_ctx();
	if (!ctx)
		return -1;
	char *root = ctx + 0xd60;
	char *curr = *(char **)(ctx + 0xd64);
	char name[32];
	int len = sceClibStrnlen(NAMES[slot], sizeof(name) - 1);
	sceClibMemcpy(name, NAMES[slot], len);
	name[len] = 0;
	paf_string target = {name, (unsigned int)len};

	sceClibMemset(out, 0, WAVE_SIZE);
	int fog = 0, found = 0;
	for (int guard = 0; curr != root && guard < 64; guard++) {
		if (!ptr_ok(curr))
			return -1;
		const char *kind = *(const char **)(curr + 0x14);
		if (!ptr_ok(kind)) {
			curr = *(char **)(curr + 4);
			continue;
		}
		void *store = NULL;
		if (sceClibStrcmp(kind, "Material") == 0) {
			if (ptr_ok(store = st_material(curr - 4, &target, 0))) {
				CP(0x30, 0x48, 0x10);
				for (int i = 0; i < 9; i++)
					CP(0x40 + 4 * i, 0x64 + 0xC * i, 4);
			}
		} else if (sceClibStrcmp(kind, "PointLightSphere") == 0) {
			if (ptr_ok(store = st_light(curr - 4, &target, 0))) {
				CP(0x70, 0x48, 8);
				CP(0x80, 0x70, 0x10);
				CP(0x90, 0x90, 0x10);
				CP(0xA0, 0xB0, 0x10);
				CP(0xB0, 0x5C, 4);
				CP(0xB4, 0xCC, 4);
			}
		} else if (sceClibStrcmp(kind, "Fog") == 0) {
			/* First listed Fog = param 0xC0, as set_named_wave writes it (and as
			 * psp2waveviewer reads it). Verified on 3.60 by writing a read-back and reading
			 * it again: with the other order every restore swapped the two fogs.
			 * psp2wpp's published stock .txt files label the two fogs the other way round. */
			int base = fog++ ? 0x100 : 0xC0;
			if (ptr_ok(store = st_fog(curr - 4, &target, 0))) {
				CP(base + 0x00, 0x48, 0x10);
				CP(base + 0x10, 0x68, 0x10);
				CP(base + 0x20, 0x88, 0x10);
				CP(base + 0x30, 0xA4, 4);
				CP(base + 0x34, 0xB0, 4);
			}
		} else if (sceClibStrcmp(kind, "Sky") == 0) {
			if (ptr_ok(store = st_sky(curr - 4, &target, 0))) {
				CP(0x140, 0x48, 8);
				CP(0x150, 0x70, 0x10);
				CP(0x160, 0xA8, 0x10);
				CP(0x170, 0xC8, 0x10);
				CP(0x180, 0x5C, 4);
				CP(0x184, 0x8C, 4);
				CP(0x188, 0x98, 4);
				for (int i = 0; i < 11; i++)
					CP(0x18C + 4 * i, 0xE4 + 0xC * i, 4);
				CP(0x1B8, 0x168, 4);
				CP(0x1BC, 0x16C, 4);
			}
		} else if (sceClibStrcmp(kind, "FFTWave") == 0) {
			if (ptr_ok(store = st_fft(curr - 4, &target, 0)))
				for (int i = 0; i < 7; i++)
					CP(0x1C0 + 4 * i, 0x44 + 0xC * i, 4);
		} else if (sceClibStrcmp(kind, "WaveInstance") == 0) {
			if (ptr_ok(store = st_instance(curr - 4, &target, 0))) {
				CP(0x1E0, 0x58, 0x10);
				CP(0x1F0, 0x78, 0x10);
				CP(0x200, 0x98, 0x10);
				CP(0x210, 0xE0, 0x10);
				CP(0x220, 0x110, 0x10);
				CP(0x230, 0x140, 0x10);
				CP(0x240, 0x160, 0x10);
				CP(0x250, 0x44, 4);
				CP(0x254, 0xB4, 4);
				CP(0x258, 0xC0, 4);
				CP(0x25C, 0xCC, 4);
				CP(0x260, 0xFC, 4);
				CP(0x264, 0x12C, 4);
				CP(0x268, 0x17C, 4);
				CP(0x26C, 0x188, 4);
			}
		} else if (sceClibStrcmp(kind, "WaveRenderer") == 0) {
			if (ptr_ok(store = st_renderer(curr - 4, &target, 0))) {
				CP(0x270, 0x48, 8);
				for (int i = 0; i < 8; i++)
					CP(0x280 + 4 * i, 0x5C + 0xC * i, 4);
			}
		}
		if (store && ptr_ok(store))
			found++;
		curr = *(char **)(curr + 4);
	}
	/* Material, PointLightSphere, Fog x2, Sky, FFTWave, WaveInstance, WaveRenderer */
	return found >= 8 ? 0 : -1;
}
