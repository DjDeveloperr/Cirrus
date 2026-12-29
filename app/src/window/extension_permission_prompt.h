#pragma once

#include <gtk/gtk.h>

#include <functional>
#include <string>
#include <vector>

namespace orion::gtk {

void show_extension_permission_prompt(
    GtkWidget* parent,
    const std::string& extension_name,
    const std::vector<std::string>& permissions,
    const std::vector<std::string>& origins,
    std::function<void(bool granted)> on_decision);

} // namespace orion::gtk
