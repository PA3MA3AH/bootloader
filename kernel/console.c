#include "console.h"
#include "font.h"
#include "kheap.h"
#include "../common/rotation.h"

/* What is on screen, kept in ordinary RAM so that scrolling and rotation
 * never have to read video memory. */
#define EARLY_CELLS 16384

typedef struct {
    uint32_t fg;    /* glyph in the top byte, RGB below */
    uint32_t bg;
} CELL;

static CELL early[EARLY_CELLS];
static CELL *cells;
static uint32_t capacity;

static CELL blank(CONSOLE *con) {
    return (CELL){ (uint32_t)' ' << 24, con->bg_color };
}

static void draw_cell(CONSOLE *con, uint32_t cx, uint32_t cy) {
    if (con->deferred) return;
    CELL cell = cells[cy * con->cols + cx];
    fb_draw_glyph(&con->fb, con->origin_x + cx * con->cell_w,
                  con->origin_y + cy * con->cell_h, font8x16[cell.fg >> 24],
                  con->cell_w, con->cell_h, cell.fg & 0xFFFFFF, cell.bg);
}

static void set_cell(CONSOLE *con, uint32_t cx, uint32_t cy, char c) {
    unsigned char glyph = (unsigned char)c < 128 ? (unsigned char)c : '?';
    if (!con->fb.base || cx >= con->cols || cy >= con->rows) return;
    CELL next = glyph == ' ' ? blank(con) :
        (CELL){ (uint32_t)glyph << 24 | (con->fg_color & 0xFFFFFF), con->bg_color };
    CELL *old = &cells[cy * con->cols + cx];
    if (old->fg == next.fg && old->bg == next.bg) return;
    *old = next;
    draw_cell(con, cx, cy);
}

static void reset_cells(CONSOLE *con) {
    for (uint32_t i = 0; i < con->rows * con->cols; i++) cells[i] = blank(con);
}

static void scroll_if_needed(CONSOLE *con) {
    if (con->cursor_y < con->rows) {
        return;
    }

    /* Redraw only the cells whose contents actually change. */
    for (uint32_t y = 0; y < con->rows; y++) {
        for (uint32_t x = 0; x < con->cols; x++) {
            uint32_t i = y * con->cols + x;
            CELL next = y + 1 < con->rows ? cells[i + con->cols] : blank(con);
            CELL old = cells[i];
            if (old.fg == next.fg && old.bg == next.bg) continue;
            cells[i] = next;
            draw_cell(con, x, y);
        }
    }

    con->cursor_y = con->rows - 1;
}

static void geometry(CONSOLE *con) {
    con->cols = (con->fb.logical_w - 16) / FONT_WIDTH;
    con->rows = (con->fb.logical_h - 16) / FONT_HEIGHT;
    if (con->cols > 512) con->cols = 512;
    if (con->rows > capacity / con->cols) con->rows = capacity / con->cols;
}

/* Preserve the cursor line on a smaller grid. Move overlapping rows in
 * the correct direction and discard only text outside the new rectangle. */
int console_rotate(CONSOLE *con, uint32_t angle) {
    if (angle == ROTATE_TOGGLE) angle = con->fb.angle == 180 ? 0 : 180;
    if (!con->fb.base || !fb_rotate(&con->fb, angle)) return 0;
    uint32_t cols = con->cols, rows = con->rows;
    geometry(con);
    uint32_t skip = con->cursor_y >= con->rows ? con->cursor_y + 1 - con->rows : 0;
    if (skip) {
        rows -= skip;
        for (unsigned i = 0; i < rows * cols; ++i) cells[i] = cells[skip * cols + i];
        con->cursor_y -= skip;
    }
    if (con->cursor_x >= con->cols) con->cursor_x = con->cols - 1;
    if (rows > con->rows) rows = con->rows;
    if (cols < con->cols) {
        for (unsigned y = rows; y-- > 0;)
            for (unsigned x = con->cols; x-- > 0;)
                cells[y*con->cols+x] = x < cols ? cells[y*cols+x] : blank(con);
    } else if (cols > con->cols) {
        for (unsigned y = 0; y < rows; ++y)
            for (unsigned x = 0; x < con->cols; ++x)
                cells[y*con->cols+x] = cells[y*cols+x];
    }
    for (unsigned i = rows * con->cols; i < con->rows * con->cols; ++i) cells[i] = blank(con);
    con->deferred = 1;
    console_flush(con);
    return 1;
}

void console_flush(CONSOLE *con) {
    if (!con->deferred) return;
    con->deferred = 0;
    fb_clear(&con->fb, con->bg_color);
    for (unsigned y = 0; y < con->rows; ++y)
        for (unsigned x = 0; x < con->cols; ++x) {
            CELL c = cells[y*con->cols+x];
            if (c.fg != blank(con).fg || c.bg != con->bg_color) draw_cell(con,x,y);
        }
}

void console_expand(CONSOLE *con) {
    uint32_t need = (uint64_t)con->fb.width * con->fb.height / (FONT_WIDTH * FONT_HEIGHT);
    if (!con->fb.base || need <= capacity || need > 262144) return;
    CELL *larger = kmalloc(need * sizeof(*cells));
    if (!larger) return;
    for (unsigned i = 0; i < need; ++i)
        larger[i] = i < con->cols * con->rows ? cells[i] : blank(con);
    cells = larger;
    capacity = need;
    geometry(con);
}

static void write_signed(CONSOLE *con, int64_t value) {
    if (value < 0) {
        console_putchar(con, '-');
        console_write_udec(con, (uint64_t)(-value));
        return;
    }

    console_write_udec(con, (uint64_t)value);
}

void console_init(CONSOLE *con, BOOT_INFO *boot_info, uint32_t fg, uint32_t bg) {
    fb_init(&con->fb, boot_info);
    con->deferred = 0;

    con->fg_color = fg;
    con->bg_color = bg;

    con->cursor_x = 0;
    con->cursor_y = 0;

    con->cell_w = FONT_WIDTH;
    con->cell_h = FONT_HEIGHT;

    con->origin_x = 8;
    con->origin_y = 8;

    cells = early;
    capacity = EARLY_CELLS;
    con->cols = con->rows = 1;
    if (con->fb.base) geometry(con);
    reset_cells(con);
}

void console_clear(CONSOLE *con) {
    if (!con->deferred) fb_clear(&con->fb, con->bg_color);
    reset_cells(con);
    con->cursor_x = 0;
    con->cursor_y = 0;
}

void console_set_colors(CONSOLE *con, uint32_t fg, uint32_t bg) {
    con->fg_color = fg;
    con->bg_color = bg;
}

void console_backspace(CONSOLE *con) {
    if (con->cursor_x == 0) {
        if (con->cursor_y == 0) {
            return;
        }
        con->cursor_y--;
        con->cursor_x = con->cols - 1;
    } else {
        con->cursor_x--;
    }

    set_cell(con, con->cursor_x, con->cursor_y, ' ');
}

void console_putchar(CONSOLE *con, char c) {
    if (!con->fb.base) return;
    if (c == '\n') {
        con->cursor_x = 0;
        con->cursor_y++;
        scroll_if_needed(con);
        return;
    }

    if (c == '\r') {
        con->cursor_x = 0;
        return;
    }

    if (c == '\t') {
        /* The cursor can wrap to zero before the next tab stop. */
        uint32_t spaces = 4 - con->cursor_x % 4;
        while (spaces--) {
            console_putchar(con, ' ');
        }
        return;
    }

    if (c == '\b') {
        console_backspace(con);
        return;
    }

    set_cell(con, con->cursor_x, con->cursor_y, c);

    con->cursor_x++;
    if (con->cursor_x >= con->cols) {
        con->cursor_x = 0;
        con->cursor_y++;
        scroll_if_needed(con);
    }
}

void console_write(CONSOLE *con, const char *s) {
    while (*s) {
        console_putchar(con, *s++);
    }
}

void console_write_len(CONSOLE *con, const char *s, uint32_t len) {
    uint32_t i;
    for (i = 0; i < len; i++) {
        console_putchar(con, s[i]);
    }
}

void console_write_hex(CONSOLE *con, uint64_t value) {
    static const char *hex = "0123456789ABCDEF";
    console_write(con, "0x");

    for (int i = 15; i >= 0; i--) {
        uint8_t nibble = (uint8_t)((value >> (i * 4)) & 0xF);
        console_putchar(con, hex[nibble]);
    }
}

void console_write_dec(CONSOLE *con, uint64_t value) {
    write_signed(con, (int64_t)value);
}

void console_write_udec(CONSOLE *con, uint64_t value) {
    char buf[32];
    int i = 0;

    if (value == 0) {
        console_putchar(con, '0');
        return;
    }

    while (value > 0) {
        buf[i++] = (char)('0' + (value % 10));
        value /= 10;
    }

    while (i > 0) {
        console_putchar(con, buf[--i]);
    }
}

void console_write_ptr(CONSOLE *con, const void *ptr) {
    console_write_hex(con, (uint64_t)(uintptr_t)ptr);
}

void console_vprintf(CONSOLE *con, const char *fmt, va_list args) {
    while (*fmt) {
        if (*fmt != '%') {
            console_putchar(con, *fmt++);
            continue;
        }

        fmt++;

        if (*fmt == '\0') {
            break;
        }

        switch (*fmt) {
            case '%':
                console_putchar(con, '%');
                break;

            case 'c': {
                int ch = va_arg(args, int);
                console_putchar(con, (char)ch);
                break;
            }

            case 's': {
                const char *s = va_arg(args, const char*);
                if (!s) {
                    console_write(con, "(null)");
                } else {
                    console_write(con, s);
                }
                break;
            }

            case 'd':
            case 'i': {
                int value = va_arg(args, int);
                write_signed(con, (int64_t)value);
                break;
            }

            case 'u': {
                unsigned int value = va_arg(args, unsigned int);
                console_write_udec(con, (uint64_t)value);
                break;
            }

            case 'x':
            case 'X': {
                unsigned int value = va_arg(args, unsigned int);
                console_write_hex(con, (uint64_t)value);
                break;
            }

            case 'p': {
                void *ptr = va_arg(args, void*);
                console_write_ptr(con, ptr);
                break;
            }

            default:
                console_putchar(con, '%');
                console_putchar(con, *fmt);
                break;
        }

        fmt++;
    }
}

void console_printf(CONSOLE *con, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    console_vprintf(con, fmt, args);
    va_end(args);
}
