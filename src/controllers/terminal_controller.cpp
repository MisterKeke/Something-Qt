#include "terminal_controller.h"
#include "../application/command_completion.h"

namespace something::controllers {
TerminalController::TerminalController(services::ApplicationCommandService *commands,
                                       QObject *parent)
    : QObject(parent), m_commands(commands)
{
    Q_ASSERT(m_commands);
    connect(m_commands, &services::ApplicationCommandService::requestRejected,
            this, &TerminalController::onRejected);
    connect(m_commands, &services::ApplicationCommandService::requestPending,
            this, &TerminalController::onPending);
    connect(m_commands, &services::ApplicationCommandService::requestFinished,
            this, &TerminalController::onFinished);
    connect(m_commands, &services::ApplicationCommandService::requestCancelled,
            this, &TerminalController::onCancelled);
    connect(m_commands, &services::ApplicationCommandService::routeRequested,
            this, &TerminalController::routeRequested);
}

void TerminalController::submit(const QString &input)
{
    if (input.trimmed().isEmpty()) return;
    m_output.append(QStringLiteral("> %1").arg(input), QStringLiteral("normal"));
    addHistory(input);
    resetHistoryNavigation();
    m_commands->submit(input);
}

void TerminalController::clearOutput()
{
    m_output.clear();
}

QVariantMap TerminalController::completions(const QString &input, int cursorPosition) const
{
    return application::CommandCompletion::complete(m_commands->registry(), input, cursorPosition);
}

QVariantMap TerminalController::applyCompletion(const QString &input,
                                                 const QVariantMap &suggestion) const
{
    int cursor = input.size();
    const QString updated = application::CommandCompletion::apply(input, suggestion, &cursor);
    return {{QStringLiteral("text"), updated}, {QStringLiteral("cursorPosition"), cursor}};
}

QString TerminalController::historyUp(const QString &currentDraft)
{
    if (m_history.isEmpty()) return currentDraft;
    if (m_historyPosition >= m_history.size()) m_savedDraft = currentDraft;
    if (m_historyPosition > 0) --m_historyPosition;
    return m_history.at(m_historyPosition);
}

QString TerminalController::historyDown(const QString &currentDraft)
{
    if (m_historyPosition >= m_history.size()) return currentDraft;
    if (m_historyPosition < m_history.size() - 1) {
        ++m_historyPosition;
        return m_history.at(m_historyPosition);
    }
    if (m_historyPosition == m_history.size() - 1) {
        m_historyPosition = m_history.size();
        return m_savedDraft;
    }
    return m_savedDraft;
}

void TerminalController::addHistory(const QString &input)
{
    if (m_history.isEmpty() || m_history.constLast() != input)
        m_history.push_back(input);
    constexpr int maximumHistoryEntries = 100;
    while (m_history.size() > maximumHistoryEntries) m_history.removeFirst();
    emit stateChanged();
}

void TerminalController::resetHistoryNavigation()
{
    m_historyPosition = m_history.size();
    m_savedDraft.clear();
}

} // namespace something::controllers
