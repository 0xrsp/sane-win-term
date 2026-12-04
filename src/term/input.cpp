// STUB (Phase 0) — agent E replaces this.
#include "term/input.h"

u32 input_key(const Term*, u32, u8, char*, u32) { return 0; }
u32 input_char(u32, u8, char*, u32) { return 0; }
u32 input_paste(const Term*, const char*, u32, char* out, u32 cap) {
    if (cap) out[0] = 0;
    return 0;
}
u32 input_mouse(const Term*, u32, bool, bool, u32, u32, u8, char*, u32) { return 0; }
u32 input_focus(const Term*, bool, char*, u32) { return 0; }
