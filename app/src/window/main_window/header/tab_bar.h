#pragma once

#include <gtk/gtk.h>
#include <adwaita.h>

#include "window/orion_webview_tabview_widgets/orion_webview_tab_view.h"
#include "window/orion_webview_tabview_widgets/orion_webview_tab_content.h"

#define APP_TAB_BAR_TYPE (tab_bar_get_type ())

G_DECLARE_FINAL_TYPE(TabBar, tab_bar, APP, TAB_BAR, GtkBox)

void tab_bar_set_tab_view(TabBar* self, OrionWebviewTabView* tab_view);
void tab_bar_set_swipe_progress(TabBar* self, double progress);

// Safari Compact Tabs: host the live address bar overlay directly inside the active tab slot
// in its exact tab-order position (zero duplicate active tab).
void tab_bar_set_compact_address_widget(TabBar* self, GtkWidget* address_widget);
GtkWidget* tab_bar_get_compact_address_widget(TabBar* self);
void tab_bar_detach_compact_address_widget(TabBar* self, GtkBox* dest_box);
