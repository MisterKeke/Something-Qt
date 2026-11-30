#include "provider_parsers.h"

#include "provider_html_helpers_p.h"
#include "provider_parse_helpers_p.h"

#include <QStringList>

#include <algorithm>
#include <string>
#include <utility>

namespace something::providers {
namespace {

using parse_helpers::invalidPayload;
using parse_helpers::kMaximumProviderPayloadBytes;
using parse_helpers::isSafeHttpsUrl;

using html_helpers::lexborAttribute;
using html_helpers::lexborText;

bool hasClass(lxb_dom_element_t *element, const QByteArray &expected)
{
    size_t length = 0;
    const lxb_char_t *value = lxb_dom_element_class(element, &length);
    if (!value || length == 0) {
        return false;
    }
    const QByteArray classes(reinterpret_cast<const char *>(value), qsizetype(length));
    const auto tokens = classes.simplified().split(' ');
    return std::find(tokens.cbegin(), tokens.cend(), expected) != tokens.cend();
}

QVector<lxb_dom_element_t *> descendantsWithClass(lxb_dom_node_t *root,
                                                   const QByteArray &className)
{
    QVector<lxb_dom_element_t *> result;
    for (lxb_dom_node_t *node = root; node;) {
        if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            auto *element = lxb_dom_interface_element(node);
            if (hasClass(element, className)) {
                result.push_back(element);
            }
        }
        if (node->first_child) {
            node = node->first_child;
            continue;
        }
        while (node && node != root && !node->next) {
            node = node->parent;
        }
        node = !node || node == root ? nullptr : node->next;
    }
    return result;
}

QVector<lxb_dom_element_t *> descendantsWithAttribute(lxb_dom_node_t *root,
                                                       const char *attributeName)
{
    QVector<lxb_dom_element_t *> result;
    const qsizetype nameLength = qsizetype(std::char_traits<char>::length(attributeName));
    for (lxb_dom_node_t *node = root; node;) {
        if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            auto *element = lxb_dom_interface_element(node);
            if (lxb_dom_element_has_attribute(element,
                    reinterpret_cast<const lxb_char_t *>(attributeName), size_t(nameLength))) {
                result.push_back(element);
            }
        }
        if (node->first_child) {
            node = node->first_child;
            continue;
        }
        while (node && node != root && !node->next) {
            node = node->parent;
        }
        node = !node || node == root ? nullptr : node->next;
    }
    return result;
}

QString cssUrl(const QByteArray &style)
{
    const QByteArray lowered = style.toLower();
    qsizetype position = lowered.indexOf("url(");
    while (position >= 0) {
        qsizetype start = position + 4;
        while (start < style.size() && (style.at(start) == ' ' || style.at(start) == '\t')) {
            ++start;
        }
        char quote = 0;
        if (start < style.size() && (style.at(start) == '\'' || style.at(start) == '"')) {
            quote = style.at(start++);
        }
        qsizetype end = start;
        while (end < style.size()) {
            const char current = style.at(end);
            if ((quote != 0 && current == quote) || (quote == 0 && current == ')')) {
                break;
            }
            if (current == '\\' && end + 1 < style.size()) {
                end += 2;
            } else {
                ++end;
            }
        }
        const QString candidate = QString::fromUtf8(style.mid(start, end - start)).trimmed();
        QString safe;
        if (isSafeHttpsUrl(candidate, &safe)) {
            return safe;
        }
        position = lowered.indexOf("url(", end);
    }
    return {};
}

QString postIdFromHref(const QString &href)
{
    const QUrl url(href, QUrl::StrictMode);
    if (!url.isValid() || (!url.host().isEmpty() &&
        url.host().compare(QStringLiteral("t.me"), Qt::CaseInsensitive) != 0)) {
        return {};
    }
    QStringList segments = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (!segments.isEmpty() && segments.first() == QStringLiteral("s")) {
        segments.removeFirst();
    }
    if (segments.size() < 2) {
        return {};
    }
    const QString channel = segments.at(segments.size() - 2);
    const QString post = segments.last();
    if (channel.isEmpty() || post.isEmpty()) {
        return {};
    }
    for (const QChar ch : post) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) {
            return {};
        }
    }
    return channel + QLatin1Char('/') + post;
}

} // namespace

ProviderParseResult<TelegramPost> parseTelegramPosts(const QByteArray &body)
{
    ProviderParseResult<TelegramPost> result;
    if (body.trimmed().isEmpty() || body.size() > kMaximumProviderPayloadBytes) {
        result.error = invalidPayload();
        return result;
    }

    lxb_html_parser_t *parser = lxb_html_parser_create();
    if (!parser || lxb_html_parser_init(parser) != LXB_STATUS_OK) {
        if (parser) lxb_html_parser_destroy(parser);
        result.error = invalidPayload();
        return result;
    }
    lxb_html_document_t *document = lxb_html_parse(
        parser, reinterpret_cast<const lxb_char_t *>(body.constData()), size_t(body.size()));
    lxb_html_parser_destroy(parser);
    if (!document) {
        result.error = invalidPayload();
        return result;
    }

    lxb_dom_node_t *root = lxb_dom_interface_node(document);
    const auto wrappers = descendantsWithClass(root, QByteArrayLiteral("tgme_widget_message_wrap"));
    for (lxb_dom_element_t *wrapper : wrappers) {
        TelegramPost post;
        const auto textNodes = descendantsWithClass(
            lxb_dom_interface_node(wrapper), QByteArrayLiteral("tgme_widget_message_text"));
        if (!textNodes.isEmpty()) {
            post.text = lexborText(lxb_dom_interface_node(textNodes.first()));
        }

        const auto photoContainers = descendantsWithClass(
            lxb_dom_interface_node(wrapper), QByteArrayLiteral("tgme_widget_message_photo_wrap"));
        for (lxb_dom_element_t *container : photoContainers) {
            const QString image = cssUrl(lexborAttribute(container, "style"));
            if (!image.isEmpty()) {
                post.images.push_back(image);
            }
        }

        const auto imageContainers = descendantsWithClass(
            lxb_dom_interface_node(wrapper), QByteArrayLiteral("tgme_widget_message_photo"));
        for (lxb_dom_element_t *container : imageContainers) {
            const auto imageNodes = descendantsWithAttribute(lxb_dom_interface_node(container), "src");
            for (lxb_dom_element_t *imageNode : imageNodes) {
                QString image;
                if (isSafeHttpsUrl(QString::fromUtf8(lexborAttribute(imageNode, "src")), &image)) {
                    post.images.push_back(image);
                }
            }
        }

        const auto dateNodes = descendantsWithClass(
            lxb_dom_interface_node(wrapper), QByteArrayLiteral("tgme_widget_message_date"));
        if (!dateNodes.isEmpty()) {
            const auto dateElements = descendantsWithAttribute(lxb_dom_interface_node(dateNodes.first()),
                                                               "datetime");
            if (!dateElements.isEmpty()) {
                post.date = QString::fromUtf8(lexborAttribute(dateElements.first(), "datetime")).trimmed();
            }
        }

        const auto viewNodes = descendantsWithClass(
            lxb_dom_interface_node(wrapper), QByteArrayLiteral("tgme_widget_message_views"));
        if (!viewNodes.isEmpty()) {
            post.views = lexborText(lxb_dom_interface_node(viewNodes.first()));
        }

        const QByteArray directPostId = lexborAttribute(wrapper, "data-post");
        if (!directPostId.isEmpty()) {
            post.postId = QString::fromUtf8(directPostId).trimmed();
        } else {
            const auto messageNodes = descendantsWithClass(
                lxb_dom_interface_node(wrapper), QByteArrayLiteral("tgme_widget_message"));
            if (!messageNodes.isEmpty()) {
                post.postId = QString::fromUtf8(lexborAttribute(messageNodes.first(), "data-post")).trimmed();
            }
            if (post.postId.isEmpty() && !dateNodes.isEmpty()) {
                post.postId = postIdFromHref(QString::fromUtf8(
                    lexborAttribute(dateNodes.first(), "href")));
            }
        }

        if (!post.text.isEmpty() || !post.images.isEmpty() || !post.postId.isEmpty() ||
            !post.date.isEmpty()) {
            result.items.push_back(std::move(post));
        }
    }
    lxb_html_document_destroy(document);

    std::reverse(result.items.begin(), result.items.end());
    return result;
}

} // namespace something::providers
