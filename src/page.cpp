// Which home page is on screen: topmenu_plugin's home scene (5E9535B3) -> scroll_view
// 0E61B084 -> its first child (scroll_view_parent), whose y is 512 * (page - 1).
// vtawavelog 1.8 showed that by the time SceShell switches the wave, this y already
// is the new page. Called on SceShell's main thread only (from the wave switch), so
// the tree can't change while it's read. Every pointer is checked.
//
// Method after engram-vita's shell probing (alanpoulain, MIT).

#include "paf_widgets.h"

// paf.h defines a static Log in every file that includes it. Nothing runs static
// constructors or destructors here (-nostartfiles); these only satisfy the linker.
template <> char paf::basic_string<char, paf::char_traits<char>, paf::allocator<char>>::empty_string = 0;
extern "C" void sce_paf_free(void *) {}
void *__dso_handle = 0;
extern "C" int __aeabi_atexit(void *, void (*)(void *), void *) { return 0; }

#define MAX_CHILDREN 256

DrawOrderElement *vta_plugin_scene_list(const char *name, uint32_t *count) {
	Plugin *plugin = Plugin::Find(name);
	if (!obj(plugin))
		return NULL;
	const uint32_t *words = (const uint32_t *)&plugin->draw_order;
	DrawOrderElement *scenes = (DrawOrderElement *)words[0];
	*count = words[1];
	if (!obj(scenes) || *count > MAX_SCENES)
		return NULL;
	return scenes;
}

ui::Scene *vta_home_scene(void) {
	uint32_t count;
	DrawOrderElement *scenes = vta_plugin_scene_list("topmenu_plugin", &count);
	for (uint32_t i = 0; scenes && i < count; i++) {
		ui::Scene *scene = scenes[i].page;
		if (widget(scene) && id_of(scene) == HOME_SCENE)
			return scene;
	}
	return NULL;
}

// The home screen is in sight: its scene shown and no lock screen over it (power_manage_plugin's
// scene A3C0A317, the lock screen engram-vita gives a font). Main thread.
#define LOCK_SCENE 0xA3C0A317
extern "C" int vta_home_seen(void) {
	ui::Scene *home = vta_home_scene();
	if (!widget(home) || !home->IsVisible())
		return 0;
	uint32_t count;
	DrawOrderElement *scenes = vta_plugin_scene_list("power_manage_plugin", &count);
	for (uint32_t i = 0; scenes && i < count; i++) {
		ui::Scene *scene = scenes[i].page;
		if (widget(scene) && id_of(scene) == LOCK_SCENE && scene->IsVisible())
			return 0;
	}
	return 1;
}

ui::Widget *vta_find_id(ui::Widget *w, uint32_t id, int depth) {
	if (!widget(w) || depth > 8)
		return NULL;
	if (id_of(w) == id)
		return w;
	int n = w->GetChildrenNum();
	if (n < 0 || n > MAX_CHILDREN)
		return NULL;
	for (int i = 0; i < n; i++) {
		ui::Widget *f = vta_find_id(w->GetChild(i), id, depth + 1);
		if (f)
			return f;
	}
	return NULL;
}

ui::Widget *vta_child_id(ui::Widget *p, uint32_t id) {
	if (!widget(p))
		return NULL;
	int n = p->GetChildrenNum();
	if (n < 0 || n > MAX_CHILDREN)
		return NULL;
	for (int i = 0; i < n; i++) {
		ui::Widget *c = p->GetChild(i);
		if (widget(c) && id_of(c) == id)
			return c;
	}
	return NULL;
}

// A widget's name hash (0 if the pointer doesn't look like a widget).
extern "C" uint32_t vta_widget_id(void *w) {
	if (!widget(w))
		return 0;
	return id_of((ui::Widget *)w);
}

// A direct child of w with this name hash (NULL if none).
extern "C" void *vta_widget_child_by_id(void *w, uint32_t id) {
	return vta_child_id((ui::Widget *)w, id);
}

// A widget's parent (NULL if none / not a widget).
extern "C" void *vta_widget_parent(void *w) {
	if (!widget(w))
		return NULL;
	return ((ui::Widget *)w)->GetParent();
}

// Gives a widget another name hash (what FindChild and SceShell's tick look up).
extern "C" void vta_widget_set_name(void *w, uint32_t hash) {
	if (widget(w))
		((ui::Widget *)w)->SetName(hash);
}

// Multiplies a widget (and what it draws) by a colour.
extern "C" void vta_widget_tint(void *w, float r, float g, float b, float a) {
	if (widget(w))
		((ui::Widget *)w)->SetColor(math::v4(r, g, b, a));
}

// IDParam with an id hash and an empty string of our own (as engram-vita builds them).
struct IdHolder {
	uint32_t raw[(sizeof(IDParam) + 3) / 4];
};
static char empty_id[1];

static const IDParam &make_id(IdHolder *holder, uint32_t hash) {
	sceClibMemset(holder, 0, sizeof(*holder));
	IDParam *id = (IDParam *)holder;
	id->m_id.ptr = empty_id;
	id->m_id.count = 0;
	id->m_idhash = hash;
	return *id;
}

// A text widget from topmenu_plugin's own style (size w x h), with a UTF-16 string.
extern "C" void *vta_make_text(void *parent, uint32_t name, uint32_t style, const uint16_t *text, int len, float w,
                               float h) {
	Plugin *plugin = Plugin::Find("topmenu_plugin");
	if (!obj(plugin) || !obj(parent))
		return NULL;
	IdHolder n, s;
	ui::Widget *t = plugin->CreateWidget((ui::Widget *)parent, "text", make_id(&n, name), make_id(&s, style));
	if (!widget(t))
		return NULL;
	t->SetSize(math::v4(w, h, 0.0f, 0.0f));
	struct {
		const uint16_t *ptr;
		size_t count;
		uint32_t alloc;
	} ws = {text, (size_t)len, 0};
	const void *p = &ws; // same layout as paf::wstring; the barrier keeps ws's stores before the read
	__asm__ volatile("" : "+r"(p) : : "memory");
	t->SetString(*(const paf::wstring *)p);
	return t;
}

// ---- pictures made from our own pixels (picker tile art) ----
// The same path engram-vita (alanpoulain, MIT) uses for its shadows: a Surface from
// topmenu_plugin's surface pool, our own reference kept for good (never released: the plugin
// keeps a fixed few and repaints them), pixels copied in, set on a plane. Called by symbol, so
// nothing depends on the headers' vtable order or class sizes.
extern "C" void *paf_surface_ctor(void *self, graph::SurfacePool *pool, int width, int height, int mode, int order,
                                  int num_page, int num_level, bool unk)
	asm("_ZN3paf5graph7SurfaceC1EPNS0_11SurfacePoolEii9ImageMode10ImageOrderiib");
extern "C" int paf_surface_copy(void *self, int page, const void *src, int order, int line_bytes, int level)
	asm("_ZN3paf5graph7Surface4CopyEiPKv10ImageOrderii");
extern "C" int paf_surface_add_ref(void *self) asm("_ZN3paf5graph7Surface6AddRefEv");
extern "C" int paf_surface_release(void *self) asm("_ZN3paf5graph7Surface7ReleaseEv");
extern "C" graph::SurfacePool *paf_surface_pool_get(int index) asm("_ZN3paf5graph11SurfacePool7GetPoolEi");
struct SurfaceRef {
	void *ptr; // what Paf's intrusive_ptr<Surface> is: one pointer
};
extern "C" int paf_plane_set_texture(void *self, const SurfaceRef *surf, int obj, unsigned index)
	asm("_ZN3paf2ui5Plane10SetTextureERKNS_13intrusive_ptrINS_5graph7SurfaceEEEij");
extern "C" void *paf_new(unsigned size) asm("_Znwj");
#define SURFACE_ALLOC 0x400 // more than a Surface needs, whatever this firmware's layout

static graph::SurfacePool *topmenu_pool(void) {
	Plugin *plugin = Plugin::Find("topmenu_plugin");
	graph::SurfacePool *pool = obj(plugin) ? plugin->surface_pool : NULL;
	if (!obj(pool))
		pool = paf_surface_pool_get(0);
	return obj(pool) ? pool : NULL;
}

// Free bytes in topmenu's surface pool (256 KB on 3.60, ~90 KB free after boot), -1 if unknown.
// GetFreeSize is the 5th virtual (two destructors, Allocate, Free, GetFreeSize); only called
// when that slot points into ScePaf's code and differs from its neighbours.
extern "C" long vta_pool_free(void) {
	graph::SurfacePool *pool = topmenu_pool();
	if (!pool)
		return -1;
	const uint32_t *vt = *(const uint32_t *const *)pool;
	uint32_t fn = obj(vt) ? vt[4] : 0;
	if (fn >= 0xE0000000u && fn < 0xF0000000u && fn != vt[2] && fn != vt[3])
		return (long)pool->GetFreeSize();
	return -1;
}

// A width x height RGBA picture (NULL on failure), with the plugin's own reference. `mem` is a
// block from an earlier vta_tex_create whose picture was destroyed (reused), or NULL for a new one.
extern "C" void *vta_tex_create(int width, int height, void *mem) {
	graph::SurfacePool *pool = topmenu_pool();
	if (!pool)
		return NULL;
	if (!mem)
		mem = paf_new(SURFACE_ALLOC);
	if (!obj(mem))
		return NULL;
	sceClibMemset(mem, 0, SURFACE_ALLOC);
	paf_surface_ctor(mem, pool, width, height, ImageMode_RGBA8888, ImageOrder_Linear, 1, 1, false);
	paf_surface_add_ref(mem);
	return mem;
}

// The picture's reference count (ours is one of them), -1 if unknown.
extern "C" int vta_tex_refs(void *tex) {
	return obj(tex) ? ((graph::Surface *)tex)->m_ref_count : -1;
}

// Destroys the picture (its pixels go back to the pool); the block stays ours for reuse. Only
// when nothing else holds it (count 1 = only our reference). 0 when destroyed.
extern "C" int vta_tex_destroy(void *tex) {
	if (!obj(tex) || ((graph::Surface *)tex)->m_ref_count != 1)
		return -1;
	((graph::Surface *)tex)->~Surface(); // the complete-object destructor (virtual): frees the pixels
	return 0;
}

// Drops the plugin's reference to a decoded picture (vta_tex_load_png). Paf frees the pixels and
// the picture object when the last reference goes (sprites still showing it keep it until they
// get another picture). Returns the count before, -1 if unknown.
extern "C" int vta_tex_release(void *tex) {
	if (!obj(tex))
		return -1;
	int refs = ((graph::Surface *)tex)->m_ref_count;
	if (refs < 1)
		return refs;
	paf_surface_release(tex);
	return refs;
}

// Another reference to a picture (effects sharing one file each hold one).
extern "C" void vta_tex_add_ref(void *tex) {
	if (obj(tex))
		paf_surface_add_ref(tex);
}

// Copies width x height pixels (bytes R,G,B,A) into the picture.
extern "C" int vta_tex_copy(void *tex, const void *pixels, int width) {
	if (!obj(tex))
		return -1;
	return paf_surface_copy(tex, 0, pixels, ImageOrder_Linear, width * 4, 0);
}

// Shows the picture on a plane widget (only "plane", not plane_button).
extern "C" int vta_plane_set_texture(void *plane, void *tex) {
	if (!widget(plane) || !obj(tex))
		return -1;
	SurfaceRef ref = {tex};
	return paf_plane_set_texture(plane, &ref, 0, 0);
}

// ---- widgets of our own ----
// Per page (engram-vita's shadow layer, alanpoulain, MIT): home scene -> scroll view -> its
// plane -> pages; page -> inner (child 0) -> wallpaper plane + icon container C6063E76.
// Widget::GetDrawObj is vtable slot 62 (engram-vita, used on hardware).
#define ICON_CONTAINER      0xC6063E76
#define STYLE_PLAIN_PLANE   0x03C69492 // topmenu_plugin's untextured white style_plane
#define FX_MAX_PAGES        32
#define WIDGET_GET_DRAW_OBJ 62
extern "C" int paf_widget_set_behind_now(void *self, void *target) asm("_ZN3paf2ui6Widget14SetBehind_coreEPS1_");
extern "C" int vta_paf_widget_bg_pass(void *widget, int on);

static ui::Widget *fx_plane(ui::Widget *parent, uint32_t id, float size) {
	Plugin *plugin = Plugin::Find("topmenu_plugin");
	if (!obj(plugin))
		return NULL;
	IdHolder n, s;
	ui::Widget *w = plugin->CreateWidget(parent, "plane", make_id(&n, id), make_id(&s, STYLE_PLAIN_PLANE));
	if (!widget(w))
		return NULL;
	w->SetSize(math::v4(size, size, 0.0f, 0.0f));
	// Ours never take touch (a full-screen one over the pages stopped swiping, 0.16c): touches
	// pass by it and its children to the home screen.
	w->m_hit_detect_mode = ui::Widget::HIT_DETECT_ALWAYSFAIL;
	w->m_hit_find_mode = ui::Widget::HIT_FIND_WO_CHILDREN;
	return w;
}

// A widget's draw object `id` (NULL if it has none): Widget::GetDrawObj, vtable slot 62, which
// looks the number up in the widget's own list and returns NULL if it isn't there.
static graph::DrawObj *draw_obj(ui::Widget *w, int id) {
	if (!widget(w))
		return NULL;
	const uint32_t *vt = *(const uint32_t *const *)w;
	uint32_t fn = vt[WIDGET_GET_DRAW_OBJ];
	if (fn < 0x80000000u || fn >= 0xF0000000u)
		return NULL;
	void *o = ((void *(*)(ui::Widget *, int))fn)(w, id);
	return widget(o) ? (graph::DrawObj *)o : NULL;
}

// ListView::SetSegmentHeader(segment, header, floating, disappearance).
extern "C" void vta_set_segment_header(void *list, int segment, void *header) {
	if (obj(list) && obj(header))
		((ui::ListView *)list)->SetSegmentHeader(segment, (ui::Widget *)header, false, false);
}

extern "C" int vta_current_page(void) {
	ui::Widget *sv = vta_find_id(vta_home_scene(), SCROLL_VIEW, 0);
	if (!sv || sv->GetChildrenNum() < 1)
		return 0;
	ui::Widget *parent = sv->GetChild(0);
	if (!obj(parent))
		return 0;
	float y = ((const float *)&parent->m_pos)[1];
	// 10 home pages on a stock Vita; page-limit plugins allow more (vta.h MAX_PAGES = 32)
	if (!(y > -256.0f && y < 512.0f * 32 - 256.0f))
		return 0;
	return (int)((y + 256.0f) / 512.0f) + 1;
}

// ---- effects layer (fx.c) ----
// What the probes established (2026-12-08):
// - Paf draws in priority passes: the scene's background pass, then the icon bubbles' own lists,
//   then the scene's main list. Added widgets go to the main list (over the icons) unless moved
//   to the background pass with the unnamed ScePafWidget export 0xCB95F8F2 (widget, 1), which
//   SceShell itself uses on the wallpaper. Per widget, after its draw objects exist, once.
// - SceShell keeps 3 page widgets with content and reuses them as you scroll, so effects follow
//   the page number (from the page widget's y: page n sits at -512 * (n - 1)), not the widget.
// - Never add children to the scroll plane (it counts them as pages and scrolling breaks).
extern "C" {
#include "vta.h"
}
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/sysmem.h>
#define FXL_LAYER_ID  0x56544C31 // "VTL1", made up
#define FXL_SPRITE_ID 0x56545331 // "VTS1"
#define PAGE_STEP     512.0f
#define PAGE_CENTRE_Y 288.0f     // screen y (from the top) of a page's centre: 960x512 below the 32 px bar
extern "C" int paf_decode_image(graph::SurfacePool *pool, graph::Surface::LoadOption *opt, SurfaceRef *out, void *buf,
                                unsigned size) asm("_ZN3paf5graph7Surface11DecodeImageEPNS0_11SurfacePoolEPNS1_10LoadOptionERNS_13intrusive_ptrIS1_EEPvj");

extern "C" int vta_fx_slots(fx_slot out[FX_SLOTS]) {
	ui::Scene *scene = vta_home_scene();
	ui::Widget *sv = scene ? vta_find_id(scene, SCROLL_VIEW, 0) : NULL;
	ui::Widget *plane = sv && sv->GetChildrenNum() > 0 ? sv->GetChild(0) : NULL;
	if (!widget(plane))
		return 0;
	int n = plane->GetChildrenNum(), k = 0;
	if (n < 0 || n > FX_MAX_PAGES)
		return 0;
	for (int i = 0; i < n && k < FX_SLOTS; i++) {
		ui::Widget *page = plane->GetChild(i);
		if (!widget(page) || page->GetChildrenNum() < 1)
			continue;
		ui::Widget *inner = page->GetChild(0);
		if (!widget(inner) || !vta_child_id(inner, ICON_CONTAINER))
			continue;
		float y = ((const float *)&page->m_pos)[1];
		if (!(y <= PAGE_STEP / 2 && y > -PAGE_STEP * MAX_PAGES))
			continue;
		out[k].inner = inner;
		out[k].page = (int)((-y + PAGE_STEP / 2) / PAGE_STEP) + 1;
		k++;
	}
	return k;
}

// The page's effects layer: a size-0 plane after the wallpaper plane, before the icon container,
// in the background pass. NULL if there isn't one (and make is 0, or making failed).
extern "C" void *vta_fx_layer(void *inner_p, int make) {
	ui::Widget *inner = (ui::Widget *)inner_p;
	if (!widget(inner))
		return NULL;
	ui::Widget *layer = vta_child_id(inner, FXL_LAYER_ID);
	if (layer || !make)
		return layer;
	ui::Widget *icons = vta_child_id(inner, ICON_CONTAINER);
	if (!icons)
		return NULL;
	layer = fx_plane(inner, FXL_LAYER_ID, 0.0f);
	if (!layer)
		return NULL;
	layer->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
	paf_widget_set_behind_now(layer, icons);
	vta_paf_widget_bg_pass(layer, 1);
	return layer;
}


// The page's front layer (depth="front"): a size-0 plane appended after everything in the page
// (after the icon container), left in the normal pass, so it draws over the icons (what every
// layer did before the background pass was found, probe v08). Only made when the page has a
// back layer too.
#define FXL_FRONT_ID 0x56544632 // "VTF2", made up
extern "C" void *vta_fx_layer_front(void *inner_p, int make) {
	ui::Widget *inner = (ui::Widget *)inner_p;
	if (!widget(inner))
		return NULL;
	ui::Widget *layer = vta_child_id(inner, FXL_FRONT_ID);
	if (layer || !make)
		return layer;
	if (!vta_child_id(inner, ICON_CONTAINER))
		return NULL;
	layer = fx_plane(inner, FXL_FRONT_ID, 0.0f);
	if (!layer)
		return NULL;
	layer->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
	return layer;
}

// The home icons follow the music (MusicUI): each icon (child of the page's icon container)
// scaled on its own (0.12c scaled the whole container: too heavy, user), the container tinted.
// Called only when the values change; scale 1 and white put it back.
extern "C" void vta_icons_music(void *inner_p, float scale, const float rgb[3]) {
	ui::Widget *inner = (ui::Widget *)inner_p;
	if (!widget(inner))
		return;
	ui::Widget *icons = vta_child_id(inner, ICON_CONTAINER);
	if (!icons)
		return;
	const float *sc = (const float *)&icons->m_scale;
	if (sc[0] != 1.0f || sc[1] != 1.0f)
		icons->SetScale(math::v4(1.0f, 1.0f, 1.0f, 1.0f)); /* 0.12c scaled the container itself */
	int n = icons->GetChildrenNum();
	for (int i = 0; i < n && i < 48; i++) {
		ui::Widget *c = icons->GetChild(i);
		if (widget(c))
			c->SetScale(math::v4(scale, scale, 1.0f, 1.0f));
	}
	icons->SetColor(math::v4(rgb[0], rgb[1], rgb[2], 1.0f));
}

// ---- more of the UI following the music (0.12e) ----
// The status bar is indicator_plugin's (SceShell's plugin list). statusTint colours every one of
// its scenes (SetColor on the scene), white puts it back.
static int plugin_scenes(const char *name, ui::Scene **out, int max) {
	uint32_t count;
	DrawOrderElement *scenes = vta_plugin_scene_list(name, &count);
	int n = 0;
	for (uint32_t i = 0; scenes && i < count && n < max; i++)
		if (widget(scenes[i].page))
			out[n++] = scenes[i].page;
	return n;
}

extern "C" void vta_status_music(const float rgb[3]) {
	ui::Scene *sc[8];
	int n = plugin_scenes("indicator_plugin", sc, 8);
	for (int i = 0; i < n; i++)
		sc[i]->SetColor(math::v4(rgb[0], rgb[1], rgb[2], 1.0f));
}

// The layer's k-th sprite. With tex, a missing sprite k (k = the current count) is made with that
// picture, hidden, and moved into the background pass.
extern "C" void *vta_fx_sprite(void *layer_p, int k, void *tex) {
	ui::Widget *layer = (ui::Widget *)layer_p;
	if (!widget(layer))
		return NULL;
	int n = layer->GetChildrenNum();
	if (k < n) {
		ui::Widget *s = layer->GetChild(k);
		return widget(s) ? s : NULL;
	}
	if (!tex || k != n || n >= 64)
		return NULL;
	ui::Widget *s = fx_plane(layer, FXL_SPRITE_ID, 16.0f);
	if (!s)
		return NULL;
	s->SetColor(math::v4(1.0f, 1.0f, 1.0f, 0.0f));
	SurfaceRef ref = {tex};
	paf_plane_set_texture(s, &ref, 0, 0);
	if (id_of(layer) != FXL_FRONT_ID)
		vta_paf_widget_bg_pass(s, 1); /* front layer: normal pass, over the icons */
	return s;
}

// Places a sprite: screen pixels (960x544, top-left origin, y down) relative to its page.
extern "C" void vta_fx_sprite_set(void *sp, float x, float y, float size, float rot, const float rgb[3], float a) {
	ui::Widget *s = (ui::Widget *)sp;
	if (!widget(s))
		return;
	s->SetPos(math::v4(x - 480.0f, PAGE_CENTRE_Y - y, 0.0f, 0.0f));
	s->SetSize(math::v4(size, size, 0.0f, 0.0f));
	s->SetRot(math::v4(0.0f, 0.0f, rot, 0.0f));
	s->SetColor(math::v4(rgb[0], rgb[1], rgb[2], a));
}

// The same with its own width and height (track effects can stretch a picture).
static float fx_z; /* depth for the sprites placed next (vta_fx_z) */
extern "C" void vta_fx_z(float z) {
	fx_z = z;
}

extern "C" void vta_fx_sprite_set_wh(void *sp, float x, float y, float w, float h, float rot, const float rgb[3], float a) {
	ui::Widget *s = (ui::Widget *)sp;
	if (!widget(s))
		return;
	s->SetPos(math::v4(x - 480.0f, PAGE_CENTRE_Y - y, fx_z, 0.0f));
	s->SetSize(math::v4(w, h, 0.0f, 0.0f));
	s->SetRot(math::v4(0.0f, 0.0f, rot, 0.0f));
	s->SetColor(math::v4(rgb[0], rgb[1], rgb[2], a));
}

extern "C" int vta_fx_sprite_tex(void *sp, void *tex) {
	if (!widget(sp) || !tex)
		return -1;
	SurfaceRef ref = {tex};
	return paf_plane_set_texture(sp, &ref, 0, 0);
}

// A PNG (or any image Paf reads) from a file, decoded by Paf into topmenu's surface pool, with
// the plugin's own reference (free with vta_tex_destroy). Only kept when the pool still has
// 64 KB free after it. NULL on failure.
#define FX_POOL_SPARE (64 * 1024)
extern "C" void *vta_tex_load_png(const char *path, int max_bytes, int *w, int *h) {
	graph::SurfacePool *pool = topmenu_pool();
	if (!pool)
		return NULL;
	void *buf;
	int size, got;
	SceUID blk = vta_read_file(path, max_bytes, "vtatheme_png", 0, &buf, &size, &got);
	if (blk < 0)
		return NULL;
	void *tex = NULL;
	if (got == size) {
		graph::Surface::LoadOption opt;
		SurfaceRef out = {NULL};
		int r = paf_decode_image(pool, &opt, &out, buf, (unsigned)size);
		graph::Surface *s = (graph::Surface *)out.ptr;
		int sw = obj(s) ? s->m_width : 0, sh = obj(s) ? s->m_height : 0;
		if (r >= 0 && obj(s)) {
			*w = sw;
			*h = sh;
			long after = vta_pool_free();
			if (after >= 0 && after < FX_POOL_SPARE) {
				vta_tex_destroy(s);
				vta_own_note_short(); /* the pool is low for now: tried again once pages free theirs */
			} else {
				tex = s;
			}
		} else if (r < 0) {
			vta_own_note_short(); /* Paf's decoder short of memory for now (a broken file gives up later) */
		}
	}
	sceKernelFreeMemBlock(blk);
	return tex;
}

// ---- the plugin's own picture memory (big pictures: backdrops, patterns) ----
// topmenu's pool has ~90 KB free, so a full-screen picture needs memory of its own. Each big
// picture gets its own block: a memory block (normal user memory: SceShell may use ~2 MB of it,
// probed 2026-12-09; its CDRAM/phycont types are refused), mapped for the GPU, with Paf's own
// SurfacePool on top (MemoryType_Normal: Paf only puts a heap over it). Freed with the picture.
// Not ScePaf's GraphMem::AllocOSMemory: on failure it hits Paf's on_error (a breakpoint).
// Only DDS/GXT files (stored GPU formats, e.g. DXT1 = 4 bits a pixel: a full screen ~255 KB):
// Paf copies them in. A big PNG would need Paf's decoder heap, whose failure path isn't safe.
#include <psp2/gxm.h>
extern "C" void paf_surface_pool_ctor(void *self, void *addr, int size, const char *name, const void *opt, int type)
	asm("_ZN3paf5graph11SurfacePoolC1EPviPKcPKNS_6memory13HeapAllocator6OptionENS1_10MemoryTypeE");
extern "C" void paf_surface_pool_dtor(void *self) asm("_ZN3paf5graph11SurfacePoolD1Ev");
extern "C" void paf_delete(void *p) asm("_ZdlPv");

#define OWN_POOLS     16
// Everything the plugin takes from SceShell's memory for pictures and video together (own picture
// blocks + video read-ahead). 0.11c: a block of 104 KB was refused with ~2.2 MB in use, so SceShell's
// whole budget is about that; this leaves it room for its own work.
#define OWN_MAX_TOTAL (1792 * 1024)
#define OWN_FILE_MAX  (1024 * 1024)
#define OWN_SLACK     (16 * 1024)   // Paf's heap bookkeeping + alignment inside the pool
#define POOL_OBJ_SIZE 0x100         // SurfacePool is ~0x40 bytes on 3.60; room to spare

struct own_pool {
	SceUID blk;
	void *addr;
	unsigned size;
	void *pool;   // the SurfacePool object (made with Paf's new)
	int mapped;
};
static own_pool own[OWN_POOLS];
static unsigned own_total;
static int own_short; // a load failed for lack of memory (try again once something is freed)

extern "C" int vta_own_take_short(void) {
	int s = own_short;
	own_short = 0;
	return s;
}

extern "C" void vta_own_note_short(void) {
	own_short = 1;
}

extern "C" void *vta_own_take(vta_own_mem *m, const char *name, unsigned bytes) {
	m->blk = 0;
	m->bytes = 0;
	bytes = (bytes + 0xFFF) & ~0xFFFu;
	if (!bytes || own_total + bytes > OWN_MAX_TOTAL) {
		own_short = 1;
		return NULL;
	}
	SceUID blk = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, bytes, NULL);
	void *base = NULL;
	if (blk < 0 || sceKernelGetMemBlockBase(blk, &base) < 0 || !base) {
		if (blk >= 0)
			sceKernelFreeMemBlock(blk);
		own_short = 1; /* SceShell itself is out of memory */
		return NULL;
	}
	own_total += bytes;
	m->blk = blk;
	m->bytes = bytes;
	return base;
}

extern "C" void vta_own_give(vta_own_mem *m) {
	if (m->bytes) {
		sceKernelFreeMemBlock(m->blk);
		own_total -= m->bytes < own_total ? m->bytes : own_total;
	}
	m->blk = 0;
	m->bytes = 0;
}

static void own_free(own_pool *p) {
	if (p->pool) {
		paf_surface_pool_dtor(p->pool);
		paf_delete(p->pool);
	}
	if (p->mapped)
		sceGxmUnmapMemory(p->addr);
	if (p->blk >= 0) {
		sceKernelFreeMemBlock(p->blk);
		own_total -= p->size;
	}
	sceClibMemset(p, 0, sizeof(*p));
	p->blk = -1;
}

// A mapped memory block of `size` bytes with a SurfacePool on it, or NULL.
static own_pool *own_make(unsigned size) {
	own_pool *p = NULL;
	for (int i = 0; i < OWN_POOLS && !p; i++)
		if (!own[i].addr && !own[i].pool)
			p = &own[i];
	size = (size + 0xFFF) & ~0xFFFu;
	if (!p || own_total + size > OWN_MAX_TOTAL) {
		own_short = 1;
		return NULL;
	}
	sceClibMemset(p, 0, sizeof(*p));
	// uncached first (the GPU reads what the CPU wrote with no cache flush), then cached
	static const SceKernelMemBlockType types[2] = {SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
	                                                SCE_KERNEL_MEMBLOCK_TYPE_USER_RW};
	int t = 0;
	for (; t < 2; t++) {
		p->blk = sceKernelAllocMemBlock("vtatheme_pic", types[t], size, NULL);
		if (p->blk >= 0)
			break;
	}
	if (p->blk < 0) {
		p->blk = -1;
		own_short = 1; /* SceShell itself is out of memory */
		return NULL;
	}
	own_total += size;
	p->size = size;
	sceKernelGetMemBlockBase(p->blk, &p->addr);
	int r = sceGxmMapMemory(p->addr, size, (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE));
	if (r < 0) {
		own_free(p);
		return NULL;
	}
	p->mapped = 1;
	p->pool = paf_new(POOL_OBJ_SIZE);
	if (!obj(p->pool)) {
		p->pool = NULL;
		own_free(p);
		return NULL;
	}
	sceClibMemset(p->pool, 0, POOL_OBJ_SIZE);
	paf_surface_pool_ctor(p->pool, p->addr, (int)size, "vtatheme_pic", NULL, 0);
	return p;
}

// Frees a picture's own memory (after the picture is gone: vta_tex_release with refs 1).
extern "C" void vta_loader_forget(void *owner);
extern "C" void vta_own_free(void *handle) {
	own_pool *p = (own_pool *)handle;
	if (p >= own && p < own + OWN_POOLS) {
		vta_loader_forget(p); /* nothing may still be decoding into it */
		own_free(p);
	}
}

// Bytes the stored picture needs (DDS: from its header; else the file's size), 0 if unusable.
static unsigned dds_need(const unsigned char *b, unsigned n) {
	if (n < 128 || sceClibMemcmp(b, "DDS ", 4) != 0)
		return 0;
	unsigned h = b[12] | b[13] << 8 | b[14] << 16 | (unsigned)b[15] << 24;
	unsigned w = b[16] | b[17] << 8 | b[18] << 16 | (unsigned)b[19] << 24;
	if (!w || !h || w > 2048 || h > 2048)
		return 0;
	unsigned bpp = sceClibMemcmp(b + 0x54, "DXT1", 4) == 0 ? 4 : 8; // DXT3/5 8 bits; else assume 8
	if (!(b[0x50] & 4)) // no fourCC: uncompressed
		bpp = b[0x58] ? b[0x58] : 32;
	return ((w + 3) & ~3u) * ((h + 3) & ~3u) * bpp / 8;
}

// 8-bit indexed PNGs (the Vita theme rule for pictures; user, 2026-12-09: backdrops and video
// frames follow it too). How Paf stores a decoded indexed PNG isn't known yet: 1 byte a pixel
// (index8 + palette) or expanded to 4. Until a decode shows it (pool use measured, remembered
// for this boot), a PNG only loads when its 4-bytes-a-pixel size fits under the cap.
static int png_index8_kept = 1; // measured on 3.60 (0.9c): Paf keeps them index8. Re-measured on the first decode
static int png_checked;
static unsigned png_need(const unsigned char *b, unsigned n, unsigned *w_out, unsigned *h_out) {
	unsigned w, h;
	if (n < 33 || !vta_png_size(b, (int)n, &w, &h))
		return 0;
	*w_out = w, *h_out = h;
	if (!w || !h || w > 1024 || h > 1024)
		return 0;
	if (!(b[24] == 8 && b[25] == 3)) // bit depth 8, colour type 3 (indexed)
		return 0;
	return png_index8_kept == 1 ? w * h + 1024 : w * h * 4;
}

// Width x height of a PNG file (its header only), 0 if not a PNG.
extern "C" unsigned vta_png_pixels(const char *path) {
	unsigned char b[32];
	unsigned w, h;
	if (!vta_png_size(b, vta_read_head(path, b, sizeof(b)), &w, &h))
		return 0;
	return w <= 4096 && h <= 4096 ? w * h : 0;
}

// A big picture (indexed PNG, DDS or GXT file) in memory of its own. *handle gets what
// vta_own_free frees. Animated pictures (frames > 1): the first frame makes one block with room
// for all frames (each the first one's size); later frames pass that *handle back in and go into
// the same block (frames of one animation are all the same size and format).
extern "C" void *vta_tex_load_own(const char *path, void **handle, int frames, int *w, int *h) {
	own_pool *into = (own_pool *)*handle;
	if (!(into >= own && into < own + OWN_POOLS && into->pool))
		into = NULL, *handle = NULL;
	if (frames < 1)
		frames = 1;
	void *buf;
	int size, got;
	SceUID blk = vta_read_file(path, OWN_FILE_MAX, "vtatheme_file", 0, &buf, &size, &got);
	if (blk < 0)
		return NULL;
	void *tex = NULL;
	const unsigned char *b = (const unsigned char *)buf;
	int is_gxt = got >= 4 && sceClibMemcmp(b, "GXT", 3) == 0;
	int is_png = got >= 4 && sceClibMemcmp(b, "\x89PNG", 4) == 0;
	unsigned pw = 0, ph = 0;
	unsigned need = got != size ? 0 : is_gxt ? (unsigned)size : is_png ? png_need(b, (unsigned)size, &pw, &ph)
	                                                          : dds_need(b, (unsigned)size);
	unsigned block = into ? 0 : (need + 1024) * (unsigned)frames + OWN_SLACK; /* +1 KB: Paf's per-picture header */
	if (need && !into && block > OWN_MAX_TOTAL)
		need = 0;
	if (need) {
		own_pool *p = into ? into : own_make(block);
		if (p) {
			graph::Surface::LoadOption opt;
			SurfaceRef out = {NULL};
			int r = paf_decode_image((graph::SurfacePool *)p->pool, &opt, &out, buf, (unsigned)size);
			graph::Surface *s = (graph::Surface *)out.ptr;
			int sw = obj(s) ? s->m_width : 0, sh = obj(s) ? s->m_height : 0;
			if (r >= 0 && obj(s) && is_png && !png_checked++ && sw > 0 && sh > 0) {
				// learn how Paf keeps an indexed PNG: compare what the pool lost with the pixel count
				unsigned used = p->size - (unsigned)((graph::SurfacePool *)p->pool)->GetFreeSize();
				png_index8_kept = used < (unsigned)(sw * sh) * 2 ? 1 : 0;
			}
			if (r >= 0 && obj(s)) {
				*w = sw;
				*h = sh;
				tex = s;
				*handle = p;
			} else {
				if (obj(s))
					paf_surface_release(s);
				if (!into)
					own_free(p); /* a frame's block stays: it holds the earlier frames */
				own_short = 1; /* short of memory for now, most likely (a broken file gives up later) */
			}
		}
	}
	sceKernelFreeMemBlock(blk);
	return tex;
}

// ---- video pictures: 8-bit pictures with a palette each, refilled frame by frame ----
// A SurfaceCLUT (palette object) per picture: ctor (pool, format, entries) puts its palette in
// the pool at +0x24 (3.60 disassembly of D9637C55: +0x1C entries, +0x1E bytes, +0x20 pool,
// +0x24 the palette). AttachCLUT takes its reference; the picture releases it when it goes.
extern "C" void paf_clut_ctor(void *self, void *pool, int format, int entries)
	asm("_ZN3paf5graph11SurfaceCLUTC1EPNS0_11SurfacePoolE9ImageModei");
extern "C" int paf_surface_attach_clut(void *self, const SurfaceRef *clut)
	asm("_ZN3paf5graph7Surface10AttachCLUTERKNS_13intrusive_ptrINS0_11SurfaceCLUTEEE");
#define CLUT_ALLOC 0x100

// One empty 8-bit picture of w x h in pool p, its palette (256 x RGBA, clear) in *pal. 0, or -1
// (*tex then holds what was made, for release_texs).
static int make_index8(own_pool *p, int w, int h, void **tex, void **pal) {
	void *s = paf_new(SURFACE_ALLOC), *c = paf_new(CLUT_ALLOC);
	if (!obj(s) || !obj(c))
		return -1;
	sceClibMemset(s, 0, SURFACE_ALLOC);
	sceClibMemset(c, 0, CLUT_ALLOC);
	paf_surface_ctor(s, (graph::SurfacePool *)p->pool, w, h, ImageMode_index8, ImageOrder_Linear, 1, 1, false);
	paf_surface_add_ref(s);
	*tex = s;
	paf_clut_ctor(c, p->pool, ImageMode_RGBA8888, 256);
	void *pl = *(void **)((char *)c + 0x24);
	if (!pl)
		return -1;
	SurfaceRef ref = {c};
	paf_surface_attach_clut(s, &ref);
	sceClibMemset(pl, 0, 1024);
	*pal = pl;
	return 0;
}

// One empty DXT1 picture (4 bits a px, opaque: 8 bytes a 4 x 4 block) of w x h, both powers of
// two, in pool p (its blocks in the order the GPU reads them: see video.c dxt_at). 0, or -1 (*tex
// then holds what was made, for release_texs).
static int make_dxt1(own_pool *p, int w, int h, void **tex) {
	void *s = paf_new(SURFACE_ALLOC);
	if (!obj(s))
		return -1;
	sceClibMemset(s, 0, SURFACE_ALLOC);
	paf_surface_ctor(s, (graph::SurfacePool *)p->pool, w, h, ImageMode_DXT1, ImageOrder_Linear, 1, 1, true);
	paf_surface_add_ref(s);
	*tex = s;
	return 0;
}

static void release_texs(void **texs, int count) {
	for (int k = 0; k < count; k++)
		if (texs[k]) {
			paf_surface_release(texs[k]);
			texs[k] = NULL;
		}
}

// count pictures of w x h (8-bit, 256-colour palette each) in one block of the plugin's own
// memory. texs[k] gets each picture, pals[k] its palette (256 x 4 bytes, R G B A). 0 on success.
extern "C" int vta_video_pictures(int w, int h, int count, void **handle, void **texs, void **pals) {
	*handle = NULL;
	own_pool *p = own_make((unsigned)(w * h + 4096) * (unsigned)count + OWN_SLACK);
	if (!p)
		return -1;
	for (int k = 0; k < count; k++)
		if (make_index8(p, w, h, &texs[k], &pals[k]) < 0) {
			release_texs(texs, count);
			own_free(p);
			return -1;
		}
	*handle = p;
	return 0;
}

// count pictures of different sizes (a layered video's): 8-bit, a 256-colour palette each, over
// blocks of the plugin's own memory of at most PIECE bytes (a picture bigger than that gets one of
// its own): the home screen can't be counted on for one block much over 1 MB once its memory has
// been used (measured 1008 KB), so a big layered video in one block didn't load at all.
// table: count entries `stride` bytes apart, each starting with u16 w, u16 h (little endian; w a
// multiple of 16; w | 0x8000: a DXT1 picture, no palette: pals[k] NULL). handles[] gets each block
// (at most max_handles). The number of blocks, or -1.
#define PIECE (512 * 1024)
extern "C" int vta_pictures_sized(int count, const unsigned char *table, int stride, void **handles, int max_handles,
                                  void **texs, void **pals) {
	int nh = 0;
	for (int k = 0; k < count; k++)
		texs[k] = NULL;
	int k = 0;
	while (k < count) {
		/* the next pictures that fit one block */
		unsigned total = OWN_SLACK;
		int end = k;
		while (end < count) {
			const unsigned char *e = table + end * stride;
			unsigned w = e[0] | e[1] << 8, h = e[2] | e[3] << 8;
			unsigned need = w & 0x8000 ? (w & 0x7FFF) * h / 2 + 1024 : w * h + 2048; /* + palette, alignment */
			if (end > k && total + need > PIECE)
				break;
			total += need;
			end++;
		}
		if (nh >= max_handles)
			goto fail;
		own_pool *p = own_make(total);
		if (!p)
			goto fail;
		handles[nh++] = p;
		for (; k < end; k++) {
			const unsigned char *e = table + k * stride;
			int w = e[0] | e[1] << 8, h = e[2] | e[3] << 8;
			pals[k] = NULL;
			if ((w & 0x8000 ? make_dxt1(p, w & 0x7FFF, h, &texs[k]) : make_index8(p, w, h, &texs[k], &pals[k])) < 0)
				goto fail;
		}
	}
	return nh;
fail:
	release_texs(texs, count);
	for (int q = 0; q < nh; q++)
		own_free((own_pool *)handles[q]);
	return -1;
}

extern "C" void *paf_surface_lock(void *self, int area) asm("_ZN3paf5graph7Surface4LockEi");
extern "C" void paf_surface_unlock(void *self) asm("_ZN3paf5graph7Surface6UnlockEv");
// Where an 8-bit picture keeps its pixels (rows w bytes apart: 0.11e probe at 480 wide), for the
// background loader to decode straight into. NULL if Paf gives none.
extern "C" unsigned char *vta_tex_pixels(void *tex) {
	if (!obj(tex))
		return NULL;
	unsigned char *p = (unsigned char *)paf_surface_lock(tex, 0);
	if (p)
		paf_surface_unlock(tex);
	return p;
}

// ---- the wave layer (attach="background") ----
// Effects that stay put like the wave: one root plane appended to the home scene itself (not
// inside the pages, so it doesn't scroll, isn't shrunk in edit mode, and stays behind the
// LiveArea, which lives inside the scene). Appended LAST: SceShell appends its own scene
// children too (the edit-mode button), so it doesn't index them by position — unlike the scroll
// plane, whose children it counts as pages (adding one there broke scrolling). In the background
// pass, after the wallpaper. Two sub-layers so the old page's effects can fade out while the new
// page's fade in.
#define FXL_BG_ROOT  0x56544231 // "VTB1", made up: kind 1, in front of the page image
#define FXL_BG_UNDER 0x56544232 // "VTB2": kind 2, behind the page image
#define FXL_BG_SUB   0x56544241 // "VTBA" + 16 * kind + sub
#define HOME_MAIN    0x9CC405A3 // the home scene's child holding the pages, LiveArea, launch
// Kind 2 (depth="behindImage"): placed just before HOME_MAIN in the scene, so in the background
// pass it draws before the page image (the scroll view's own draw object, inside HOME_MAIN) and
// before the LiveArea, but still after the wave. This one does move HOME_MAIN up an index in the
// scene.
extern "C" void *vta_fx_bg_layer(int kind, int sub, int make) {
	ui::Scene *scene = vta_home_scene();
	if (!widget(scene) || sub < 0 || sub > 1 || kind < 1 || kind > 2)
		return NULL;
	uint32_t root_id = kind == 1 ? FXL_BG_ROOT : FXL_BG_UNDER;
	ui::Widget *root = vta_child_id(scene, root_id);
	if (!root) {
		if (!make)
			return NULL;
		ui::Widget *main_w = kind == 2 ? vta_child_id(scene, HOME_MAIN) : NULL;
		if (kind == 2 && !main_w)
			return NULL;
		root = fx_plane(scene, root_id, 0.0f);
		if (!root)
			return NULL;
		root->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
		// Sprites are placed like page sprites (screen y 288 = 0); the scene's centre is at 272.
		root->SetPos(math::v4(0.0f, -16.0f, 0.0f, 0.0f));
		if (main_w)
			paf_widget_set_behind_now(root, main_w);
		vta_paf_widget_bg_pass(root, 1);
	}
	uint32_t sub_id = FXL_BG_SUB + 16 * kind + sub;
	ui::Widget *layer = vta_child_id(root, sub_id);
	if (layer || !make)
		return layer;
	layer = fx_plane(root, sub_id, 0.0f);
	if (!layer)
		return NULL;
	layer->SetColor(math::v4(1.0f, 1.0f, 1.0f, 1.0f));
	vta_paf_widget_bg_pass(layer, 1);
	return layer;
}

// The front wave layer (kind 1: hidden-picture covers, their waves, the next-page picture) is a
// scene child drawn after HOME_MAIN, so it would cover a LiveArea. It slides with the home card
// instead, like the page picture it stands in for (the page scroller's x within the scene), and
// the copy behind the picture (kind 2) is what shows behind a LiveArea, like the stock wave.
extern "C" void vta_fx_bg_follow(void) {
	static float last;
	ui::Scene *scene = vta_home_scene();
	ui::Widget *root = scene ? vta_child_id(scene, FXL_BG_ROOT) : NULL;
	ui::Widget *sv = root ? vta_find_id(scene, SCROLL_VIEW, 0) : NULL;
	if (!sv)
		return;
	float x = 0.0f;
	int depth = 0;
	for (ui::Widget *w = sv; w && (void *)w != (void *)scene && depth < 16; depth++) {
		if (!widget(w))
			return;
		x += ((const float *)&w->m_pos)[0];
		w = w->GetParent();
	}
	if (depth >= 16 || !(x > -4000.0f && x < 4000.0f))
		return;
	if (x - last > 0.25f || last - x > 0.25f) {
		last = x;
		root->SetPos(math::v4(x, -16.0f, 0.0f, 0.0f));
	}
}

// A block of memory that's mapped (the lookup with size 0, at both ends: a real size makes it fail).
static bool readable(const void *p, int n) {
	return obj(p) && sceKernelFindMemBlockByAddr(p, 0) >= 0 && sceKernelFindMemBlockByAddr((const char *)p + n - 1, 0) >= 0;
}

// ---- m_hideImage (0.17g): the page picture made see-through, so the wave layer shows behind it ----
// 0.17f probe: the picture on screen is the page scroller's draw object 0 at +0xC4, an 8-bit
// (ImageMode 22) 960x512 Surface with a 256-colour palette (SurfaceCLUT: +0x1C entries, +0x24 the
// RGBA palette). When it changes (SceShell loads each page's picture as you arrive), it belongs to
// the page shown then. For a page that hides its picture, the palette's alpha goes to 0 (the 256
// alphas are kept and put back if the page stops hiding it, e.g. another wave is picked). The
// file is never touched, a Gallery photo or another picked background is not the theme's
// picture (vta_page_hides_image says no), and the outgoing picture of a cross-fade keeps what it
// had. Where the Surface keeps its palette object is learnt from one of our own (clut_off).
#define PIC_OBJ_OFF 0xC4
static int clut_off = -1;
static bool mapped(const void *p, int n) {
	uintptr_t v = (uintptr_t)p;
	return v >= 0x60000000u && v < 0xF0000000u && !(v & 3) && sceKernelFindMemBlockByAddr(p, 0) >= 0 &&
	       sceKernelFindMemBlockByAddr((const char *)p + n - 1, 0) >= 0;
}
static void learn_clut_off(void) {
	static int tried;
	if (clut_off >= 0 || tried)
		return;
	tried = 1;
	graph::SurfacePool *pool = topmenu_pool();
	void *s = pool ? paf_new(SURFACE_ALLOC) : NULL, *c = s ? paf_new(CLUT_ALLOC) : NULL;
	if (!obj(s) || !obj(c)) {
		return;
	}
	sceClibMemset(s, 0, SURFACE_ALLOC);
	sceClibMemset(c, 0, CLUT_ALLOC);
	paf_surface_ctor(s, pool, 16, 16, ImageMode_index8, ImageOrder_Linear, 1, 1, false);
	paf_clut_ctor(c, pool, ImageMode_RGBA8888, 256);
	if (*(void **)((char *)c + 0x24)) {
		SurfaceRef ref = {c};
		paf_surface_attach_clut(s, &ref);
		for (int i = 1; i < SURFACE_ALLOC / 4; i++)
			if (((void **)s)[i] == c) {
				clut_off = i * 4;
				break;
			}
	}
	paf_surface_release(s); /* the picture goes, and its palette with it */
}
static struct {
	void *s, *pal;
	unsigned char a[256];
} pic_saved[4];
extern "C" void vta_picture_tick(int (*hides)(int), void *ref) {
	static void *last_s;
	static int s_page;
	ui::Scene *scene = vta_home_scene();
	ui::Widget *sv = scene ? vta_find_id(scene, SCROLL_VIEW, 0) : NULL;
	graph::DrawObj *d = sv ? draw_obj(sv, 0) : NULL;
	if (!d || !readable(d, PIC_OBJ_OFF + 4) || !obj(ref))
		return;
	void *s = *(void **)((char *)d + PIC_OBJ_OFF);
	if (!readable(s, 0x60) || *(const uint32_t *)s != *(const uint32_t *)ref || ((const uint32_t *)s)[1] != 22)
		return;
	learn_clut_off();
	if (clut_off < 0)
		return;
	void *c = *(void **)((char *)s + clut_off);
	if (!readable(c, 0x28) || *(const short *)((char *)c + 0x1C) != 256)
		return;
	unsigned char *pal = *(unsigned char **)((char *)c + 0x24);
	if (!mapped(pal, 1024))
		return;
	/* SceShell loads each page's picture into the SAME Surface and palette (0.17g: one palette
	 * address for every page), so a new picture is seen by its colours (RGB only: our alpha
	 * edits don't change it), and belongs to the page shown when they change */
	uint32_t sig = 2166136261u;
	for (int i = 0; i < 256; i++)
		sig = (sig ^ (*(const uint32_t *)(pal + i * 4) & 0x00FFFFFFu)) * 16777619u;
	static uint32_t last_sig;
	if (s != last_s || sig != last_sig) {
		last_s = s;
		last_sig = sig;
		s_page = vta_current_page();
	}
	int want = s_page > 0 && hides(s_page);
	int k = -1;
	for (int i = 0; i < 4; i++)
		if (pic_saved[i].s == s)
			k = i;
	if (!want && k < 0)
		return;
	if (k >= 0 && pic_saved[k].pal != pal) { /* another palette: not ours */
		pic_saved[k].s = NULL;
		k = -1;
	}
	if (k >= 0) {
		/* ours: still hidden? (a new picture at the same address has its alphas back) */
		int any = 0;
		for (int i = 0; i < 256; i++)
			any |= pal[i * 4 + 3];
		if (any) {
			pic_saved[k].s = NULL;
			k = -1;
		}
	}
	if (want && k < 0) {
		static int n;
		k = n++ & 3;
		pic_saved[k].s = s;
		pic_saved[k].pal = pal;
		for (int i = 0; i < 256; i++) {
			pic_saved[k].a[i] = pal[i * 4 + 3];
			pal[i * 4 + 3] = 0;
		}
	} else if (!want && k >= 0) {
		for (int i = 0; i < 256; i++)
			pal[i * 4 + 3] = pic_saved[k].a[i];
		pic_saved[k].s = NULL;
	}
}

// Puts sub-layer `sub` of a wave layer above the other one (the old page's under the new page's,
// so the new one always fades in over it). Both made first. 1 if it moved.
extern "C" int vta_fx_bg_raise(int kind, int sub) {
	ui::Widget *a = (ui::Widget *)vta_fx_bg_layer(kind, sub, 1), *b = (ui::Widget *)vta_fx_bg_layer(kind, 1 - sub, 1);
	if (!a || !b)
		return 0;
	ui::Widget *root = (ui::Widget *)vta_widget_parent(a);
	if (!obj(root))
		return 0;
	int ia = -1, ib = -1, n = root->GetChildrenNum();
	for (int i = 0; i < n; i++) {
		if (root->GetChild(i) == a)
			ia = i;
		if (root->GetChild(i) == b)
			ib = i;
	}
	if (ia < 0 || ib < 0 || ia > ib)
		return 0;
	paf_widget_set_behind_now(b, a);
	return 1;
}

// The draw order of a wave layer's two sub-layers: the sub-layer's index in its root (made if
// missing, so the answer holds once both exist), -1 if there is no home scene.
extern "C" int vta_fx_bg_order(int kind, int sub) {
	if (!vta_fx_bg_layer(kind, 0, 1) || !vta_fx_bg_layer(kind, 1, 1))
		return -1;
	ui::Scene *scene = vta_home_scene();
	ui::Widget *root = vta_child_id(scene, kind == 1 ? FXL_BG_ROOT : FXL_BG_UNDER);
	ui::Widget *layer = root ? vta_child_id(root, FXL_BG_SUB + 16 * kind + sub) : NULL;
	if (!layer)
		return -1;
	int n = root->GetChildrenNum();
	for (int i = 0; i < n; i++)
		if (root->GetChild(i) == layer)
			return i;
	return -1;
}

// m_hideImage: a black full-screen plane just before a front-of-image sub-layer (in the wave
// layer's root, NOT inside the sub-layer: sprites are found there by child index), so the page
// image is covered and the page's wave, sky and effects show instead. Coloured like the sprites:
// a small white picture tinted black (alpha = the sub-layer's fade; 0 = hidden). Made on first
// use, in the background pass once its picture is on.
#define FXL_COVER_ID 0x56544243 // "VTBC" + sub, made up
#define COVER_TEX 8
static void *cover_tex;
static uint32_t cover_px[COVER_TEX * COVER_TEX];
extern "C" void vta_fx_bg_cover(int sub, float alpha) {
	ui::Scene *scene = vta_home_scene();
	if (!widget(scene) || sub < 0 || sub > 1)
		return;
	ui::Widget *root = vta_child_id(scene, FXL_BG_ROOT);
	ui::Widget *layer = root ? vta_child_id(root, FXL_BG_SUB + 16 + sub) : NULL;
	if (!layer)
		return;
	ui::Widget *c = vta_child_id(root, FXL_COVER_ID + sub);
	if (!c) {
		if (alpha <= 0.0f)
			return;
		if (!cover_tex) {
			for (int i = 0; i < COVER_TEX * COVER_TEX; i++)
				cover_px[i] = 0xFFFFFFFFu;
			void *t = vta_tex_create(COVER_TEX, COVER_TEX, NULL);
			if (t && vta_tex_copy(t, cover_px, COVER_TEX) >= 0)
				cover_tex = t;
			if (!cover_tex)
				return;
		}
		c = fx_plane(root, FXL_COVER_ID + sub, 0.0f);
		if (!c)
			return;
		c->SetColor(math::v4(0.0f, 0.0f, 0.0f, 0.0f));
		c->SetSize(math::v4(1100.0f, 700.0f, 0.0f, 0.0f)); // past every screen edge
		SurfaceRef ref = {cover_tex};
		paf_plane_set_texture(c, &ref, 0, 0);
		paf_widget_set_behind_now(c, layer); // drawn just before its sub-layer's effects
		vta_paf_widget_bg_pass(c, 1);
	}
	float a = alpha < 0.0f ? 0.0f : alpha > 1.0f ? 1.0f : alpha;
	static float last[2] = {-1.0f, -1.0f};
	if (last[sub] - a > 0.004f || a - last[sub] > 0.004f) {
		c->SetColor(math::v4(0.0f, 0.0f, 0.0f, a));
		last[sub] = a;
	}
}

// Leaving an m_hideImage page: the next page's picture, drawn by us over everything in the
// front-of-image layer (made after both sub-layers, so it is the root's last child) while the
// Vita's own cross-fade runs under the black cover. tex NULL / alpha 0 hides it.
#define FXL_NEXT_ID 0x5654424E // "VTBN", made up
extern "C" void vta_fx_bg_next(void *tex, int w, int h, float alpha) {
	ui::Scene *scene = vta_home_scene();
	if (!widget(scene))
		return;
	ui::Widget *root = vta_child_id(scene, FXL_BG_ROOT);
	if (!root)
		return;
	static void *last_tex;
	static float last_a = -1.0f;
	ui::Widget *c = vta_child_id(root, FXL_NEXT_ID);
	if (!c) {
		if (!tex || alpha <= 0.0f || !vta_fx_bg_layer(1, 0, 1) || !vta_fx_bg_layer(1, 1, 1))
			return;
		c = fx_plane(root, FXL_NEXT_ID, 16.0f);
		if (!c)
			return;
		c->SetColor(math::v4(1.0f, 1.0f, 1.0f, 0.0f));
		SurfaceRef ref = {tex};
		paf_plane_set_texture(c, &ref, 0, 0);
		vta_paf_widget_bg_pass(c, 1);
		// where SceShell shows a page picture: 960x512 under the 32 px status bar (centre y 288)
		c->SetPos(math::v4(0.0f, 0.0f, 0.0f, 0.0f));
		last_tex = tex;
		last_a = 0.0f;
	}
	if (w > 0 && h > 0)
		c->SetSize(math::v4((float)w, (float)h, 0.0f, 0.0f));
	if (tex && tex != last_tex) {
		SurfaceRef ref = {tex};
		paf_plane_set_texture(c, &ref, 0, 0);
		last_tex = tex;
	}
	float a = alpha < 0.0f ? 0.0f : alpha > 1.0f ? 1.0f : alpha;
	if (last_a - a > 0.004f || a - last_a > 0.004f) {
		c->SetColor(math::v4(1.0f, 1.0f, 1.0f, a));
		last_a = a;
	}
}

// System icons: iconload.c (given to the shell at load time; 0.20g's pixel patching here swapped
// icons around as the shell recycles its pictures, so it is gone).
