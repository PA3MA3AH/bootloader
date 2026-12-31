#include "framebuffer.h"

#ifndef CFOS_ROTATE180
#define CFOS_ROTATE180 0
#endif

int fb_rotate(FRAMEBUFFER *fb, uint32_t angle) {
    uint32_t w = fb->width, h = fb->height;
    switch (angle) {
        case 360: angle = 0; break;
        case 0: case 180: break;
        case 90: case 270: w = fb->height; h = fb->width; break;
        case 240:
            /* Inscribe a square: side * (|cos| + |sin|) <= min(w,h). */
            w = h = (w < h ? w : h) * 1024 / 1399;
            break;
        default: return 0;
    }
    if (w < 24 || h < 32) return 0;
    fb->angle = angle;
    fb->logical_w = w;
    fb->logical_h = h;
    return 1;
}

void fb_init(FRAMEBUFFER *fb, BOOT_INFO *boot_info) {
    fb->base   = (uint32_t*)(uintptr_t)boot_info->framebuffer_base;
    fb->size   = boot_info->framebuffer_size;
    fb->width  = boot_info->framebuffer_width;
    fb->height = boot_info->framebuffer_height;
    fb->pitch  = boot_info->framebuffer_pixels_per_scanline;
    fb->format = boot_info->framebuffer_format;
    fb->angle = fb->logical_w = fb->logical_h = 0;
    if (fb->pitch < fb->width || fb->width > 65535 || fb->height > 65535 ||
        (uint64_t)fb->pitch * fb->height > fb->size / 4 ||
        !fb_rotate(fb, CFOS_ROTATE180 ? 180 : 0)) fb->base = 0;
}

/* Q16 fixed point, clockwise in display coordinates. */
static void project(FRAMEBUFFER *fb, int x, int y, int *px, int *py) {
    int u = x - (int)fb->logical_w / 2, v = y - (int)fb->logical_h / 2;
    *px = (int)fb->width / 2 + ((-32768LL*u + 56756LL*v) >> 16);
    *py = (int)fb->height / 2 + ((-56756LL*u - 32768LL*v) >> 16);
}

void fb_put_pixel(FRAMEBUFFER *fb, uint32_t x, uint32_t y, uint32_t color) {
    if (!fb || !fb->base) {
        return;
    }

    if (x >= fb->logical_w || y >= fb->logical_h) return;
    uint32_t u = x, v = y;
    switch (fb->angle) {
        case 90: u = fb->width - 1 - y; v = x; break;
        case 180: u = fb->width - 1 - x; v = fb->height - 1 - y; break;
        case 270: u = y; v = fb->height - 1 - x; break;
        case 240: {
            int px, py;
            project(fb,x,y,&px,&py);
            u = px; v = py; break;
        }
    }
    if (u < fb->width && v < fb->height) fb->base[(uint64_t)v * fb->pitch + u] = color;
}

/* Write-only: reading video memory is extremely slow on real hardware. */
void fb_draw_glyph(FRAMEBUFFER *fb, uint32_t x, uint32_t y, const uint8_t *rows,
                   uint32_t width, uint32_t height, uint32_t fg, uint32_t bg) {
    if (!fb || !fb->base || width != 8 || height != 16 ||
        x > fb->logical_w - width || y > fb->logical_h - height) return;
    if (fb->angle == 240) {
        /* Inverse sampling avoids holes and overwriting adjacent glyphs. */
        int cx, cy;
        project(fb,x+4,y+8,&cx,&cy);
        for (int j = cy-10; j <= cy+10; ++j) {
            if ((unsigned)j >= fb->height) continue;
            for (int i = cx-10; i <= cx+10; ++i) {
                if ((unsigned)i >= fb->width) continue;
                int u = i - (int)fb->width/2, v = j - (int)fb->height/2;
                unsigned dx = fb->logical_w/2 + ((-32768LL*u - 56756LL*v) >> 16) - x;
                unsigned dy = fb->logical_h/2 + ((56756LL*u - 32768LL*v) >> 16) - y;
                if (dx < 8 && dy < 16)
                    fb->base[(uint64_t)j*fb->pitch+i] = (rows[dy] & (128u >> dx)) ? fg : bg;
            }
        }
        return;
    }
    if (fb->angle == 90 || fb->angle == 270) {
        int right = fb->angle == 90;
        for (unsigned i = 0; i < 8; ++i) {
            uint32_t line = right ? x+i : fb->height-1-x-i;
            uint32_t *dst = fb->base + (uint64_t)line*fb->pitch + (right ? fb->width-y-16 : y);
            for (unsigned j = 0; j < 16; ++j)
                dst[j] = (rows[right ? 15-j : j] & (128u >> i)) ? fg : bg;
        }
        return;
    }
    int rotated = fb->angle == 180;
    for (uint32_t yy = 0; yy < height; yy++) {
        uint32_t line = rotated ? fb->height - 1 - (y + yy) : y + yy;
        uint32_t *dst = fb->base + (uint64_t)line * fb->pitch +
                        (rotated ? fb->width - width - x : x);
        for (uint32_t xx = 0; xx < width; xx++) {
            dst[xx] = (rows[yy] & (rotated ? 1u << xx : 0x80u >> xx)) ? fg : bg;
        }
    }
}

void fb_clear(FRAMEBUFFER *fb, uint32_t color) {
    if (!fb || !fb->base) {
        return;
    }

    for (uint32_t y = 0; y < fb->height; y++) {
        for (uint32_t x = 0; x < fb->width; x++) {
            fb->base[(uint64_t)y * fb->pitch + x] = color;
        }
    }
}

void fb_fill_rect(FRAMEBUFFER *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (!fb || !fb->base) {
        return;
    }

    for (uint32_t yy = 0; yy < h; yy++) {
        for (uint32_t xx = 0; xx < w; xx++) {
            fb_put_pixel(fb, x + xx, y + yy, color);
        }
    }
}
