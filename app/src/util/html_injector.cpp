#include "html_injector.h"
#include "../window/main_window/main_window.h"

namespace orion {

HtmlInjector&
HtmlInjector::set(const std::string& key, const std::string& value)
{
    values[key] = value;
    return *this;
}

std::string
HtmlInjector::process(const std::string& content)
{
    std::string result;
    result.reserve(content.size());

    size_t pos = 0;
    while (pos < content.size()) {
        const size_t open = content.find("{{", pos);
        if (open == std::string::npos) {
            result.append(content, pos, content.size() - pos);
            break;
        }
        const size_t close = content.find('}', open + 2);
        if (close == std::string::npos) {
            result.append(content, pos, content.size() - pos);
            break;
        }
        if (close > open + 2 && close + 1 < content.size() && content[close + 1] == '}') {
            result.append(content, pos, open - pos);
            std::string key(content, open + 2, close - (open + 2));
            auto it = values.find(key);
            if (it != values.end()) {
                result += it->second;
            } else {
                result.append(content, open, (close + 2) - open);
            }
            pos = close + 2;
        } else {
            result.append(content, pos, (open + 2) - pos);
            pos = open + 2;
        }
    }

    output += result;

    return output;
}

} // namespace orion