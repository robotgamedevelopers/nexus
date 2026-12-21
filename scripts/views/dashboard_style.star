"""Build CSS for a dashboard whose main document has already matched."""

# Bundled stylesheet from src/sprint.h and src/sprint.cpp (01058c7a).
_SPRINT_STYLE = """.brand h1 { position: relative; } .brand h1 #logo { position: absolute; top: 50%; left: 0; width: 0 !important; height: 0 !important; visibility: hidden; }
.brand h1 #wordmark { display: inline !important; width: auto !important; position: relative; top: -.03em; }
a[href^="https://github.com/"][href$="/nova-sprint"], a[href^="https://github.com/"][href$="/nova-sprint/"] { display: none !important; }
footer:has(> a[href^="https://github.com/"][href$="/nova-sprint"]:only-child), footer:has(> a[href^="https://github.com/"][href$="/nova-sprint/"]:only-child) { display: none !important; }

@keyframes nexus-active { 0%,17%,100% {opacity:1} 58.5% {opacity:.55} }
@keyframes nexus-transfer { from {background-color:#a8d5ff} }
@media (prefers-reduced-motion: no-preference) {
  #overall .cell { animation-name:none; }
  #overall:not(.stopped) .cell.merging, #overall:not(.stopped) .cell.review,
  #overall:not(.stopped) .cell.fix, #overall:not(.stopped) .cell.working { animation-name:nexus-active; }
  .cell.flash { animation-name:nexus-transfer; }
}
"""

def _pixels(value):
    hundredths = int(value * 100 + 0.5)
    return str(hundredths // 100) + "." + str(100 + hundredths % 100)[1:] + "px"

def dashboard_page_style(look, fit):
    style = look.get("style", "")
    sprint = style == "@sprint"
    if sprint:
        style = _SPRINT_STYLE
    selector = look.get("fit_selector", "")
    top = fit.get("top", -1)
    if top < 0 or not selector:
        return style
    gap = max(0, fit.get("gap", 0))
    margin = max(gap, fit.get("below", 0))
    if sprint:
        selector += ":not(.folded)"
    style += "\n" + selector + " { display: flex; flex-direction: column; box-sizing: border-box; min-height: calc(100vh - " + _pixels(top + gap) + "); margin-bottom: " + _pixels(margin) + "; }\n"
    if sprint:
        style += selector + " > .spend-body { flex: 1 1 auto; }\n"
    return style
