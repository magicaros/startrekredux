#include "drivers/vesa.h"

static vesa_fb_t g_fb;

static inline uint16_t rgb888_to_rgb565(uint32_t rgb) {
    uint16_t r = (uint16_t)((rgb >> 19) & 0x1FU);
    uint16_t g = (uint16_t)((rgb >> 10) & 0x3FU);
    uint16_t b = (uint16_t)((rgb >> 3)  & 0x1FU);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

bool vesa_init(uint64_t addr, uint32_t width, uint32_t height, uint32_t pitch, uint8_t bpp) {
    if (addr == 0 || addr > 0xFFFFFFFFULL || width == 0 || height == 0 || pitch == 0) {
        g_fb.initialized = false;
        return false;
    }
    if (bpp != 32 && bpp != 24 && bpp != 16) {
        g_fb.initialized = false;
        return false;
    }

    g_fb.addr        = (uint8_t *)(uintptr_t)addr;
    g_fb.width       = width;
    g_fb.height      = height;
    g_fb.pitch       = pitch;
    g_fb.bpp         = bpp;
    g_fb.initialized = true;
    return true;
}

const vesa_fb_t *vesa_get_fb(void) {
    return &g_fb;
}

void vesa_put_pixel(uint32_t x, uint32_t y, uint32_t rgb) {
    if (!g_fb.initialized || x >= g_fb.width || y >= g_fb.height) {
        return;
    }

    if (g_fb.bpp == 32) {
        uint32_t *row = (uint32_t *)(g_fb.addr + y * g_fb.pitch);
        row[x] = rgb;
    } else if (g_fb.bpp == 24) {
        uint8_t *px = g_fb.addr + y * g_fb.pitch + x * 3U;
        px[0] = (uint8_t)(rgb & 0xFFU);
        px[1] = (uint8_t)((rgb >> 8) & 0xFFU);
        px[2] = (uint8_t)((rgb >> 16) & 0xFFU);
    } else if (g_fb.bpp == 16) {
        uint16_t *row = (uint16_t *)(g_fb.addr + y * g_fb.pitch);
        row[x] = rgb888_to_rgb565(rgb);
    }
}

void vesa_fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    if (!g_fb.initialized || w == 0 || h == 0 || x >= g_fb.width || y >= g_fb.height) {
        return;
    }

    uint32_t x_end = x + w;
    uint32_t y_end = y + h;
    if (x_end > g_fb.width) {
        x_end = g_fb.width;
    }
    if (y_end > g_fb.height) {
        y_end = g_fb.height;
    }

    if (g_fb.bpp == 32) {
        for (uint32_t py = y; py < y_end; py++) {
            uint32_t *row = (uint32_t *)(g_fb.addr + py * g_fb.pitch);
            for (uint32_t px = x; px < x_end; px++) {
                row[px] = rgb;
            }
        }
    } else if (g_fb.bpp == 16) {
        uint16_t c16 = rgb888_to_rgb565(rgb);
        for (uint32_t py = y; py < y_end; py++) {
            uint16_t *row = (uint16_t *)(g_fb.addr + py * g_fb.pitch);
            for (uint32_t px = x; px < x_end; px++) {
                row[px] = c16;
            }
        }
    } else {
        for (uint32_t py = y; py < y_end; py++) {
            for (uint32_t px = x; px < x_end; px++) {
                vesa_put_pixel(px, py, rgb);
            }
        }
    }
}

void vesa_draw_hline(uint32_t x, uint32_t y, uint32_t w, uint32_t rgb) {
    vesa_fill_rect(x, y, w, 1, rgb);
}

void vesa_draw_vline(uint32_t x, uint32_t y, uint32_t h, uint32_t rgb) {
    vesa_fill_rect(x, y, 1, h, rgb);
}

void vesa_draw_rect_outline(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    if (w == 0 || h == 0) {
        return;
    }
    vesa_draw_hline(x, y, w, rgb);
    vesa_draw_hline(x, y + h - 1, w, rgb);
    vesa_draw_vline(x, y, h, rgb);
    vesa_draw_vline(x + w - 1, y, h, rgb);
}
