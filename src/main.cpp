#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFont>
#include <QFontDatabase>
#include <QIcon>
#include <QCursor>
#include <QQmlContext>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QScreen>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QWindow>
#include <QQuickWindow>
#include <QSessionManager>

#include <algorithm>
#include <initializer_list>
#include <memory>

#include "application/application_service_graph.h"
#include "application/route_catalog.h"
#include "controllers/application_controller.h"
#include "controllers/application_usage_controller.h"
#include "controllers/automation_controller.h"
#include "controllers/background_controller.h"
#include "controllers/calendar_controller.h"
#include "controllers/currency_controller.h"
#include "controllers/cursor_trail_controller.h"
#include "controllers/dashboard_controller.h"
#include "controllers/desktop_applications_controller.h"
#include "controllers/favorites_controller.h"
#include "controllers/file_explorer_controller.h"
#include "controllers/legacy_data_import_controller.h"
#include "controllers/running_applications_controller.h"
#include "controllers/scheduling_controller.h"
#include "controllers/settings_controller.h"
#include "controllers/setups_controller.h"
#include "controllers/steam_release_controller.h"
#include "controllers/steam_collections_controller.h"
#include "controllers/steam_games_controller.h"
#include "controllers/steam_game_updates_controller.h"
#include "controllers/tasks_controller.h"
#include "controllers/universal_search_controller.h"
#include "controllers/task_history_controller.h"
#include "controllers/terminal_controller.h"
#include "controllers/wallpaper_controller.h"
#include "controllers/weather_controller.h"
#include "services/application_mutation_workflow.h"
#include "platform/location_provider.h"
#include "platform/desktop_applications_platform.h"
#include "platform/application_usage_platform.h"
#include "platform/file_explorer_platform.h"
#include "platform/system_clock.h"
#include "providers/wallpaper_image_provider.h"
#include "providers/provider_image_provider.h"
#include "providers/application_icon_image_provider.h"
#include "providers/application_usage_icon_image_provider.h"
#include "providers/setup_icon_image_provider.h"
#include "providers/steam_artwork_image_provider.h"
#include "services/file_explorer_service.h"
#include "services/application_command_service.h"
#include "services/application_usage_service.h"

namespace {

void showCenteredOnLaunch(QWindow &window)
{
    QScreen *screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen || screen->availableGeometry().isEmpty()) {
        window.showNormal();
        return;
    }

    window.setScreen(screen);
    // Create the native frame while hidden so its title bar and resize borders
    // can be included in the initial size and position.
    window.create();
    const QRect available = screen->availableGeometry();
    const QMargins frame = window.frameMargins();
    const QSize frameSize(frame.left() + frame.right(), frame.top() + frame.bottom());
    constexpr int edgeGap = 16;
    const QSize clientLimit(
        std::max(1, available.width() - frameSize.width() - 2 * edgeGap),
        std::max(1, available.height() - frameSize.height() - 2 * edgeGap));
    // A scaled or smaller monitor may have less space than the design minimum.
    window.setMinimumSize(window.minimumSize().boundedTo(clientLimit));
    window.resize(window.size().boundedTo(clientLimit));
    const QSize outerSize = window.size() + frameSize;
    window.setFramePosition(available.topLeft()
        + QPoint((available.width() - outerSize.width()) / 2,
                 (available.height() - outerSize.height()) / 2));
    // Position once, rather than binding x/y, so normal title-bar dragging works.
    window.showNormal();
}

namespace controllers = something::controllers;

void registerConsoleSnapshots(something::services::ApplicationCommandService &commandService,
    controllers::SettingsController &settingsController,
    controllers::WallpaperController &wallpaperController,
    controllers::SteamGamesController &steamGamesController)
{
    commandService.setSnapshotProvider(QStringLiteral("settings"), [&settingsController, &wallpaperController,
                                                                     &steamGamesController] {
        QVariantMap fields;
        QVariantList unavailable;
        if (settingsController.loaded()) fields.insert(QStringLiteral("weekStartSundayZero"), settingsController.weekStart());
        else unavailable.push_back(QStringLiteral("weekStartSundayZero"));
        if (wallpaperController.catalogLoaded()) fields.insert(QStringLiteral("selectedWallpaper"), wallpaperController.selectedWallpaper());
        else unavailable.push_back(QStringLiteral("selectedWallpaper"));
        if (steamGamesController.snapshotLoaded()) fields.insert(QStringLiteral("steamCountry"), steamGamesController.countryCode());
        else unavailable.push_back(QStringLiteral("steamCountry"));
        return QVariantMap{{QStringLiteral("available"), !fields.isEmpty()},
                           {QStringLiteral("source"), QStringLiteral("retained-controller-state")},
                           {QStringLiteral("settings"), fields},
                           {QStringLiteral("unavailableFields"), unavailable}};
    });
    commandService.setSnapshotProvider(QStringLiteral("steam"), [&steamGamesController] {
        QVariantMap result;
        if (!steamGamesController.snapshotLoaded())
            return QVariantMap{{QStringLiteral("available"), false},
                               {QStringLiteral("source"), QStringLiteral("loaded-snapshot")},
                               {QStringLiteral("message"), QStringLiteral("Steam snapshot is not loaded.")}};
        QVariantList games;
        auto *model = steamGamesController.games();
        const QStringList fields{QStringLiteral("id"), QStringLiteral("steamAppId"),
            QStringLiteral("name"), QStringLiteral("priceStatus"), QStringLiteral("currency"),
            QStringLiteral("currentPriceMinor"), QStringLiteral("regularPriceMinor"),
            QStringLiteral("lastCheckedAt"), QStringLiteral("priceCountryCode")};
        for (int row = 0; row < model->count(); ++row) {
            const QVariantMap source = model->rowAt(row);
            QVariantMap safe;
            for (const QString &field : fields)
                if (source.contains(field)) safe.insert(field, source.value(field));
            games.push_back(safe);
        }
        return QVariantMap{{QStringLiteral("available"), true},
                           {QStringLiteral("source"), QStringLiteral("loaded-snapshot")},
                           {QStringLiteral("games"), games},
                           {QStringLiteral("total"), games.size()}};
    });
}

void connectSteamArtwork(
    controllers::SteamGamesController &steamGamesController,
    controllers::SteamReleaseController &steamReleaseController,
    controllers::SteamGameUpdatesController &steamGameUpdatesController,
    something::providers::SteamArtworkImageProvider *steamArtworkImages)
{
    QObject::connect(&steamGamesController,
                     &controllers::SteamGamesController::artworkInvalidated,
                     &steamGamesController,
                     [steamArtworkImages](const QString &filename) {
        steamArtworkImages->invalidate(filename);
    });
    QObject::connect(&steamReleaseController,
                     &controllers::SteamReleaseController::artworkInvalidated,
                     &steamReleaseController,
                     [steamArtworkImages](const QString &filename) {
        steamArtworkImages->invalidate(filename);
    });
    QObject::connect(&steamGameUpdatesController,
                     &controllers::SteamGameUpdatesController::artworkInvalidated,
                     &steamGameUpdatesController,
                     [steamArtworkImages](const QString &filename) {
        steamArtworkImages->invalidate(filename);
    });
}

void connectFeatureControllers(
    controllers::SteamGamesController &steamGamesController,
    controllers::SteamReleaseController &steamReleaseController,
    controllers::SteamGameUpdatesController &steamGameUpdatesController,
    controllers::CalendarController &calendarController,
    controllers::DesktopApplicationsController &desktopApplicationsController,
    controllers::SetupsController &setupsController,
    controllers::FavoritesController &favoritesController,
    controllers::TasksController &tasksController,
    controllers::DashboardController &dashboardController,
    controllers::SchedulingController &schedulingController,
    controllers::AutomationController &automationController,
    controllers::SettingsController &settingsController)
{
    QObject::connect(&steamReleaseController,
                     &controllers::SteamReleaseController::releaseCalendarDataChanged,
                     &calendarController,
                     &controllers::CalendarController::refreshScheduleData);
    QObject::connect(&desktopApplicationsController,
                     &controllers::DesktopApplicationsController::mutationFinished,
                     &setupsController, [&setupsController](bool success) {
        if (success) setupsController.reload();
    });
    favoritesController.setDashboardNewsModel(dashboardController.favoriteNews());
    QObject::connect(&tasksController, &controllers::TasksController::taskMutationCommitted,
                     &calendarController, &controllers::CalendarController::onTaskMutation);
    QObject::connect(&tasksController, &controllers::TasksController::taskMutationCommitted,
                     &dashboardController, &controllers::DashboardController::onTaskMutation);
    QObject::connect(&tasksController, &controllers::TasksController::taskMutationCommitted,
                     &schedulingController, &controllers::SchedulingController::onTaskMutationCommitted);
    QObject::connect(&tasksController, &controllers::TasksController::taskMutationCommitted,
                     &automationController, [&automationController](qint64, const QVariantMap &, bool) {
        automationController.reload();
    });
    QObject::connect(&automationController, &controllers::AutomationController::executionChanged,
                     &tasksController, [&tasksController](qint64 taskId, const QString &,
                         const QString &, const QString &) {
        if (taskId > 0) tasksController.refresh();
    });
    QObject::connect(&steamGamesController,
                     &controllers::SteamGamesController::priceRefreshCommitted,
                     &automationController,
                     &controllers::AutomationController::onSteamPriceRefreshCommitted);
    QObject::connect(&steamReleaseController,
                     &controllers::SteamReleaseController::releaseRefreshCommitted,
                     &automationController,
                     &controllers::AutomationController::onSteamReleaseRefreshCommitted);
    QObject::connect(&steamGameUpdatesController,
                     &controllers::SteamGameUpdatesController::newNewsDiscovered,
                     &automationController,
                     &controllers::AutomationController::onSteamNewsRefreshCommitted);
    QObject::connect(&tasksController, &controllers::TasksController::taskMutationMayHaveCommitted,
                     &calendarController, &controllers::CalendarController::refreshSelectedDate);
    QObject::connect(&tasksController, &controllers::TasksController::taskMutationMayHaveCommitted,
                     &dashboardController, &controllers::DashboardController::refreshTaskSummaries);
    QObject::connect(&tasksController, &controllers::TasksController::taskMutationMayHaveCommitted,
                     &schedulingController, &controllers::SchedulingController::onTaskMutationMayHaveCommitted);
    QObject::connect(&schedulingController, &controllers::SchedulingController::schedulesSaved,
                     &calendarController, &controllers::CalendarController::refreshScheduleData);
    QObject::connect(&favoritesController, &controllers::FavoritesController::newsChanged,
                     &dashboardController, &controllers::DashboardController::reloadFavoriteNews);
    QObject::connect(&settingsController, &controllers::SettingsController::weekStartChanged,
                     &dashboardController, [&dashboardController](int weekStart) {
        dashboardController.setWeekStart(weekStart);
    });
    QObject::connect(&dashboardController, &controllers::DashboardController::favoriteNewsItemsChanged,
                     &favoritesController, &controllers::FavoritesController::loadNewsImages);
}

struct QmlObjectProperty {
    QString name;
    QObject *object;
};

void registerQmlObjects(QQmlContext &context, std::initializer_list<QmlObjectProperty> properties)
{
    for (const QmlObjectProperty &property : properties)
        context.setContextProperty(property.name, property.object);
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QCommandLineParser commandLine;
    commandLine.addHelpOption();
    const QCommandLineOption backgroundOption(
        QStringLiteral("background"),
        QStringLiteral("Start Something hidden in the system tray when available."));
    commandLine.addOption(backgroundOption);
    commandLine.process(app);
    const int bundledFontId = QFontDatabase::addApplicationFont(
        QStringLiteral(":/something/assets/fonts/CascadiaCode.ttf"));
    if (bundledFontId >= 0) {
        const QStringList bundledFontFamilies = QFontDatabase::applicationFontFamilies(bundledFontId);
        if (!bundledFontFamilies.isEmpty()) {
            QFont applicationFont(bundledFontFamilies.constFirst());
            applicationFont.setPointSizeF(10.5);
            QGuiApplication::setFont(applicationFont);
        }
    }
    QGuiApplication::setApplicationName(QStringLiteral("Something"));
    QGuiApplication::setOrganizationName(QStringLiteral("Something"));
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/something/assets/appicon.png")));
    QGuiApplication::setQuitOnLastWindowClosed(false);
    // The QML controls provide their own backgrounds/content. Native Windows
    // styles reject those customizations, so use the supported base style.
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    something::application::ApplicationServiceGraph services;
    something::platform::NativeApplicationUsagePlatform applicationUsagePlatform;
    something::services::ApplicationUsageService applicationUsageService(
        &services, &applicationUsagePlatform);
    something::services::ApplicationMutationWorkflow mutationWorkflow(&services);
    something::services::ApplicationCommandService commandService(&services);
    commandService.setMutationWorkflow(&mutationWorkflow);
    something::platform::SystemClock clock;
    commandService.setClock(&clock);
    something::platform::NativeLocationProvider locationProvider;
    something::platform::NativeDesktopApplicationsPlatform desktopApplicationsPlatform;
    something::platform::NativeRunningWindowsPlatform runningWindowsPlatform;
    something::platform::NativeFileExplorerPlatform fileExplorerPlatform;
    something::platform::NativeFileExplorerShell fileExplorerShell;
    something::services::FileExplorerService fileExplorerService(
        &fileExplorerPlatform, &fileExplorerShell);
    something::controllers::ApplicationController controller(&services);
    something::controllers::BackgroundController backgroundController(
        commandLine.isSet(backgroundOption));
    something::controllers::CursorTrailController cursorTrailController;
    something::controllers::LegacyDataImportController legacyDataImportController(&services);
    auto wallpaperImages = std::make_unique<something::providers::WallpaperImageProvider>(
        services.profileDirectory());
    auto providerImages = std::make_unique<something::providers::ProviderImageProvider>();
    auto applicationImages = std::make_unique<something::providers::ApplicationIconImageProvider>(
        services.profileDirectory());
    auto applicationUsageImages = std::make_unique<something::providers::ApplicationUsageIconImageProvider>(
        &desktopApplicationsPlatform);
    auto setupImages = std::make_unique<something::providers::SetupIconImageProvider>(
        services.profileDirectory());
    auto steamArtworkImages = std::make_unique<something::providers::SteamArtworkImageProvider>(
        services.profileDirectory());
    something::controllers::WallpaperController wallpaperController(&services,
                                                                     wallpaperImages.get());
    something::controllers::TasksController tasksController(&services, &clock, &mutationWorkflow);
    something::controllers::SchedulingController schedulingController(&services, &clock);
    something::controllers::TaskHistoryController taskHistoryController(&services);
    something::controllers::TerminalController terminalController(&commandService);
    something::controllers::CalendarController calendarController(&services, &clock);
    something::controllers::DashboardController dashboardController(&services, &clock);
    something::controllers::FavoritesController favoritesController(
        &services, &clock, providerImages.get());
    something::controllers::WeatherController weatherController(
        &services, &clock, &locationProvider);
    something::controllers::CurrencyController currencyController(&services);
    something::controllers::DesktopApplicationsController desktopApplicationsController(
        &services, &desktopApplicationsPlatform, applicationImages.get());
    something::controllers::RunningApplicationsController runningApplicationsController(
        &services, &runningWindowsPlatform);
    something::controllers::UniversalSearchController universalSearchController(&services);
    universalSearchController.setRunningWindowsModel(runningApplicationsController.windows());
    something::controllers::ApplicationUsageController applicationUsageController(
        &services, &applicationUsageService);
    something::controllers::SettingsController settingsController(&services, &clock, &mutationWorkflow);
    something::controllers::SetupsController setupsController(
        &services, &desktopApplicationsPlatform, setupImages.get());
    something::controllers::FileExplorerController fileExplorerController(
        &services, &fileExplorerService, &fileExplorerShell);
    something::controllers::SteamGamesController steamGamesController(&services);
    something::controllers::SteamReleaseController steamReleaseController(&services);
    something::controllers::SteamCollectionsController steamCollectionsController(&services);
    something::controllers::SteamGameUpdatesController steamGameUpdatesController(&services);
    something::controllers::AutomationController automationController(
        &services, &mutationWorkflow, &applicationUsageService,
        &desktopApplicationsPlatform, &backgroundController, nullptr, {}, &clock);
    registerConsoleSnapshots(commandService, settingsController, wallpaperController,
                             steamGamesController);
    connectSteamArtwork(steamGamesController, steamReleaseController,
                        steamGameUpdatesController, steamArtworkImages.get());
    connectFeatureControllers(steamGamesController, steamReleaseController,
        steamGameUpdatesController, calendarController, desktopApplicationsController,
        setupsController, favoritesController, tasksController, dashboardController,
        schedulingController, automationController, settingsController);

    // The engine owns its image providers and destroys the QML tree before
    // the stack-owned controllers and platform services go out of scope.
    QQmlApplicationEngine engine;
    engine.addImageProvider(QStringLiteral("wallpapers"), wallpaperImages.release());
    engine.addImageProvider(QStringLiteral("provider-media"), providerImages.release());
    engine.addImageProvider(QStringLiteral("application-icons"), applicationImages.release());
    engine.addImageProvider(QStringLiteral("application-usage-icons"), applicationUsageImages.release());
    engine.addImageProvider(QStringLiteral("setup-icons"), setupImages.release());
    engine.addImageProvider(QStringLiteral("steam-artwork"), steamArtworkImages.release());
    auto &context = *engine.rootContext();
    context.setContextProperty(QStringLiteral("appController"), &controller);
    context.setContextProperty(QStringLiteral("backgroundController"),
                                             &backgroundController);
    context.setContextProperty(QStringLiteral("routeCatalog"), QVariantMap{
        {QStringLiteral("routeTitles"), something::application::RouteCatalog::titleMap()},
        {QStringLiteral("navigationItems"), something::application::RouteCatalog::navigationItems()}});
    registerQmlObjects(context, {
        {QStringLiteral("cursorTrailController"), &cursorTrailController},
        {QStringLiteral("wallpaperController"), &wallpaperController},
        {QStringLiteral("legacyDataImportController"), &legacyDataImportController},
        {QStringLiteral("taskController"), &tasksController},
        {QStringLiteral("automationRulesController"), &automationController},
        {QStringLiteral("schedulingController"), &schedulingController},
        {QStringLiteral("taskHistoryController"), &taskHistoryController},
        {QStringLiteral("terminalController"), &terminalController},
        {QStringLiteral("calendarController"), &calendarController},
        {QStringLiteral("dashboardController"), &dashboardController},
        {QStringLiteral("favoritesController"), &favoritesController},
        {QStringLiteral("weatherController"), &weatherController},
        {QStringLiteral("currencyController"), &currencyController},
        {QStringLiteral("desktopApplicationsController"), &desktopApplicationsController},
        {QStringLiteral("runningApplicationsController"), &runningApplicationsController},
        {QStringLiteral("universalSearchController"), &universalSearchController},
        {QStringLiteral("applicationUsageController"), &applicationUsageController},
        {QStringLiteral("appSettingsController"), &settingsController},
        {QStringLiteral("setupsController"), &setupsController},
        {QStringLiteral("fileExplorerController"), &fileExplorerController},
        {QStringLiteral("steamGamesController"), &steamGamesController},
        {QStringLiteral("steamReleaseController"), &steamReleaseController},
        {QStringLiteral("steamCollectionsController"), &steamCollectionsController},
        {QStringLiteral("steamGameUpdatesController"), &steamGameUpdatesController},
    });
    engine.loadFromModule(QStringLiteral("Something.App"), QStringLiteral("Main"));

    if (engine.rootObjects().isEmpty()) {
        return 1;
    }
    auto *mainWindow = qobject_cast<QWindow *>(engine.rootObjects().constFirst());
    if (!mainWindow) return 1;
    auto *consoleWindow = mainWindow->findChild<QWindow *>(QStringLiteral("consoleWindow"));
    if (!consoleWindow) return 1;
    cursorTrailController.attachToWindow(mainWindow);
    backgroundController.attachWindows(mainWindow, consoleWindow);
    if (auto *quickWindow = qobject_cast<QQuickWindow *>(mainWindow)) {
        quickWindow->setPersistentGraphics(false);
        quickWindow->setPersistentSceneGraph(false);
    }
    if (auto *quickWindow = qobject_cast<QQuickWindow *>(consoleWindow)) {
        quickWindow->setPersistentGraphics(false);
        quickWindow->setPersistentSceneGraph(false);
    }

    QObject::connect(&commandService, &something::services::ApplicationCommandService::fullWindowRequested,
                     &controller, &something::controllers::ApplicationController::requestFullWindow);
    QObject::connect(&controller, &something::controllers::ApplicationController::fullWindowRequested,
                     mainWindow, [mainWindow, firstShow = true]() mutable {
        if (firstShow) {
            firstShow = false;
            mainWindow->setProperty("fullUiOpened", true);
            showCenteredOnLaunch(*mainWindow);
        } else if (mainWindow->windowState() & Qt::WindowMinimized) {
            if (mainWindow->windowState() & Qt::WindowMaximized)
                mainWindow->showMaximized();
            else
                mainWindow->showNormal();
        } else if (!mainWindow->isVisible()) {
            // show() selects the normal window state and can restore an old
            // smaller geometry. Revealing an existing window must retain its
            // current size and maximized/full-screen state.
            mainWindow->setVisible(true);
        }
        mainWindow->raise();
        mainWindow->requestActivate();
    });

    QObject::connect(&backgroundController,
                     &something::controllers::BackgroundController::openMainRequested,
                     &controller,
                     &something::controllers::ApplicationController::requestFullWindow);
    QObject::connect(&backgroundController,
                     &something::controllers::BackgroundController::exitRequested,
                     &controller,
                     &something::controllers::ApplicationController::requestShutdown);
    QObject::connect(&controller,
                     &something::controllers::ApplicationController::shutdownRequestedChanged,
                     &backgroundController, [&backgroundController](bool requested) {
        backgroundController.setShutdownRequested(requested);
    });
    QObject::connect(&controller,
                     &something::controllers::ApplicationController::shutdownPreparationRequested,
                     &controller, [&automationController, &applicationUsageService] {
        automationController.prepareShutdown();
        applicationUsageService.prepareShutdown();
    });
    QObject::connect(&applicationUsageService,
                     &something::services::ApplicationUsageService::shutdownFlushFinished,
                     &controller,
                     &something::controllers::ApplicationController::reportShutdownPreparationResult);
    QObject::connect(&automationController,
                     &something::controllers::AutomationController::shutdownPreparationFinished,
                     &controller,
                     &something::controllers::ApplicationController::reportShutdownPreparationResult);
    QObject::connect(&backgroundController,
                     &something::controllers::BackgroundController::toggleUsageTrackingRequested,
                     &applicationUsageService, [&applicationUsageService] {
        applicationUsageService.setTrackingEnabled(!applicationUsageService.trackingEnabled());
    });
    QObject::connect(&applicationUsageService,
                     &something::services::ApplicationUsageService::stateChanged,
                     &backgroundController, [&applicationUsageService, &backgroundController] {
        backgroundController.setUsageTrackingState(applicationUsageService.trackingEnabled(),
                                                    applicationUsageService.trackingStatus());
    });
    QObject::connect(&controller,
                     &something::controllers::ApplicationController::stateChanged,
                     &backgroundController, [&controller, &backgroundController] {
        if (controller.lifecycleState() == QStringLiteral("failed")
            && !backgroundController.hasVisibleWindow()) {
            backgroundController.openConsoleWindow();
        }
    });
    QObject::connect(&app, &QGuiApplication::commitDataRequest,
                     &backgroundController,
                     [&controller, &backgroundController](QSessionManager &) {
        controller.beginSystemShutdown();
        backgroundController.beginSystemShutdown();
    });

    QObject::connect(&app, &QGuiApplication::lastWindowClosed,
                     &backgroundController, [&backgroundController, &controller] {
        if ((!backgroundController.inTrayMode()
             || !backgroundController.minimizeToTrayOnClose())
            && !controller.shutdownRequested())
            controller.requestShutdown();
    });
    QObject::connect(&controller, &something::controllers::ApplicationController::shutdownFinished,
                     &app, [&app] { app.quit(); });

    // Keep the existing Console-first workflow unless startup explicitly asks
    // for the tray. A missing tray always falls back to a visible Console.
    if (!backgroundController.presentInitiallyInTray())
        showCenteredOnLaunch(*consoleWindow);
    services.start();

    return app.exec();
}
