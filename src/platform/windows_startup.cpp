#include "windows_startup.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>

namespace something::platform::startup {

bool supported() noexcept
{
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

QString command(const QString &executablePath, bool startMinimized)
{
    const QString nativePath = QDir::toNativeSeparators(executablePath);
    return QStringLiteral("\"%1\"%2")
        .arg(nativePath,
             startMinimized ? QStringLiteral(" --background") : QString());
}

QString executableFromCommand(const QString &command)
{
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty()) return {};
    if (trimmed.startsWith(QLatin1Char('"'))) {
        const qsizetype closingQuote = trimmed.indexOf(QLatin1Char('"'), 1);
        return closingQuote > 1 ? trimmed.mid(1, closingQuote - 1) : QString();
    }
    qsizetype argumentStart = -1;
    for (qsizetype index = 0; index < trimmed.size(); ++index) {
        if (trimmed.at(index).isSpace()) {
            argumentStart = index;
            break;
        }
    }
    return argumentStart < 0 ? trimmed : trimmed.left(argumentStart);
}

bool commandPathIsStale(const QString &command)
{
    const QString executable = executableFromCommand(command);
    return executable.isEmpty() || !QFileInfo::exists(executable);
}

void updateRegistration(bool enabled, const bool &startMinimized,
                        const std::function<void(RegistrationNotice)> &notify)
{
#ifdef Q_OS_WIN
    QSettings runKey(QSettings::NativeFormat, QSettings::UserScope,
                     QStringLiteral("Microsoft"), QStringLiteral("Windows"));
    runKey.beginGroup(QStringLiteral("CurrentVersion/Run"));
    const QString valueName = QStringLiteral("SomethingQt");
    if (!enabled) {
        runKey.remove(valueName);
        runKey.sync();
        if (runKey.status() != QSettings::NoError) notify(RegistrationNotice::RemoveFailed);
        return;
    }

    const QString executable = QCoreApplication::applicationFilePath();
    const QString existingCommand = runKey.value(valueName).toString();
    if (!existingCommand.isEmpty() && commandPathIsStale(existingCommand)) {
        notify(RegistrationNotice::StalePath);
    }
    // The notice can synchronously change the controller's preference.
    const QString desiredCommand = command(executable, startMinimized);
    if (existingCommand != desiredCommand)
        runKey.setValue(valueName, desiredCommand);
    runKey.sync();
    if (runKey.status() != QSettings::NoError) notify(RegistrationNotice::UpdateFailed);
#else
    Q_UNUSED(enabled);
    Q_UNUSED(startMinimized);
    Q_UNUSED(notify);
#endif
}

} // namespace something::platform::startup
