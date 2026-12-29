#pragma once

#include <gtk/gtk.h>
#include <adwaita.h>

#define CIRRUS_TYPE_SHORTCUTS_DIALOG (cirrus_shortcuts_dialog_get_type())

G_DECLARE_FINAL_TYPE(CirrusShortcutsDialog, cirrus_shortcuts_dialog, CIRRUS, SHORTCUTS_DIALOG, AdwDialog)

AdwDialog* shortcuts_dialog_new(void);
void shortcuts_dialog_present(GtkWidget* parent);
