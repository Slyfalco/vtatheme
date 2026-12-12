/* vtatheme: sine and cosine without libm. */
#include "vmath.h"

#define PI      3.14159265f
#define TWO_PI  6.28318531f
#define HALF_PI 1.57079633f

/* Reduced to [-pi, pi], folded onto [-pi/2, pi/2], then a 9th-order polynomial. */
float vta_sinf(float x) {
	int turns = (int)(x / TWO_PI);
	x -= turns * TWO_PI;
	if (x > PI)
		x -= TWO_PI;
	else if (x < -PI)
		x += TWO_PI;
	if (x > HALF_PI)
		x = PI - x;
	else if (x < -HALF_PI)
		x = -PI - x;
	float x2 = x * x;
	return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}

float vta_cosf(float x) {
	return vta_sinf(x + HALF_PI);
}
