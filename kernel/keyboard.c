#include "keyboard.h"
#include "io.h"
#include "interrupts.h"
#include "sched.h"
#include "task.h"
#include "process.h"
#include "../common/cfos_abi.h"

#define PS2_DATA_PORT   0x60
#define PS2_STATUS_PORT 0x64

#define STATUS_OUTPUT_FULL 0x01
#define KEYBOARD_BUFFER_SIZE 1024

static int left_shift   = 0;
static int right_shift  = 0;
static int caps_lock    = 0;
static int ctrl_pressed = 0;
static int alt_pressed  = 0;
static int e0_prefix    = 0;

static volatile uint32_t g_kbd_head = 0;
static volatile uint32_t g_kbd_tail = 0;
static char g_kbd_buffer[KEYBOARD_BUFFER_SIZE];
static wait_queue_t readers;

/* --------------------------------------------------------------------------
 * Scancode set 1 → ASCII maps
 * -------------------------------------------------------------------------- */

static const char scancode_set1_map[128] = {
    [0x01] = 0,
    [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4',
    [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8',
    [0x0A] = '9', [0x0B] = '0',
    [0x0C] = '-', [0x0D] = '=',
    [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r',
    [0x14] = 't', [0x15] = 'y', [0x16] = 'u', [0x17] = 'i',
    [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']',
    [0x1C] = '\n',
    [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f',
    [0x22] = 'g', [0x23] = 'h', [0x24] = 'j', [0x25] = 'k',
    [0x26] = 'l',
    [0x27] = ';', [0x28] = '\'', [0x29] = '`',
    [0x2B] = '\\',
    [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v',
    [0x30] = 'b', [0x31] = 'n', [0x32] = 'm',
    [0x33] = ',', [0x34] = '.', [0x35] = '/',
    [0x39] = ' '
};

static const char scancode_set1_shift_map[128] = {
    [0x01] = 0,
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$',
    [0x06] = '%', [0x07] = '^', [0x08] = '&', [0x09] = '*',
    [0x0A] = '(', [0x0B] = ')',
    [0x0C] = '_', [0x0D] = '+',
    [0x0E] = '\b', [0x0F] = '\t',
    [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R',
    [0x14] = 'T', [0x15] = 'Y', [0x16] = 'U', [0x17] = 'I',
    [0x18] = 'O', [0x19] = 'P',
    [0x1A] = '{', [0x1B] = '}',
    [0x1C] = '\n',
    [0x1E] = 'A', [0x1F] = 'S', [0x20] = 'D', [0x21] = 'F',
    [0x22] = 'G', [0x23] = 'H', [0x24] = 'J', [0x25] = 'K',
    [0x26] = 'L',
    [0x27] = ':', [0x28] = '"', [0x29] = '~',
    [0x2B] = '|',
    [0x2C] = 'Z', [0x2D] = 'X', [0x2E] = 'C', [0x2F] = 'V',
    [0x30] = 'B', [0x31] = 'N', [0x32] = 'M',
    [0x33] = '<', [0x34] = '>', [0x35] = '?',
    [0x39] = ' '
};

/* --------------------------------------------------------------------------
 * Ring buffer
 * -------------------------------------------------------------------------- */

static void keyboard_buffer_clear(void) {
    g_kbd_head = 0;
    g_kbd_tail = 0;
}

static void keyboard_buffer_push(char ch) {
    uint32_t next = (g_kbd_head + 1U) % KEYBOARD_BUFFER_SIZE;
    if (next == g_kbd_tail) return;
    g_kbd_buffer[g_kbd_head] = ch;
    g_kbd_head = next;
    sched_wake_one(&readers);
}

int keyboard_buffer_has_data(void) {
    return g_kbd_head != g_kbd_tail;
}

char keyboard_buffer_getchar(void) {
    uint64_t flags = irq_save();
    char ch = 0;
    if (g_kbd_head != g_kbd_tail) {
        ch = g_kbd_buffer[g_kbd_tail];
        g_kbd_tail = (g_kbd_tail + 1U) % KEYBOARD_BUFFER_SIZE;
    }
    irq_restore(flags);
    return ch;
}

char keyboard_buffer_peek(void) {
    if (g_kbd_head == g_kbd_tail) return 0;
    return g_kbd_buffer[g_kbd_tail];
}

uint8_t keyboard_get_modifiers(void) {
    uint8_t m = 0;
    if (ctrl_pressed)  m |= MOD_CTRL;
    if (alt_pressed)   m |= MOD_ALT;
    if (left_shift || right_shift) m |= MOD_SHIFT;
    return m;
}

/* --------------------------------------------------------------------------
 * Init / low-level
 * -------------------------------------------------------------------------- */

void keyboard_init(void) {
    left_shift    = 0;
    right_shift   = 0;
    caps_lock     = 0;
    ctrl_pressed  = 0;
    alt_pressed   = 0;
    e0_prefix     = 0;
    keyboard_buffer_clear();
    for (unsigned n = 0; n < 64 && keyboard_has_data(); ++n) (void)inb(PS2_DATA_PORT);
}

int keyboard_has_data(void) {
    uint8_t status = inb(PS2_STATUS_PORT);
    return status != 0xff && (status & STATUS_OUTPUT_FULL);
}

uint8_t keyboard_read_scancode(void) {
    while (!keyboard_has_data()) __asm__ __volatile__("pause");
    return inb(PS2_DATA_PORT);
}

/* --------------------------------------------------------------------------
 * Scancode → ASCII / keycode translation
 *
 * Order of processing:
 *   1. E0 prefix detection
 *   2. E0-prefixed keys  (right Ctrl/Alt, arrow keys)
 *   3. Non-E0 modifier press/release
 *   4. Function keys + Escape
 *   5. Key-release filtering
 *   6. Ctrl+letter pre-translation
 *   7. Normal / shifted character lookup
 * -------------------------------------------------------------------------- */

char keyboard_scancode_to_ascii(uint8_t scancode) {
    /* 1. E0 prefix */
    if (scancode == 0xE0) {
        e0_prefix = 1;
        return 0;
    }

    /* 2. E0-prefixed scancodes */
    if (e0_prefix) {
        e0_prefix = 0;

        /* Right Ctrl */
        if (scancode == 0x1D) { ctrl_pressed = 1; return 0; }
        if (scancode == 0x9D) { ctrl_pressed = 0; return 0; }

        /* Right Alt */
        if (scancode == 0x38) { alt_pressed = 1; return 0; }
        if (scancode == 0xB8) { alt_pressed = 0; return 0; }

        /* Arrow keys */
        switch (scancode) {
            case 0x48: return (char)KEY_ARROW_UP;
            case 0x50: return (char)KEY_ARROW_DOWN;
            case 0x4B: return (char)KEY_ARROW_LEFT;
            case 0x4D: return (char)KEY_ARROW_RIGHT;
            default:   return 0;
        }
    }

    /* 3. Non-E0 modifier press / release */
    if (scancode == 0x2A) { left_shift = 1; return 0; }
    if (scancode == 0xAA) { left_shift = 0; return 0; }
    if (scancode == 0x36) { right_shift = 1; return 0; }
    if (scancode == 0xB6) { right_shift = 0; return 0; }
    if (scancode == 0x3A) { caps_lock = !caps_lock; return 0; }

    /* Left Ctrl */
    if (scancode == 0x1D) { ctrl_pressed = 1; return 0; }
    if (scancode == 0x9D) { ctrl_pressed = 0; return 0; }

    /* Left Alt */
    if (scancode == 0x38) { alt_pressed = 1; return 0; }
    if (scancode == 0xB8) { alt_pressed = 0; return 0; }

    /* 4. Function keys (non-E0) */
    switch (scancode) {
        case 0x3B: return (char)KEY_F1;
        case 0x3C: return (char)KEY_F2;
        case 0x3D: return (char)KEY_F3;
        case 0x3E: return (char)KEY_F4;
        case 0x3F: return (char)KEY_F5;
        case 0x40: return (char)KEY_F6;
        case 0x41: return (char)KEY_F7;
        case 0x42: return (char)KEY_F8;
        case 0x43: return (char)KEY_F9;
        case 0x44: return (char)KEY_F10;
        case 0x57: return (char)KEY_F11;
        case 0x58: return (char)KEY_F12;
        case 0x01: return (char)KEY_ESCAPE;   /* was 0 (discarded) */
        default:   break;
    }

    /* 5. Key-release scancode (bit 7 set) -- already handled Ctrl/Alt/Shift
       releases above, so anything else with bit 7 is just ignored. */
    if (scancode & 0x80) return 0;

    /* 6. Ctrl+letter pre-translation: produce 0x01–0x1A */
    if (ctrl_pressed && scancode < 128) {
        char base = scancode_set1_map[scancode];
        if (base >= 'a' && base <= 'z')
            return (char)(base - 'a' + 1);
    }

    /* 7. Normal or shifted character */
    int shifted = left_shift || right_shift;
    char base = scancode_set1_map[scancode];
    if (caps_lock && base >= 'a' && base <= 'z') {
        if (shifted) return base;
        return (char)(base - 'a' + 'A');
    }
    if (shifted)
        return scancode_set1_shift_map[scancode];
    return base;
}

/* --------------------------------------------------------------------------
 * IRQ handler + blocking getchar
 * -------------------------------------------------------------------------- */

static void deliver(char ch) {
    if (ch == 3 && process_signal_foreground(CFOS_SIGINT)) return;
    if (ch != 0) keyboard_buffer_push(ch);
}

void keyboard_irq_handler(void) {
    for (unsigned n = 0; n < 64 && keyboard_has_data(); ++n) {
        uint8_t scancode = inb(PS2_DATA_PORT);
        deliver(keyboard_scancode_to_ascii(scancode));
    }
}

/* HID usage IDs, US layout. PS/2 prefix and modifier state stay independent. */
static const uint8_t hid_scan[100] = {
    [4]=30,48,46,32,18,33,34,35,23,36,37,38,50,49,24,25,16,19,31,20,22,47,17,45,21,44,
    [30]=2,3,4,5,6,7,8,9,10,11, [40]=28,1,14,15,57,12,13,26,27,43,43,39,40,41,51,52,53,
    [88]=28
};
static uint8_t previous[8], repeat_key;
static unsigned repeat_ticks;

static char hid_key(unsigned key, uint8_t mods) {
    if (key >= 58 && key <= 69) return (char)(KEY_F1 + key - 58);
    switch (key) {
        case 41: return (char)KEY_ESCAPE;
        case 76: return 127;
        case 79: return (char)KEY_ARROW_RIGHT;
        case 80: return (char)KEY_ARROW_LEFT;
        case 81: return (char)KEY_ARROW_DOWN;
        case 82: return (char)KEY_ARROW_UP;
    }
    if (key >= sizeof(hid_scan)) return 0;
    uint8_t scan = hid_scan[key];
    char ch = scancode_set1_map[scan];
    int shifted = !!(mods & 0x22);
    if (ch >= 'a' && ch <= 'z') {
        if (mods & 0x11) return ch-'a'+1;
        shifted ^= caps_lock;
    }
    return shifted ? scancode_set1_shift_map[scan] : ch;
}

static int held(const uint8_t *report, unsigned key) {
    for (unsigned i = 2; i < 8; ++i) if (report[i] == key) return 1;
    return 0;
}

void keyboard_usb_report(const uint8_t report[8]) {
    for (unsigned i = 2; i < 8; ++i)
        if (report[i] && report[i] < 4) { repeat_key = 0; return; } /* rollover */
    if (!held(report,repeat_key)) repeat_key = 0;
    for (unsigned i = 2; i < 8; ++i) {
        unsigned key = report[i];
        if (!key || held(previous,key)) continue;
        if (key == 57) { caps_lock ^= 1; continue; }
        char ch = hid_key(key,report[0]);
        deliver(ch);
        if (ch && !(report[0]&0x11) && (key < 40 || (key >= 42 && key <= 56) ||
                                       (key >= 79 && key <= 82))) {
            repeat_key = key;
            repeat_ticks = 45;
        }
    }
    for (unsigned i = 0; i < 8; ++i) previous[i] = report[i];
}

void keyboard_usb_tick(void) {
    if (repeat_key && !--repeat_ticks) {
        if (!(previous[0]&0x11)) deliver(hid_key(repeat_key,previous[0]));
        repeat_ticks = 4;
    }
}

char keyboard_getchar(void) {
    uint64_t flags = irq_save();
    while (!keyboard_buffer_has_data()) {
        if (irq_in_handler()) break;
        if (task_signal_pending(task_get_current())) break;
        if (!sched_wait_locked(&readers))
            __asm__ volatile ("sti; hlt; cli" ::: "memory");
    }
    task_t *t = task_get_current();
    char ch = 0;
    if (!t || !t->process || process_can_read_tty(t->process->pid)) ch = keyboard_buffer_getchar();
    else if (keyboard_buffer_has_data()) sched_wake_one(&readers);
    irq_restore(flags);
    return ch;
}
