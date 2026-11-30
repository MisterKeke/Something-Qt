#pragma once

#include <QCache>
#include <QMutex>
#include <QQuickImageProvider>

namespace something::providers {

class ApplicationIconImageProvider final : public QQuickImageProvider {
public:
    explicit ApplicationIconImageProvider(QString profileDirectory);
    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override;
    void invalidate(const QString &filename);

private:
    QString m_profileDirectory;
    QString m_directory;
    QCache<QString, QImage> m_cache;
    QMutex m_mutex;
};

} // namespace something::providers
