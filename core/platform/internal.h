// nexus core, layer 1: what the platform's tests and model walks reach that core's other layers do not.
#pragma once

#include "platform.h"

namespace nexus::core::platform::internal {

// durable_replace's steps, in order (models/CoreDurable.tla names the same ones). On Windows sync_dir does nothing:
// the rename is written through.
enum Step { open_temp = 1, write_temp = 2, sync_temp = 3, close_temp = 4, rename_temp = 5, sync_dir = 6 };

// durable_replace, stopped right after step `stop_after` as a process that died there would stop: nothing cleaned
// up. 0 runs it whole. A stopped run returns Code::os with "stopped after step N" in `what`.
Status durable_replace_until(const std::string& path, const void* data, std::size_t size, int stop_after);

// The name of the temporary file durable_replace writes for `path`.
std::string temp_path(const std::string& path);

}  // namespace nexus::core::platform::internal
