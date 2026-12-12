// A template is a snapshot at connect, never a return channel for a window's own settings.
// It can replace only the settings changed since this machine's last successful receipt.
#pragma once

#include <string>

namespace nexus {

// Called only from the window's bundle worker, never its frame or the link thread.
bool takeClientTemplate(const std::string& home, const std::string& bytes, std::string& why);

// The window that promoted its own settings already has them. Record only the returned
// template's origin and revision after the server has confirmed publication.
bool rememberTemplate(const std::string& home, const std::string& stamp, std::string& why);

} // namespace nexus
