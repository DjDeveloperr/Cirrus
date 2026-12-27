#pragma once

#include <gtk/gtk.h>

void dew_mpris_init(GtkApplication* app);
void dew_mpris_shutdown();
void dew_mpris_on_webview_audio_changed(GObject* webview);
