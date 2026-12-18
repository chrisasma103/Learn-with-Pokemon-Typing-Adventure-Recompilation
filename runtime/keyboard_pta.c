// Universal PC Keyboard Peripheral Emulation for Learn with Pokemon: Typing Adventure (EUR / UZPP).
//
// Translates any host PC keyboard input (layout-independent Unicode text + special keys)
// into the exact 32-bit event format expected by the game's wireless Bluetooth keyboard driver:
//   bits  0..15: UTF-16 character code or PTA special keycode
//   bits 16..23: HID usage / keyID (from UZPP EUR typingMap)
//   bits 24..31: modifier flags
#include "compat.h"
#include "ds.h"
#include "keyboard_pta.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Global Bluetooth wireless keyboard enable flag in UZPP EUR RAM (0x020C87D7)
#define PTA_KBD_ENABLE_ADDR 0x020C87D7u

// Sorted (character, keyID) pairs for UZPP EUR
typedef struct {
    uint16_t ch;
    uint16_t key_id;
} CharKeyID;

static const CharKeyID g_typing_map[] = {
    {0x0008, 0x2A}, {0x0009, 0x2B}, {0x000D, 0x28}, {0x0020, 0x2C},
    {0x0021, 0x1E}, {0x0022, 0x34}, {0x0023, 0x32}, {0x0024, 0x21},
    {0x0025, 0x22}, {0x0026, 0x24}, {0x0027, 0x34}, {0x0028, 0x26},
    {0x0029, 0x27}, {0x002A, 0x25}, {0x002B, 0x2E}, {0x002C, 0x36},
    {0x002D, 0x2D}, {0x002E, 0x37}, {0x002F, 0x38}, {0x0030, 0x27},
    {0x0031, 0x1E}, {0x0032, 0x1F}, {0x0033, 0x20}, {0x0034, 0x21},
    {0x0035, 0x22}, {0x0036, 0x23}, {0x0037, 0x24}, {0x0038, 0x25},
    {0x0039, 0x26}, {0x003A, 0x33}, {0x003B, 0x33}, {0x003C, 0x36},
    {0x003D, 0x2E}, {0x003E, 0x37}, {0x003F, 0x38}, {0x0040, 0x1F},
    {0x0041, 0x04}, {0x0042, 0x05}, {0x0043, 0x06}, {0x0044, 0x07},
    {0x0045, 0x08}, {0x0046, 0x09}, {0x0047, 0x0A}, {0x0048, 0x0B},
    {0x0049, 0x0C}, {0x004A, 0x0D}, {0x004B, 0x0E}, {0x004C, 0x0F},
    {0x004D, 0x10}, {0x004E, 0x11}, {0x004F, 0x12}, {0x0050, 0x13},
    {0x0051, 0x14}, {0x0052, 0x15}, {0x0053, 0x16}, {0x0054, 0x17},
    {0x0055, 0x18}, {0x0056, 0x19}, {0x0057, 0x1A}, {0x0058, 0x1B},
    {0x0059, 0x1C}, {0x005A, 0x1D}, {0x005B, 0x2F}, {0x005C, 0x64},
    {0x005D, 0x30}, {0x005E, 0x23}, {0x005F, 0x2D}, {0x0060, 0x35},
    {0x0061, 0x04}, {0x0062, 0x05}, {0x0063, 0x06}, {0x0064, 0x07},
    {0x0065, 0x08}, {0x0066, 0x09}, {0x0067, 0x0A}, {0x0068, 0x0B},
    {0x0069, 0x0C}, {0x006A, 0x0D}, {0x006B, 0x0E}, {0x006C, 0x0F},
    {0x006D, 0x10}, {0x006E, 0x11}, {0x006F, 0x12}, {0x0070, 0x13},
    {0x0071, 0x14}, {0x0072, 0x15}, {0x0073, 0x16}, {0x0074, 0x17},
    {0x0075, 0x18}, {0x0076, 0x19}, {0x0077, 0x1A}, {0x0078, 0x1B},
    {0x0079, 0x1C}, {0x007A, 0x1D}, {0x007B, 0x2F}, {0x007C, 0x64},
    {0x007D, 0x30}, {0x007E, 0x32}, {0x00A3, 0x20}, {0x20AC, 0x08},
    {0xE048, 0x52}, {0xE04B, 0x50}, {0xE04D, 0x4F}, {0xE050, 0x51},
    {0xFF00, 0x72}, {0xFF01, 0x71}, {0xFF02, 0x70}, {0xFF04, 0x73},
    {0xFF06, 0x39}, {0xFF07, 0x75}, {0xFF08, 0x74}, {0xFF0B, 0x76},
};

static uint8_t find_key_id(uint16_t ch) {
    int lo = 0, hi = (int)(sizeof(g_typing_map) / sizeof(g_typing_map[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (g_typing_map[mid].ch < ch) lo = mid + 1;
        else if (g_typing_map[mid].ch > ch) hi = mid - 1;
        else return (uint8_t)g_typing_map[mid].key_id;
    }
    return 0xFF;
}

#define KBD_Q_SIZE 128
static uint32_t g_q[KBD_Q_SIZE];
static volatile int g_q_rd, g_q_wr;
static CRITICAL_SECTION g_q_cs;
static int g_q_init;
static volatile int g_kbd_connected = 1;
static uint16_t g_arrow_pulse;  // 1-frame pulse for 0x020C87E2 (bit0=Up, bit1=Down, bit2=Right, bit3=Left)

static void ensure_init(void) {
    if (!g_q_init) {
        InitializeCriticalSection(&g_q_cs);
        g_q_init = 1;
    }
}

void pta_kbd_push(uint16_t ch, uint8_t mod_flags) {
    ensure_init();
    uint8_t kid = find_key_id(ch);
    uint32_t ev = ((uint32_t)mod_flags << 24) | ((uint32_t)kid << 16) | (uint32_t)ch;
    EnterCriticalSection(&g_q_cs);
    int nxt = (g_q_wr + 1) % KBD_Q_SIZE;
    if (nxt != g_q_rd) {
        g_q[g_q_wr] = ev;
        g_q_wr = nxt;
    }
    if (ch == PTA_KEY_UP)    g_arrow_pulse |= 0x0001u;
    if (ch == PTA_KEY_DOWN)  g_arrow_pulse |= 0x0002u;
    if (ch == PTA_KEY_RIGHT) g_arrow_pulse |= 0x0004u;
    if (ch == PTA_KEY_LEFT)  g_arrow_pulse |= 0x0008u;
    g_kbd_connected = 1;
    LeaveCriticalSection(&g_q_cs);
}

void pta_kbd_push_text(const char *utf8) {
    const unsigned char *p = (const unsigned char *)utf8;
    while (*p) {
        uint32_t cp = *p++;
        int more = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
        cp &= more == 3 ? 0x07 : more == 2 ? 0x0F : more == 1 ? 0x1F : 0x7F;
        while (more-- && (*p & 0xC0) == 0x80) cp = (cp << 6) | (*p++ & 0x3F);
        if (cp <= 0xFFFF) pta_kbd_push((uint16_t)cp, 0);
    }
}

void pta_kbd_frame(void) {
    ensure_init();
    // Emulate a ready Broadcom BCM2070 Bluetooth chip + connected keyboard:
    //   0x020C87D0 = 0 (BT init not busy)
    //   0x020C87D1 = 1 (BT init succeeded; 2 = hardware error)
    //   0x020C87D7 = 1 (wireless keyboard connected & enabled)
    //   0x020C87E2 = 16-bit arrow navigation bitmask (bit0=Up, bit1=Down, bit2=Right, bit3=Left)
    g_main[0x020C87D0u & 0x3FFFFFu] = 0;
    g_main[0x020C87D1u & 0x3FFFFFu] = 1;
    if (g_kbd_connected) {
        g_main[PTA_KBD_ENABLE_ADDR & 0x3FFFFFu] = 1;
    }
    EnterCriticalSection(&g_q_cs);
    uint16_t arrows = g_arrow_pulse;
    g_arrow_pulse = 0;
    LeaveCriticalSection(&g_q_cs);
    memcpy(g_main + (0x020C87E2u & 0x3FFFFFu), &arrows, 2);
    // Emulate BCM2070 SPI flash completion so T_02019854 / T_0201B384 / T_0201B3B4
    // do not wait forever for non-existent BCM2070 flash hardware (actual saves are handled by save_pta.c).
    uint32_t zero = 0;
    memcpy(g_main + (0x020C8CC0u & 0x3FFFFFu), &zero, 4);  // A_0206C3D8: BCM2070 busy = 0
    uint32_t bk;
    memcpy(&bk, g_main + (0x020C30CCu & 0x3FFFFFu), 4);
    if ((bk & 0xFF000000u) == 0x02000000u) {
        uint32_t off = bk & 0x3FFFFFu;
        if (off + 0x9050u <= sizeof(g_main)) {
            // Keep bit 0 (0x01 = backup initialized/ready) set so T_020194BA actually writes saves;
            // only clear error (0x04) and async busy (0x08) flags so callers don't wait on BCM2070 flash.
            g_main[off + 0x9010u] = (uint8_t)((g_main[off + 0x9010u] & ~0x0Cu) | 0x01u);
            uint32_t b3 = off + 0x9014u;
            memcpy(g_main + b3 + 0u, &zero, 4);
            memcpy(g_main + b3 + 12u, &zero, 4);
            g_main[b3 + 0x18u] = 0xFF;                 // signed < 0 => idle
            memcpy(g_main + b3 + 28u, &zero, 4);
            memcpy(g_main + off + 0x9040u, &zero, 4);  // BCM2070 flash result = 0 (OK)
            g_main[off + 0x9044u] = 1;                 // backup mounted / enabled (T_02018FDC)
            memcpy(g_main + off + 0x9048u, &zero, 4);  // last error = 0 (OK)
        }
    }
}

void pta_get_input(Cpu *c) {
    ensure_init();
    uint32_t ev = 0;
    EnterCriticalSection(&g_q_cs);
    if (g_q_rd != g_q_wr) {
        ev = g_q[g_q_rd];
        g_q_rd = (g_q_rd + 1) % KBD_Q_SIZE;
    }
    LeaveCriticalSection(&g_q_cs);
    if (ev && getenv("PTA_KBD_LOG")) {
        fprintf(stderr, "[kbd] delivered event %08X (ch=%04X id=%02X mod=%02X)\n",
                ev, ev & 0xFFFF, (ev >> 16) & 0xFF, ev >> 24);
    }
    c->r[0] = ev;
}

void pta_skip_kbd_popup(Cpu *c) {
    // Returning 0 immediately finishes Overlay 4's wireless keyboard registration popup
    // and transitions straight to the Title Screen with the PC keyboard enabled.
    c->r[0] = 0;
}
