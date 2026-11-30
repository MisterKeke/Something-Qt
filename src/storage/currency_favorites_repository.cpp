#include "repositories.h"
#include "repository_sql_helpers_p.h"

#include <QRegularExpression>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>

namespace something::storage {
namespace {
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;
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
