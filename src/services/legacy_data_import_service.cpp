#include "legacy_data_import_service.h"
#include "legacy_import_p.h"
#include "managed_asset_path.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

namespace something::services {

using namespace legacy_import;

namespace {

using managedassets::ensureManagedAssetDirectory;
using managedassets::managedProfilePath;
using managedassets::pathIsWithin;

QString generatedId()
{
    return QUuid::createUuid().toString(QUuid::Id128).toLower();
}

QString stageRoot(const QString &profileDirectory, const QString &importId)
{
    return QDir(profileDirectory).filePath(QStringLiteral(".legacy-import-staging/") + importId);
}

QString journalPath(const QString &profileDirectory)
{
    return QDir(profileDirectory).filePath(QStringLiteral(".legacy-import-journal.json"));
}

bool validJournal(const QJsonObject &journal, const QString &importId)
{
    static const QRegularExpression digest(QStringLiteral("^[a-f0-9]{64}$"));
    if (!validId(importId) || journal.value(QStringLiteral("importId")).toString() != importId
        || !journal.value(QStringLiteral("assets")).isArray()) return false;
    QSet<QString> targets;
    for (const QJsonValue &value : journal.value(QStringLiteral("assets")).toArray()) {
        if (!value.isObject()) return false;
        const QJsonObject asset = value.toObject();
        const QString target = asset.value(QStringLiteral("targetRelative")).toString();
        bool sizeOk = false;
        const qint64 bytes = asset.value(QStringLiteral("byteSize")).toString().toLongLong(&sizeOk);
        if (!safeRelativeAsset(importId, asset.value(QStringLiteral("stageRelative")).toString(),
                                target, asset.value(QStringLiteral("kind")).toString())
            || targets.contains(target) || !sizeOk || bytes <= 0 || bytes > maximumWallpaperBytes
            || !digest.match(asset.value(QStringLiteral("sha256")).toString()).hasMatch()) return false;
        targets.insert(target);
    }
    return true;
}

bool writeJsonFile(const QString &path, const QJsonObject &object)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        file.cancelWriting();
        return false;
    }
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (bytes.size() > maximumPlanBytes) { file.cancelWriting(); return false; }
    return file.write(bytes) == bytes.size() && file.commit();
}

bool loadJsonFile(const QString &path, QJsonObject *object)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > maximumPlanBytes) return false;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) return false;
    *object = document.object();
    return true;
}

bool matchesAssetFile(const QString &profileDirectory, const QString &path,
                       const QJsonObject &asset)
{
    if (!managedProfilePath(profileDirectory, path)) return false;
    const QFileInfo info(path);
    const qint64 expectedSize = asset.value(QStringLiteral("byteSize")).toString().toLongLong();
    const QString expectedHash = asset.value(QStringLiteral("sha256")).toString();
    static const QRegularExpression hashPattern(QStringLiteral("^[a-f0-9]{64}$"));
    if (!info.isFile() || info.isSymLink() || expectedSize <= 0
        || expectedSize > maximumWallpaperBytes || info.size() != expectedSize
        || !hashPattern.match(expectedHash).hasMatch()) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    return QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex()) == expectedHash;
}

bool removeStageTree(const QString &profileDirectory, const QString &path, int depth)
{
    const QFileInfo entry(path);
    if (depth > 4 || entry.isSymLink() || entry.isJunction()
        || !managedProfilePath(profileDirectory, path)) return false;
    if (entry.isFile()) return QFile::remove(path);
    if (!entry.isDir()) return false;
    const QFileInfoList children = QDir(path).entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    for (const QFileInfo &child : children) {
        if (!removeStageTree(profileDirectory, child.absoluteFilePath(), depth + 1)) return false;
    }
    return QDir().rmdir(path);
}

} // namespace

namespace legacy_import {

bool validId(const QString &value)
{
    static const QRegularExpression pattern(QStringLiteral("^[a-f0-9]{32}$"));
    return pattern.match(value).hasMatch();
}

bool removeStageDirectory(const QString &profileDirectory, const QString &importId)
{
    if (!validId(importId)) return false;
    const QString path = stageRoot(profileDirectory, importId);
    if (QFileInfo(path).isSymLink() || QFileInfo(path).isJunction()) return false;
    if (!QFileInfo::exists(path)) return true;
    return removeStageTree(profileDirectory, path, 0);
}

} // namespace legacy_import

domain::AppError LegacyDataImportService::prepare(
    const QString &sourceDatabasePath, const QString &profileDirectory,
    bool sourceClosedConfirmed, const application::CancellationToken &cancellation,
    QVariantMap *result)
{
    if (!result) return domain::AppError(domain::ErrorCategory::Validation);
    result->clear();
    const QString importId = generatedId();
    const QJsonObject initialReport{{QStringLiteral("committed"), false},
        {QStringLiteral("sourceCounts"), QJsonObject{}}, {QStringLiteral("skippedCounts"), QJsonObject{}},
        {QStringLiteral("missingAssets"), QJsonArray{}},
        {QStringLiteral("failures"), QJsonArray{QStringLiteral("The source snapshot, schema, or retained relationships failed validation.")}}};
    result->insert(QStringLiteral("importId"), importId);
    result->insert(QStringLiteral("reportJson"), QString::fromUtf8(QJsonDocument(initialReport).toJson(QJsonDocument::Compact)));
    if (!sourceClosedConfirmed || sourceDatabasePath.isEmpty()
        || profileDirectory.isEmpty()) return domain::AppError(domain::ErrorCategory::Validation);
    const QFileInfo sourceInfo(sourceDatabasePath);
    if (!sourceInfo.exists() || !sourceInfo.isFile() || sourceInfo.isSymLink()
        || sourceInfo.fileName().compare(QStringLiteral("database.db"), Qt::CaseInsensitive) != 0) {
        return domain::AppError(domain::ErrorCategory::Validation);
    }
    const QString sourceDb = sourceInfo.canonicalFilePath();
    const QString sourceRoot = QFileInfo(sourceDb).absolutePath();
    const QString canonicalProfile = QFileInfo(profileDirectory).canonicalFilePath();
    if (canonicalProfile.isEmpty() || pathIsWithin(sourceRoot, canonicalProfile)
        || pathIsWithin(canonicalProfile, sourceRoot)) return domain::AppError(domain::ErrorCategory::Validation);
    const QString stage = stageRoot(profileDirectory, importId);
    if (QFileInfo::exists(stage) || QFileInfo(stage).isSymLink() || QFileInfo(stage).isJunction())
        return domain::AppError(domain::ErrorCategory::Conflict);
    const QString snapshot = QDir(stage).filePath(QStringLiteral("snapshot/database.db"));
    if (!ensureManagedAssetDirectory(profileDirectory, QStringLiteral(".legacy-import-staging/")
                                  + importId + QStringLiteral("/snapshot")))
        return domain::AppError(domain::ErrorCategory::Storage);

    QJsonObject report{{QStringLiteral("sourceCounts"), QJsonObject{}},
                       {QStringLiteral("skippedCounts"), QJsonObject{}},
                       {QStringLiteral("missingAssets"), QJsonArray{}},
                       {QStringLiteral("failures"), QJsonArray{}}};
    QJsonObject allRows;
    int schemaVersion = 0;
    const auto snapshotError = readLegacySnapshot(sourceDb, sourceRoot, snapshot, profileDirectory,
        importId, cancellation, initialReport, allRows, schemaVersion, report, *result);
    if (snapshotError.isError() || snapshotError.isCancelled()) return snapshotError;

    auto invalidData = [&](const QString &message, domain::ErrorCategory category = domain::ErrorCategory::Validation) {
        report.insert(QStringLiteral("committed"), false);
        report.insert(QStringLiteral("failures"), QJsonArray{message});
        result->insert(QStringLiteral("reportJson"), QString::fromUtf8(QJsonDocument(report).toJson(QJsonDocument::Compact)));
        removeStageDirectory(profileDirectory, importId);
        return domain::AppError(category);
    };

    QJsonObject skippedCounts;
    QJsonArray warnings;
    QHash<QString, QString> steamAppIds;
    const QString normalizationError = normalizeLegacyRows(allRows, steamAppIds, skippedCounts, warnings);
    if (!normalizationError.isEmpty()) return invalidData(normalizationError);

    const auto assets = prepareLegacyAssets(sourceRoot, profileDirectory, importId,
        steamAppIds, cancellation, allRows, skippedCounts);
    report.insert(QStringLiteral("skippedCounts"), skippedCounts);
    report.insert(QStringLiteral("missingAssets"), assets.missing);
    report.insert(QStringLiteral("assetFailures"), assets.failures);
    if (cancellation.isCancellationRequested()) {
        removeStageDirectory(profileDirectory, importId);
        return domain::AppError::cancelled();
    }
    if (assets.targetStorageFailed) return invalidData(QStringLiteral("Retained asset staging failed in the Qt profile."), domain::ErrorCategory::Storage);

    normalizeLegacyPreferences(allRows, skippedCounts, warnings);

    report.insert(QStringLiteral("skippedCounts"), skippedCounts);
    report.insert(QStringLiteral("missingAssets"), assets.missing);
    report.insert(QStringLiteral("assetFailures"), assets.failures);
    report.insert(QStringLiteral("warnings"), warnings);
    report.insert(QStringLiteral("browserStorageImported"), false);
    report.insert(QStringLiteral("committed"), false);
    report.insert(QStringLiteral("failures"), QJsonArray{});
    result->insert(QStringLiteral("reportJson"), QString::fromUtf8(QJsonDocument(report).toJson(QJsonDocument::Compact)));
    const QString planPath = QDir(stage).filePath(QStringLiteral("plan.json"));
    const QJsonObject plan{{QStringLiteral("importId"), importId},
                           {QStringLiteral("sourceSchemaVersion"), schemaVersion},
                           {QStringLiteral("rows"), allRows},
                           {QStringLiteral("assets"), assets.files},
                           {QStringLiteral("report"), report}};
    if (cancellation.isCancellationRequested() || !managedProfilePath(profileDirectory, planPath)
        || !writeJsonFile(planPath, plan)) {
        removeStageDirectory(profileDirectory, importId);
        return cancellation.isCancellationRequested() ? domain::AppError::cancelled()
            : domain::AppError(domain::ErrorCategory::Storage);
    }
    result->insert(QStringLiteral("importId"), importId);
    result->insert(QStringLiteral("planPath"), planPath);
    result->insert(QStringLiteral("stageDirectory"), stage);
    result->insert(QStringLiteral("sourceSchemaVersion"), schemaVersion);
    result->insert(QStringLiteral("reportJson"), QString::fromUtf8(QJsonDocument(report).toJson(QJsonDocument::Compact)));
    return domain::AppError::none();
}

domain::AppError LegacyDataImportService::installAssets(
    const QString &profileDirectory, const QString &importId, const QString &planPath,
    const application::CancellationToken &cancellation)
{
    if (!validId(importId)) return domain::AppError(domain::ErrorCategory::Validation);
    const QString expectedPlan = QDir(stageRoot(profileDirectory, importId)).filePath(QStringLiteral("plan.json"));
    if (QDir::cleanPath(planPath) != QDir::cleanPath(expectedPlan)
        || !managedProfilePath(profileDirectory, planPath)
        || QFileInfo::exists(journalPath(profileDirectory)))
        return domain::AppError(domain::ErrorCategory::Conflict);
    QJsonObject plan;
    if (!loadJsonFile(planPath, &plan) || plan.value(QStringLiteral("importId")).toString() != importId
        || !plan.value(QStringLiteral("assets")).isArray()) return domain::AppError(domain::ErrorCategory::Validation);
    const QJsonArray assets = plan.value(QStringLiteral("assets")).toArray();
    QSet<QString> targetFiles;
    for (const QJsonValue &value : assets) {
        if (!value.isObject()) return domain::AppError(domain::ErrorCategory::Validation);
        const QJsonObject asset = value.toObject();
        const QString kind = asset.value(QStringLiteral("kind")).toString();
        const QString stageRelative = asset.value(QStringLiteral("stageRelative")).toString();
        const QString targetRelative = asset.value(QStringLiteral("targetRelative")).toString();
        if (!safeRelativeAsset(importId, stageRelative, targetRelative, kind))
            return domain::AppError(domain::ErrorCategory::Validation);
        const QString stagedPath = QDir(profileDirectory).filePath(stageRelative);
        const QString targetPath = QDir(profileDirectory).filePath(targetRelative);
        if (targetFiles.contains(targetRelative) || QFileInfo::exists(targetPath)
            || !matchesAssetFile(profileDirectory, stagedPath, asset)
            || !ensureManagedAssetDirectory(profileDirectory, targetDirectoryForKind(kind)))
            return domain::AppError(domain::ErrorCategory::Validation);
        targetFiles.insert(targetRelative);
    }
    const QJsonObject journal{{QStringLiteral("importId"), importId},
                              {QStringLiteral("stageRelative"), QStringLiteral(".legacy-import-staging/") + importId},
                              {QStringLiteral("assets"), assets}};
    if (!managedProfilePath(profileDirectory, journalPath(profileDirectory))
        || !writeJsonFile(journalPath(profileDirectory), journal))
        return domain::AppError(domain::ErrorCategory::Storage);

    for (const QJsonValue &value : assets) {
        if (cancellation.isCancellationRequested()) {
            rollback(profileDirectory, importId);
            return domain::AppError::cancelled();
        }
        const QJsonObject asset = value.toObject();
        const QString source = QDir(profileDirectory).filePath(asset.value(QStringLiteral("stageRelative")).toString());
        const QString target = QDir(profileDirectory).filePath(asset.value(QStringLiteral("targetRelative")).toString());
        if (!managedProfilePath(profileDirectory, source) || !managedProfilePath(profileDirectory, target)
            || !QFileInfo::exists(source) || QFileInfo::exists(target) || !QFile::rename(source, target)) {
            rollback(profileDirectory, importId);
            return domain::AppError(domain::ErrorCategory::Storage);
        }
    }
    if (cancellation.isCancellationRequested()) {
        rollback(profileDirectory, importId);
        return domain::AppError::cancelled();
    }
    return domain::AppError::none();
}

domain::AppError LegacyDataImportService::rollback(const QString &profileDirectory, const QString &importId)
{
    if (!validId(importId)) return domain::AppError(domain::ErrorCategory::Validation);
    const QString path = journalPath(profileDirectory);
    if (QFileInfo(path).isSymLink() || QFileInfo(path).isJunction())
        return domain::AppError(domain::ErrorCategory::Validation);
    if (!QFileInfo::exists(path)) {
        return removeStageDirectory(profileDirectory, importId) ? domain::AppError::none()
            : domain::AppError(domain::ErrorCategory::Storage);
    }
    QJsonObject journal;
    if (!managedProfilePath(profileDirectory, path) || !loadJsonFile(path, &journal)
        || !validJournal(journal, importId))
        return domain::AppError(domain::ErrorCategory::Validation);
    bool cleaned = true;
    for (const QJsonValue &value : journal.value(QStringLiteral("assets")).toArray()) {
        const QJsonObject asset = value.toObject();
        const QString relative = asset.value(QStringLiteral("targetRelative")).toString();
        if (!safeRelativeAsset(importId, asset.value(QStringLiteral("stageRelative")).toString(),
                               relative, asset.value(QStringLiteral("kind")).toString()))
            return domain::AppError(domain::ErrorCategory::Validation);
        const QString target = QDir(profileDirectory).filePath(relative);
        if (!QFileInfo::exists(target)) continue;
        if (!matchesAssetFile(profileDirectory, target, asset) || !QFile::remove(target)) cleaned = false;
    }
    if (!cleaned || !removeStageDirectory(profileDirectory, importId) || !QFile::remove(path))
        return domain::AppError(domain::ErrorCategory::Storage);
    return domain::AppError::none();
}

domain::AppError LegacyDataImportService::finish(const QString &profileDirectory, const QString &importId)
{
    if (!validId(importId)) return domain::AppError(domain::ErrorCategory::Validation);
    const QString path = journalPath(profileDirectory);
    if (QFileInfo(path).isSymLink() || QFileInfo(path).isJunction())
        return domain::AppError(domain::ErrorCategory::Validation);
    if (!QFileInfo::exists(path)) return removeStageDirectory(profileDirectory, importId)
        ? domain::AppError::none() : domain::AppError(domain::ErrorCategory::Storage);
    QJsonObject journal;
    if (!managedProfilePath(profileDirectory, path) || !loadJsonFile(path, &journal)
        || !validJournal(journal, importId))
        return domain::AppError(domain::ErrorCategory::Validation);
    if (!removeStageDirectory(profileDirectory, importId))
        return domain::AppError(domain::ErrorCategory::Storage);
    return QFile::remove(path) ? domain::AppError::none() : domain::AppError(domain::ErrorCategory::Storage);
}

domain::AppError LegacyDataImportService::journalImportId(
    const QString &profileDirectory, QString *importId, bool *exists)
{
    if (!importId || !exists) return domain::AppError(domain::ErrorCategory::Validation);
    const QString path = journalPath(profileDirectory);
    if (QFileInfo(path).isSymLink() || QFileInfo(path).isJunction())
        return domain::AppError(domain::ErrorCategory::Validation);
    if (!QFileInfo::exists(path)) {
        *exists = false;
        importId->clear();
        return domain::AppError::none();
    }
    QJsonObject journal;
    if (!managedProfilePath(profileDirectory, path) || !loadJsonFile(path, &journal))
        return domain::AppError(domain::ErrorCategory::Validation);
    const QString value = journal.value(QStringLiteral("importId")).toString();
    if (!validJournal(journal, value))
        return domain::AppError(domain::ErrorCategory::Validation);
    *exists = true;
    *importId = value;
    return domain::AppError::none();
}

void LegacyDataImportService::cleanupUnjournaledStages(const QString &profileDirectory)
{
    if (QFileInfo::exists(journalPath(profileDirectory))) return;
    const QString base = QDir(profileDirectory).filePath(QStringLiteral(".legacy-import-staging"));
    const QFileInfo baseInfo(base);
    if (baseInfo.isSymLink() || !baseInfo.isDir()) return;
    static const QRegularExpression childPattern(QStringLiteral("^[a-f0-9]{32}$"));
    QDir directory(base);
    const QFileInfoList children = directory.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const QFileInfo &child : children) {
        if (child.isSymLink() || !child.isDir() || !childPattern.match(child.fileName()).hasMatch()) continue;
        removeStageDirectory(profileDirectory, child.fileName());
    }
}

domain::AppError LegacyDataImportService::recover(const QString &profileDirectory, const QString &importId,
                                      bool databaseCommitExists)
{
    if (!validId(importId)) return domain::AppError(domain::ErrorCategory::Validation);
    return databaseCommitExists ? finish(profileDirectory, importId) : rollback(profileDirectory, importId);
}

domain::AppError LegacyDataImportService::saveReport(
    const QString &profileDirectory, const QString &importId, const QString &reportJson)
{
    if (!validId(importId) || reportJson.isEmpty()) return domain::AppError(domain::ErrorCategory::Validation);
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(reportJson.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()
        || !ensureManagedAssetDirectory(profileDirectory, QStringLiteral("import-reports")))
        return domain::AppError(domain::ErrorCategory::Validation);
    const QString path = QDir(profileDirectory).filePath(QStringLiteral("import-reports/") + importId + QStringLiteral(".json"));
    return managedProfilePath(profileDirectory, path) && writeJsonFile(path, document.object())
        ? domain::AppError::none() : domain::AppError(domain::ErrorCategory::Storage);
}

} // namespace something::services
