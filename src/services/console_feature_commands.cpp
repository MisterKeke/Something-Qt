#include "application_command_service.h"

#include "task_service.h"
#include "wallpaper_service.h"
#include "favorites_service.h"
#include "desktop_applications_service.h"
#include "setups_service.h"
#include "../application/route_catalog.h"
#include "../domain/clock.h"

#include <QDate>

#include <utility>

namespace something::services {

namespace {

QStringList pageArguments(const QStringList &args)
{
    return args.mid(1);
}

application::CommandExecution pagedStorage(storage::StorageCommand command,
                                           QString resultShape, int page)
{
    application::CommandExecution execution;
    execution.storageCommand = std::move(command);
    execution.data.insert(QStringLiteral("resultShape"), std::move(resultShape));
    execution.data.insert(QStringLiteral("page"), page);
    execution.data.insert(QStringLiteral("pageSize"), 50);
    return execution;
}

} // namespace

QString ApplicationCommandService::listPage(const QStringList &args, qsizetype firstOption, int *page)
{
    *page = 1;
    if (firstOption == args.size()) return {};
    if (firstOption + 2 != args.size() || args.at(firstOption) != QStringLiteral("--page"))
        return QStringLiteral("Expected optional --page <n>.");
    qint64 parsed = 0;
    if (positiveInteger(args.at(firstOption + 1), 1000000, &parsed).isEmpty()) {
        *page = static_cast<int>(parsed);
        return {};
    }
    return QStringLiteral("--page requires a number from 1 to 1000000.");
}

void ApplicationCommandService::registerFeatureCommands()
{
    using application::CommandDefinition;
    auto reg = [this](CommandDefinition definition) {
        QString error;
        const bool ok = m_registry.registerCommand(std::move(definition), &error);
        Q_ASSERT_X(ok, "ApplicationCommandService::registerFeatureCommands", qPrintable(error));
        Q_UNUSED(ok);
    };
    const auto listExecution = [](storage::StorageCommand command, const QString &shape,
                                  const QStringList &args, qsizetype firstOption) {
        int page = 1;
        listPage(args, firstOption, &page);
        return pagedStorage(std::move(command), shape, page);
    };

    reg({QStringLiteral("page"), QStringLiteral("List routes or select a route."),
         QStringLiteral("page list | page open <route-id>"),
         [](const QStringList &args) {
             if (args == QStringList{QStringLiteral("list")}) return QString();
             if (args.size() == 2 && args.first() == QStringLiteral("open"))
                 return application::RouteCatalog::contains(args.at(1))
                     ? QString() : QStringLiteral("Unknown route id.");
             return QStringLiteral("Usage: page list | page open <route-id>");
         },
         [](const QStringList &args) {
             application::CommandExecution execution;
             if (args.first() == QStringLiteral("list"))
                 execution.data.insert(QStringLiteral("routes"), application::RouteCatalog::routes());
             else {
                 execution.data.insert(QStringLiteral("routeId"), args.at(1));
                 execution.data.insert(QStringLiteral("title"), application::RouteCatalog::titleFor(args.at(1)));
                 execution.data.insert(QStringLiteral("openRoute"), args.at(1));
                 execution.data.insert(QStringLiteral("routeSelected"), true);
                 execution.data.insert(QStringLiteral("pageLoadConfirmed"), false);
             }
             return execution;
         }, [](const QStringList &complete, const QString &) {
             if (complete.isEmpty()) return QStringList{QStringLiteral("list"), QStringLiteral("open")};
             if (complete == QStringList{QStringLiteral("open")}) {
                 QStringList routes;
                 for (const QVariant &row : application::RouteCatalog::routes())
                     routes.push_back(row.toMap().value(QStringLiteral("id")).toString());
                 return routes;
             }
             return QStringList{};
         }});

    reg({QStringLiteral("settings"), QStringLiteral("Show supported retained settings or update the week start."),
         QStringLiteral("settings show | settings week-start <0..6>"), [](const QStringList &args) {
             if (args == QStringList{QStringLiteral("show")}) return QString();
             if (args.size() == 2 && args.first() == QStringLiteral("week-start")) {
                 bool ok = false;
                 const int value = args.at(1).toInt(&ok, 10);
                 return ok && value >= 0 && value <= 6 ? QString()
                     : QStringLiteral("Week start must be a decimal integer from 0 to 6.");
             }
             return QStringLiteral("Usage: settings show | settings week-start <0..6>");
         }, [this](const QStringList &args) {
             application::CommandExecution execution;
             if (args.first() == QStringLiteral("week-start")) {
                 execution.data.insert(QStringLiteral("mutationKind"), QStringLiteral("week-start"));
                 execution.data.insert(QStringLiteral("weekStart"), args.at(1).toInt());
                 return execution;
             }
             const auto it = m_snapshotProviders.constFind(QStringLiteral("settings"));
             execution.data = it == m_snapshotProviders.cend()
                 ? QVariantMap{{QStringLiteral("available"), false},
                               {QStringLiteral("message"), QStringLiteral("Settings snapshot is unavailable.")}}
                 : it.value()();
             return execution;
         }, [](const QStringList &complete, const QString &partial) {
             if (complete.isEmpty()) return QStringList{QStringLiteral("show"), QStringLiteral("week-start")};
             if (complete == QStringList{QStringLiteral("week-start")})
                 return QStringList{QStringLiteral("0"), QStringLiteral("1"), QStringLiteral("2"),
                                    QStringLiteral("3"), QStringLiteral("4"), QStringLiteral("5"), QStringLiteral("6")};
             Q_UNUSED(partial);
             return QStringList{};
         }});

    reg({QStringLiteral("wallpaper"), QStringLiteral("List built-in and imported wallpaper catalog entries."),
         QStringLiteral("wallpaper list [--page n]"), [](const QStringList &args) {
             if (args.isEmpty() || args.first() != QStringLiteral("list"))
                 return QStringLiteral("Usage: wallpaper list [--page n]");
             int page = 1;
             return listPage(args, 1, &page);
         }, [listExecution](const QStringList &args) {
             return listExecution(WallpaperService::loadCatalog(), QStringLiteral("wallpapers"),
                                  pageArguments(args), 0);
         }});

    reg({QStringLiteral("calendar"), QStringLiteral("Read tasks due on a calendar date."),
         QStringLiteral("calendar tasks <YYYY-MM-DD> [--page n]"), [](const QStringList &args) {
             if (args.size() < 2 || args.first() != QStringLiteral("tasks"))
                 return QStringLiteral("Usage: calendar tasks <YYYY-MM-DD> [--page n]");
             const QDate date = QDate::fromString(args.at(1), Qt::ISODate);
             if (!date.isValid() || date.toString(Qt::ISODate) != args.at(1))
                 return QStringLiteral("Date must be a valid YYYY-MM-DD date.");
             int page = 1;
             return listPage(args.mid(2), 0, &page);
         }, [](const QStringList &args) {
             const QDate date = QDate::fromString(args.at(1), Qt::ISODate);
             int page = 1;
             listPage(args, 2, &page);
             auto execution = pagedStorage(TaskService::calendarDatePage(date, (page - 1) * 50),
                                           QStringLiteral("calendar-tasks"), page);
             execution.data.insert(QStringLiteral("date"), date.toString(Qt::ISODate));
             execution.data.insert(QStringLiteral("source"), QStringLiteral("fresh-query"));
             return execution;
         }});

    reg({QStringLiteral("dashboard"), QStringLiteral("Read today's or this week's task summaries."),
         QStringLiteral("dashboard tasks today|week"), [](const QStringList &args) {
             if (args.size() < 2 || args.first() != QStringLiteral("tasks")
                 || (args.at(1) != QStringLiteral("today") && args.at(1) != QStringLiteral("week")))
                 return QStringLiteral("Usage: dashboard tasks today|week");
             return args.size() == 2 ? QString()
                 : QStringLiteral("Usage: dashboard tasks today|week");
         }, [this](const QStringList &args) {
             const QDate today = m_clock ? m_clock->localDate() : QDate::currentDate();
             const bool week = args.at(1) == QStringLiteral("week");
             auto command = week ? TaskService::dashboardWeek(today)
                                 : TaskService::dashboardToday(today);
             auto execution = pagedStorage(std::move(command), week ? QStringLiteral("dashboard-week")
                                                                   : QStringLiteral("dashboard-today"), 1);
             execution.data.insert(QStringLiteral("pageSize"), 50);
             return execution;
         }});

    reg({QStringLiteral("favorites"), QStringLiteral("List saved Telegram or YouTube favorites."),
         QStringLiteral("favorites list <telegram|youtube> [--page n]"), [](const QStringList &args) {
             if (args.size() < 2 || args.first() != QStringLiteral("list")
                 || (args.at(1) != QStringLiteral("telegram") && args.at(1) != QStringLiteral("youtube")))
                 return QStringLiteral("Usage: favorites list <telegram|youtube> [--page n]");
             int page = 1;
             return listPage(args.mid(2), 0, &page);
         }, [listExecution](const QStringList &args) {
             return listExecution(FavoritesService::loadSourceSnapshot(args.at(1)),
                                  QStringLiteral("favorites"), args, 2);
         }, [](const QStringList &complete, const QString &) {
             if (complete.isEmpty()) return QStringList{QStringLiteral("list")};
             if (complete == QStringList{QStringLiteral("list")})
                 return QStringList{QStringLiteral("telegram"), QStringLiteral("youtube")};
             return QStringList{};
         }});

    reg({QStringLiteral("news"), QStringLiteral("List cached favorite-provider news."),
         QStringLiteral("news list [--page n]"), [](const QStringList &args) {
             if (args.isEmpty() || args.first() != QStringLiteral("list"))
                 return QStringLiteral("Usage: news list [--page n]");
             int page = 1;
             return listPage(args, 1, &page);
         }, [listExecution](const QStringList &args) {
             return listExecution(FavoritesService::recentNews(500), QStringLiteral("items"),
                                  pageArguments(args), 0);
         }});

    reg({QStringLiteral("apps"), QStringLiteral("List saved application records (without launching them)."),
         QStringLiteral("apps list [--page n]"), [](const QStringList &args) {
             if (args.isEmpty() || args.first() != QStringLiteral("list"))
                 return QStringLiteral("Usage: apps list [--page n]");
             int page = 1;
             return listPage(args, 1, &page);
         }, [listExecution](const QStringList &args) {
             return listExecution(DesktopApplicationsService::list(), QStringLiteral("applications"),
                                  pageArguments(args), 0);
         }});

    reg({QStringLiteral("setups"), QStringLiteral("List saved setup records."),
         QStringLiteral("setups list [--page n]"), [](const QStringList &args) {
             if (args.isEmpty() || args.first() != QStringLiteral("list"))
                 return QStringLiteral("Usage: setups list [--page n]");
             int page = 1;
             return listPage(args, 1, &page);
         }, [listExecution](const QStringList &args) {
             return listExecution(SetupsService::list(), QStringLiteral("setups"),
                                  pageArguments(args), 0);
         }});

    reg({QStringLiteral("steam"), QStringLiteral("List games from the already-loaded Steam snapshot."),
         QStringLiteral("steam list [--page n]"), [](const QStringList &args) {
             if (args.isEmpty() || args.first() != QStringLiteral("list"))
                 return QStringLiteral("Usage: steam list [--page n]");
             int page = 1;
             return listPage(args, 1, &page);
         }, [this](const QStringList &args) {
             application::CommandExecution execution;
             const auto it = m_snapshotProviders.constFind(QStringLiteral("steam"));
             QVariantMap snapshot = it == m_snapshotProviders.cend()
                 ? QVariantMap{{QStringLiteral("available"), false},
                               {QStringLiteral("message"), QStringLiteral("Steam snapshot is not loaded.")}}
                 : it.value()();
             if (snapshot.value(QStringLiteral("available")).toBool()) {
                 int page = 1;
                 listPage(args, 1, &page);
                 const QVariantList games = snapshot.take(QStringLiteral("games")).toList();
                 const int start = (page - 1) * 50;
                 QVariantList displayed;
                 for (int i = start; i < games.size() && displayed.size() < 50; ++i)
                     displayed.push_back(games.at(i));
                 const bool more = start + displayed.size() < games.size();
                 snapshot.insert(QStringLiteral("games"), displayed);
                 snapshot.insert(QStringLiteral("page"), page);
                 snapshot.insert(QStringLiteral("pageSize"), 50);
                 snapshot.insert(QStringLiteral("truncated"), more);
                 snapshot.insert(QStringLiteral("hasMore"), more);
             }
             execution.data = snapshot;
             return execution;
         }});
}

} // namespace something::services
