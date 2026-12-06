#include "window.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define NEXUS_UNDER_SAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define NEXUS_UNDER_SAN 1
#endif

#if !defined(NEXUS_UNDER_SAN)
namespace {
thread_local bool g_count_allocs = false;
thread_local std::size_t g_alloc_calls = 0;
}  // namespace
void* operator new(std::size_t sz) {
    if (g_count_allocs) ++g_alloc_calls;
    if (sz == 0) sz = 1;
    void* p = std::malloc(sz);
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void* operator new[](std::size_t sz) { return ::operator new(sz); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
#else
namespace {
bool g_count_allocs = false;
std::size_t g_alloc_calls = 0;
}  // namespace
#endif

int main() {
    using namespace nexus::app::window;

    WidgetTree tree;
    WidgetNode root;
    root.kind = WidgetKind::Column;
    root.style.padding = 12.0f;
    root.style.gap = 6.0f;
    const std::uint32_t root_id = tree.add_node(std::move(root));

    WidgetNode toolbar;
    toolbar.kind = WidgetKind::Toolbar;
    toolbar.style.fixed_h = 36.0f;
    const std::uint32_t tb_id = tree.add_node(std::move(toolbar), root_id);
    for (int i = 0; i < 6; ++i) {
        WidgetNode b;
        b.kind = WidgetKind::Button;
        b.focusable = true;
        b.interactive = true;
        b.style.fixed_w = 90.0f;
        b.label = "Btn";
        b.action_id = "act";
        tree.add_node(std::move(b), tb_id);
    }

    WidgetNode split;
    split.kind = WidgetKind::Split;
    split.style.flex_grow = 1.0f;
    split.style.split_ratio = 0.55f;
    const std::uint32_t sp_id = tree.add_node(std::move(split), root_id);

    WidgetNode grid;
    grid.kind = WidgetKind::Grid;
    grid.style.grid_cols = 4;
    const std::uint32_t grid_id = tree.add_node(std::move(grid), sp_id);

    // Populate ~490 rich dashboard + transcript widgets (total >= 500 nodes):
    for (int i = 0; i < 160; ++i) {
        WidgetNode card;
        card.kind = WidgetKind::Card;
        const std::uint32_t cid = tree.add_node(std::move(card), grid_id);

        WidgetNode sp;
        sp.kind = (i % 3 == 0) ? WidgetKind::Sparkline : ((i % 3 == 1) ? WidgetKind::Meter : WidgetKind::Badge);
        sp.meter_value = 0.42f;
        sp.series = {0.1f, 0.3f, 0.7f, 0.5f, 0.9f};
        sp.label = "metric";
        tree.add_node(std::move(sp), cid);

        WidgetNode bt;
        bt.kind = WidgetKind::Button;
        bt.interactive = true;
        bt.focusable = true;
        bt.label = "Run";
        bt.action_id = "run_card";
        tree.add_node(std::move(bt), cid);
    }

    WidgetNode right_col;
    right_col.kind = WidgetKind::Column;
    const std::uint32_t rcol_id = tree.add_node(std::move(right_col), sp_id);

    WidgetNode scroll;
    scroll.kind = WidgetKind::Scroll;
    scroll.style.flex_grow = 1.0f;
    scroll.row_height = 24.0f;
    scroll.total_rows = 2000;
    scroll.scroll_y = 240.0f;
    const std::uint32_t sc_id = tree.add_node(std::move(scroll), rcol_id);

    for (int i = 0; i < 12; ++i) {
        WidgetNode msg;
        msg.kind = (i % 2 == 0) ? WidgetKind::Markdown : WidgetKind::CodeDiff;
        msg.style.fixed_h = 44.0f;
        msg.text = "Streaming AI output packet with syntax and status checks.";
        tree.add_node(std::move(msg), sc_id);
    }

    WidgetNode kr;
    kr.kind = WidgetKind::KnightRider;
    kr.style.fixed_h = 28.0f;
    kr.cursor_look = nexus::app::sync::CursorLook::Pulse;
    kr.cursor_agents = 40;
    tree.add_node(std::move(kr), rcol_id);

    WidgetNode comp;
    comp.kind = WidgetKind::Composer;
    comp.style.fixed_h = 56.0f;
    comp.focusable = true;
    comp.interactive = true;
    comp.text = "Draft message...";
    const std::uint32_t comp_id = tree.add_node(std::move(comp), rcol_id);

    if (tree.nodes().size() < 500) {
        std::fprintf(stderr, "expected >= 500 widgets, got %zu\n", tree.nodes().size());
        return 1;
    }

    ChromeConfig chrome;
    const ResponsiveMetrics metrics =
        compute_responsive_metrics(chrome, FormFactor::Desktop, 1440.0f, 900.0f, {}, false, false);
    ClientLock lock(600.0, false);  // unlocked session for 240 Hz live render pass
    WidgetRenderer renderer(4u * 1024u * 1024u);
    renderer.set_prompt_widget_id(comp_id);
    DiagnosticBannerState diag{true, grid_id, "sprint_panel", "Starlark warning — last-good view kept", "line 14: nil", true};

    // Warmup 100 frames
    for (int w = 0; w < 100; ++w) {
        (void)renderer.render_frame(tree, &diag, 1, lock, metrics, static_cast<std::uint64_t>(w));
    }

    constexpr int kFrames = 10000;
    std::vector<double> frame_us;
    frame_us.reserve(kFrames);

    g_alloc_calls = 0;
    g_count_allocs = true;
    const auto t_start = std::chrono::steady_clock::now();
    std::uint64_t sink = 0;
    for (int f = 0; f < kFrames; ++f) {
        const auto f0 = std::chrono::steady_clock::now();
        tree.nodes_mut()[sc_id].scroll_y = static_cast<float>((f % 500) * 2);
        const RenderedFrame rf =
            renderer.render_frame(tree, &diag, 1, lock, metrics, static_cast<std::uint64_t>(f));
        const HitEntry* hit = renderer.hit_test(400.0f + static_cast<float>(f % 400), 200.0f + static_cast<float>(f % 300));
        const auto f1 = std::chrono::steady_clock::now();
        sink += rf.cmd_count + (hit != nullptr ? 1u : 0u);
        frame_us.push_back(std::chrono::duration<double, std::micro>(f1 - f0).count());
        if (rf.arena_overflow) {
            g_count_allocs = false;
            std::fprintf(stderr, "FrameArena overflow at frame %d\n", f);
            return 1;
        }
    }
    const auto t_end = std::chrono::steady_clock::now();
    g_count_allocs = false;

    const double total_ms = std::chrono::duration<double, std::milli>(t_end - t_start).count();
    std::sort(frame_us.begin(), frame_us.end());
    double sum_us = 0.0;
    for (double v : frame_us) sum_us += v;
    const double mean_us = sum_us / static_cast<double>(kFrames);
    const double p95_us = frame_us[static_cast<std::size_t>(kFrames * 95 / 100)];
    const double p99_us = frame_us[static_cast<std::size_t>(kFrames * 99 / 100)];
    const double max_us = frame_us.back();
    const double fps = static_cast<double>(kFrames) / (total_ms / 1000.0);

    std::printf("240Hz benchmark: widgets=%zu frames=%d steady_allocs=%zu total=%.2fms mean=%.2fus p95=%.2fus p99=%.2fus max=%.2fus peak_arena=%zuB throughput=%.0fHz sink=%llu\n",
                tree.nodes().size(), kFrames, g_alloc_calls, total_ms, mean_us, p95_us, p99_us, max_us,
                renderer.arena().peak_used_bytes(), fps, static_cast<unsigned long long>(sink));

    if (g_alloc_calls != 0) {
        std::fprintf(stderr, "FAILED: steady-state heap allocations = %zu (expected 0)\n", g_alloc_calls);
        return 1;
    }
#if !defined(NEXUS_UNDER_SAN)
    if (mean_us >= 500.0 || p99_us >= 500.0) {
        std::fprintf(stderr, "FAILED: mean=%.2fus or p99=%.2fus >= 500us budget\n", mean_us, p99_us);
        return 1;
    }
#endif
    return 0;
}
