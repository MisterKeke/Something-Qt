#pragma once

#include <QString>

#include <functional>

namespace something::platform::startup {

enum class RegistrationNotice { StalePath, RemoveFailed, UpdateFailed };

bool supported() noexcept;
QString command(const QString &executablePath, bool startMinimized);
QString executableFromCommand(const QString &command);
bool commandPathIsStale(const QString &command);
void updateRegistration(bool enabled, const bool &startMinimized,
                        const std::function<void(RegistrationNotice)> &notify);

} // namespace something::platform::startup
