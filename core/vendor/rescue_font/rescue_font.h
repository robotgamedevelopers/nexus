#ifndef NEXUS_CORE_VENDOR_RESCUE_FONT_H
#define NEXUS_CORE_VENDOR_RESCUE_FONT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NEXUS_RESCUE_FONT_WIDTH 8
#define NEXUS_RESCUE_FONT_HEIGHT 16

/* Returns a 16-byte MSB-left row bitmap for `codepoint`, or the replacement box glyph. */
const uint8_t* nexus_rescue_glyph_8x16(uint32_t codepoint);

/* Total distinct 8x16 glyphs compiled into the built-in rescue font table. */
uint32_t nexus_rescue_glyph_count(void);

#ifdef __cplusplus
}
#endif

#endif
