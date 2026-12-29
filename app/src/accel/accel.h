#pragma once

#include <gtk/gtk.h>
#include <compare>
#include <optional>
#include <string>
#include <vector>

typedef struct _OrionApp OrionApp;

namespace orion {

struct ActionAccel
{
    std::string action_name;
    std::vector<std::string> accels;
    GtkPropagationPhase phase = GTK_PHASE_BUBBLE; // currently only supports bubble and capture
};

struct NormalizedAccel
{
    guint keyval = 0;
    GdkModifierType mods = GDK_NO_MODIFIER_MASK;

    bool operator==(const NormalizedAccel&) const = default;
    auto operator<=>(const NormalizedAccel&) const = default;
};

std::optional<NormalizedAccel> normalize_accel_string(const std::string& accel);
const std::vector<ActionAccel>& get_registered_accels();

void register_accels(OrionApp* app);
void undo_tab_close_accel_set_enabled(OrionApp* app, bool is_enabled);
void register_ctrl_num_accels(OrionApp* app);

} // namespace orion
