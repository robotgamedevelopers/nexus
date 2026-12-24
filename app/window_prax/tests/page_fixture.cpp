#include "page_fixture.h"

#include "page/page_view.h"
#include "prax_painter.h"

#include <atomic>
#include <cstdint>
#include <utility>

namespace nexus::app::window_prax {

struct PageFixture::World {
    std::string html;
    std::atomic<double> ms{0};
    PageHost host{};

    static void answer(void* context, PrFetchInterceptRequest* request) {
        const World& w = *static_cast<World*>(context);
        const PrFetchHeader type{"Content-Type", "text/html; charset=utf-8"};
        const PrFetchInterceptResponse response{.status = 200, .type = PrFetchResponseType_Basic, .headers = &type,
            .headerCount = 1, .body = PrByteView{reinterpret_cast<const std::uint8_t*>(w.html.data()), w.html.size()},
            .url = {}};
        prFetchInterceptRequestRespond(request, &response);
    }
    static double now(void* context) { return static_cast<World*>(context)->ms.load(); }
    static double wall(void* context) { return 1794326567000.0 + now(context); }
};

PageFixture::PageFixture(std::string html) : world_(std::make_unique<World>()) {
    world_->html = std::move(html);
    world_->host = {World::answer, world_.get(), World::now, World::wall, world_.get()};
}
PageFixture::~PageFixture() = default;

std::shared_ptr<engine::WindowPainter> PageFixture::make_painter() const { return make_prax_painter(&world_->host); }
void PageFixture::advance_ms(double ms) { world_->ms = world_->ms.load() + ms; }

}  // namespace nexus::app::window_prax
