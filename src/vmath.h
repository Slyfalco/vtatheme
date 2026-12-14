/* vtatheme: small maths shared by every file (no libm in the plugin). */
#ifndef VMATH_H
#define VMATH_H

static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float clamp01(float v) { return clampf(v, 0.0f, 1.0f); }
static inline float absf(float v) { return v < 0 ? -v : v; }
/* square root (x >= 0): one VFP instruction on the Vita (no libm there) */
#if defined(__arm__)
static inline float vsqrtf(float x) {
	float r;
	__asm__("vsqrt.f32 %0, %1" : "=t"(r) : "t"(x));
	return r;
}
#else
#include <math.h>
static inline float vsqrtf(float x) { return sqrtf(x); }
#endif
static inline unsigned be16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }
static inline unsigned be32(const unsigned char *p) {
	return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

#ifdef __cplusplus
extern "C" {
#endif
float vta_sinf(float x); /* any x; error under 1e-5 */
float vta_cosf(float x);
#ifdef __cplusplus
}
#endif

#endif
