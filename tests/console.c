#include "../kernel/console.h"
#include "../common/rotation.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

void *kmalloc(size_t n) { return malloc(n); }
enum { W = 192, H = 128, PITCH = W + 13 };
static uint32_t buf[H*PITCH], original[H*PITCH];

int main(void) {
    CONSOLE con;
    BOOT_INFO info = {.framebuffer_base = (uintptr_t)buf, .framebuffer_size = sizeof(buf),
        .framebuffer_width=W, .framebuffer_height=H, .framebuffer_pixels_per_scanline=PITCH};
    memset(buf,0x55,sizeof(buf));
    console_init(&con,&info,0xffffee,0);
    console_clear(&con);
    console_write(&con,"ABCDE\nabcde\bX");
    memcpy(original,buf,sizeof(buf));
    assert(console_rotate(&con,ROTATE_TOGGLE) && con.fb.angle == 180);
    for (unsigned y=0;y<H;y++)
        for (unsigned x=0;x<W;x++)
            assert(buf[(H-1-y)*PITCH+W-1-x] == original[y*PITCH+x]);
    assert(console_rotate(&con,ROTATE_TOGGLE) && !memcmp(original,buf,sizeof(buf)));
    assert(console_rotate(&con,90) && con.cols == 14 && con.rows == 11);
    for (unsigned y=0;y<40;y++)
        for (unsigned x=0;x<48;x++)
            assert(buf[x*PITCH+W-1-y] == original[y*PITCH+x]);
    assert(console_rotate(&con,270));
    for (unsigned y=0;y<40;y++)
        for (unsigned x=0;x<48;x++)
            assert(buf[(H-1-x)*PITCH+y] == original[y*PITCH+x]);
    assert(console_rotate(&con,360) && !memcmp(original,buf,sizeof(buf)));
    assert(!console_rotate(&con,400) && !memcmp(original,buf,sizeof(buf)));
    for (unsigned i=0;i<200;++i) {
        static const unsigned angles[] = {270,180,90,240,0};
        assert(console_rotate(&con,angles[i%5]));
        console_write(&con,"Some scrolling text...\nA\nB\nC\nD\nE\nF\nG\nH\nI\n");
        assert(con.cursor_x<con.cols && con.cursor_y<con.rows);
    }
    for (unsigned y=0;y<H;y++)
        for (unsigned x=W;x<PITCH;x++) assert(buf[y*PITCH+x] == 0x55555555);
    unsigned n;
    assert(parse_rotation("180",&n) && n==180 && !parse_rotation("240abc",&n));
    assert(!parse_rotation("-90",&n) && !parse_rotation("90 0",&n));
    puts("PASS: framebuffer rotation, glyphs, scroll, cursor, angle validation and pitch");
}
