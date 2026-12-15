# A planted map for build_unit_doc_paths_detects (tests/build/doc_paths_check.cmake)

Real paths pass: `core/CMakeLists.txt`, `src/server/supervisor.h`, `drivers/rpc/nexus_rpc/`, `models/*.tla`, `AGENTS.md`.
Names that are not repository paths are not checked: `nexus_bus_send`, `~/.nexus/server`, `Hub::sendBus`.
The planted ones, which the check must name: `src/server/no_such_file.cpp`, `core/no_such_v2_file.cpp`.
