#include "window/orion_webview_tabview_widgets/scripts/markdown_viewer_scripts.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void
check(bool cond, const char* name)
{
    if (!cond) {
        std::cerr << "FAIL: " << name << "\n";
        ++g_failures;
    }
}

bool
contains(const std::string& haystack, const std::string& needle)
{
    return haystack.find(needle) != std::string::npos;
}

bool
contains_ci(const std::string& haystack, const std::string& needle)
{
    auto lower = [](const std::string& s) {
        std::string out = s;
        std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return out;
    };
    return lower(haystack).find(lower(needle)) != std::string::npos;
}

} // namespace

int
main()
{
    const std::string script = orion::gtk::get_markdown_viewer_script();

    check(!script.empty(), "script is non-empty");
    check(contains(script, "(() => {"), "script is wrapped in an IIFE");
    check(contains(script, "window !== window.top"), "script restricts execution to top frame");
    check(contains(script, "__orionMarkdownViewerInit"), "script has idempotency guard");

    // MIME & document-type safety guards (never alter text/html pages)
    check(contains(script, "'text/markdown'"), "supports text/markdown MIME type");
    check(contains(script, "'text/x-markdown'"), "supports text/x-markdown MIME type");
    check(contains(script, "'text/plain'"), "supports text/plain with markdown extension");
    check(contains(script, "(md|markdown|mdown|mkd|mkdn)"), "checks standard markdown file extensions");
    check(contains(script, "bodyElems.length !== 1 || bodyElems[0].tagName !== 'PRE'"),
          "verifies WebKit synthesized single-<pre> TextDocument");

    // Strict XSS & URL sanitization invariants
    check(contains(script, "const escapeHtml"), "defines HTML escaper");
    check(contains(script, "const safeUrl"), "defines URL sanitizer");
    check(contains(script, "scheme === 'http' || scheme === 'https' || scheme === 'mailto'"),
          "whitelists only safe link schemes");
    check(contains(script, "^data:image\\/(png|jpeg|jpg|gif|webp);base64,"),
          "restricts data: URLs to safe raster images");
    check(!contains(script, "javascript:"), "never whitelists javascript: URLs");
    check(!contains(script, "vbscript:"), "never whitelists vbscript: URLs");
    check(!contains(script, "eval("), "never invokes eval");
    check(!contains(script, "new Function"), "never invokes dynamic Function constructor");

    // Flat Cirrus aesthetic & titlebar consistency invariants
    check(!contains_ci(script, "linear-gradient"), "uses zero linear gradients");
    check(!contains_ci(script, "radial-gradient"), "uses zero radial gradients");
    check(!contains_ci(script, "conic-gradient"), "uses zero conic gradients");
    check(!contains_ci(script, "tahoe"), "contains no legacy branding strings");
    check(contains(script, "color-scheme: light dark"), "supports system light and dark modes");
    check(contains(script, "ensureMeta('theme-color'"), "syncs meta theme-color for titlebar consistency");
    check(contains(script, "data-cirrus-markdown"), "marks root attribute for observer notifications");
    check(contains(script, "btnRendered.textContent = 'Rendered'"), "provides Rendered toggle button");
    check(contains(script, "btnRaw.textContent = 'Raw'"), "provides Raw toggle button");
    check(contains(script, "@media print"), "includes clean print stylesheet");

    if (g_failures > 0) {
        std::cerr << g_failures << " check(s) failed.\n";
        return 1;
    }

    std::cout << "All cirrus_markdown_viewer_tests passed.\n";
    return 0;
}
