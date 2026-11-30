#pragma once

#include "legacy_data_import_service.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

namespace something::services::legacy_import {

inline constexpr qint64 maximumPlanBytes = 64LL * 1024LL * 1024LL;
inline constexpr qint64 maximumWallpaperBytes = 20LL * 1024LL * 1024LL;

struct LegacyAssets {
    QJsonArray files;
    QJsonArray missing;
    QJsonArray failures;
    bool targetStorageFailed{false};
};

bool validId(const QString &value);
bool removeStageDirectory(const QString &profileDirectory, const QString &importId);
QString targetDirectoryForKind(const QString &kind);
bool safeRelativeAsset(const QString &importId, const QString &stageRelative,
                       const QString &targetRelative, const QString &kind);

domain::AppError readLegacySnapshot(const QString &sourceDb, const QString &sourceRoot,
                                    const QString &snapshot, const QString &profileDirectory,
                                    const QString &importId,
                                    const application::CancellationToken &cancellation,
                                    const QJsonObject &initialReport, QJsonObject &allRows,
                                    int &schemaVersion, QJsonObject &report, QVariantMap &result);

QString normalizeLegacyRows(QJsonObject &allRows, QHash<QString, QString> &steamAppIds,
                            QJsonObject &skippedCounts, QJsonArray &warnings);

void normalizeLegacyPreferences(QJsonObject &allRows, QJsonObject &skippedCounts,
                                QJsonArray &warnings);

LegacyAssets prepareLegacyAssets(const QString &sourceRoot, const QString &profileDirectory,
                                 const QString &importId, const QHash<QString, QString> &steamAppIds,
                                 const application::CancellationToken &cancellation,
                                 QJsonObject &allRows, QJsonObject &skippedCounts);

} // namespace something::services::legacy_import
