#pragma once

#include "pr/font_set.h"
#include "pr/text.h"

namespace nexus_test {

// These fixtures run serially in one test executable. Keep the platform font
// catalogue and shaping caches warm, but give each Window its own layout
// tree, kit, UI state, clock and link. No case changes the font configuration.
struct SharedFonts {
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    SharedFonts() {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
    }
    SharedFonts(const SharedFonts&) = delete;
    SharedFonts& operator=(const SharedFonts&) = delete;
    ~SharedFonts() {
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }
};

inline SharedFonts& sharedFonts() {
    static SharedFonts shared;
    return shared;
}

} // namespace nexus_test
