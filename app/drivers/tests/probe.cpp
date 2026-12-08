#include "sessions.h"

int main() {
    auto ver = nexus::app::drivers::proto::kProtocolVersion;
    return ver == 1 ? 0 : 1;
}
