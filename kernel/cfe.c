#include "cfe.h"
#ifndef CFOS_USER
#include "console.h"
#include "fat32.h"
#include "storage.h"
#include "kheap.h"
#endif
#include "keyboard.h"
#include <stdint.h>

/* Forward declaration — string compare helper used throughout */
static int cfe_str_eq(const char *a, const char *b);

/* --------------------------------------------------------------------------
 * CFE — CFOS Editor
 *
 * Shared editor core for cfe.elf and the host FAT32 regression suite.
 *
 * Usage:  cfe <part> <file> [-kbp-vim]
 *
 * CFE style (default):
 *   Alt+key  → opens mini-command prompt (sq, fq, f, w…)
 *   Ctrl+S   → save
 *   Ctrl+X   → quit (confirm with Ctrl+Q to discard unsaved changes)
 *   Enter    → execute typed command
 *   Escape   → cancel current mode
 *
 * VIM style (-kbp-vim):
 *   Escape   → normal mode (arrows navigate, no text insertion)
 *   i        → insert/write mode
 *   :wq      → save & quit
 *   :q!      → force quit
 *   /        → find mode
 *   n        → next match
 * -------------------------------------------------------------------------- */

#define CFE_MAX_LINES     1024
#define CFE_MAX_LINE_LEN  (64 * 1024) /* bytes excluding terminator and EOL */
#define CFE_CMD_BUF_LEN   128
#define CFE_FIND_LEN      256

typedef enum {
    CFE_MODE_WRITE,   /* inserting text (default in CFE style)       */
    CFE_MODE_CMD,     /* typing a command shortcut after Alt prefix   */
    CFE_MODE_FIND,    /* typing find pattern                          */
    CFE_MODE_REPLACE, /* typing replace text after find               */
    CFE_MODE_NORMAL,  /* vim normal mode (navigation only)            */
    CFE_MODE_VISUAL,  /* vim visual mode (selection — stub)           */
    CFE_MODE_COLON,   /* vim :command line                            */
} CFE_MODE;

typedef struct {
    char *data;
    int len;
    int capacity;
    int crlf; /* Separator before the next line. Last line has no separator. */
} CFE_LINE;

static CONSOLE *g_con;
static PARTITION_INFO *g_part;

static CFE_LINE g_lines[CFE_MAX_LINES];
static int g_line_count;

static int g_cursor_line;
static int g_cursor_col;
static int g_scroll_top;
static int g_top_col;
static int g_dirty;
static int g_new_file;
static int g_confirm_quit;
static char g_filename[FAT32_NAME_MAX];

static CFE_MODE g_mode;
static CFE_CONFIG g_cfg;

static char g_cmd_buf[CFE_CMD_BUF_LEN];
static int g_cmd_pos;
/* removed: g_alt_was_pressed — Alt detection (now unused) */

static char g_find_pattern[CFE_FIND_LEN];
static int g_find_len;
static int g_find_active;

static char g_replace_text[CFE_FIND_LEN];
static int g_replace_len;

static char g_status_msg[256];
static int g_running;

/* removed: g_prev_modifiers, g_alt_was_pressed — Alt detection (now unused) */

/* --------------------------------------------------------------------------
 * Line helpers
 * -------------------------------------------------------------------------- */

static void cfe_free_all(void) {
    while (g_line_count) {
        CFE_LINE *line = &g_lines[--g_line_count];
        kfree(line->data);
        *line = (CFE_LINE){0};
    }
}

static void cfe_set_status(const char *msg) {
    int i = 0;
    while (msg[i] && i < 254) { g_status_msg[i] = msg[i]; i++; }
    g_status_msg[i] = '\0';
}

static int cfe_reserve(CFE_LINE *line, int len) {
    if (len > CFE_MAX_LINE_LEN) {
        cfe_set_status("Line exceeds 65536 bytes");
        return 0;
    }
    if (len < line->capacity) return 1;
    int capacity = line->capacity ? line->capacity : 32;
    while (capacity <= len) capacity *= 2;
    if (capacity > CFE_MAX_LINE_LEN + 1) capacity = CFE_MAX_LINE_LEN + 1;
    char *data = krealloc(line->data, capacity);
    if (!data) {
        cfe_set_status("Out of memory");
        return 0;
    }
    line->data = data;
    line->capacity = capacity;
    return 1;
}

/* --------------------------------------------------------------------------
 * File I/O
 * -------------------------------------------------------------------------- */

static int cfe_load_file(void) {
#ifndef CFOS_USER
    STORAGE_GUARD(0);
    FAT32_FS fs;
    FAT32_DIR_ENTRY file;
#endif
    uint8_t *buf = NULL;
    uint32_t size = 0;
    cfe_free_all();
    g_dirty = g_new_file = g_confirm_quit = 0;
    cfe_set_status("");
#ifdef CFOS_USER
    if (!load_text(g_filename, &buf, &size, &g_new_file)) {
        cfe_set_status("Cannot read file (limit 4 MiB)");
        return 0;
    }
    if (g_new_file) cfe_set_status("[New File]");
#else
    if (!fat32_mount(g_part, &fs)) {
        cfe_set_status("Cannot mount FAT32");
        return 0;
    }
    if (!fat32_lookup_ex(&fs, g_filename, &file, &g_new_file)) {
        if (!g_new_file) {
            cfe_set_status("Cannot look up file or parent directory");
            return 0;
        }
        cfe_set_status("[New File]");
    } else {
        if (file.is_dir || file.size > CFE_MAX_LINES * (CFE_MAX_LINE_LEN + 2)) {
            cfe_set_status(file.is_dir ? "Path is a directory" : "File too large");
            return 0;
        }
        size = file.size;
        if (size) {
            buf = kmalloc(size);
            if (!buf) {
                cfe_set_status("Out of memory");
                return 0;
            }
            if (fat32_read_at(&fs, &file, buf, 0, size) != size) {
                cfe_set_status("Cannot read entire file");
                goto fail;
            }
        }
    }

#endif
    /* A final newline is represented by an empty last line. */
    uint32_t start = 0;
    for (uint32_t i = 0; i <= size; ++i) {
        if (i < size && buf[i] != '\n') continue;
        if (g_line_count == CFE_MAX_LINES) {
            cfe_set_status("File exceeds 1024 lines");
            goto fail;
        }
        CFE_LINE *line = &g_lines[g_line_count];
        int crlf = i < size && i > start && buf[i - 1] == '\r';
        int len = (int)(i - start) - crlf;
        if (!cfe_reserve(line, len)) goto fail;
        for (int j = 0; j < len; ++j) line->data[j] = (char)buf[start + j];
        line->data[len] = '\0';
        line->len = len;
        line->crlf = crlf;
        ++g_line_count;
        start = i + 1;
    }
    kfree(buf);
    return 1;
fail:
    kfree(buf);
    cfe_free_all();
    return 0;
}

static int cfe_save_file(void) {
#ifndef CFOS_USER
    STORAGE_GUARD(0);
#endif
    if (!g_line_count) return 0;
    if (!g_dirty && !g_new_file) {
        cfe_set_status("No changes");
        return 1;
    }
    int total = 0;
    for (int i = 0; i < g_line_count; i++)
        total += g_lines[i].len + (i + 1 < g_line_count ? 1 + g_lines[i].crlf : 0);
    char *buf = kmalloc(total ? total : 1);
    if (!buf) {
        cfe_set_status("Out of memory!");
        return 0;
    }

    int pos = 0;
    for (int i = 0; i < g_line_count; i++) {
        for (int j = 0; j < g_lines[i].len; j++)
            buf[pos++] = g_lines[i].data[j];
        if (i + 1 < g_line_count) {
            if (g_lines[i].crlf) buf[pos++] = '\r';
            buf[pos++] = '\n';
        }
    }

#ifdef CFOS_USER
    int fd = open(g_filename, O_WRONLY | (g_new_file ? O_CREAT | O_EXCL : 0));
    if (fd >= 0) g_new_file = 0;
    int ok = fd >= 0 && !__cfos_syscall(SYS_REPLACE, fd, (uintptr_t)buf, pos, 0, 0, 0);
    if (fd >= 0 && close(fd)) ok = 0;
#else
    int created = g_new_file;
    if (created) {
        if (!fat32_create_file(NULL, g_part, g_filename)) {
            kfree(buf);
            cfe_set_status("Cannot create file (name taken or disk error)");
            return 0;
        }
        g_new_file = 0; /* Retry a failed data write without creating again. */
    }
    int ok = (created && !pos) || fat32_write_file(NULL, g_part, g_filename, buf, pos);
#endif
    kfree(buf);

    if (ok) {
        g_dirty = 0;
        cfe_set_status("File saved");
    } else {
        cfe_set_status("Error saving file!");
    }
    return ok;
}

/* --------------------------------------------------------------------------
 * Cursor / scroll
 * -------------------------------------------------------------------------- */

static int cfe_next_column(int col, char ch) {
    int tab = g_cfg.tab_size ? g_cfg.tab_size : 4;
    return col + (ch == '\t' ? tab - col % tab : 1);
}

static void cfe_move_cursor(int new_line, int new_col) {
    if (new_line < 0) new_line = 0;
    if (new_line >= g_line_count) new_line = g_line_count - 1;

    int max_col = g_lines[new_line].len;
    if (new_col < 0) new_col = 0;
    if (new_col > max_col) new_col = max_col;

    g_cursor_line = new_line;
    g_cursor_col = new_col;

    int text_rows = (int)g_con->rows - 2;
    if (text_rows < 1) text_rows = 1;

    if (g_cursor_line < g_scroll_top)
        g_scroll_top = g_cursor_line;
    else if (g_cursor_line >= g_scroll_top + text_rows)
        g_scroll_top = g_cursor_line - text_rows + 1;

    int text_cols = (int)g_con->cols - 2;
    if (text_cols < 1) text_cols = 1;
    int visual = 0;
    for (int i = 0; i < g_cursor_col; i++)
        visual = cfe_next_column(visual, g_lines[new_line].data[i]);
    if (visual < g_top_col)
        g_top_col = visual;
    else if (visual >= g_top_col + text_cols)
        g_top_col = visual - text_cols + 1;
}

/* --------------------------------------------------------------------------
 * Editing operations
 * -------------------------------------------------------------------------- */

/* Reserve first, then move the overlapping tail in the safe direction.
 * The replacement bytes must come from outside this line. */
static int cfe_splice(CFE_LINE *line, int col, int remove_len, const char *text, int len) {
    int delta = len - remove_len;
    if (!cfe_reserve(line, line->len + delta)) return 0;
    if (delta > 0) {
        for (int i = line->len - 1; i >= col + remove_len; --i)
            line->data[i + delta] = line->data[i];
    } else if (delta < 0) {
        for (int i = col + remove_len; i < line->len; ++i)
            line->data[i + delta] = line->data[i];
    }
    for (int i = 0; i < len; ++i) line->data[col + i] = text[i];
    line->len += delta;
    line->data[line->len] = '\0';
    g_dirty = 1;
    return 1;
}

static void cfe_insert_char(char c) {
    if (g_mode != CFE_MODE_WRITE) return;
    if (cfe_splice(&g_lines[g_cursor_line], g_cursor_col, 0, &c, 1))
        cfe_move_cursor(g_cursor_line, g_cursor_col + 1);
}

static void cfe_insert_newline(void) {
    if (g_mode != CFE_MODE_WRITE) return;
    if (g_line_count == CFE_MAX_LINES) {
        cfe_set_status("Cannot exceed 1024 lines");
        return;
    }

    CFE_LINE *old = &g_lines[g_cursor_line];
    CFE_LINE next = {.len = old->len - g_cursor_col, .crlf = old->crlf};
    if (!cfe_reserve(&next, next.len)) return;
    for (int i = 0; i <= next.len; i++)
        next.data[i] = old->data[g_cursor_col + i];
    if (g_cursor_line == g_line_count - 1 && g_cursor_line > 0)
        old->crlf = g_lines[g_cursor_line - 1].crlf;
    old->data[g_cursor_col] = '\0';
    old->len = g_cursor_col;
    for (int i = g_line_count; i > g_cursor_line + 1; i--)
        g_lines[i] = g_lines[i - 1];
    g_lines[g_cursor_line + 1] = next;
    ++g_line_count;
    cfe_move_cursor(g_cursor_line + 1, 0);
    g_dirty = 1;
}

static void cfe_backspace(void) {
    if (g_cursor_line >= g_line_count) return;

    if (g_cursor_col > 0) {
        if (cfe_splice(&g_lines[g_cursor_line], g_cursor_col - 1, 1, NULL, 0))
            cfe_move_cursor(g_cursor_line, g_cursor_col - 1);
    } else if (g_cursor_line > 0) {
        CFE_LINE *prev = &g_lines[g_cursor_line - 1];
        CFE_LINE *cur  = &g_lines[g_cursor_line];
        int prev_len = prev->len;
        if (!cfe_splice(prev, prev_len, 0, cur->data, cur->len)) return;
        prev->crlf = cur->crlf;
        kfree(cur->data);
        for (int i = g_cursor_line; i < g_line_count - 1; i++)
            g_lines[i] = g_lines[i + 1];
        g_lines[--g_line_count] = (CFE_LINE){0};
        cfe_move_cursor(g_cursor_line - 1, prev_len);
    }
}

/* --------------------------------------------------------------------------
 * Find
 * -------------------------------------------------------------------------- */

static int cfe_find_next(void) {
    if (!g_find_active || g_find_len == 0) return 0;

    /* Start from cursor position, search forward */
    int start_line = g_cursor_line;
    int start_col = g_cursor_col + 1;

    for (int attempt = 0; attempt < g_line_count; attempt++) {
        int line = (start_line + attempt) % g_line_count;
        CFE_LINE *ln = &g_lines[line];
        if (!ln->data) continue;

        int search_from = (attempt == 0) ? start_col : 0;
        for (int col = search_from; col <= ln->len - g_find_len; col++) {
            int match = 1;
            for (int j = 0; j < g_find_len; j++) {
                if (ln->data[col + j] != g_find_pattern[j]) {
                    match = 0;
                    break;
                }
            }
            if (match) {
                g_cursor_line = line;
                g_cursor_col = col;
                cfe_move_cursor(line, col);
                return 1;
            }
        }
    }
    cfe_set_status("Pattern not found");
    return 0;
}

static void cfe_replace_at_cursor(void) {
    if (!g_find_active || g_replace_len == 0) return;

    CFE_LINE *line = &g_lines[g_cursor_line];
    if (!line->data) return;

    /* Verify we're still at a match position */
    int match = 1;
    for (int j = 0; j < g_find_len; j++) {
        if (g_cursor_col + j >= line->len || line->data[g_cursor_col + j] != g_find_pattern[j]) {
            match = 0;
            break;
        }
    }
    if (!match) { cfe_find_next(); return; }

    cfe_splice(line, g_cursor_col, g_find_len, g_replace_text, g_replace_len);
}

/* --------------------------------------------------------------------------
 * Rendering
 * -------------------------------------------------------------------------- */

static void cfe_draw_row(int row, const char *text, int text_len, uint32_t fg, uint32_t bg) {
    uint32_t saved_fg = g_con->fg_color;
    uint32_t saved_bg = g_con->bg_color;

    console_set_colors(g_con, fg, bg);
    g_con->cursor_x = 0;
    g_con->cursor_y = (uint32_t)row;

    /* Writing the bottom-right cell makes console_putchar scroll the screen. */
    int width = (int)g_con->cols - (row == (int)g_con->rows - 1);
    int left = row > 0 && row < (int)g_con->rows - 1 && row <= g_line_count - g_scroll_top
               ? g_top_col : 0;
    int col = 0;
    for (int i = 0; i < text_len && col < left + width; ++i) {
        char ch = text[i];
        int next = cfe_next_column(col, ch);
        if (next > left + width) next = left + width;
        if (col < left) col = next < left ? next : left;
        while (col < next) {
            console_putchar(g_con, (unsigned char)ch < 32 ? ' ' : ch);
            ++col;
        }
    }
    if (col < left) col = left;
    while (col++ < left + width) console_putchar(g_con, ' ');

#ifdef CFOS_USER
    if (__cfos_syscall(SYS_TTY_ROW, CF_TTY_DRAW, row, (uintptr_t)cells, width, fg, bg))
        _exit(1);
#endif
    console_set_colors(g_con, saved_fg, saved_bg);
}

static void cfe_render(void) {
    uint32_t rows = g_con->rows;
    uint32_t cols = g_con->cols;

    /* Title bar */
    {
        char title[256];
        int tlen = 0;
        title[tlen++] = ' ';
        title[tlen++] = '~';
        title[tlen++] = ' ';
        const char *fn = g_filename;
        while (*fn && tlen < 250) title[tlen++] = *fn++;
        if (g_dirty && tlen < 250) title[tlen++] = ' ';
        if (g_dirty && tlen < 250) title[tlen++] = '*';

        /* Mode indicator */
        const char *mode_str = "";
        switch (g_mode) {
            case CFE_MODE_WRITE:  mode_str = " [WRITE]"; break;
            case CFE_MODE_CMD:    mode_str = " [CMD]"; break;
            case CFE_MODE_FIND:   mode_str = " [FIND]"; break;
            case CFE_MODE_REPLACE: mode_str = " [REPLACE]"; break;
            case CFE_MODE_NORMAL: mode_str = " [NORMAL]"; break;
            case CFE_MODE_VISUAL: mode_str = " [VISUAL]"; break;
            case CFE_MODE_COLON:  mode_str = " [COLON]"; break;
        }
        const char *mp = mode_str;
        while (*mp && tlen < 255) title[tlen++] = *mp++;

        cfe_draw_row(0, title, tlen, g_cfg.title_fg, g_cfg.title_bg);
    }

    /* Text area */
    for (int r = 1; r < (int)rows - 1; r++) {
        int file_line = g_scroll_top + (r - 1);

        if (file_line >= g_line_count) {
            cfe_draw_row(r, "~", 1, g_cfg.tilde_fg, g_cfg.text_bg);
        } else {
            CFE_LINE *ln = &g_lines[file_line];
            uint32_t bg = file_line == g_cursor_line ? g_cfg.cursor_bg : g_cfg.text_bg;
            cfe_draw_row(r, ln->data, ln->len, g_cfg.text_fg, bg);
        }
    }

    /* Status bar / command line */
    {
        char status[256];
        int slen = 0;

        if (g_mode == CFE_MODE_CMD) {
            status[slen++] = ':';
            for (int i = 0; i < g_cmd_pos && slen < 254; i++)
                status[slen++] = g_cmd_buf[i];
            while ((uint32_t)slen < cols && slen < 255) status[slen++] = ' ';
            status[slen] = '\0';
            cfe_draw_row((int)rows - 1, status, slen, g_cfg.cmd_fg, g_cfg.cmd_bg);
        } else if (g_mode == CFE_MODE_FIND) {
            status[slen++] = '/';
            for (int i = 0; i < g_find_len && slen < 254; i++)
                status[slen++] = g_find_pattern[i];
            while ((uint32_t)slen < cols && slen < 255) status[slen++] = ' ';
            status[slen] = '\0';
            cfe_draw_row((int)rows - 1, status, slen, g_cfg.cmd_fg, g_cfg.cmd_bg);
        } else if (g_mode == CFE_MODE_REPLACE) {
            status[slen++] = 'R';
            status[slen++] = '/';
            for (int i = 0; i < g_replace_len && slen < 254; i++)
                status[slen++] = g_replace_text[i];
            while ((uint32_t)slen < cols && slen < 255) status[slen++] = ' ';
            status[slen] = '\0';
            cfe_draw_row((int)rows - 1, status, slen, g_cfg.cmd_fg, g_cfg.cmd_bg);
        } else if (g_mode == CFE_MODE_COLON) {
            status[slen++] = ':';
            for (int i = 0; i < g_cmd_pos && slen < 254; i++)
                status[slen++] = g_cmd_buf[i];
            while ((uint32_t)slen < cols && slen < 255) status[slen++] = ' ';
            status[slen] = '\0';
            cfe_draw_row((int)rows - 1, status, slen, g_cfg.cmd_fg, g_cfg.cmd_bg);
        } else {
            /* Normal status bar */
            const char *msg = g_status_msg;
            if (!msg[0]) {
                /* Cursor position + dirty */
                char pos[64];
                int p = 0;
                pos[p++] = 'L';
                /* Simple int to string */
                int ln = g_cursor_line + 1;
                char tmp[16];
                int ti = 0;
                do { tmp[ti++] = (char)('0' + (ln % 10)); ln /= 10; } while (ln > 0);
                while (ti > 0) pos[p++] = tmp[--ti];
                pos[p++] = ' ';
                pos[p++] = 'C';
                int cl = g_cursor_col + 1;
                ti = 0;
                do { tmp[ti++] = (char)('0' + (cl % 10)); cl /= 10; } while (cl > 0);
                while (ti > 0) pos[p++] = tmp[--ti];
                pos[p] = '\0';

                for (int i = 0; i < p; ++i) status[slen++] = pos[i];
                if (g_dirty) status[slen++] = ' ';
                if (g_dirty) status[slen++] = '*';
            } else {
                while (msg[slen] && slen < 254) {
                    status[slen] = msg[slen];
                    ++slen;
                }
            }
            cfe_draw_row((int)rows - 1, status, slen, g_cfg.status_fg, g_cfg.status_bg);
        }
    }
}

/* --------------------------------------------------------------------------
 * Command execution
 * -------------------------------------------------------------------------- */

static int cfe_lookup_command(const char *cmd) {
    for (int i = 0; i < g_cfg.keybind_count; i++)
        if (cfe_str_eq(g_cfg.keybinds[i].shortcut, cmd))
            return i;
    return -1;
}

static void cfe_request_quit(void) {
    if (!g_dirty) {
        g_running = 0;
        return;
    }
    g_confirm_quit = 1;
    cfe_set_status("Unsaved changes: Ctrl+S to save, Ctrl+Q to discard");
}

static void cfe_execute_command(void) {
    int idx = cfe_lookup_command(g_cmd_buf);
    if (idx < 0) {
        cfe_set_status("Unknown command");
        g_mode = CFE_MODE_WRITE;
        g_cmd_pos = 0;
        g_cmd_buf[0] = '\0';
        return;
    }

    CFE_COMMAND action = g_cfg.keybinds[idx].action;
    g_mode = CFE_MODE_WRITE;
    switch (action) {
        case CFE_CMD_SAVE_QUIT:
            if (cfe_save_file()) g_running = 0;
            break;
        case CFE_CMD_FORCE_QUIT:
            g_running = 0;
            break;
        case CFE_CMD_FIND_MODE:
            g_mode = CFE_MODE_FIND;
            g_find_len = 0;
            g_find_pattern[0] = '\0';
            break;
        case CFE_CMD_WRITE_MODE:
            g_mode = CFE_MODE_WRITE;
            cfe_set_status("Write mode");
            break;
        case CFE_CMD_SAVE:
            cfe_save_file();
            g_mode = CFE_MODE_WRITE;
            break;
        case CFE_CMD_QUIT:
            cfe_request_quit();
            break;
        case CFE_CMD_GOTO_LINE:
            /* Parse line number from command buffer (after the first char) */
            break;
        case CFE_CMD_NEXT_MATCH:
            cfe_find_next();
            break;
        default:
            break;
    }

    g_cmd_pos = 0;
    g_cmd_buf[0] = '\0';
}

/* --------------------------------------------------------------------------
 * Vim-style colon command parsing
 * -------------------------------------------------------------------------- */

static void cfe_execute_colon_cmd(void) {
    /* Parse :w, :wq, :q!, :q, :N */
    g_mode = CFE_MODE_NORMAL;
    if (g_cmd_pos == 0) return;

    if (g_cmd_pos == 1 && g_cmd_buf[0] == 'w') {
        cfe_save_file();
    } else if (g_cmd_pos == 2 && g_cmd_buf[0] == 'w' && g_cmd_buf[1] == 'q') {
        if (cfe_save_file()) {
            g_running = 0;
        }
    } else if (g_cmd_pos == 2 && g_cmd_buf[0] == 'q' && g_cmd_buf[1] == '!') {
        g_running = 0;
    } else if (g_cmd_pos == 1 && g_cmd_buf[0] == 'q') {
        if (g_dirty) {
            cfe_set_status("No write since last change (use :q! to override)");
            return;
        }
        g_running = 0;
    } else {
        /* Try to parse as line number */
        int ln = 0;
        int valid = 1;
        for (int i = 0; i < g_cmd_pos; i++) {
            if (g_cmd_buf[i] < '0' || g_cmd_buf[i] > '9') { valid = 0; break; }
            ln = ln * 10 + (g_cmd_buf[i] - '0');
            if (ln > g_line_count) { valid = 0; break; }
        }
        if (valid && ln > 0) {
            cfe_move_cursor(ln - 1, 0);
            return;
        }
        cfe_set_status("Unknown command");
    }

    g_cmd_pos = 0;
    g_cmd_buf[0] = '\0';
}

/* --------------------------------------------------------------------------
 * Find mode input
 * -------------------------------------------------------------------------- */

static void cfe_handle_find_input(char ch) {
    if (ch == '\n' || ch == '\r') {
        if (g_find_len > 0) {
            g_find_active = 1;
            g_find_pattern[g_find_len] = '\0';
            cfe_find_next();
        }
        g_mode = CFE_MODE_WRITE;
        g_cmd_pos = 0;
    } else if (ch == '\b' || ch == 0x7F) {
        if (g_find_len > 0) g_find_len--;
    } else if ((unsigned char)ch == KEY_ESCAPE) {
        g_mode = CFE_MODE_WRITE;
        g_find_len = 0;
    } else if (g_find_len < CFE_FIND_LEN - 1 && ch >= 0x20 && ch < 0x7F) {
        g_find_pattern[g_find_len++] = ch;
    }
}

static void cfe_handle_replace_input(char ch) {
    if (ch == '\n' || ch == '\r') {
        g_replace_text[g_replace_len] = '\0';
        cfe_replace_at_cursor();
        g_mode = CFE_MODE_WRITE;
        g_cmd_pos = 0;
    } else if (ch == '\b' || ch == 0x7F) {
        if (g_replace_len > 0) g_replace_len--;
    } else if ((unsigned char)ch == KEY_ESCAPE) {
        g_mode = CFE_MODE_WRITE;
        g_replace_len = 0;
    } else if (g_replace_len < CFE_FIND_LEN - 1 && ch >= 0x20 && ch < 0x7F) {
        g_replace_text[g_replace_len++] = ch;
    }
}

/* --------------------------------------------------------------------------
 * Main input dispatch
 * -------------------------------------------------------------------------- */

static void cfe_handle_write_input(char ch) {
    if ((unsigned char)ch == KEY_ESCAPE) {
        if (g_cfg.vim_preset) g_mode = CFE_MODE_NORMAL;
        return;
    }

    if ((unsigned char)ch >= 0x80) {
        /* Special keys */
        switch ((unsigned char)ch) {
            case KEY_ARROW_UP:
                cfe_move_cursor(g_cursor_line - 1, g_cursor_col);
                break;
            case KEY_ARROW_DOWN:
                cfe_move_cursor(g_cursor_line + 1, g_cursor_col);
                break;
            case KEY_ARROW_LEFT:
                if (g_cursor_col > 0)
                    cfe_move_cursor(g_cursor_line, g_cursor_col - 1);
                else if (g_cursor_line > 0) {
                    int prev_len = g_lines[g_cursor_line - 1].len;
                    cfe_move_cursor(g_cursor_line - 1, prev_len);
                }
                break;
            case KEY_ARROW_RIGHT:
                {
                    CFE_LINE *ln = &g_lines[g_cursor_line];
                    if (ln->data && g_cursor_col < ln->len)
                        cfe_move_cursor(g_cursor_line, g_cursor_col + 1);
                    else if (g_cursor_line + 1 < g_line_count)
                        cfe_move_cursor(g_cursor_line + 1, 0);
                }
                break;
            default:
                break;
        }
        return;
    }

    if (ch == '\n' || ch == '\r') {
        cfe_insert_newline();
    } else if (ch == '\b' || ch == 0x7F) {
        cfe_backspace();
    } else if (ch == '\t' || (ch >= 0x20 && ch < 0x7F)) {
        cfe_insert_char(ch);
    }
}

static void cfe_handle_normal_input(char ch) {
    /* Vim normal mode: arrows navigate, i=insert, :=colon, /=find */
    if ((unsigned char)ch >= 0x80) {
        switch ((unsigned char)ch) {
            case KEY_ARROW_UP:    cfe_move_cursor(g_cursor_line - 1, g_cursor_col); break;
            case KEY_ARROW_DOWN:  cfe_move_cursor(g_cursor_line + 1, g_cursor_col); break;
            case KEY_ARROW_LEFT:
                if (g_cursor_col > 0)
                    cfe_move_cursor(g_cursor_line, g_cursor_col - 1);
                else if (g_cursor_line > 0)
                    cfe_move_cursor(g_cursor_line - 1, g_lines[g_cursor_line - 1].len);
                break;
            case KEY_ARROW_RIGHT:
                {
                    CFE_LINE *ln = &g_lines[g_cursor_line];
                    if (ln->data && g_cursor_col < ln->len)
                        cfe_move_cursor(g_cursor_line, g_cursor_col + 1);
                    else if (g_cursor_line + 1 < g_line_count)
                        cfe_move_cursor(g_cursor_line + 1, 0);
                }
                break;
            default: break;
        }
        return;
    }

    switch (ch) {
        case 'i': case 'a': case 'o':
            g_mode = CFE_MODE_WRITE;
            cfe_set_status("Write mode");
            if (ch == 'o') {
                cfe_move_cursor(g_cursor_line, g_lines[g_cursor_line].len);
                cfe_insert_newline();
            }
            break;
        case ':':
            g_mode = CFE_MODE_COLON;
            g_cmd_pos = 0;
            g_cmd_buf[0] = '\0';
            break;
        case '/':
            g_mode = CFE_MODE_FIND;
            g_find_len = 0;
            g_find_pattern[0] = '\0';
            break;
        case 'n':
            cfe_find_next();
            break;
        case '\b': case 0x7F:
            /* Backspace = move cursor left */
            if (g_cursor_col > 0)
                cfe_move_cursor(g_cursor_line, g_cursor_col - 1);
            else if (g_cursor_line > 0)
                cfe_move_cursor(g_cursor_line - 1, g_lines[g_cursor_line - 1].len);
            break;
        default:
            /* Unknown key — ignore in normal mode */
            break;
    }
}

static void cfe_handle_cmd_input(char ch) {
    if (ch == '\n' || ch == '\r') {
        g_cmd_buf[g_cmd_pos] = '\0';
        cfe_execute_command();
    } else if (ch == '\b' || ch == 0x7F) {
        if (g_cmd_pos > 0) g_cmd_pos--;
    } else if ((unsigned char)ch == KEY_ESCAPE) {
        g_mode = CFE_MODE_WRITE;
        g_cmd_pos = 0;
        g_cmd_buf[0] = '\0';
        cfe_set_status("Cancelled");
    } else if (g_cmd_pos < CFE_CMD_BUF_LEN - 1 && ch >= 0x20 && ch < 0x7F) {
        g_cmd_buf[g_cmd_pos++] = ch;
    }
}

static void cfe_handle_colon_input(char ch) {
    if (ch == '\n' || ch == '\r') {
        g_cmd_buf[g_cmd_pos] = '\0';
        cfe_execute_colon_cmd();
    } else if (ch == '\b' || ch == 0x7F) {
        if (g_cmd_pos > 0) g_cmd_pos--;
    } else if ((unsigned char)ch == KEY_ESCAPE) {
        g_mode = CFE_MODE_WRITE;
        g_cmd_pos = 0;
        g_cmd_buf[0] = '\0';
    } else if (g_cmd_pos < CFE_CMD_BUF_LEN - 1 && ch >= 0x20 && ch < 0x7F) {
        g_cmd_buf[g_cmd_pos++] = ch;
    }
}

static void cfe_handle_key(char ch) {
    /* Ctrl+letter is already encoded by the keyboard IRQ. The modifier may
     * have been released by the time the editor consumes the queued byte. */
    int confirming = g_confirm_quit;
    g_confirm_quit = 0;
    cfe_set_status("");
    if (ch == 0x13) {
        g_mode = g_cfg.vim_preset ? CFE_MODE_NORMAL : CFE_MODE_WRITE;
        cfe_save_file();
        return;
    }
    if (ch == 0x18) {
        g_mode = g_cfg.vim_preset ? CFE_MODE_NORMAL : CFE_MODE_WRITE;
        cfe_request_quit();
        return;
    }
    if (confirming && ch == 0x11) {
        g_running = 0;
        return;
    }
    switch (g_mode) {
        case CFE_MODE_WRITE:   cfe_handle_write_input(ch);   break;
        case CFE_MODE_CMD:     cfe_handle_cmd_input(ch);     break;
        case CFE_MODE_FIND:    cfe_handle_find_input(ch);    break;
        case CFE_MODE_REPLACE: cfe_handle_replace_input(ch); break;
        case CFE_MODE_NORMAL:  cfe_handle_normal_input(ch);  break;
        case CFE_MODE_COLON:   cfe_handle_colon_input(ch);   break;
        default: break;
    }
}

/* --------------------------------------------------------------------------
 * str_equal for command lookup (defined in cfe_config.c, need local copy)
 * -------------------------------------------------------------------------- */

static int cfe_str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return (*a == '\0' && *b == '\0');
}

/* --------------------------------------------------------------------------
 * Main entry
 * -------------------------------------------------------------------------- */

void cfe_run(CONSOLE *con, PARTITION_INFO *part, const char *filename, int vim_preset) {
    if (!con || !part || !filename) return;

    /* Copy globals */
    g_con = con;
    g_part = part;
    int flen = 0;
    while (filename[flen] && flen < FAT32_NAME_MAX - 1) {
        g_filename[flen] = filename[flen];
        flen++;
    }
    g_filename[flen] = '\0';
    if (!flen || filename[flen] || filename[flen - 1] == '/') {
        console_printf(con, "cfe: invalid or excessively long file path\n");
        return;
    }

    if (!cfe_load_file()) {
        console_printf(con, "cfe: %s: %s\n", g_filename, g_status_msg);
        return;
    }

    /* Load config */
    if (vim_preset)
        cfe_load_preset_vim(&g_cfg);
    else
        cfe_load_defaults(&g_cfg);
    cfe_try_load_config_file(&g_cfg, part);

    /* Init state */
    g_cursor_line = 0;
    g_cursor_col = 0;
    g_scroll_top = 0;
    g_top_col = 0;
    g_mode = vim_preset ? CFE_MODE_NORMAL : CFE_MODE_WRITE;
    g_running = 1;
#ifdef CFOS_USER
    started = 1;
#endif
    g_cmd_pos = 0;
    g_cmd_buf[0] = '\0';
    g_find_len = 0;
    g_find_active = 0;
    g_replace_len = 0;

    console_clear(con);

#ifndef CFOS_USER
    /* Flush any stale keyboard input so the shell doesn't pick up leftover keys */
    while (keyboard_buffer_has_data()) {
        (void)keyboard_buffer_getchar();
    }

#endif
    cfe_render();

    /* Share the shell's blocking keyboard reader. */
    while (g_running) {
        cfe_handle_key(keyboard_getchar());
        if (g_running) cfe_render();
    }

    cfe_free_all();

#ifndef CFOS_USER
    /* Flush keyboard buffer before returning to shell */
    while (keyboard_buffer_has_data()) {
        (void)keyboard_buffer_getchar();
    }

#endif
    console_clear(con);
}
