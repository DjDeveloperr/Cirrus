#pragma once

#include <string>

namespace orion::gtk {

// Returns the self-contained isolated-world script injected at document-end on
// top-level frames for one-click extension installation on Chrome Web Store
// and Firefox Add-ons (AMO).
std::string get_store_install_script();

} // namespace orion::gtk
