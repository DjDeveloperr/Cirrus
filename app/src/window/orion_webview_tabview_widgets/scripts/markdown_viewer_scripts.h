#pragma once

#include <string>

namespace orion::gtk {

// Returns the self-contained CommonMark + GFM Markdown viewer script injected
// into an isolated WebKit script world at document-end for top-level documents.
// It activates strictly on text/markdown, text/x-markdown, or text/plain URLs
// ending in .md/.markdown/.mdown/.mkd/.mkdn (never on text/html pages).
std::string get_markdown_viewer_script();

} // namespace orion::gtk
