#include "ui/qrview.h"

int
cobalt_qr_module_px(int size, int room, int cap)
{
   int px = size > 0 ? room / (size + 8) : 0;
   return px > cap ? cap : px;
}

void
cobalt_qr_draw(cobalt_render *r, const uint8_t *modules, int size, int module_px,
               int x, int y)
{
   const int quiet = 4 * module_px;
   const int side = size * module_px + 2 * quiet;
   const SDL_Rect paper = { x, y, side, side };
   cobalt_fill_rect(r, &paper, (SDL_Color) { 0xFF, 0xFF, 0xFF, 0xFF });
   for (int row = 0; row < size; row++) {
      for (int col = 0; col < size; col++) {
         if (modules[row * size + col]) {
            const SDL_Rect m = { x + quiet + col * module_px, y + quiet + row * module_px,
                                 module_px, module_px };
            cobalt_fill_rect(r, &m, (SDL_Color) { 0, 0, 0, 0xFF });
         }
      }
   }
}
