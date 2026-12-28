#pragma once

#include <cstddef>
#include <cstdint>
#include <gtk/gtk.h>

namespace orion::gtk {

const double SUSPENDED_FAVICON_ALPHA = 0.7;

GdkTexture* create_transparent_grayscale_favicon(GdkTexture* src, double alpha);
GdkTexture* convert_g_themed_icon_to_texture(GThemedIcon* icon, int size);
GdkTexture* convert_icon_to_texture(GIcon* icon, int size);

// Decodes WebP / JPEG / PNG in-process with direct downscaling to <= max_w x max_h
// (bypassing out-of-process glycin-image-rs + bwrap daemons that hold ~57 MB PSS).
// Rejects images whose source dimensions exceed max_source_side (setting *out_rejected = true).
// Falls back cleanly to gdk-pixbuf / GdkTexture only for unsupported formats.
GdkTexture* load_scaled_texture_from_bytes_in_process(
    const uint8_t* data,
    size_t len,
    int max_w,
    int max_h,
    int max_source_side = 16384,
    bool* out_rejected = nullptr);
GdkTexture* load_scaled_texture_in_process(const char* path, int max_w, int max_h);

} // namespace orion::gtk