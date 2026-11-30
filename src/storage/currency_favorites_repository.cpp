#include "repositories.h"

#include <QRegularExpression>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>

namespace something::storage {
namespace {

template<typename T>
RepositoryResult<T> failure(domain::ErrorCategory category)
{
    RepositoryResult<T> result;
    result.error = domain::AppError(category);
    return result;
}

RepositoryResult<void> failureVoid(domain::ErrorCategory category)
{
    RepositoryResult<void> result;
    result.error = domain::AppError(category);
    return result;
}

domain::ErrorCategory queryFailure(const QSqlQuery &query)
{
    bool nativeCodeOk = false;
    const int nativeCode = query.lastError().nativeErrorCode().toInt(&nativeCodeOk);
    // SQLite's SQLITE_CONSTRAINT is 19; extended constraint result codes keep
    // the low byte equal to that base code.
    return nativeCodeOk && (nativeCode & 0xff) == 19
        ? domain::ErrorCategory::Conflict : domain::ErrorCategory::Storage;
}

} // namespace

CurrencyFavoritesRepository::CurrencyFavoritesRepository(QSqlDatabase &database)
    : m_database(database)
{
}

RepositoryResult<QVector<CurrencyPair>> CurrencyFavoritesRepository::list() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT base_code,quote_code FROM currency_favorites ORDER BY base_code,quote_code")))
        return failure<QVector<CurrencyPair>>(queryFailure(query));
    RepositoryResult<QVector<CurrencyPair>> result;
    while (query.next())
        result.value.push_back({query.value(0).toString(), query.value(1).toString()});
    return result;
}

RepositoryResult<void> CurrencyFavoritesRepository::add(QString baseCode, QString quoteCode)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    baseCode = baseCode.trimmed().toUpper();
    quoteCode = quoteCode.trimmed().toUpper();
    static const QRegularExpression code(QStringLiteral("^[A-Z]{3}$"));
    if (!code.match(baseCode).hasMatch() || !code.match(quoteCode).hasMatch()
        || baseCode == quoteCode) {
        return failureVoid(domain::ErrorCategory::Validation);
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO currency_favorites(base_code,quote_code) VALUES(?,?) "
        "ON CONFLICT(base_code,quote_code) DO NOTHING"));
    query.addBindValue(baseCode);
    query.addBindValue(quoteCode);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> CurrencyFavoritesRepository::remove(QString baseCode, QString quoteCode)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    baseCode = baseCode.trimmed().toUpper();
    quoteCode = quoteCode.trimmed().toUpper();
    static const QRegularExpression code(QStringLiteral("^[A-Z]{3}$"));
    if (!code.match(baseCode).hasMatch() || !code.match(quoteCode).hasMatch())
        return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "DELETE FROM currency_favorites WHERE base_code=? AND quote_code=?"));
    query.addBindValue(baseCode);
    query.addBindValue(quoteCode);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

} // namespace something::storage
