#include "legacy_import_p.h"

#include "managed_asset_path.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStringList>

#include <utility>

namespace something::services::legacy_import {
namespace {

using managedassets::ensureManagedAssetDirectory;
using managedassets::managedProfilePath;

bool sameFileSnapshot(const QFileInfo &before, const QFileInfo &after)
{
    return before.exists() == after.exists()
        && (!before.exists() || (before.isFile() && after.isFile()
            && before.size() == after.size()
            && before.lastModified() == after.lastModified()));
}

bool copyClosedSnapshotFile(const QString &source, const QString &destination,
                            const QString &profileDirectory,
                            const application::CancellationToken &cancellation)
{
    const QFileInfo before(source);
    if (!before.exists() || !before.isFile() || before.isSymLink() || before.isJunction()) return false;
    if (cancellation.isCancellationRequested()) return false;
    if (!managedProfilePath(profileDirectory, destination)) return false;
    QFile sourceFile(source);
    if (!sourceFile.open(QIODevice::ReadOnly)) return false;
    QSaveFile target(destination);
    if (!target.open(QIODevice::WriteOnly)) return false;
    QByteArray buffer(64 * 1024, '\0');
    while (!sourceFile.atEnd()) {
        if (cancellation.isCancellationRequested()) {
            target.cancelWriting();
            return false;
        }
        const qint64 count = sourceFile.read(buffer.data(), buffer.size());
        if (count <= 0 || target.write(buffer.constData(), count) != count) {
            target.cancelWriting();
            return false;
        }
    }
    if (!managedProfilePath(profileDirectory, destination)
        || !target.commit() || !managedProfilePath(profileDirectory, destination)) return false;
    QFileInfo after(source);
    if (!sameFileSnapshot(before, after)) {
        if (managedProfilePath(profileDirectory, destination)) QFile::remove(destination);
        return false;
    }
    QFile::setPermissions(destination, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

QJsonObject stringRow(const QSqlQuery &query, const QStringList &columns)
{
    QJsonObject row;
    for (qsizetype index = 0; index < columns.size(); ++index) {
        const QVariant value = query.value(index);
        const QString text = value.metaType().id() == QMetaType::Double
            ? QString::number(value.toDouble(), 'g', 17) : value.toString();
        row.insert(columns.at(index), value.isNull() ? QJsonValue(QJsonValue::Null) : QJsonValue(text));
    }
    return row;
}

bool readRows(const QSqlDatabase &database, const QString &sql,
              const QStringList &columns, QJsonArray *rows, qint64 *remainingBytes,
              const application::CancellationToken &cancellation)
{
    QSqlQuery query(database);
    query.setForwardOnly(true);
    if (!query.exec(sql)) return false;
    while (query.next()) {
        if (cancellation.isCancellationRequested()) return false;
        const QJsonObject row = stringRow(query, columns);
        const qint64 bytes = QJsonDocument(row).toJson(QJsonDocument::Compact).size();
        if (bytes > *remainingBytes) { *remainingBytes = -1; return false; }
        *remainingBytes -= bytes;
        rows->append(row);
    }
    return !query.lastError().isValid();
}

bool readSourceVersion(const QSqlDatabase &database, int *version)
{
    QSqlQuery query(database);
    if (!query.exec(QStringLiteral(
            "SELECT COUNT(*),MIN(version),MAX(version) FROM schema_migrations")) || !query.next()) return false;
    const int count = query.value(0).toInt();
    const int minimum = query.value(1).toInt();
    *version = query.value(2).toInt();
    return (*version == 24 || *version == 25) && minimum == 1 && count == *version;
}

bool retainedRelationshipsAreValid(const QSqlDatabase &database)
{
    static const QStringList tables{
        QStringLiteral("todo_tags"), QStringLiteral("todo_subtasks"),
        QStringLiteral("telegram_favorites"), QStringLiteral("youtube_favorites"),
        QStringLiteral("desktop_app_icons"), QStringLiteral("setup_apps"),
        QStringLiteral("setup_icons"), QStringLiteral("steam_game_images")};
    for (const QString &table : tables) {
        QSqlQuery query(database);
        if (!query.exec(QStringLiteral("PRAGMA foreign_key_check(") + table + QLatin1Char(')'))) return false;
        if (query.next()) return false;
    }
    return true;
}

} // namespace

domain::AppError readLegacySnapshot(const QString &sourceDb, const QString &sourceRoot,
                                    const QString &snapshot, const QString &profileDirectory,
                                    const QString &importId,
                                    const application::CancellationToken &cancellation,
                                    const QJsonObject &initialReport, QJsonObject &allRows,
                                    int &schemaVersion, QJsonObject &report, QVariantMap &result)
{
    const QString sourceBasename = QFileInfo(sourceDb).fileName();
    const QStringList suffixes{QString(), QStringLiteral("-wal"), QStringLiteral("-shm")};
    QStringList sourceNames;
    for (const QString &suffix : suffixes) sourceNames.push_back(sourceBasename + suffix);
    QList<QFileInfo> before;
    before.reserve(sourceNames.size());
    for (const QString &name : sourceNames) before.push_back(QFileInfo(QDir(sourceRoot).filePath(name)));
    for (qsizetype i = 0; i < sourceNames.size(); ++i) {
        if (!before.at(i).exists()) continue;
        const QString copiedName = QStringLiteral("database.db") + suffixes.at(i);
        if (!ensureManagedAssetDirectory(profileDirectory, QStringLiteral(".legacy-import-staging/")
                                      + importId + QStringLiteral("/snapshot"))
            || !copyClosedSnapshotFile(before.at(i).absoluteFilePath(),
                                    QDir(QFileInfo(snapshot).absolutePath()).filePath(copiedName),
                                    profileDirectory,
                                    cancellation)) {
            removeStageDirectory(profileDirectory, importId);
            return cancellation.isCancellationRequested() ? domain::AppError::cancelled()
                : domain::AppError(domain::ErrorCategory::Storage);
        }
    }
    for (qsizetype i = 0; i < sourceNames.size(); ++i) {
        const QFileInfo after(QDir(sourceRoot).filePath(sourceNames.at(i)));
        if (!sameFileSnapshot(before.at(i), after)) {
            removeStageDirectory(profileDirectory, importId);
            return domain::AppError(domain::ErrorCategory::Conflict);
        }
    }
    if (cancellation.isCancellationRequested()) {
        removeStageDirectory(profileDirectory, importId);
        return domain::AppError::cancelled();
    }

    const QString connectionName = QStringLiteral("legacy-snapshot-") + importId;
    qint64 remainingMetadataBytes = maximumPlanBytes;
    bool readOk = false;
    {
        if (!managedProfilePath(profileDirectory, snapshot)) {
            removeStageDirectory(profileDirectory, importId);
            return domain::AppError(domain::ErrorCategory::Storage);
        }
        QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        database.setDatabaseName(snapshot);
        if (database.open()) {
            QSqlQuery trustedSchema(database);
            QSqlQuery trustedSchemaCheck(database);
            readOk = trustedSchema.exec(QStringLiteral("PRAGMA trusted_schema=OFF"))
                && trustedSchemaCheck.exec(QStringLiteral("PRAGMA trusted_schema"));
            if (readOk && trustedSchemaCheck.next())
                readOk = trustedSchemaCheck.value(0).toInt() == 0;
            trustedSchema.finish();
            trustedSchemaCheck.finish();
            QSqlQuery integrity(database);
            QSqlQuery checkpoint(database);
            readOk = readOk && integrity.exec(QStringLiteral("PRAGMA integrity_check"))
                && integrity.next() && integrity.value(0).toString() == QStringLiteral("ok");
            integrity.finish();
            if (readOk) readOk = readSourceVersion(database, &schemaVersion)
                && retainedRelationshipsAreValid(database);
            if (readOk) {
                readOk = checkpoint.exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"))
                    && checkpoint.next() && checkpoint.value(0).toInt() == 0;
                checkpoint.finish();
            }
            if (readOk) {
                QSqlQuery queryOnly(database);
                QSqlQuery queryOnlyCheck(database);
                readOk = queryOnly.exec(QStringLiteral("PRAGMA query_only=ON"))
                    && queryOnlyCheck.exec(QStringLiteral("PRAGMA query_only"));
                if (readOk && queryOnlyCheck.next())
                    readOk = queryOnlyCheck.value(0).toInt() == 1;
                queryOnly.finish();
                queryOnlyCheck.finish();
            }
            if (readOk) {
                const QList<QPair<QString, QStringList>> sourceQueries{
                    {"tasks", {"id","title","description","is_completed","created_at","updated_at","due_date","priority","difficulty","revision"}},
                    {"tags", {"id","name"}},
                    {"task_tags", {"task_id","tag_id"}},
                    {"task_subtasks", {"id","task_id","title","is_completed","position","created_at"}},
                    {"currency_favorites", {"base_code","quote_code"}},
                    {"favorite_categories", {"id","name","source","color","created_at","display_order","updated_at"}},
                    {"telegram_favorites", {"username","added_at","category_id"}},
                    {"youtube_favorites", {"channel_id","added_at","category_id","username"}},
                    {"favorite_update_checkpoints", {"source","source_id","checked_through","last_success_at","last_attempted_at","last_error","updated_at"}},
                    {"favorite_update_seen_items", {"source","source_id","item_id","published_at","first_seen_at","updated_at"}},
                    {"favorite_news_items", {"source","source_id","item_id","published_at","discovered_at","payload_json","updated_at"}},
                    {"favorite_news_state", {"id","scan_started_at","errors_json","updated_at"}},
                    {"saved_weather", {"id","latitude","longitude","created_at","updated_at","forecast_json","forecast_updated_at"}},
                    {"desktop_apps", {"id","display_name","executable_path","created_at","updated_at"}},
                    {"setups", {"id","name","description","created_at","updated_at"}},
                    {"setup_apps", {"setup_id","app_id","position"}},
                    {"steam_game_settings", {"id","country_code","updated_at"}},
                    {"steam_games", {"id","steam_app_id","store_url","name","image_source_url","price_status","currency","regular_price_minor","current_price_minor","discount_percent","price_country_code","last_checked_at","last_attempted_at","last_refresh_error","created_at","updated_at"}},
                    {"user_wallpapers", {"id","display_name","filename","mime_type","byte_size","created_at"}},
                    {"desktop_app_icons", {"app_id","filename","mime_type","byte_size","updated_at"}},
                    {"setup_icons", {"setup_id","filename","mime_type","byte_size","updated_at"}},
                    {"steam_game_images", {"game_id","filename","mime_type","byte_size","updated_at"}},
                };
                for (const auto &entry : sourceQueries) {
                    QString sql = QStringLiteral("SELECT ") + entry.second.join(QLatin1Char(','))
                        + QStringLiteral(" FROM ") + entry.first;
                    if (entry.first == QStringLiteral("tasks")) sql += QStringLiteral(" ORDER BY id");
                    else if (entry.first == QStringLiteral("tags")) sql += QStringLiteral(" ORDER BY id");
                    else if (entry.first == QStringLiteral("task_tags")) sql += QStringLiteral(" ORDER BY todo_id,tag_id");
                    else if (entry.first == QStringLiteral("task_subtasks")) sql += QStringLiteral(" ORDER BY todo_id,position,id");
                    else if (entry.first == QStringLiteral("favorite_categories")) sql += QStringLiteral(" ORDER BY source,display_order,id");
                    else if (entry.first == QStringLiteral("setup_apps")) sql += QStringLiteral(" ORDER BY setup_id,position,app_id");
                    else sql += QStringLiteral(" ORDER BY 1");
                    QStringList aliases = entry.second;
                    QJsonArray tableRows;
                    if (entry.first == QStringLiteral("tasks")) {
                        sql = QStringLiteral("SELECT id,title,COALESCE(description,''),is_completed,created_at,updated_at,due_date,priority,difficulty,revision FROM todos ORDER BY id");
                        aliases = {"id","title","description","is_completed","created_at","updated_at","due_date","priority","difficulty","revision"};
                    } else if (entry.first == QStringLiteral("task_tags")) {
                        sql = QStringLiteral("SELECT todo_id,tag_id FROM todo_tags ORDER BY todo_id,tag_id");
                        aliases = {"task_id","tag_id"};
                    } else if (entry.first == QStringLiteral("task_subtasks")) {
                        sql = QStringLiteral("SELECT id,todo_id,title,is_completed,position,created_at FROM todo_subtasks ORDER BY todo_id,position,id");
                        aliases = {"id","task_id","title","is_completed","position","created_at"};
                    } else if (entry.first == QStringLiteral("currency_favorites")) {
                        sql = QStringLiteral("SELECT base,quote FROM favorite_rates ORDER BY base,quote");
                        aliases = {"base_code","quote_code"};
                    } else if (entry.first == QStringLiteral("saved_weather")) {
                        sql = QStringLiteral("SELECT id,latitude,longitude,created_at,updated_at,forecast_json,forecast_updated_at FROM location ORDER BY id");
                    } else if (entry.first == QStringLiteral("user_wallpapers")) {
                        sql = QStringLiteral("SELECT id,display_name,filename,mime_type,byte_size,created_at FROM user_wallpapers ORDER BY created_at,id");
                        aliases = {"id","display_name","filename","mime_type","byte_size","created_at"};
                    } else if (entry.first == QStringLiteral("steam_game_settings")) {
                        sql = QStringLiteral("SELECT id,country_code,updated_at FROM steam_game_settings ORDER BY id");
                    }
                    readOk = readRows(database, sql, aliases, &tableRows, &remainingMetadataBytes, cancellation);
                    if (!readOk) break;
                    const QString key = entry.first == QStringLiteral("user_wallpapers")
                        ? QStringLiteral("source_wallpapers") : entry.first;
                    allRows.insert(key, tableRows);
                }
                if (readOk) {
                    QJsonArray preferences;
                    QSqlQuery state(database);
                    state.prepare(QStringLiteral(
                        "SELECT key,value FROM app_state WHERE key IN (?,?,?,?,?,?) ORDER BY key"));
                    state.addBindValue(QStringLiteral("todos.week_start"));
                    state.addBindValue(QStringLiteral("selected_wallpaper"));
                    state.addBindValue(QStringLiteral("previous_opened_at"));
                    state.addBindValue(QStringLiteral("current_opened_at"));
                    state.addBindValue(QStringLiteral("previous_refresh_at"));
                    state.addBindValue(QStringLiteral("last_refresh_at"));
                    readOk = state.exec();
                    while (readOk && state.next()) {
                        QString key = state.value(0).toString();
                        if (key == QStringLiteral("todos.week_start")) key = QStringLiteral("tasks.week_start");
                        else if (key == QStringLiteral("selected_wallpaper")) key = QStringLiteral("appearance.selected_wallpaper");
                        else key = QStringLiteral("favorite_updates.") + key;
                        preferences.append(QJsonObject{{QStringLiteral("key"), key},
                                                       {QStringLiteral("value"), state.value(1).toString()}});
                    }
                    if (readOk) allRows.insert(QStringLiteral("preferences"), preferences);
                }
            }
            database.close();
        }
        database = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
    }

    if (!readOk || cancellation.isCancellationRequested()) {
        if (remainingMetadataBytes < 0) {
            QJsonObject limitedReport = initialReport;
            limitedReport.insert(QStringLiteral("failures"), QJsonArray{QStringLiteral("Retained import metadata exceeds the 64 MiB plan limit.")});
            result.insert(QStringLiteral("reportJson"), QString::fromUtf8(QJsonDocument(limitedReport).toJson(QJsonDocument::Compact)));
        }
        removeStageDirectory(profileDirectory, importId);
        return cancellation.isCancellationRequested() ? domain::AppError::cancelled()
            : domain::AppError(domain::ErrorCategory::Validation);
    }

    QFile snapshotFile(snapshot);
    QCryptographicHash snapshotHash(QCryptographicHash::Sha256);
    if (!snapshotFile.open(QIODevice::ReadOnly) || !snapshotHash.addData(&snapshotFile)) {
        removeStageDirectory(profileDirectory, importId);
        return domain::AppError(domain::ErrorCategory::Storage);
    }
    snapshotFile.close();
    report.insert(QStringLiteral("sourceSchemaVersion"), schemaVersion);
    report.insert(QStringLiteral("snapshotSha256"), QString::fromLatin1(snapshotHash.result().toHex()));

    QJsonObject sourceCounts;
    for (auto it = allRows.constBegin(); it != allRows.constEnd(); ++it) {
        if (it.value().isArray()) sourceCounts.insert(
            it.key() == QStringLiteral("source_wallpapers") ? QStringLiteral("wallpapers") : it.key(),
            it.value().toArray().size());
    }
    report.insert(QStringLiteral("sourceCounts"), sourceCounts);
    return {};
}

} // namespace something::services::legacy_import
