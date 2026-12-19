#ifndef STAR_TREK_DRIVERS_VESA_H
#define STAR_TREK_DRIVERS_VESA_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t *addr;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint8_t  bpp;
    bool     initialized;
} vesa_fb_t;

bool vesa_init(uint64_t addr, uint32_t width, uint32_t height, uint32_t pitch, uint8_t bpp);
const vesa_fb_t *vesa_get_fb(void);

void vesa_put_pixel(uint32_t x, uint32_t y, uint32_t rgb);
void vesa_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
void vesa_draw_rect_outline(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
void vesa_draw_hline(uint32_t x, uint32_t y, uint32_t w, uint32_t rgb);
void vesa_draw_vline(uint32_t x, uint32_t y, uint32_t h, uint32_t rgb);

#endif /* STAR_TREK_DRIVERS_VESA_H */
