# rescue_font (8x16 Monospace Bitmap Font)

Self-contained C99 8x16 monospace bitmap glyph data for Nexus Core Layer 9
(`core/rescue/`):

- **Count**: 362 glyphs (5792 bytes in `.rodata`)
- **Coverage**:
  - `U+0020..U+007E` (95 ASCII printable glyphs, MIT `u_vga16`)
  - `U+00A0..U+00FF` (96 Latin-1 printable glyphs, MIT `u_vga16`)
  - `U+2500..U+257F` (128 Unicode Box Drawing glyphs, public domain)
  - `U+2580..U+259F` (32 Unicode Block Elements glyphs, public domain)
  - Arrows (`← ↑ → ↓`), bullet (`•`), ellipsis (`…`), squares (`■ □`), check/cross (`✓ ✗`), and hollow replacement box (`□`) for unknown codepoints.
