#include "mac/adb_bridge.h"

#include <stdbool.h>
#include <stdint.h>

#include "drivers/ps2.h"
#include "drivers/serial.h"
#include "drivers/vesa.h"
#include "mac/memory.h"
#include "mac/time_mgr.h"

/* Event Queue pool in reserved high Mac RAM (32 EvQEl slots * 24 bytes each) */
#define PV_EVQ_POOL_BASE (MAC_PV_AREA_BASE + 0x5000U)
#define PV_EVQ_SLOTS     32U
#define PV_EVQ_ELEM_SIZE 24U

static int32_t  g_mouse_x       = 512;
static int32_t  g_mouse_y       = 384;
static uint8_t  g_mouse_buttons = 0;
static uint16_t g_modifiers     = 0;
static bool     g_caps_lock     = false;
static bool     g_e0_prefix     = false;
static uint32_t g_events_posted = 0;

/*
 * PS/2 Set 1 make scancode -> Macintosh Virtual Keycode (US ANSI)
 * 0xFF = unmapped
 */
static const uint8_t g_ps2_to_mac_key[128] = {
    /* 0x00 */ 0xFF, 0x35, 0x12, 0x13, 0x14, 0x15, 0x17, 0x16, /* -, Esc, 1..6 */
    /* 0x08 */ 0x1A, 0x1C, 0x19, 0x1D, 0x1B, 0x18, 0x33, 0x30, /* 7..0, -, =, BS, Tab */
    /* 0x10 */ 0x0C, 0x0D, 0x0E, 0x0F, 0x11, 0x10, 0x20, 0x22, /* Q W E R T Y U I */
    /* 0x18 */ 0x1F, 0x23, 0x21, 0x1E, 0x24, 0x3B, 0x00, 0x01, /* O P [ ] Ret LCtrl A S */
    /* 0x20 */ 0x02, 0x03, 0x05, 0x04, 0x26, 0x28, 0x25, 0x29, /* D F G H J K L ; */
    /* 0x28 */ 0x27, 0x32, 0x38, 0x2A, 0x06, 0x07, 0x08, 0x09, /* ' ` LShift \ Z X C V */
    /* 0x30 */ 0x0B, 0x2D, 0x2E, 0x2B, 0x2F, 0x2C, 0x38, 0x43, /* B N M , . / RShift KP* */
    /* 0x38 */ 0x3A, 0x31, 0x39, 0x7A, 0x78, 0x63, 0x76, 0x60, /* LAlt Space Caps F1..F5 */
    /* 0x40 */ 0x61, 0x62, 0x64, 0x65, 0x6D, 0x47, 0xFF, 0x59, /* F6..F10 Num Scr KP7 */
    /* 0x48 */ 0x5B, 0x5C, 0x4E, 0x56, 0x57, 0x58, 0x45, 0x53, /* KP8 KP9 KP- KP4 KP5 KP6 KP+ KP1 */
    /* 0x50 */ 0x54, 0x55, 0x52, 0x41, 0xFF, 0xFF, 0xFF, 0x67, /* KP2 KP3 KP0 KP. - - - F11 */
    /* 0x58 */ 0x6F, 0xFF, 0xFF, 0x37, 0x37, 0xFF, 0xFF, 0xFF  /* F12 - - Cmd Cmd */
};

/* Minimal ASCII lookup for Macintosh virtual keycodes (unshifted & shifted) */
static const char g_mac_key_ascii[128] = {
    [0x00] = 'a', [0x01] = 's', [0x02] = 'd', [0x03] = 'f', [0x04] = 'h',
    [0x05] = 'g', [0x06] = 'z', [0x07] = 'x', [0x08] = 'c', [0x09] = 'v',
    [0x0B] = 'b', [0x0C] = 'q', [0x0D] = 'w', [0x0E] = 'e', [0x0F] = 'r',
    [0x10] = 'y', [0x11] = 't', [0x12] = '1', [0x13] = '2', [0x14] = '3',
    [0x15] = '4', [0x16] = '6', [0x17] = '5', [0x18] = '=', [0x19] = '9',
    [0x1A] = '7', [0x1B] = '-', [0x1C] = '8', [0x1D] = '0', [0x1E] = ']',
    [0x1F] = 'o', [0x20] = 'u', [0x21] = '[', [0x22] = 'i', [0x23] = 'p',
    [0x24] = '\r',[0x25] = 'l', [0x26] = 'j', [0x27] = '\'',[0x28] = 'k',
    [0x29] = ';', [0x2A] = '\\',[0x2B] = ',', [0x2C] = '/', [0x2D] = 'n',
    [0x2E] = 'm', [0x2F] = '.', [0x30] = '\t',[0x31] = ' ', [0x32] = '`',
    [0x33] = '\b',[0x35] = 0x1B,
    [0x4C] = 0x03, /* Keypad Enter */
    [0x75] = 0x7F, /* Forward Delete */
    [0x7B] = 0x1C, /* Left Arrow */
    [0x7C] = 0x1D, /* Right Arrow */
    [0x7D] = 0x1F, /* Down Arrow */
    [0x7E] = 0x1E  /* Up Arrow */
};

static const char g_mac_key_ascii_shift[128] = {
    [0x00] = 'A', [0x01] = 'S', [0x02] = 'D', [0x03] = 'F', [0x04] = 'H',
    [0x05] = 'G', [0x06] = 'Z', [0x07] = 'X', [0x08] = 'C', [0x09] = 'V',
    [0x0B] = 'B', [0x0C] = 'Q', [0x0D] = 'W', [0x0E] = 'E', [0x0F] = 'R',
    [0x10] = 'Y', [0x11] = 'T', [0x12] = '!', [0x13] = '@', [0x14] = '#',
    [0x15] = '$', [0x16] = '^', [0x17] = '%', [0x18] = '+', [0x19] = '(',
    [0x1A] = '&', [0x1B] = '_', [0x1C] = '*', [0x1D] = ')', [0x1E] = '}',
    [0x1F] = 'O', [0x20] = 'U', [0x21] = '{', [0x22] = 'I', [0x23] = 'P',
    [0x24] = '\r',[0x25] = 'L', [0x26] = 'J', [0x27] = '"', [0x28] = 'K',
    [0x29] = ':', [0x2A] = '|', [0x2B] = '<', [0x2C] = '?', [0x2D] = 'N',
    [0x2E] = 'M', [0x2F] = '>', [0x30] = '\t',[0x31] = ' ', [0x32] = '~',
    [0x33] = '\b',[0x35] = 0x1B,
    [0x4C] = 0x03,
    [0x75] = 0x7F,
    [0x7B] = 0x1C, [0x7C] = 0x1D, [0x7D] = 0x1F, [0x7E] = 0x1E
};

static uint8_t translate_e0_scancode(uint8_t code) {
    switch (code) {
        case 0x48: return 0x7E; /* Up Arrow */
        case 0x50: return 0x7D; /* Down Arrow */
        case 0x4B: return 0x7B; /* Left Arrow */
        case 0x4D: return 0x7C; /* Right Arrow */
        case 0x53: return 0x75; /* Forward Delete */
        case 0x47: return 0x73; /* Home */
        case 0x4F: return 0x77; /* End */
        case 0x49: return 0x74; /* Page Up */
        case 0x51: return 0x79; /* Page Down */
        case 0x1C: return 0x4C; /* Keypad Enter */
        case 0x38: return 0x3A; /* Right Alt -> Option */
        case 0x1D: return 0x3B; /* Right Ctrl -> Control */
        case 0x5B:
        case 0x5C: return 0x37; /* Left/Right GUI -> Command */
        default:   return 0xFF;
    }
}

static void update_mouse_globals(void) {
    uint32_t pt = ((uint32_t)(uint16_t)g_mouse_y << 16) | (uint32_t)(uint16_t)g_mouse_x;
    /* Update MTemp (0x0828) and RawMouse (0x082C), and set CrsrNew (0x08CE) = 0xFF.
     * NEVER overwrite Mouse (0x0830) here: JCrsrTask compares RawMouse != Mouse on each
     * VBL tick to erase/redraw the cursor and copies RawMouse -> Mouse itself! */
    mac_mem_write32(MAC_LM_MTEMP,     pt);
    mac_mem_write32(MAC_LM_RAW_MOUSE, pt);
    mac_mem_write8(MAC_LM_CRSR_NEW,   0xFFU);
    mac_mem_write8(MAC_LM_MB_STATE,   (g_mouse_buttons & 0x01U) ? 0x00U : 0x80U);
}

static void update_keymap_bit(uint8_t mac_code, bool down) {
    if (mac_code >= 128U) {
        return;
    }
    uint32_t byte_idx = mac_code >> 3;
    uint8_t  bit_mask = (uint8_t)(1U << (mac_code & 7U));
    uint8_t  cur = mac_mem_read8(MAC_LM_KEY_MAP + byte_idx);
    if (down) {
        cur |= bit_mask;
    } else {
        cur &= (uint8_t)~bit_mask;
    }
    mac_mem_write8(MAC_LM_KEY_MAP + byte_idx, cur);
}

void adb_bridge_install(void) {
    const vesa_fb_t *fb = vesa_get_fb();
    if (fb->initialized) {
        g_mouse_x = (int32_t)(fb->width / 2U);
        g_mouse_y = (int32_t)(fb->height / 2U);
    }
    g_mouse_buttons = 0;
    g_modifiers     = 0;
    g_caps_lock     = false;
    g_e0_prefix     = false;
    g_events_posted = 0;

    /* Initialize EventQueue header (QHdr @ 0x014A) */
    mac_mem_write16(MAC_LM_EVENT_QUEUE + 0U, 0U); /* qFlags */
    mac_mem_write32(MAC_LM_EVENT_QUEUE + 2U, 0U); /* qHead */
    mac_mem_write32(MAC_LM_EVENT_QUEUE + 6U, 0U); /* qTail */

    /* Clear KeyMap (16 bytes @ 0x0174) and set cursor coupled */
    for (uint32_t i = 0; i < 16U; i++) {
        mac_mem_write8(MAC_LM_KEY_MAP + i, 0U);
    }
    mac_mem_write8(MAC_LM_CRSR_COUPLE, 0xFFU);
    update_mouse_globals();

    kprintf("  [ADB] PS/2 -> Mac EventQueue bridge ready (cursor=%d,%d, EventQueue @ 0x%04X).\n",
            g_mouse_x, g_mouse_y, MAC_LM_EVENT_QUEUE);
}

int16_t adb_bridge_post_event(uint16_t event_what, uint32_t event_msg) {
    g_events_posted++;
    /* Delegate directly to Mac OS's genuine _PostEvent (0xA02F) so the OS EventQueue
     * pool and EvQEl links are never corrupted by manual queue manipulation. */
    time_mgr_post_event(event_what, event_msg);
    return 0; /* noErr */
}

void adb_bridge_poll(void) {
    /* 1. Drain PS/2 keyboard scancodes */
    uint8_t sc = 0;
    while (ps2_kbd_pop(&sc)) {
        if (sc == 0xE0U) {
            g_e0_prefix = true;
            continue;
        }
        bool is_release = (sc & 0x80U) != 0U;
        uint8_t make = sc & 0x7FU;
        uint8_t mac_code = g_e0_prefix ? translate_e0_scancode(make)
                                       : g_ps2_to_mac_key[make];
        g_e0_prefix = false;

        if (mac_code >= 128U) {
            continue;
        }

        /* Track Mac modifier flags (cmdKey=0x0100, shiftKey=0x0200, alphaLock=0x0400, optionKey=0x0800, controlKey=0x1000).
         * Pure modifier keys update KeyMap (0x0174) only and MUST NOT post keyDown/keyUp events
         * (posting keyDown with ASCII 0x00 for Shift causes Mac apps to beep / flash the menu bar). */
        if (mac_code == 0x39U) {
            /* Caps Lock: toggle on key-down, ignore key-up */
            if (!is_release) {
                g_caps_lock = !g_caps_lock;
                if (g_caps_lock) {
                    g_modifiers |= 0x0400U;
                } else {
                    g_modifiers &= (uint16_t)~0x0400U;
                }
                update_keymap_bit(0x39U, g_caps_lock);
            }
            continue;
        }

        uint16_t mod_bit = 0;
        if (mac_code == 0x37U) mod_bit = 0x0100U;      /* Command */
        else if (mac_code == 0x38U) mod_bit = 0x0200U; /* Shift */
        else if (mac_code == 0x3AU) mod_bit = 0x0800U; /* Option */
        else if (mac_code == 0x3BU) mod_bit = 0x1000U; /* Control */

        if (mod_bit != 0U) {
            if (is_release) {
                g_modifiers &= (uint16_t)~mod_bit;
            } else {
                g_modifiers |= mod_bit;
            }
            update_keymap_bit(mac_code, !is_release);
            continue;
        }

        update_keymap_bit(mac_code, !is_release);

        bool shift_down = (g_modifiers & 0x0200U) != 0U;
        uint8_t ch = (uint8_t)(shift_down ? g_mac_key_ascii_shift[mac_code]
                                          : g_mac_key_ascii[mac_code]);
        if (g_caps_lock && !shift_down && ch >= 'a' && ch <= 'z') {
            ch = (uint8_t)(ch - 'a' + 'A');
        }
        uint32_t msg = ((uint32_t)mac_code << 8) | (uint32_t)ch;
        adb_bridge_post_event(is_release ? MAC_EVT_KEY_UP : MAC_EVT_KEY_DOWN, msg);
    }

    /* 2. Drain PS/2 mouse packets */
    ps2_mouse_event_t me;
    const vesa_fb_t *fb = vesa_get_fb();
    int32_t max_x = fb->initialized ? (int32_t)fb->width - 1 : 1023;
    int32_t max_y = fb->initialized ? (int32_t)fb->height - 1 : 767;

    while (ps2_mouse_pop(&me)) {
        g_mouse_x += me.dx;
        g_mouse_y += me.dy;
        if (g_mouse_x < 0) g_mouse_x = 0;
        if (g_mouse_y < 0) g_mouse_y = 0;
        if (g_mouse_x > max_x) g_mouse_x = max_x;
        if (g_mouse_y > max_y) g_mouse_y = max_y;

        uint8_t prev_btn = g_mouse_buttons & 0x01U;
        uint8_t cur_btn  = me.buttons & 0x01U;
        g_mouse_buttons  = me.buttons;

        if (cur_btn) {
            g_modifiers &= (uint16_t)~0x0080U; /* btnState=0 when down */
        } else {
            g_modifiers |= 0x0080U;            /* btnState=1 when up */
        }

        update_mouse_globals();

        if (cur_btn != prev_btn) {
            adb_bridge_post_event(cur_btn ? MAC_EVT_MOUSE_DOWN : MAC_EVT_MOUSE_UP, 0U);
        }
    }
}

uint32_t adb_bridge_get_events_posted(void) {
    return g_events_posted;
}
