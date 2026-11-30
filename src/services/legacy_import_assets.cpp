#include "legacy_import_p.h"

#include "managed_asset_path.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>

namespace something::services::legacy_import {
namespace {

using managedassets::ensureManagedAssetDirectory;
using managedassets::managedProfilePath;
using managedassets::pathIsWithin;

constexpr qint64 maximumIconBytes = 5LL * 1024LL * 1024LL;
constexpr qint64 maximumSteamArtworkBytes = 2LL * 1024LL * 1024LL;

QString mimeFromHeader(const QByteArray &header)
{
    if (header.startsWith(QByteArray::fromHex("89504e470d0a1a0a"))) return QStringLiteral("image/png");
    if (header.size() >= 3 && static_cast<unsigned char>(header[0]) == 0xff
        && static_cast<unsigned char>(header[1]) == 0xd8
        && static_cast<unsigned char>(header[2]) == 0xff) return QStringLiteral("image/jpeg");
    if (header.size() >= 12 && header.left(4) == QByteArrayLiteral("RIFF")
        && header.mid(8, 4) == QByteArrayLiteral("WEBP")) return QStringLiteral("image/webp");
    if (header.size() >= 4 && header[0] == '\0' && header[1] == '\0'
        && header[2] == '\1' && header[3] == '\0') return QStringLiteral("image/x-icon");
    return {};
}

QString extensionForMime(const QString &mime)
{
    if (mime == QStringLiteral("image/jpeg")) return QStringLiteral("jpg");
    if (mime == QStringLiteral("image/png")) return QStringLiteral("png");
    if (mime == QStringLiteral("image/webp")) return QStringLiteral("webp");
    if (mime == QStringLiteral("image/x-icon")) return QStringLiteral("ico");
    return {};
}

QString sourceDirectoryForKind(const QString &kind)
{
    if (kind == QStringLiteral("wallpaper")) return QStringLiteral("user-wallpapers");
    if (kind == QStringLiteral("desktop-icon")) return QStringLiteral("icons");
    if (kind == QStringLiteral("setup-icon")) return QStringLiteral("setup-icons");
    if (kind == QStringLiteral("steam-artwork")) return QStringLiteral("steam-game-images");
    return {};
}

bool copyAsset(const QString &sourceRoot, const QString &profileDirectory,
               const QString &importId, const QString &kind, const QString &ownerId,
               const QString &sourceFilename, const QString &expectedMime,
               qint64 expectedSize, const application::CancellationToken &cancellation,
               QJsonArray *assets, QJsonObject *metadata, QString *failureReason)
{
    *failureReason = QStringLiteral("unsafe-reference-or-invalid-metadata");
    const QString sourceDirectory = sourceDirectoryForKind(kind);
    const QString targetDirectory = targetDirectoryForKind(kind);
    if (sourceDirectory.isEmpty() || targetDirectory.isEmpty() || sourceFilename.isEmpty()
        || QFileInfo(sourceFilename).fileName() != sourceFilename
        || sourceFilename.contains(QLatin1Char(':')) || sourceFilename.contains(QLatin1Char('\\'))
        || sourceFilename.contains(QLatin1Char('/'))
        || sourceFilename == QStringLiteral(".") || sourceFilename == QStringLiteral("..")) return false;

    const QString sourceBase = QDir(sourceRoot).filePath(sourceDirectory);
    const QFileInfo baseInfo(sourceBase);
    const QFileInfo sourceInfo(QDir(sourceBase).filePath(sourceFilename));
    if (!sourceInfo.exists() || !baseInfo.exists()) {
        *failureReason = QStringLiteral("missing");
        return false;
    }
    const QString canonicalBase = baseInfo.canonicalFilePath();
    const QString canonicalFile = sourceInfo.canonicalFilePath();
    if (canonicalBase.isEmpty() || canonicalFile.isEmpty() || baseInfo.isSymLink() || baseInfo.isJunction()
        || !pathIsWithin(sourceRoot, canonicalBase)
        || sourceInfo.isSymLink() || sourceInfo.isJunction() || !sourceInfo.isFile()
        || QFileInfo(canonicalFile).absolutePath().compare(canonicalBase, Qt::CaseInsensitive) != 0
        || sourceInfo.size() <= 0) return false;

    const qint64 maximum = kind == QStringLiteral("wallpaper") ? maximumWallpaperBytes
        : kind == QStringLiteral("steam-artwork") ? maximumSteamArtworkBytes : maximumIconBytes;
    if (sourceInfo.size() > maximum || expectedSize <= 0 || sourceInfo.size() != expectedSize) return false;
    QFile source(canonicalFile);
    *failureReason = QStringLiteral("unreadable");
    if (!source.open(QIODevice::ReadOnly)) return false;
    const QByteArray header = source.read(16);
    const QString detectedMime = mimeFromHeader(header);
    *failureReason = QStringLiteral("unsupported-or-invalid-image");
    if (detectedMime.isEmpty() || detectedMime != expectedMime
        || (kind != QStringLiteral("desktop-icon") && kind != QStringLiteral("setup-icon")
            && detectedMime == QStringLiteral("image/x-icon"))) return false;
    if (!source.seek(0)) return false;

    QImageReader reader(&source);
    reader.setAutoTransform(true);
    reader.setDecideFormatFromContent(true);
    if (!reader.canRead() || !reader.size().isValid() || reader.size().isEmpty()) return false;
    const QSize original = reader.size();
    if (original.width() > 32768 || original.height() > 32768
        || static_cast<qint64>(original.width()) * original.height() > 100'000'000) return false;
    QSize thumbnail = reader.size();
    thumbnail.scale(128, 128, Qt::KeepAspectRatio);
    reader.setScaledSize(QSize(qMax(1, thumbnail.width()), qMax(1, thumbnail.height())));
    if (reader.read().isNull() || !source.seek(0)) return false;

    if (kind == QStringLiteral("wallpaper") && !validId(ownerId)) return false;
    QString steamDigest;
    if (kind == QStringLiteral("steam-artwork")) {
        bool idOk = false;
        const quint64 appId = ownerId.toULongLong(&idOk);
        if (!idOk || appId == 0 || appId > 0xffffffffULL) return false;
        QCryptographicHash digest(QCryptographicHash::Sha256);
        if (!digest.addData(&source) || !source.seek(0)) return false;
        steamDigest = QString::fromLatin1(digest.result().toHex());
    }
    const QString assetId = kind == QStringLiteral("wallpaper") ? ownerId : generatedId();
    const QString filename = (kind == QStringLiteral("steam-artwork")
        ? ownerId + QLatin1Char('-') + steamDigest : assetId)
        + QLatin1Char('.') + extensionForMime(detectedMime);
    const QString stageRelative = QStringLiteral(".legacy-import-staging/") + importId
        + QStringLiteral("/assets/") + filename;
    const QString targetRelative = targetDirectory + QLatin1Char('/') + filename;
    if (!safeRelativeAsset(importId, stageRelative, targetRelative, kind)) return false;
    const QString stagedPath = QDir(profileDirectory).filePath(stageRelative);
    *failureReason = QStringLiteral("target-storage-failure");
    if (!ensureManagedAssetDirectory(profileDirectory, QStringLiteral(".legacy-import-staging/")
                                  + importId + QStringLiteral("/assets"))) return false;
    QSaveFile target(stagedPath);
    if (!target.open(QIODevice::WriteOnly)) return false;
    QByteArray buffer(64 * 1024, '\0');
    qint64 copied = 0;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!source.atEnd()) {
        if (cancellation.isCancellationRequested()) {
            target.cancelWriting();
            return false;
        }
        const qint64 bytes = source.read(buffer.data(), buffer.size());
        if (bytes <= 0 || (copied += bytes) > maximum
            || target.write(buffer.constData(), bytes) != bytes) {
            target.cancelWriting();
            return false;
        }
        hash.addData(QByteArrayView(buffer.constData(), bytes));
    }
    if (copied != sourceInfo.size() || (!steamDigest.isEmpty() && QString::fromLatin1(hash.result().toHex()) != steamDigest)
        || !sameFileSnapshot(sourceInfo, QFileInfo(canonicalFile))
        || !target.commit()) return false;

    QJsonObject asset{
        {QStringLiteral("kind"), kind}, {QStringLiteral("ownerId"), ownerId},
        {QStringLiteral("stageRelative"), stageRelative},
        {QStringLiteral("targetRelative"), targetRelative},
        {QStringLiteral("sha256"), QString::fromLatin1(hash.result().toHex())},
        {QStringLiteral("byteSize"), QString::number(copied)}};
    assets->append(asset);
    *metadata = {{QStringLiteral("filename"), filename},
                 {QStringLiteral("mime_type"), detectedMime},
                 {QStringLiteral("byte_size"), QString::number(copied)}};
    failureReason->clear();
    return true;
}

} // namespace

QString targetDirectoryForKind(const QString &kind)
{
    if (kind == QStringLiteral("wallpaper")) return QStringLiteral("assets/wallpapers");
    if (kind == QStringLiteral("desktop-icon")) return QStringLiteral("assets/application-icons");
    if (kind == QStringLiteral("setup-icon")) return QStringLiteral("assets/setup-icons");
    if (kind == QStringLiteral("steam-artwork")) return QStringLiteral("assets/steam-game-artwork");
    return {};
}

bool safeRelativeAsset(const QString &importId, const QString &stageRelative,
                       const QString &targetRelative, const QString &kind)
{
    static const QRegularExpression filenamePattern(
        QStringLiteral("^[a-f0-9]{32}\\.(jpg|png|webp|ico)$"));
    static const QRegularExpression steamFilenamePattern(
        QStringLiteral("^[1-9][0-9]{0,9}-[a-f0-9]{64}\\.(jpg|png|webp)$"));
    const QString directory = targetDirectoryForKind(kind);
    if (directory.isEmpty()) return false;
    const QString stagePrefix = QStringLiteral(".legacy-import-staging/") + importId
        + QStringLiteral("/assets/");
    if (!stageRelative.startsWith(stagePrefix)
        || stageRelative.contains(QStringLiteral(".."))
        || stageRelative.contains(QLatin1Char('\\'))) return false;
    const QString expectedTargetPrefix = directory + QLatin1Char('/');
    if (!targetRelative.startsWith(expectedTargetPrefix)
        || targetRelative.contains(QStringLiteral(".."))
        || targetRelative.contains(QLatin1Char('\\'))) return false;
    const QString filename = targetRelative.mid(expectedTargetPrefix.size());
    return (kind == QStringLiteral("steam-artwork") ? steamFilenamePattern.match(filename).hasMatch()
                                                     : filenamePattern.match(filename).hasMatch())
        && stageRelative == stagePrefix + filename
        && targetRelative == expectedTargetPrefix + filename;
}

LegacyAssets prepareLegacyAssets(const QString &sourceRoot, const QString &profileDirectory,
                                 const QString &importId, const QHash<QString, QString> &steamAppIds,
                                 const application::CancellationToken &cancellation,
                                 QJsonObject &allRows, QJsonObject &skippedCounts)
{
    LegacyAssets prepared;
    const QJsonArray wallpaperRows = allRows.take(QStringLiteral("source_wallpapers")).toArray();
    QJsonArray wallpapers;
    for (const QJsonValue &value : wallpaperRows) {
        const QJsonObject source = value.toObject();
        QJsonObject metadata;
        QString failureReason;
        const QString ownerId = source.value(QStringLiteral("id")).toString();
        if (!copyAsset(sourceRoot, profileDirectory, importId, QStringLiteral("wallpaper"), ownerId,
                       source.value(QStringLiteral("filename")).toString(),
                       source.value(QStringLiteral("mime_type")).toString(),
                       source.value(QStringLiteral("byte_size")).toString().toLongLong(),
                       cancellation, &prepared.files, &metadata, &failureReason)) {
            if (failureReason == QStringLiteral("target-storage-failure")) prepared.targetStorageFailed = true;
            if (failureReason == QStringLiteral("missing")) prepared.missing.append(QStringLiteral("wallpaper:") + ownerId);
            else prepared.failures.append(QJsonObject{{"kind","wallpaper"},{"ownerId",ownerId},{"reason",failureReason}});
            skippedCounts.insert(QStringLiteral("wallpapers"), skippedCounts.value(QStringLiteral("wallpapers")).toInt() + 1);
            continue;
        }
        QJsonObject target = source;
        target.insert(QStringLiteral("filename"), metadata.value(QStringLiteral("filename")));
        target.insert(QStringLiteral("mime_type"), metadata.value(QStringLiteral("mime_type")));
        target.insert(QStringLiteral("byte_size"), metadata.value(QStringLiteral("byte_size")));
        wallpapers.append(target);
    }
    allRows.insert(QStringLiteral("wallpapers"), wallpapers);

    auto stageMetadataRows = [&](const QString &sourceKey, const QString &targetKey,
                                  const QString &kind, const QString &ownerField) {
        const QJsonArray sourceRows = allRows.value(sourceKey).toArray();
        QJsonArray targetRows;
        for (const QJsonValue &value : sourceRows) {
            const QJsonObject source = value.toObject();
            const QString owner = source.value(ownerField).toString();
            QJsonObject metadata;
            QString failureReason;
            QString assetIdentity = owner;
            if (kind == QStringLiteral("steam-artwork")) assetIdentity = steamAppIds.value(owner);
            if (!copyAsset(sourceRoot, profileDirectory, importId, kind, assetIdentity,
                           source.value(QStringLiteral("filename")).toString(),
                           source.value(QStringLiteral("mime_type")).toString(),
                           source.value(QStringLiteral("byte_size")).toString().toLongLong(),
                           cancellation, &prepared.files, &metadata, &failureReason)) {
                if (failureReason == QStringLiteral("target-storage-failure")) prepared.targetStorageFailed = true;
                if (failureReason == QStringLiteral("missing")) prepared.missing.append(kind + QLatin1Char(':') + owner);
                else prepared.failures.append(QJsonObject{{"kind",kind},{"ownerId",owner},{"reason",failureReason}});
                skippedCounts.insert(targetKey, skippedCounts.value(targetKey).toInt() + 1);
                continue;
            }
            QJsonObject target = source;
            for (auto it = metadata.constBegin(); it != metadata.constEnd(); ++it) target.insert(it.key(), it.value());
            targetRows.append(target);
        }
        if (sourceKey != targetKey) allRows.remove(sourceKey);
        allRows.insert(targetKey, targetRows);
    };
    stageMetadataRows(QStringLiteral("desktop_app_icons"), QStringLiteral("desktop_app_icons"),
                      QStringLiteral("desktop-icon"), QStringLiteral("app_id"));
    stageMetadataRows(QStringLiteral("setup_icons"), QStringLiteral("setup_icons"),
                      QStringLiteral("setup-icon"), QStringLiteral("setup_id"));
    stageMetadataRows(QStringLiteral("steam_game_images"), QStringLiteral("steam_game_images"),
                      QStringLiteral("steam-artwork"), QStringLiteral("game_id"));
    return prepared;
}

} // namespace something::services::legacy_import
