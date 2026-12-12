/* vtatheme: picker tile pictures drawn in RAM (tileart.c). */
#ifndef TILEART_H
#define TILEART_H

#define TILE_ART_W 64 /* shown stretched to the 160x90 tile; small: topmenu's pool is tight */
#define TILE_ART_H 32

enum { TILE_ART_WAVE = 1 }; /* later: other background kinds */

/* Draws a kind's picture (TILE_ART_W x TILE_ART_H, bytes R,G,B,A) from its values. 0 = drawn. */
int tileart_draw(int kind, const unsigned char *param, unsigned int *px);

#endif
