#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QStringList>

namespace something::services::managedassets {

inline bool pathIsWithin(const QString &parent, const QString &path)
{
#if defined(Q_OS_WIN)
    constexpr Qt::CaseSensitivity sensitivity = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity sensitivity = Qt::CaseSensitive;
#endif
    const QString base = QDir::cleanPath(parent);
    const QString candidate = QDir::cleanPath(path);
    const QString prefix = base.endsWith(QLatin1Char('/')) ? base : base + QLatin1Char('/');
    return candidate.compare(base, sensitivity) == 0
        || candidate.startsWith(prefix, sensitivity);
}

inline bool managedProfilePath(const QString &profileDirectory, const QString &path)
{
    const QFileInfo profile(profileDirectory);
    if (!profile.exists() || !profile.isDir()) return false;

    // The graph supplies the profile root as the trusted anchor; it may be a
    // user-redirection alias. Links below that root are rejected separately.
    const QString profilePath = QDir::cleanPath(profile.absoluteFilePath());
    const QString canonicalProfile = QDir::cleanPath(profile.canonicalFilePath());
    const QString targetPath = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    if (canonicalProfile.isEmpty() || !pathIsWithin(profilePath, targetPath)) return false;

    QString current = profilePath;
    const QString relative = QDir(profilePath).relativeFilePath(targetPath);
    if (relative == QStringLiteral(".")) return true;
    for (const QString &part : relative.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QStringLiteral("..")) return false;
        current = QDir(current).filePath(part);
        const QFileInfo component(current);
        if (component.isSymLink() || component.isJunction()) return false;
        if (!component.exists()) continue;

        const QString canonical = QDir::cleanPath(component.canonicalFilePath());
        if (canonical.isEmpty() || !pathIsWithin(canonicalProfile, canonical))
            return false;
    }
    return true;
}

inline bool managedAssetPath(const QString &profileDirectory, const QString &path)
{
    return managedProfilePath(profileDirectory, path);
}

inline bool ensureManagedAssetDirectory(const QString &profileDirectory,
                                        const QString &relativeDirectory,
                                        QString *absoluteDirectory = nullptr)
{
    if (profileDirectory.isEmpty() || relativeDirectory.isEmpty()
        || QDir::isAbsolutePath(relativeDirectory)) return false;
    const QString path = QDir(profileDirectory).filePath(relativeDirectory);
    if (!managedProfilePath(profileDirectory, path) || !QDir().mkpath(path)
        || !managedProfilePath(profileDirectory, path)) return false;
    const QFileInfo directory(path);
    if (!directory.isDir()) return false;
    if (absoluteDirectory) *absoluteDirectory = QDir::cleanPath(directory.absoluteFilePath());
    return true;
}

} // namespace something::services::managedassets
