#pragma once

/* Drawing a QR module matrix from wolfram/qr.h. */

#include "ui/render.h"

#include <stdint.h>

/* Largest whole-pixel module that fits `room` pixels with the four-module quiet
 * zone, at most `cap`; 0 when even one pixel per module does not fit. */
int cobalt_qr_module_px(int size, int room, int cap);

/* Dark on white, quiet zone included: the side is (size + 8) * module_px. */
void cobalt_qr_draw(cobalt_render *r, const uint8_t *modules, int size,
                    int module_px, int x, int y);
