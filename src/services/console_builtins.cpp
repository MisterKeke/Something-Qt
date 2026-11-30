#include "application_command_service.h"

#include "task_service.h"

#include <QDate>
#include <QSet>

#include <limits>
#include <utility>

namespace something::services {

namespace {

QString requireNoArguments(const QStringList &arguments)
{
    return arguments.isEmpty() ? QString() : QStringLiteral("This command takes no arguments.");
}

} // namespace

QString ApplicationCommandService::positiveInteger(const QString &value, qint64 maximum, qint64 *result)
{
    bool ok = false;
    const qint64 parsed = value.toLongLong(&ok, 10);
    if (!ok || parsed < 1 || parsed > maximum)
        return QStringLiteral("Expected a positive decimal integer.");
    *result = parsed;
    return {};
}

void ApplicationCommandService::registerBuiltins()
{
    using application::CommandDefinition;
    auto registerOne = [this](CommandDefinition command) {
        QString error;
        const bool registered = m_registry.registerCommand(std::move(command), &error);
        Q_ASSERT_X(registered, "ApplicationCommandService::registerBuiltins", qPrintable(error));
        Q_UNUSED(registered);
    };

    registerOne({QStringLiteral("help"), QStringLiteral("List commands or show command help."),
        QStringLiteral("help [command]"),
        [this](const QStringList &args) {
            if (args.size() > 1) return QStringLiteral("Usage: help [command]");
            if (!args.isEmpty() && !m_registry.find(args.constFirst()))
                return QStringLiteral("No such registered command.");
            return QString();
        },
        [this](const QStringList &args) {
            application::CommandExecution execution;
            if (args.isEmpty()) {
                execution.data.insert(QStringLiteral("commands"), m_registry.metadata());
                execution.data.insert(QStringLiteral("escapeSyntax"),
                    QStringLiteral("Backslash escapes a quote, backslash, or whitespace. Quotes group one argument; empty quotes make an empty argument."));
            } else {
                const auto *definition = m_registry.find(args.constFirst());
                execution.data.insert(QStringLiteral("command"), definition->name);
                execution.data.insert(QStringLiteral("description"), definition->description);
                execution.data.insert(QStringLiteral("usage"), definition->usage);
            }
            return execution;
        }});

    registerOne({QStringLiteral("status"), QStringLiteral("Show application readiness and capabilities."),
        QStringLiteral("status"), requireNoArguments,
        [this](const QStringList &) {
            application::CommandExecution execution;
            QVariantMap status{
                {QStringLiteral("lifecycle"), m_graph->lifecycle().stateName()},
                {QStringLiteral("maintenance"), m_graph->isProfileMaintenance()},
                {QStringLiteral("pendingConsoleRequests"), m_pending.size() + m_mutationRequests.size()},
                {QStringLiteral("unavailableCapabilities"), m_graph->capabilities().unavailableCapabilities()},
            };
            execution.data.insert(QStringLiteral("status"), status);
            return execution;
        }});

    registerOne({QStringLiteral("run"), QStringLiteral("Open or activate the full application window."),
        QStringLiteral("run full"),
        [](const QStringList &args) {
            return args == QStringList{QStringLiteral("full")}
                ? QString() : QStringLiteral("Usage: run full");
        },
        [](const QStringList &) {
            application::CommandExecution execution;
            execution.data.insert(QStringLiteral("openFullWindow"), true);
            return execution;
        }, [](const QStringList &complete, const QString &) {
            return complete.isEmpty() ? QStringList{QStringLiteral("full")} : QStringList{};
        }});

    registerOne({QStringLiteral("task"), QStringLiteral("Read, add, or complete saved tasks."),
        QStringLiteral("task list [--query \"text\"] [--page n] | task show <id> | task add \"title\" [--due YYYY-MM-DD] [--priority low|medium|high] | task complete <id> --revision <revision>"),
        [](const QStringList &args) {
            if (args.isEmpty()) return QStringLiteral("Usage: task list [--query \"text\"] [--page n] | task show <id> | task add \"title\" [--due YYYY-MM-DD] [--priority low|medium|high] | task complete <id> --revision <revision>");
            if (args.constFirst() == QStringLiteral("add")) {
                if (args.size() < 2) return QStringLiteral("Usage: task add \"title\" [--due YYYY-MM-DD] [--priority low|medium|high]");
                QSet<QString> seen;
                for (qsizetype i = 2; i < args.size(); ++i) {
                    const QString option = args.at(i);
                    if ((option != QStringLiteral("--due") && option != QStringLiteral("--priority"))
                        || seen.contains(option) || i + 1 >= args.size())
                        return QStringLiteral("Expected one optional --due <date> and --priority <low|medium|high>.");
                    const QString value = args.at(++i);
                    if (option == QStringLiteral("--due")) {
                        const QDate date = QDate::fromString(value, Qt::ISODate);
                        if (value.isEmpty() || !date.isValid() || date.toString(Qt::ISODate) != value)
                            return QStringLiteral("--due must be a valid YYYY-MM-DD date.");
                    } else if (value != QStringLiteral("low") && value != QStringLiteral("medium")
                               && value != QStringLiteral("high")) {
                        return QStringLiteral("--priority must be low, medium, or high.");
                    }
                    seen.insert(option);
                }
                return QString();
            }
            if (args.constFirst() == QStringLiteral("complete")) {
                qint64 id = 0, revision = 0;
                if (args.size() != 4 || args.at(2) != QStringLiteral("--revision"))
                    return QStringLiteral("Usage: task complete <id> --revision <revision>");
                const QString idError = positiveInteger(args.at(1), std::numeric_limits<qint64>::max(), &id);
                if (!idError.isEmpty()) return idError;
                return positiveInteger(args.at(3), std::numeric_limits<qint64>::max(), &revision);
            }
            if (args.constFirst() == QStringLiteral("show")) {
                qint64 id = 0;
                if (args.size() != 2) return QStringLiteral("Usage: task show <id>");
                return positiveInteger(args.at(1), std::numeric_limits<qint64>::max(), &id);
            }
            if (args.constFirst() != QStringLiteral("list"))
                return QStringLiteral("Expected 'list', 'show', 'add', or 'complete'.");
            QSet<QString> seen;
            for (qsizetype i = 1; i < args.size(); ++i) {
                const QString option = args.at(i);
                if (option != QStringLiteral("--query") && option != QStringLiteral("--page"))
                    return QStringLiteral("Unknown task list option.");
                if (seen.contains(option))
                    return QStringLiteral("A task list option may be used only once.");
                if (option == QStringLiteral("--query")) {
                    if (i + 1 >= args.size()) return QStringLiteral("--query requires text.");
                    seen.insert(option);
                    ++i;
                } else {
                    if (i + 1 >= args.size()) return QStringLiteral("--page requires a page number.");
                    qint64 page = 0;
                    const QString error = positiveInteger(args.at(i + 1), 1000000, &page);
                    if (!error.isEmpty()) return QStringLiteral("--page requires a page number from 1 to 1000000.");
                    seen.insert(option);
                    ++i;
                }
            }
            return QString();
        },
        [](const QStringList &args) {
            application::CommandExecution execution;
            if (args.constFirst() == QStringLiteral("add")) {
                storage::TaskInput input;
                input.title = args.at(1);
                input.priority = QStringLiteral("medium");
                for (qsizetype i = 2; i < args.size(); ++i) {
                    if (args.at(i) == QStringLiteral("--due")) input.dueDate = args.at(++i);
                    else if (args.at(i) == QStringLiteral("--priority")) input.priority = args.at(++i);
                }
                execution.data.insert(QStringLiteral("mutationKind"), QStringLiteral("task-add"));
                execution.data.insert(QStringLiteral("title"), input.title);
                execution.data.insert(QStringLiteral("dueDate"), input.dueDate);
                execution.data.insert(QStringLiteral("priority"), input.priority);
                return execution;
            }
            if (args.constFirst() == QStringLiteral("complete")) {
                execution.data.insert(QStringLiteral("mutationKind"), QStringLiteral("task-complete"));
                execution.data.insert(QStringLiteral("taskId"), args.at(1).toLongLong());
                execution.data.insert(QStringLiteral("revision"), args.at(3).toLongLong());
                return execution;
            }
            if (args.constFirst() == QStringLiteral("show")) {
                const qint64 id = args.at(1).toLongLong();
                execution.storageCommand = TaskService::get(id);
                execution.data.insert(QStringLiteral("resultShape"), QStringLiteral("task-show"));
                execution.data.insert(QStringLiteral("source"), QStringLiteral("fresh-query"));
                return execution;
            }
            storage::TaskFilter filter;
            int page = 1;
            for (qsizetype i = 1; i < args.size(); ++i) {
                if (args.at(i) == QStringLiteral("--query")) filter.query = args.at(++i);
                else if (args.at(i) == QStringLiteral("--page")) page = args.at(++i).toInt();
            }
            constexpr int pageSize = 50;
            filter.offset = (page - 1) * pageSize;
            execution.storageCommand = TaskService::list(filter, pageSize);
            execution.data.insert(QStringLiteral("resultShape"), QStringLiteral("task-list"));
            execution.data.insert(QStringLiteral("page"), page);
            execution.data.insert(QStringLiteral("pageSize"), pageSize);
            execution.data.insert(QStringLiteral("source"), QStringLiteral("fresh-query"));
            return execution;
        }, [](const QStringList &complete, const QString &partial) {
            QStringList values;
            if (complete.isEmpty()) values = {QStringLiteral("list"), QStringLiteral("show"),
                                              QStringLiteral("add"), QStringLiteral("complete")};
            else if (complete.first() == QStringLiteral("add") && complete.size() >= 2) {
                // The title occupies argument 1. Only later pairs are options;
                // a title equal to an option name must remain ordinary text.
                QSet<QString> usedOptions;
                for (qsizetype i = 2; i < complete.size(); i += 2) {
                    const QString option = complete.at(i);
                    if ((option != QStringLiteral("--priority") && option != QStringLiteral("--due"))
                        || usedOptions.contains(option)) return QStringList{};
                    usedOptions.insert(option);
                    if (i + 1 == complete.size()) {
                        return option == QStringLiteral("--priority")
                            ? QStringList{QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")}
                            : QStringList{};
                    }
                }
                if (!usedOptions.contains(QStringLiteral("--priority"))) values << QStringLiteral("--priority");
                if (!usedOptions.contains(QStringLiteral("--due"))) values << QStringLiteral("--due");
            }
            values.removeAll(partial);
            return values;
        }});

    registerFeatureCommands();
}

} // namespace something::services
