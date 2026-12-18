#pragma once
#include <stdint.h>

typedef struct Cpu Cpu;

// Push a UTF-16 character or special PTA keycode into the wireless keyboard queue.
// mod_flags: bit 0 = Shift, bit 1 = AltGr/Fn (optional; 0 is fine for text input).
void pta_kbd_push(uint16_t ch, uint8_t mod_flags);

// Push an ASCII string (used by automated test scripts).
void pta_kbd_push_text(const char *utf8);

// Update wireless keyboard connected flag in NDS RAM once per frame / on input.
void pta_kbd_frame(void);

// Hook replacing T_0205AEB8 (GetInput). Pops next 32-bit key event into c->r[0].
void pta_get_input(Cpu *c);

// Special PTA keycodes (matching UZPP EUR typingMap)
enum {
    PTA_KEY_BACKSPACE = 0x0008,
    PTA_KEY_TAB       = 0x0009,
    PTA_KEY_ENTER     = 0x000D,
    PTA_KEY_SPACE     = 0x0020,
    PTA_KEY_UP        = 0xE048,
    PTA_KEY_LEFT      = 0xE04B,
    PTA_KEY_RIGHT     = 0xE04D,
    PTA_KEY_DOWN      = 0xE050,
    PTA_KEY_LSHIFT    = 0xFF00,
    PTA_KEY_RSHIFT    = 0xFF01,
    PTA_KEY_CTRL      = 0xFF02,
    PTA_KEY_LALT      = 0xFF04,
    PTA_KEY_CAPSLOCK  = 0xFF06,
    PTA_KEY_FN        = 0xFF07,
    PTA_KEY_HOME      = 0xFF08,
    PTA_KEY_RALT      = 0xFF0B,
};
