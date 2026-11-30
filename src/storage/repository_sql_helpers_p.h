#pragma once

#include "repository_types.h"

#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QVariant>

namespace something::storage::repository_detail {

class Transaction final {
public:
    explicit Transaction(QSqlDatabase &database)
        : m_database(database), m_active(database.transaction())
    {
    }

    ~Transaction()
    {
        if (m_active) m_database.rollback();
    }

    bool active() const { return m_active; }
    bool commit()
    {
        if (!m_active) return false;
        m_active = !m_database.commit();
        return !m_active;
    }

private:
    QSqlDatabase &m_database;
    bool m_active{false};
};

template<typename T>
RepositoryResult<T> failure(domain::ErrorCategory category)
{
    RepositoryResult<T> result;
    result.error = domain::AppError(category);
    return result;
}

inline RepositoryResult<void> failureVoid(domain::ErrorCategory category)
{
    RepositoryResult<void> result;
    result.error = domain::AppError(category);
    return result;
}

inline domain::ErrorCategory queryFailure(const QSqlQuery &query)
{
    bool nativeCodeOk = false;
    const int nativeCode = query.lastError().nativeErrorCode().toInt(&nativeCodeOk);
    // SQLite constraint result codes, including extended codes, share low byte 19.
    return nativeCodeOk && (nativeCode & 0xff) == 19
        ? domain::ErrorCategory::Conflict : domain::ErrorCategory::Storage;
}

inline QVariant nullableString(const QString &value)
{
    return value.isEmpty() ? QVariant() : QVariant(value);
}

// A default QString is SQL NULL, not the empty text required by optional
// NOT NULL columns. Nullable columns continue to use nullableString instead.
inline QString sqlText(const QString &value)
{
    return value.isNull() ? QStringLiteral("") : value;
}

inline QString sqlContainsPattern(QString value)
{
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    value.replace(QLatin1Char('%'), QStringLiteral("\\%"));
    value.replace(QLatin1Char('_'), QStringLiteral("\\_"));
    return QStringLiteral("%") + value + QStringLiteral("%");
}

} // namespace something::storage::repository_detail
