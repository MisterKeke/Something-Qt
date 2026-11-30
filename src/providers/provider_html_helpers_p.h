#pragma once

#include <QString>

#include <lexbor/dom/interfaces/element.h>
#include <lexbor/dom/interfaces/node.h>
#include <lexbor/html/html.h>

namespace something::providers::html_helpers {

inline QString lexborString(const lxb_char_t *data, size_t length)
{
    if (!data || length == 0) {
        return {};
    }
    return QString::fromUtf8(reinterpret_cast<const char *>(data), qsizetype(length));
}

inline QByteArray lexborAttribute(lxb_dom_element_t *element, const char *name)
{
    size_t length = 0;
    const auto *value = lxb_dom_element_get_attribute(
        element, reinterpret_cast<const lxb_char_t *>(name), std::char_traits<char>::length(name), &length);
    if (!value || length == 0) {
        return {};
    }
    return QByteArray(reinterpret_cast<const char *>(value), qsizetype(length));
}

inline QString lexborText(lxb_dom_node_t *node)
{
    size_t length = 0;
    lxb_char_t *value = lxb_dom_node_text_content(node, &length);
    return lexborString(value, length).trimmed();
}

} // namespace something::providers::html_helpers
