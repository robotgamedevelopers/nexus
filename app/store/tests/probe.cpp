#include "store.h"

#include <memory>

int main() {
    nexus::app::store::MemFs mem;
    std::unique_ptr<nexus::app::store::Store> s;
    nexus::app::store::OpenOptions opts;
    auto st = nexus::app::store::Store::open(mem, "probe", opts, s);
    if (!st.is_ok()) return 1;
    auto tx = s->begin();
    (void)tx->put("cards", "c1", {1, 2, 3});
    (void)tx->commit();
    (void)s->compact();
    (void)s->close();
    return 0;
}
