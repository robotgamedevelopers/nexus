#include "sync.h"

#include <memory>

int main() {
    nexus::app::store::MemFs mem;
    std::unique_ptr<nexus::app::store::Store> store;
    if (!nexus::app::store::Store::open(mem, "probe", nexus::app::store::OpenOptions{}, store).is_ok()) return 1;
    nexus::app::sync::MemoryChannelPair channels;
    nexus::app::sync::ServerSync srv(*store, channels.server_side());
    nexus::app::sync::WindowSync win(channels.window_side());
    (void)srv.start();
    (void)win.tick();
    (void)srv.tick();
    (void)win.tick();
    nexus::app::store::Bytes ho;
    (void)win.save_handover(ho);
    (void)win.restore_handover(ho);
    srv.stop();
    (void)store->close();
    return 0;
}
