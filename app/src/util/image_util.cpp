#include "image_util.h"
#include <common/src/log.h>
#include <common/src/defer.h>

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(CIRRUS_HAVE_LIBWEBP) && CIRRUS_HAVE_LIBWEBP
#include <webp/decode.h>
#endif

#if defined(CIRRUS_HAVE_LIBJPEG) && CIRRUS_HAVE_LIBJPEG
#include <jpeglib.h>
#endif

namespace orion::gtk {

// The caller takes ownership of the data and is responsible for freeing it.
GdkTexture*
create_transparent_grayscale_favicon(GdkTexture* src, double alpha)
{
    int width = gdk_texture_get_width(src);
    int height = gdk_texture_get_height(src);

    gsize stride = width * 4;
    guchar *pixels = static_cast<guchar*>(g_malloc(stride * height));

    gdk_texture_download(src, pixels, stride);

    for (int y = 0; y < height; y++) {
        guchar *row = pixels + y * stride;
        for (int x = 0; x < width; x++) {
            guchar *px = row + x * 4;

            // Format is RGBA (8-bit per channel)
            guchar r = px[0];
            guchar g = px[1];
            guchar b = px[2];
            guchar a = px[3];

            // Compute luminance (Rec. 709 luma formula)
            guchar gray = (guchar)(0.2126*r + 0.7152*g + 0.0722*b);

            px[0] = gray;
            px[1] = gray;
            px[2] = gray;

            // Apply alpha multiplier
            px[3] = (guchar)(a * alpha);
        }
    }

    GBytes *bytes = g_bytes_new_take(pixels, stride * height);
    GdkTexture *tex = gdk_memory_texture_new(width, height, GDK_MEMORY_DEFAULT, bytes, stride);
    g_bytes_unref(bytes);

    return tex;
}

GdkTexture*
convert_g_themed_icon_to_texture(GThemedIcon* icon, int size)
{
    // Check if the GIcon is a GThemedIcon
    if (!G_TYPE_CHECK_INSTANCE_TYPE(icon, G_TYPE_THEMED_ICON)) {
        log_warning("convert_g_themed_icon_to_texture: icon is not GThemedIcon");
        return NULL;
    }

    // Get the default icon theme
    GtkIconTheme* icon_theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
    if (!icon_theme) {
        log_warning("convert_g_themed_icon_to_texture: failed to get default icon theme");
        return NULL;
    }

    // Look up the icon as a GtkIconPaintable
    GtkIconPaintable* paintable = gtk_icon_theme_lookup_by_gicon(
        icon_theme,
        G_ICON(icon),     // The GThemedIcon
        size,             // Desired icon size
        1,                // Scale factor (1 for standard DPI)
        GTK_TEXT_DIR_LTR, // Text direction
        GTK_ICON_LOOKUP_FORCE_REGULAR // TODO: is this flag appropriate?
    );

    if (!paintable) {
        log_warning("convert_g_themed_icon_to_texture: failed to look up icon paintable");
        return NULL;
    }

    defer([paintable]{ g_object_unref(paintable); });

    // Get the GFile for the icon
    GFile* file = gtk_icon_paintable_get_file(paintable);
    if (!file) {
        log_warning("convert_g_themed_icon_to_texture: no file for icon paintable");
        return NULL;
    }
    defer([file]{ g_object_unref(file); });

    // Reference the file (since paintable owns it, and we'll unref paintable soon)
    g_object_ref(file);

    // Load the file as a GdkTexture
    GError* error = NULL;
    GdkTexture* texture = gdk_texture_new_from_file(file, &error);
    if (!texture) {
        log_warning("convert_g_themed_icon_to_texture: failed to load texture from file: %s", error->message);
        g_clear_error(&error);
        return NULL;
    }

    return texture;
}

GdkTexture*
convert_icon_to_texture(GIcon* icon, int size)
{
    if (G_IS_THEMED_ICON(icon)) {
        return convert_g_themed_icon_to_texture(G_THEMED_ICON(icon), size);
    }
    else
    {
        if(icon)
        {
            return GDK_TEXTURE(g_object_ref(icon));
        }
        else
        {
            return NULL;
        }
    }
}

namespace {

void
compute_fitted_dimensions(int src_w, int src_h, int max_w, int max_h, int& out_w, int& out_h)
{
    if (src_w <= 0 || src_h <= 0) {
        out_w = 0;
        out_h = 0;
        return;
    }
    if (max_w <= 0 || max_h <= 0 || (src_w <= max_w && src_h <= max_h)) {
        out_w = src_w;
        out_h = src_h;
        return;
    }
    const double sx = static_cast<double>(max_w) / static_cast<double>(src_w);
    const double sy = static_cast<double>(max_h) / static_cast<double>(src_h);
    const double s = std::min(sx, sy);
    out_w = std::max(1, static_cast<int>(std::lround(static_cast<double>(src_w) * s)));
    out_h = std::max(1, static_cast<int>(std::lround(static_cast<double>(src_h) * s)));
}

GdkTexture*
downscale_rgba_to_texture(const uint8_t* src, int src_w, int src_h, int channels, int dst_w, int dst_h)
{
    if (!src || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0 || (channels != 3 && channels != 4)) {
        return nullptr;
    }
    const gsize dst_stride = static_cast<gsize>(dst_w) * static_cast<gsize>(channels);
    const gsize dst_bytes = dst_stride * static_cast<gsize>(dst_h);
    auto* dst = static_cast<uint8_t*>(g_malloc(dst_bytes));

    if (dst_w == src_w && dst_h == src_h) {
        std::memcpy(dst, src, dst_bytes);
    } else {
        const gsize src_stride = static_cast<gsize>(src_w) * static_cast<gsize>(channels);
        const double scale_x = static_cast<double>(src_w) / static_cast<double>(dst_w);
        const double scale_y = static_cast<double>(src_h) / static_cast<double>(dst_h);
        for (int y = 0; y < dst_h; ++y) {
            const double sy = (static_cast<double>(y) + 0.5) * scale_y - 0.5;
            const int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, src_h - 1);
            const int y1 = std::min(y0 + 1, src_h - 1);
            const double fy = std::clamp(sy - static_cast<double>(y0), 0.0, 1.0);
            const uint8_t* row0 = src + static_cast<gsize>(y0) * src_stride;
            const uint8_t* row1 = src + static_cast<gsize>(y1) * src_stride;
            uint8_t* out_row = dst + static_cast<gsize>(y) * dst_stride;

            for (int x = 0; x < dst_w; ++x) {
                const double sx = (static_cast<double>(x) + 0.5) * scale_x - 0.5;
                const int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, src_w - 1);
                const int x1 = std::min(x0 + 1, src_w - 1);
                const double fx = std::clamp(sx - static_cast<double>(x0), 0.0, 1.0);

                const double w00 = (1.0 - fx) * (1.0 - fy);
                const double w10 = fx * (1.0 - fy);
                const double w01 = (1.0 - fx) * fy;
                const double w11 = fx * fy;

                const gsize o00 = static_cast<gsize>(x0) * static_cast<gsize>(channels);
                const gsize o10 = static_cast<gsize>(x1) * static_cast<gsize>(channels);
                const gsize oo = static_cast<gsize>(x) * static_cast<gsize>(channels);
                for (int c = 0; c < channels; ++c) {
                    const double v =
                        w00 * static_cast<double>(row0[o00 + c]) +
                        w10 * static_cast<double>(row0[o10 + c]) +
                        w01 * static_cast<double>(row1[o00 + c]) +
                        w11 * static_cast<double>(row1[o10 + c]);
                    out_row[oo + c] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
                }
            }
        }
    }

    GBytes* bytes = g_bytes_new_take(dst, dst_bytes);
    const GdkMemoryFormat fmt = (channels == 4) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8;
    GdkTexture* tex = gdk_memory_texture_new(dst_w, dst_h, fmt, bytes, dst_stride);
    g_bytes_unref(bytes);
    return tex;
}

#if defined(CIRRUS_HAVE_LIBWEBP) && CIRRUS_HAVE_LIBWEBP
GdkTexture*
decode_webp_scaled(const uint8_t* data, size_t len, int max_w, int max_h, int max_source_side, bool* out_rejected)
{
    WebPBitstreamFeatures features{};
    if (WebPGetFeatures(data, len, &features) != VP8_STATUS_OK ||
        features.width <= 0 || features.height <= 0 || features.has_animation) {
        return nullptr;
    }
    if (max_source_side > 0 && (features.width > max_source_side || features.height > max_source_side)) {
        if (out_rejected) *out_rejected = true;
        return nullptr;
    }

    int dst_w = 0;
    int dst_h = 0;
    compute_fitted_dimensions(features.width, features.height, max_w, max_h, dst_w, dst_h);
    if (dst_w <= 0 || dst_h <= 0) {
        return nullptr;
    }

    WebPDecoderConfig config{};
    if (!WebPInitDecoderConfig(&config)) {
        return nullptr;
    }

    const int channels = features.has_alpha ? 4 : 3;
    const gsize stride = static_cast<gsize>(dst_w) * static_cast<gsize>(channels);
    const gsize total_bytes = stride * static_cast<gsize>(dst_h);
    auto* pixels = static_cast<uint8_t*>(g_malloc(total_bytes));

    config.options.use_scaling = (dst_w != features.width || dst_h != features.height) ? 1 : 0;
    config.options.scaled_width = dst_w;
    config.options.scaled_height = dst_h;
    config.options.no_fancy_upsampling = 0;
    config.output.colorspace = features.has_alpha ? MODE_RGBA : MODE_RGB;
    config.output.is_external_memory = 1;
    config.output.u.RGBA.rgba = pixels;
    config.output.u.RGBA.stride = static_cast<int>(stride);
    config.output.u.RGBA.size = total_bytes;

    const VP8StatusCode status = WebPDecode(data, len, &config);
    WebPFreeDecBuffer(&config.output);
    if (status != VP8_STATUS_OK) {
        g_free(pixels);
        return nullptr;
    }

    GBytes* bytes = g_bytes_new_take(pixels, total_bytes);
    const GdkMemoryFormat fmt = features.has_alpha ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8;
    GdkTexture* tex = gdk_memory_texture_new(dst_w, dst_h, fmt, bytes, stride);
    g_bytes_unref(bytes);
    return tex;
}
#endif

#if defined(CIRRUS_HAVE_LIBJPEG) && CIRRUS_HAVE_LIBJPEG
struct CirrusJpegErrorMgr {
    jpeg_error_mgr pub;
    jmp_buf jump;
};

void
cirrus_jpeg_error_exit(j_common_ptr cinfo)
{
    auto* err = reinterpret_cast<CirrusJpegErrorMgr*>(cinfo->err);
    longjmp(err->jump, 1);
}

GdkTexture*
decode_jpeg_scaled(const uint8_t* data, size_t len, int max_w, int max_h, int max_source_side, bool* out_rejected)
{
    jpeg_decompress_struct cinfo{};
    CirrusJpegErrorMgr jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = cirrus_jpeg_error_exit;

    std::vector<uint8_t> decoded;
    if (setjmp(jerr.jump) != 0) {
        jpeg_destroy_decompress(&cinfo);
        return nullptr;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, data, static_cast<unsigned long>(len));
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        return nullptr;
    }

    const int orig_w = static_cast<int>(cinfo.image_width);
    const int orig_h = static_cast<int>(cinfo.image_height);
    const int side_cap = (max_source_side > 0) ? max_source_side : 16384;
    if (orig_w <= 0 || orig_h <= 0 || orig_w > side_cap || orig_h > side_cap) {
        if (out_rejected && (orig_w > side_cap || orig_h > side_cap)) {
            *out_rejected = true;
        }
        jpeg_destroy_decompress(&cinfo);
        return nullptr;
    }

    int dst_w = 0;
    int dst_h = 0;
    compute_fitted_dimensions(orig_w, orig_h, max_w, max_h, dst_w, dst_h);

    // Choose fastest DCT downscale factor that stays >= target dimensions for crisp bilinear finish.
    cinfo.scale_num = 1;
    cinfo.scale_denom = 1;
    for (unsigned int denom : {8U, 4U, 2U}) {
        if ((orig_w / static_cast<int>(denom)) >= dst_w &&
            (orig_h / static_cast<int>(denom)) >= dst_h) {
            cinfo.scale_denom = denom;
            break;
        }
    }
    cinfo.out_color_space = JCS_RGB;
    cinfo.dct_method = JDCT_ISLOW;

    jpeg_start_decompress(&cinfo);
    const int dec_w = static_cast<int>(cinfo.output_width);
    const int dec_h = static_cast<int>(cinfo.output_height);
    const int comps = static_cast<int>(cinfo.output_components);
    if (dec_w <= 0 || dec_h <= 0 || comps != 3) {
        jpeg_destroy_decompress(&cinfo);
        return nullptr;
    }

    const size_t row_stride = static_cast<size_t>(dec_w) * 3U;
    decoded.resize(row_stride * static_cast<size_t>(dec_h));
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row_ptr = decoded.data() + static_cast<size_t>(cinfo.output_scanline) * row_stride;
        jpeg_read_scanlines(&cinfo, &row_ptr, 1);
    }

    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);

    return downscale_rgba_to_texture(decoded.data(), dec_w, dec_h, 3, dst_w, dst_h);
}
#endif

struct CairoPngReadCursor {
    const uint8_t* data;
    size_t len;
    size_t pos;
};

cairo_status_t
cairo_png_read_mem(void* closure, unsigned char* out, unsigned int length)
{
    auto* cur = static_cast<CairoPngReadCursor*>(closure);
    if (!cur || cur->pos + length > cur->len) {
        return CAIRO_STATUS_READ_ERROR;
    }
    std::memcpy(out, cur->data + cur->pos, length);
    cur->pos += length;
    return CAIRO_STATUS_SUCCESS;
}

GdkTexture*
decode_png_scaled(const uint8_t* data, size_t len, int max_w, int max_h, int max_source_side, bool* out_rejected)
{
    // Validate PNG IHDR dimensions before Cairo allocates the full surface (prevents decompression bombs).
    if (len < 24 || std::memcmp(data + 12, "IHDR", 4) != 0) {
        return nullptr;
    }
    const uint32_t ihdr_w =
        (static_cast<uint32_t>(data[16]) << 24) | (static_cast<uint32_t>(data[17]) << 16) |
        (static_cast<uint32_t>(data[18]) << 8) | static_cast<uint32_t>(data[19]);
    const uint32_t ihdr_h =
        (static_cast<uint32_t>(data[20]) << 24) | (static_cast<uint32_t>(data[21]) << 16) |
        (static_cast<uint32_t>(data[22]) << 8) | static_cast<uint32_t>(data[23]);
    const uint32_t side_cap = static_cast<uint32_t>((max_source_side > 0) ? max_source_side : 16384);
    if (ihdr_w == 0 || ihdr_h == 0 || ihdr_w > side_cap || ihdr_h > side_cap) {
        if (out_rejected && (ihdr_w > side_cap || ihdr_h > side_cap)) {
            *out_rejected = true;
        }
        return nullptr;
    }

    CairoPngReadCursor cursor{data, len, 0};
    cairo_surface_t* src = cairo_image_surface_create_from_png_stream(cairo_png_read_mem, &cursor);
    if (!src || cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        if (src) cairo_surface_destroy(src);
        return nullptr;
    }
    defer([src] { cairo_surface_destroy(src); });

    const int src_w = cairo_image_surface_get_width(src);
    const int src_h = cairo_image_surface_get_height(src);
    int dst_w = 0;
    int dst_h = 0;
    compute_fitted_dimensions(src_w, src_h, max_w, max_h, dst_w, dst_h);
    if (dst_w <= 0 || dst_h <= 0) {
        return nullptr;
    }

    cairo_surface_t* final_surf = src;
    cairo_surface_t* scaled_surf = nullptr;
    if (dst_w != src_w || dst_h != src_h) {
        scaled_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dst_w, dst_h);
        if (!scaled_surf || cairo_surface_status(scaled_surf) != CAIRO_STATUS_SUCCESS) {
            if (scaled_surf) cairo_surface_destroy(scaled_surf);
            return nullptr;
        }
        cairo_t* cr = cairo_create(scaled_surf);
        cairo_scale(cr, static_cast<double>(dst_w) / static_cast<double>(src_w),
                    static_cast<double>(dst_h) / static_cast<double>(src_h));
        cairo_set_source_surface(cr, src, 0.0, 0.0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_paint(cr);
        cairo_destroy(cr);
        cairo_surface_flush(scaled_surf);
        final_surf = scaled_surf;
    }
    defer([scaled_surf] {
        if (scaled_surf) cairo_surface_destroy(scaled_surf);
    });

    const int stride = cairo_image_surface_get_stride(final_surf);
    const uint8_t* pixels = cairo_image_surface_get_data(final_surf);
    if (!pixels || stride < dst_w * 4) {
        return nullptr;
    }

    const gsize out_stride = static_cast<gsize>(dst_w) * 4U;
    const gsize out_bytes = out_stride * static_cast<gsize>(dst_h);
    auto* copy = static_cast<uint8_t*>(g_malloc(out_bytes));
    for (int y = 0; y < dst_h; ++y) {
        std::memcpy(
            copy + static_cast<gsize>(y) * out_stride,
            pixels + static_cast<gsize>(y) * static_cast<gsize>(stride),
            out_stride);
    }
    GBytes* bytes = g_bytes_new_take(copy, out_bytes);
    GdkTexture* tex = gdk_memory_texture_new(
        dst_w, dst_h, GDK_MEMORY_B8G8R8A8_PREMULTIPLIED, bytes, out_stride);
    g_bytes_unref(bytes);
    return tex;
}

} // namespace

GdkTexture*
load_scaled_texture_from_bytes_in_process(
    const uint8_t* data,
    size_t len,
    int max_w,
    int max_h,
    int max_source_side,
    bool* out_rejected)
{
    if (out_rejected) {
        *out_rejected = false;
    }
    if (!data || len < 12) {
        return nullptr;
    }

    // WebP magic: "RIFF" .... "WEBP"
#if defined(CIRRUS_HAVE_LIBWEBP) && CIRRUS_HAVE_LIBWEBP
    if (std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) {
        if (GdkTexture* tex = decode_webp_scaled(data, len, max_w, max_h, max_source_side, out_rejected)) {
            return tex;
        }
        if (out_rejected && *out_rejected) return nullptr;
    }
#endif

    // JPEG magic: FF D8 FF
#if defined(CIRRUS_HAVE_LIBJPEG) && CIRRUS_HAVE_LIBJPEG
    if (data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        if (GdkTexture* tex = decode_jpeg_scaled(data, len, max_w, max_h, max_source_side, out_rejected)) {
            return tex;
        }
        if (out_rejected && *out_rejected) return nullptr;
    }
#endif

    // PNG magic: 89 50 4E 47 0D 0A 1A 0A
    static constexpr uint8_t kPngMagic[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(data, kPngMagic, sizeof(kPngMagic)) == 0) {
        if (GdkTexture* tex = decode_png_scaled(data, len, max_w, max_h, max_source_side, out_rejected)) {
            return tex;
        }
        if (out_rejected && *out_rejected) return nullptr;
    }

    return nullptr;
}

GdkTexture*
load_scaled_texture_in_process(const char* path, int max_w, int max_h)
{
    if (!path || !*path) {
        return nullptr;
    }
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        return nullptr;
    }
    defer([f] { std::fclose(f); });

    if (std::fseek(f, 0, SEEK_END) != 0) {
        return nullptr;
    }
    const long file_size = std::ftell(f);
    constexpr long kMaxImageBytes = 64L * 1024L * 1024L;
    if (file_size < 12 || file_size > kMaxImageBytes) {
        return nullptr;
    }
    if (std::fseek(f, 0, SEEK_SET) != 0) {
        return nullptr;
    }

    std::vector<uint8_t> buf(static_cast<size_t>(file_size));
    if (std::fread(buf.data(), 1, buf.size(), f) != buf.size()) {
        return nullptr;
    }
    return load_scaled_texture_from_bytes_in_process(buf.data(), buf.size(), max_w, max_h);
}

} // namespace orion::gtk