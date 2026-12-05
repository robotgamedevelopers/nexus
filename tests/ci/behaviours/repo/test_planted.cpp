// Planted test for .github/behaviours-check.sh --selftest: each behaviour's line carries its mark.
static void overlayOpacity() {
    check(stock.overlay_opacity == 0.9, "opacity");  // behaviour: overlay-opacity
    check(stock.loaded, "loaded");
}

static void personBold() {
    check(!style.person_bold, "regular weight");  // behaviour: person-bold
}
