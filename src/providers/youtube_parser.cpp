#include "provider_parsers.h"

#include "provider_html_helpers_p.h"
#include "provider_parse_helpers_p.h"

#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QStringList>
#include <QUrl>
#include <QXmlStreamReader>

#include <utility>

namespace something::providers {
namespace {

using parse_helpers::invalidPayload;
using parse_helpers::kMaximumProviderPayloadBytes;
using parse_helpers::isSafeHttpsUrl;

using html_helpers::lexborString;
using html_helpers::lexborAttribute;
using html_helpers::lexborText;

bool validYouTubeVideoId(const QString &value)
{
    if (value.size() != 11) {
        return false;
    }
    for (const QChar ch : value) {
        const ushort code = ch.unicode();
        if (!((code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z') ||
              (code >= '0' && code <= '9') || ch == QLatin1Char('_') || ch == QLatin1Char('-'))) {
            return false;
        }
    }
    return true;
}

bool validYouTubeChannelId(const QString &value)
{
    if (value.size() != 24 || !value.startsWith(QStringLiteral("UC"))) {
        return false;
    }
    for (const QChar ch : value) {
        const ushort code = ch.unicode();
        if (!((code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z') ||
              (code >= '0' && code <= '9') || ch == QLatin1Char('_') || ch == QLatin1Char('-'))) {
            return false;
        }
    }
    return true;
}

QVector<lxb_dom_element_t *> allElements(lxb_dom_node_t *root)
{
    QVector<lxb_dom_element_t *> result;
    for (lxb_dom_node_t *node = root; node;) {
        if (node->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            result.push_back(lxb_dom_interface_element(node));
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

QString elementName(lxb_dom_element_t *element)
{
    size_t length = 0;
    const lxb_char_t *name = lxb_dom_element_local_name(element, &length);
    return lexborString(name, length);
}

QString channelIdFromPageUrl(const QString &raw)
{
    const QUrl url(raw, QUrl::StrictMode);
    const QString host = url.host().toLower();
    if (!url.isValid() || url.scheme() != QStringLiteral("https") ||
        (host != QStringLiteral("www.youtube.com") && host != QStringLiteral("youtube.com")) ||
        !url.userInfo().isEmpty()) {
        return {};
    }
    const QStringList segments = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (qsizetype i = 0; i + 1 < segments.size(); ++i) {
        if (segments.at(i) == QStringLiteral("channel") && validYouTubeChannelId(segments.at(i + 1))) {
            return segments.at(i + 1);
        }
    }
    return {};
}

QString findChannelIdInJson(const QJsonValue &value)
{
    QVector<QJsonValue> pending{value};
    while (!pending.isEmpty()) {
        const QJsonValue current = pending.takeLast();
        if (!current.isObject() && !current.isArray()) {
            continue;
        }
        if (current.isObject()) {
            const QJsonObject object = current.toObject();
            for (const QString &key : {QStringLiteral("channelId"), QStringLiteral("channel_id"),
                                       QStringLiteral("externalChannelId")}) {
                const QJsonValue candidate = object.value(key);
                if (candidate.isString() && validYouTubeChannelId(candidate.toString())) {
                    return candidate.toString();
                }
            }
            for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                pending.push_back(it.value());
            }
        } else {
            for (const QJsonValue &item : current.toArray()) {
                pending.push_back(item);
            }
        }
    }
    return {};
}

QJsonObject firstJsonObjectInScript(const QString &script)
{
    for (qsizetype start = 0; start < script.size(); ++start) {
        if (script.at(start) != QLatin1Char('{')) {
            continue;
        }
        qsizetype depth = 0;
        bool inString = false;
        bool escaped = false;
        for (qsizetype end = start; end < script.size(); ++end) {
            const QChar ch = script.at(end);
            if (inString) {
                if (escaped) {
                    escaped = false;
                } else if (ch == QLatin1Char('\\')) {
                    escaped = true;
                } else if (ch == QLatin1Char('"')) {
                    inString = false;
                }
                continue;
            }
            if (ch == QLatin1Char('"')) {
                inString = true;
            } else if (ch == QLatin1Char('{')) {
                ++depth;
            } else if (ch == QLatin1Char('}') && --depth == 0) {
                const QByteArray candidate = script.mid(start, end - start + 1).toUtf8();
                QJsonParseError parseError;
                const QJsonDocument document = QJsonDocument::fromJson(candidate, &parseError);
                if (parseError.error == QJsonParseError::NoError && document.isObject()) {
                    return document.object();
                }
                break;
            }
        }
    }
    return {};
}

QString readXmlText(QXmlStreamReader &reader)
{
    return reader.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
}

void parseMediaGroup(QXmlStreamReader &reader,
                     QString *thumbnail,
                     QString *description,
                     QString *views)
{
    const QString mediaNamespace = QStringLiteral("http://search.yahoo.com/mrss/");
    while (reader.readNextStartElement()) {
        if (reader.namespaceUri() == mediaNamespace && reader.name() == QStringLiteral("thumbnail")) {
            *thumbnail = reader.attributes().value(QStringLiteral("url")).toString().trimmed();
            reader.skipCurrentElement();
        } else if (reader.namespaceUri() == mediaNamespace &&
                   reader.name() == QStringLiteral("description")) {
            *description = readXmlText(reader);
        } else if (reader.namespaceUri() == mediaNamespace &&
                   reader.name() == QStringLiteral("community")) {
            while (reader.readNextStartElement()) {
                if (reader.namespaceUri() == mediaNamespace &&
                    reader.name() == QStringLiteral("statistics")) {
                    *views = reader.attributes().value(QStringLiteral("views")).toString().trimmed();
                    reader.skipCurrentElement();
                } else {
                    reader.skipCurrentElement();
                }
            }
        } else {
            reader.skipCurrentElement();
        }
    }
}

YouTubeVideo parseFeedEntry(QXmlStreamReader &reader, const QString &channelId)
{
    const QString atomNamespace = QStringLiteral("http://www.w3.org/2005/Atom");
    const QString videoNamespace = QStringLiteral("http://www.youtube.com/xml/schemas/2015");
    const QString mediaNamespace = QStringLiteral("http://search.yahoo.com/mrss/");
    YouTubeVideo video;
    video.channelId = channelId;

    while (reader.readNextStartElement()) {
        const QString name = reader.name().toString();
        const QString nameSpace = reader.namespaceUri().toString();
        if (nameSpace == atomNamespace && name == QStringLiteral("title")) {
            video.title = readXmlText(reader);
        } else if (nameSpace == atomNamespace && name == QStringLiteral("published")) {
            video.publishedAt = readXmlText(reader);
        } else if (nameSpace == atomNamespace && name == QStringLiteral("author")) {
            while (reader.readNextStartElement()) {
                if (reader.namespaceUri() == atomNamespace && reader.name() == QStringLiteral("name")) {
                    video.channelTitle = readXmlText(reader);
                } else {
                    reader.skipCurrentElement();
                }
            }
        } else if (nameSpace == videoNamespace && name == QStringLiteral("videoId")) {
            video.videoId = readXmlText(reader);
        } else if (nameSpace == mediaNamespace && name == QStringLiteral("group")) {
            parseMediaGroup(reader, &video.thumbnail, &video.description, &video.views);
        } else {
            reader.skipCurrentElement();
        }
    }

    if (validYouTubeVideoId(video.videoId)) {
        video.videoUrl = QStringLiteral("https://www.youtube.com/watch?v=") + video.videoId;
    }
    QString safeThumbnail;
    if (isSafeHttpsUrl(video.thumbnail, &safeThumbnail)) {
        video.thumbnail = std::move(safeThumbnail);
    } else {
        video.thumbnail.clear();
    }
    return video;
}

} // namespace

ProviderParseResult<YouTubeVideo> parseYouTubeFeed(const QByteArray &body,
                                                   const QString &channelId)
{
    ProviderParseResult<YouTubeVideo> result;
    if (body.isEmpty() || body.size() > kMaximumProviderPayloadBytes ||
        !validYouTubeChannelId(channelId)) {
        result.error = invalidPayload();
        return result;
    }

    QXmlStreamReader reader(body);
    const QString atomNamespace = QStringLiteral("http://www.w3.org/2005/Atom");
    bool foundFeed = false;
    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::DTD) {
            result.error = invalidPayload();
            return result;
        }
        if (token == QXmlStreamReader::StartElement &&
            reader.name() == QStringLiteral("feed") && reader.namespaceUri() == atomNamespace) {
            foundFeed = true;
            while (reader.readNextStartElement()) {
                if (reader.name() == QStringLiteral("entry") && reader.namespaceUri() == atomNamespace) {
                    YouTubeVideo video = parseFeedEntry(reader, channelId);
                    if (validYouTubeVideoId(video.videoId)) {
                        result.items.push_back(std::move(video));
                    }
                } else {
                    reader.skipCurrentElement();
                }
            }
            break;
        }
    }
    if (!foundFeed || reader.hasError()) {
        result.items.clear();
        result.error = invalidPayload();
    }
    return result;
}

QString parseYouTubeChannelIdPage(const QByteArray &body, something::domain::AppError *error)
{
    if (error) {
        *error = {};
    }
    if (body.trimmed().isEmpty() || body.size() > kMaximumProviderPayloadBytes) {
        if (error) *error = invalidPayload();
        return {};
    }

    lxb_html_parser_t *parser = lxb_html_parser_create();
    if (!parser || lxb_html_parser_init(parser) != LXB_STATUS_OK) {
        if (parser) lxb_html_parser_destroy(parser);
        if (error) *error = invalidPayload();
        return {};
    }
    lxb_html_document_t *document = lxb_html_parse(
        parser, reinterpret_cast<const lxb_char_t *>(body.constData()), size_t(body.size()));
    lxb_html_parser_destroy(parser);
    if (!document) {
        if (error) *error = invalidPayload();
        return {};
    }

    QString channelId;
    const auto elements = allElements(lxb_dom_interface_node(document));
    for (lxb_dom_element_t *element : elements) {
        const QString itemprop = QString::fromUtf8(lexborAttribute(element, "itemprop"));
        if (itemprop == QStringLiteral("channelId")) {
            const QString candidate = QString::fromUtf8(lexborAttribute(element, "content")).trimmed();
            if (validYouTubeChannelId(candidate)) {
                channelId = candidate;
                break;
            }
        }
        const QString rel = QString::fromUtf8(lexborAttribute(element, "rel")).toLower();
        if (rel == QStringLiteral("canonical")) {
            channelId = channelIdFromPageUrl(QString::fromUtf8(lexborAttribute(element, "href")));
        }
        const QString property = QString::fromUtf8(lexborAttribute(element, "property"));
        if (property == QStringLiteral("og:url")) {
            const QString candidate = channelIdFromPageUrl(
                QString::fromUtf8(lexborAttribute(element, "content")));
            if (channelId.isEmpty()) {
                channelId = candidate;
            }
        }
        if (!channelId.isEmpty()) {
            break;
        }
        if (elementName(element) == QStringLiteral("script")) {
            const QString script = lexborText(lxb_dom_interface_node(element));
            const QString candidate = findChannelIdInJson(firstJsonObjectInScript(script));
            if (!candidate.isEmpty()) {
                channelId = candidate;
                break;
            }
        }
    }
    lxb_html_document_destroy(document);
    if (!validYouTubeChannelId(channelId)) {
        if (error) *error = invalidPayload();
        return {};
    }
    return channelId;
}

} // namespace something::providers
