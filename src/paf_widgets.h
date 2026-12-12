// vtatheme: what page.cpp and anim.cpp share about Paf's widget tree. The lookups are defined
// once, in page.cpp. Every pointer read from the tree is checked before use.
#ifndef PAF_WIDGETS_H
#define PAF_WIDGETS_H

#include <limits>             // paf's vector uses std::numeric_limits
#include <psp2/kernel/clib.h> // paf's headers use sceClibPrintf

#define private public
#define protected public
#include <paf.h>
#undef private
#undef protected

#include <stdint.h>

using namespace paf;

#define HOME_SCENE  0x5E9535B3 // topmenu_plugin's home screen
#define SCROLL_VIEW 0x0E61B084 // holds the plane the pages sit on
#define MAX_SCENES  64

// A pointer into the shell's heap or code (word aligned).
static inline bool obj(const void *p) {
	uintptr_t v = (uintptr_t)p;
	return v >= 0x80000000u && v < 0xF0000000u && (v & 3) == 0;
}
static inline bool has_vtable(const void *w) { return obj(*(const uint32_t *const *)w); }
static inline bool widget(const void *w) { return obj(w) && has_vtable(w); }
static inline uint32_t id_of(ui::Widget *w) { return w->GetName().GetIDHash(); }

// A plugin's scenes (in draw order) and how many; NULL if the plugin or its list looks wrong.
DrawOrderElement *vta_plugin_scene_list(const char *plugin, uint32_t *count);
ui::Scene *vta_home_scene(void);
// The first widget named id in w's tree (w itself included), at most 8 levels down.
ui::Widget *vta_find_id(ui::Widget *w, uint32_t id, int depth);
// A direct child of p named id.
ui::Widget *vta_child_id(ui::Widget *p, uint32_t id);

#endif
