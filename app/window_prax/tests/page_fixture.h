// A Prax painter whose dashboards' pages are one page kept in memory, over a clock the test moves: no socket. Plain
// C++17, for the tests of the whole engine; Prax's own headers are in page_fixture.cpp.
#pragma once

#include "app/engine/window_painter.h"

#include <memory>
#include <string>

namespace nexus::app::window_prax {

class PageFixture {
public:
    explicit PageFixture(std::string html);
    ~PageFixture();
    std::shared_ptr<engine::WindowPainter> make_painter() const;   // which this must outlive
    void advance_ms(double ms);

private:
    struct World;
    std::unique_ptr<World> world_;
};

}  // namespace nexus::app::window_prax
