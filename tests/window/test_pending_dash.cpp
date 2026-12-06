// Pure geometry unit tests for src/pending_dash.h: verifies per-bubble rounded-rectangle centerline perimeter
// snapping, exact dash:gap ratio preservation, 64-step march periodicity, and divide-by-zero / degenerate guards.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "pending_dash.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool near(float a, float b, float tol = 1e-3f) { return std::abs(a - b) <= tol; }

void snapsIntegerPatternsToPerimeter() {
    struct Case {
        float w, h, outline, radius, scale, dashUnits, gapUnits;
    };
    const std::vector<Case> cases = {
        {263.f, 180.f, 3.f, 12.f, 2.0f, 3.f, 2.f},
        {263.f, 180.f, 3.f, 12.f, 2.222f, 3.f, 2.f},
        {44.f, 34.f, 3.f, 12.f, 1.0f, 3.f, 2.f},
        {80.f, 44.f, 3.f, 12.f, 1.5f, 3.f, 2.f},
        {1200.f, 600.f, 3.f, 12.f, 2.0f, 3.f, 2.f},
        {263.f, 180.f, 3.f, 12.f, 2.0f, 1.f, 1.f},
        {263.f, 180.f, 3.f, 12.f, 2.0f, 5.f, 1.f},
        {263.f, 180.f, 3.f, 12.f, 2.0f, 0.5f, 1.5f},
    };
    for (const auto& c : cases) {
        const float sw = c.outline * c.scale;
        const float r = c.radius * c.scale;
        for (unsigned step = 0; step < 64; ++step) {
            const auto d = nexus::pendingDashPattern(c.w, c.h, sw, r, c.dashUnits, c.gapUnits, step);
            CHECK(d.draw && d.dashed);
            CHECK(d.count >= 1.f && near(d.count, std::round(d.count), 1e-5f));
            CHECK(near(d.dash + d.gap, d.period, 1e-4f));
            CHECK(near(d.count * d.period, d.perimeter, 1e-2f));
            CHECK(near(d.dash / d.period, c.dashUnits / (c.dashUnits + c.gapUnits), 1e-4f));
            CHECK(near(d.dashOffset, -d.period * float(step) / 64.f, 1e-4f));
        }
    }

    // 100 varied bubble dimensions from tiny 1-char (44x34) to wide multi-line (1200x600).
    for (int i = 0; i < 100; ++i) {
        const float w = 44.f + float((i * 73) % 1157);
        const float h = 34.f + float((i * 41) % 567);
        const float scale = 1.0f + float(i % 5) * 0.35f;
        const float sw = 3.f * scale;
        const auto d = nexus::pendingDashPattern(w, h, sw, 12.f * scale, 3.f, 2.f, unsigned(i % 64));
        CHECK(d.draw && d.dashed);
        CHECK(d.count >= 1.f);
        CHECK(near(d.count * (d.dash + d.gap), d.perimeter, 1e-2f));
        CHECK(near(d.dash / (d.dash + d.gap), 0.6f, 1e-4f));
        CHECK(d.radius >= 0.f && d.radius <= 0.5f * std::min(w - sw, h - sw) + 1e-4f);
    }
}

void degenerateAndFallbackGuards() {
    // Non-positive width or box smaller than stroke -> draw = false.
    CHECK(!nexus::pendingDashPattern(200.f, 100.f, 0.f, 12.f, 3.f, 2.f, 0).draw);
    CHECK(!nexus::pendingDashPattern(6.f, 100.f, 6.f, 12.f, 3.f, 2.f, 0).draw);
    CHECK(!nexus::pendingDashPattern(200.f, 5.f, 6.f, 12.f, 3.f, 2.f, 0).draw);
    // dash_units <= 0 -> draw = false (no divide-by-zero).
    CHECK(!nexus::pendingDashPattern(263.f, 180.f, 6.f, 24.f, 0.f, 2.f, 0).draw);
    CHECK(!nexus::pendingDashPattern(263.f, 180.f, 6.f, 24.f, -1.f, 2.f, 0).draw);
    // gap_units <= 0 -> solid outline fallback without divide-by-zero.
    const auto solid = nexus::pendingDashPattern(263.f, 180.f, 6.f, 24.f, 3.f, 0.f, 12);
    CHECK(solid.draw && !solid.dashed && solid.perimeter > 0.f);
    // Pill corner clamping when height < 2 * radius.
    const auto pill = nexus::pendingDashPattern(200.f, 30.f, 4.f, 40.f, 3.f, 2.f, 7);
    CHECK(pill.draw && pill.dashed && near(pill.radius, 13.f, 1e-4f));
    constexpr float kPi = 3.14159265358979323846f;
    CHECK(near(pill.perimeter, 2.f * (196.f + 26.f) - (8.f - 2.f * kPi) * 13.f, 1e-3f));
}

} // namespace

int main() {
    snapsIntegerPatternsToPerimeter();
    degenerateAndFallbackGuards();
    if (failures != 0) {
        std::fprintf(stderr, "pending_dash_unit: %d failures\n", failures);
        return 1;
    }
    std::printf("pending_dash_unit: all checks passed\n");
    return 0;
}
