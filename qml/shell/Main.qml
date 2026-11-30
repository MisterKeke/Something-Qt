import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components" as Shared
import "../dialogs" as Dialogs
import "../pages" as Pages
import Something.App as ThemeModule

ApplicationWindow {
    id: window

    width: 1440
    height: 960
    minimumWidth: 900
    minimumHeight: 620
    // C++ fits and centers the native frame before its first show.
    visible: false
    title: qsTr("Something")
    color: ThemeModule.Theme.windowBackground
    palette.window: ThemeModule.Theme.windowBackground
    palette.windowText: ThemeModule.Theme.textPrimary
    palette.base: ThemeModule.Theme.insetSurface
    palette.alternateBase: ThemeModule.Theme.panelSurface
    palette.text: ThemeModule.Theme.textPrimary
    palette.button: ThemeModule.Theme.raisedSurface
    palette.buttonText: ThemeModule.Theme.textPrimary
    palette.highlight: ThemeModule.Theme.selectionBlue
    palette.highlightedText: ThemeModule.Theme.textPrimary
    palette.placeholderText: ThemeModule.Theme.textSecondary
    palette.light: ThemeModule.Theme.strongBorder
    palette.mid: ThemeModule.Theme.borderColor
    palette.dark: ThemeModule.Theme.shadowBorder
    palette.shadow: ThemeModule.Theme.windowBackground

    Dialog {
        title: legacyDataImportController.restartRequired ? qsTr("Profile imported") : qsTr("Importing profile")
        modal: true
        focus: true
        visible: legacyDataImportController.importActive
        closePolicy: Popup.NoAutoClose
        anchors.centerIn: Overlay.overlay
        width: Math.min(480, window.width - 40)
        padding: 22
        background: Rectangle {
            color: ThemeModule.Theme.raisedSurface
            border.color: ThemeModule.Theme.accentCyan
            radius: ThemeModule.Theme.panelRadius
        }
        contentItem: Label {
            text: legacyDataImportController.busy ? legacyDataImportController.progressMessage
                  : qsTr("The retained data is saved in this Qt profile. Close Something and start it again to load it. The import report is available in Settings.")
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: ThemeModule.Theme.textPrimary
            font.family: ThemeModule.Theme.fontFamily
        }
        footer: DialogButtonBox {
            Shared.AppButton {
                text: qsTr("Cancel import")
                visible: legacyDataImportController.canCancel
                onClicked: legacyDataImportController.cancelImport()
            }
            Shared.AppButton {
                text: qsTr("Close Something")
                visible: legacyDataImportController.restartRequired
                enabled: !legacyDataImportController.busy
                onClicked: appController.requestShutdown()
            }
        }
    }

    property string currentRoute: "dashboard"
    property bool fullUiOpened: false
    property bool pageActive: fullUiOpened
    property var routeState: ({})
    readonly property var trayIntegration: backgroundController
    readonly property var routeTitles: routeCatalog.routeTitles
    readonly property var navigationItems: routeCatalog.navigationItems
    property bool shuttingDown: false
    property var pendingSearchResult: null
    property string pendingSearchAction: ""
    property var searchReturnFocusItem: null
    property bool searchReturnToConsole: false

    onVisibleChanged: applicationUsageController.setPageVisible(
        visible && currentRoute === "usageStatistics")
    onCurrentRouteChanged: applicationUsageController.setPageVisible(
        visible && currentRoute === "usageStatistics")

    onClosing: {
        if (window.trayIntegration.handleWindowClose(window)) {
            close.accepted = false
            return
        }
        shuttingDown = true
        consoleWindow.hide()
        appController.requestShutdown()
    }

    ConsoleWindow {
        id: consoleWindow
        palette: window.palette
        controller: terminalController
        lifecycleController: appController
        fullApplicationOpened: window.fullUiOpened
        returnRoute: window.currentRoute
        returnTitle: window.routeTitles[window.currentRoute] || qsTr("Main Page")
        interactionBlocked: legacyDataImportController.importActive || window.shuttingDown
        onNavigateRequested: function(routeId) { window.navigateTo(routeId) }
    }

    ApplicationWindow {
        id: shutdownWarning
        transientParent: null
        flags: Qt.Dialog
        modality: Qt.ApplicationModal
        visible: false
        width: 460
        height: Math.max(170, shutdownWarningContent.implicitHeight + 40)
        title: qsTr("Something could not save all changes")
        palette: window.palette
        color: ThemeModule.Theme.windowBackground
        onClosing: appController.acknowledgeShutdownWarning()

        ColumnLayout {
            id: shutdownWarningContent
            anchors.fill: parent
            anchors.margins: 20
            spacing: 16

            Label {
                Layout.fillWidth: true
                Layout.fillHeight: true
                text: appController.shutdownErrorMessage
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                Accessible.role: Accessible.AlertMessage
            }

            Shared.AppButton {
                id: exitAfterWarningButton
                Layout.alignment: Qt.AlignRight
                text: qsTr("Close Something")
                onClicked: shutdownWarning.close()
            }
        }

        Connections {
            target: appController
            function onShutdownWarningRequested() {
                shutdownWarning.show()
                shutdownWarning.raise()
                shutdownWarning.requestActivate()
                exitAfterWarningButton.forceActiveFocus()
            }
        }
    }

    Dialogs.UniversalSearchDialog {
        id: universalSearchDialog
        controller: universalSearchController
        onClosed: window.restoreSearchFocus()
    }

    function openUniversalSearch() {
        if (shuttingDown || legacyDataImportController.importActive || setupLaunchResult.visible)
            return
        if (universalSearchDialog.visible) {
            window.raise()
            window.requestActivate()
            universalSearchDialog.forceActiveFocus()
            return
        }
        searchReturnToConsole = consoleWindow.active
        searchReturnFocusItem = searchReturnToConsole
                ? consoleWindow.activeFocusItem : window.activeFocusItem
        appController.requestFullWindow()
        window.raise()
        window.requestActivate()
        universalSearchDialog.open()
        universalSearchDialog.forceActiveFocus()
    }

    function restoreSearchFocus() {
        const target = searchReturnFocusItem
        const returnToConsole = searchReturnToConsole
        searchReturnFocusItem = null
        searchReturnToConsole = false
        if (returnToConsole && consoleWindow.visible) {
            consoleWindow.raise()
            consoleWindow.requestActivate()
            Qt.callLater(function() {
                if (target && target.visible !== false && consoleWindow.visible)
                    target.forceActiveFocus()
            })
            return
        }
        focusMainPage()
        Qt.callLater(function() {
            if (target && target.visible !== false && window.visible)
                target.forceActiveFocus()
        })
    }

    function handleSearchResult(result, action) {
        if (!result || !result.type) return
        const payload = result.payload || ({})
        const targetId = result.targetId
        universalSearchDialog.close()

        if (result.type === "route") {
            navigateTo(String(result.routeId || targetId || ""))
            return
        }
        if (result.type === "task" && (action === "markComplete" || action === "markIncomplete")) {
            taskController.toggleTaskFromView(Number(payload.taskId || targetId),
                Number(payload.revision), action === "markComplete")
            return
        }
        if (result.type === "desktopApplication" && action === "launch") {
            desktopApplicationsController.launchApplication(Number(targetId))
            return
        }
        if (result.type === "setup" && action === "launch") {
            setupsController.startSetup(Number(targetId))
            return
        }
        if (result.type === "runningApplication" && action === "activate") {
            runningApplicationsController.activateWindow(String(targetId))
            return
        }
        if ((result.type === "telegramFavorite" || result.type === "youtubeFavorite")
                && action === "external") {
            favoritesController.openExternal(String(payload.source || ""),
                                             String(payload.externalUrl || ""))
            return
        }
        if (action === "store") {
            if (result.type === "steamPrice")
                steamGamesController.openStore(Number(payload.id || targetId))
            else if (result.type === "steamRelease")
                steamReleaseController.openStore(Number(payload.appId || targetId))
            else if (result.type === "steamGameUpdates")
                steamGameUpdatesController.openStore(Number(payload.appId || targetId))
            else if (result.type === "steamCollectionGame")
                steamCollectionsController.openStore(Number(payload.appId || targetId))
            return
        }

        const routeId = String(result.routeId || "")
        if (!routeId || routeId === "terminal") {
            navigateTo(routeId)
            return
        }
        pendingSearchResult = result
        pendingSearchAction = action
        navigateTo(routeId)
        if (routeId === currentRoute)
            Qt.callLater(dispatchPendingSearchResult)
    }

    function dispatchPendingSearchResult() {
        const result = pendingSearchResult
        if (!result || !pageLoader.item || String(result.routeId || "") !== currentRoute)
            return
        const action = pendingSearchAction
        pendingSearchResult = null
        pendingSearchAction = ""
        if (typeof pageLoader.item.openSearchResult === "function")
            pageLoader.item.openSearchResult(result, action)
    }

    function focusMainPage() {
        Qt.callLater(function() {
            if (!window.active || window.shuttingDown)
                return
            if (window.currentRoute === "dashboard" && pageLoader.item
                    && typeof pageLoader.item.restoreShellFocus === "function")
                pageLoader.item.restoreShellFocus()
            else if (window.currentRoute !== "dashboard")
                pageNavigationSelector.forceActiveFocus()
            else
                mainPageButton.forceActiveFocus()
        })
    }

    function shortcutIsBlocked() {
        if (legacyDataImportController.importActive || setupLaunchResult.visible)
            return true
        let item = consoleWindow.active ? consoleWindow.activeFocusItem : window.activeFocusItem
        let remaining = 32
        let insideWindowContent = false
        while (item && remaining-- > 0) {
            if (item === window.contentItem || item === consoleWindow.contentItem)
                insideWindowContent = true
            if (item.modal === true && item.visible !== false)
                return true
            if (item.inputMethodComposing === true)
                return true
            item = item.parent
        }
        if (window.activeFocusItem && !insideWindowContent)
            return true
        return false
    }

    function navigateTo(routeId) {
        if (shuttingDown || !routeTitles[routeId])
            return
        if (pendingSearchResult && String(pendingSearchResult.routeId || "") !== routeId) {
            pendingSearchResult = null
            pendingSearchAction = ""
        }
        if (routeId === "terminal") {
            if (!legacyDataImportController.importActive && !setupLaunchResult.visible)
                consoleWindow.present()
            return
        }

        // Navigation inside the active window changes content only. Console
        // navigation still presents/activates the main window when necessary.
        if (!window.active)
            appController.requestFullWindow()
        focusMainPage()
        if (routeId === currentRoute)
            return

        if (pageLoader.item && typeof pageLoader.item.captureViewState === "function") {
            const nextState = Object.assign({}, routeState)
            nextState[currentRoute] = pageLoader.item.captureViewState()
            routeState = nextState
        }
        routeScrollPositions[currentRoute] = shellScroll.contentItem.contentY
        pageActive = false
        currentRoute = routeId
        Qt.callLater(function() { window.pageActive = true })
    }

    property var routeScrollPositions: ({})

    Component {
        id: wallpaperPageComponent
        Pages.WallpaperSettingsPage {
            controller: wallpaperController
            importController: legacyDataImportController
            settingsController: appSettingsController
            backgroundController: window.trayIntegration
            usageController: applicationUsageController
            automationController: automationRulesController
            onNavigateRequested: function(routeId) { window.navigateTo(routeId) }
        }
    }

    Component {
        id: automationRulesPageComponent
        Pages.AutomationRulesPage {
            controller: automationRulesController
            usageController: applicationUsageController
            desktopApplicationChoicesController: desktopApplicationsController
            setupChoicesController: setupsController
            steamGameChoicesController: steamGamesController
            steamReleaseChoicesController: steamReleaseController
            gameUpdatesController: steamGameUpdatesController
        }
    }

    Component {
        id: tasksPageComponent
        Pages.TasksPage {
            controller: taskController
        }
    }

    Component {
        id: dashboardPageComponent
        Pages.DashboardPage {
            controller: dashboardController
            navigationItems: window.navigationItems
            onNavigateRequested: function(routeId) { window.navigateTo(routeId) }
            onSteamReleaseRequested: function(appId) {
                steamReleaseController.openReleaseDetails(Number(appId))
                window.navigateTo("steam")
            }
        }
    }

    Component {
        id: favoritesPageComponent
        Pages.FavoritesPage {
            providerSource: window.currentRoute
        }
    }

    Component {
        id: calendarPageComponent
        Pages.CalendarPage {
            controller: calendarController
            onReleaseRequested: function(appId) {
                steamReleaseController.openReleaseDetails(Number(appId))
                window.navigateTo("steam")
            }
        }
    }

    Component {
        id: weatherPageComponent
        Pages.WeatherPage {
            controller: weatherController
        }
    }

    Component {
        id: currenciesPageComponent
        Pages.CurrenciesPage {}
    }

    Component {
        id: desktopApplicationsPageComponent
        Pages.DesktopApplicationsPage { controller: desktopApplicationsController }
    }

    Component {
        id: runningApplicationsPageComponent
        Pages.RunningApplicationsPage { controller: runningApplicationsController }
    }

    Component {
        id: applicationUsageStatisticsPageComponent
        Pages.ApplicationUsageStatisticsPage { controller: applicationUsageController }
    }

    Component {
        id: setupsPageComponent
        Pages.SetupsPage {
            controller: setupsController
            onNavigateRequested: function(routeId) { window.navigateTo(routeId) }
        }
    }

    Component {
        id: fileExplorerPageComponent
        Pages.FileExplorerPage { controller: fileExplorerController; viewportHeight: window.height - 190 }
    }

    Component {
        id: steamPageComponent
        Pages.SteamGamesPage {
            controller: steamGamesController
            releaseController: steamReleaseController
            collectionsController: steamCollectionsController
            gameUpdatesController: steamGameUpdatesController
        }
    }

    Component {
        id: gameUpdatesPageComponent
        Pages.GameUpdatesPage { controller: steamGameUpdatesController }
    }

    background: Item {
        clip: true

        Image {
            id: wallpaperBackground
            anchors.fill: parent
            source: wallpaperController.wallpaperImageSource
            sourceSize: Qt.size(Math.min(2560, window.width * Screen.devicePixelRatio),
                                Math.min(1600, window.height * Screen.devicePixelRatio))
            fillMode: Image.PreserveAspectCrop
            asynchronous: true
            cache: false
            smooth: true
            onStatusChanged: {
                if (status === Image.Error && wallpaperController.selectedWallpaper.startsWith("custom:"))
                    wallpaperController.fallbackIfMissing(wallpaperController.selectedWallpaper)
            }
        }

        Rectangle {
            anchors.fill: parent
            color: ThemeModule.Theme.scrim
        }

    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 24
            Layout.rightMargin: 24
            Layout.topMargin: 12
            Layout.bottomMargin: 6
            spacing: 8

            Shared.AppButton {
                id: mainPageButton
                text: qsTr("Main Page")
                quiet: window.currentRoute !== "dashboard"
                onClicked: window.navigateTo("dashboard")
            }
            Shared.AppButton {
                text: qsTr("⌕  Search · Ctrl+K")
                Accessible.name: qsTr("Universal Search")
                enabled: !legacyDataImportController.importActive && !window.shuttingDown
                onClicked: window.openUniversalSearch()
            }
            Item { Layout.fillWidth: true }
            Shared.AppButton {
                text: qsTr("Open Console")
                Accessible.name: qsTr("Open Console in a separate window")
                enabled: !legacyDataImportController.importActive
                         && !setupLaunchResult.visible && !window.shuttingDown
                onClicked: window.navigateTo("terminal")
            }
        }

        ScrollView {
            id: shellScroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            ScrollBar.vertical: ThemeModule.AppScrollBar { policy: ScrollBar.AsNeeded }
            ColumnLayout {
                width: shellScroll.availableWidth
                spacing: 18
                RowLayout {
                    visible: window.currentRoute !== "dashboard"
                    Layout.fillWidth: true
                    Layout.leftMargin: 24
                    Layout.rightMargin: 24
                    Layout.topMargin: 18
                    spacing: 12
                    Shared.AppButton {
                        text: qsTr("‹ Main Page")
                        quiet: true
                        onClicked: window.navigateTo("dashboard")
                    }
                    Shared.AppComboBox {
                        id: pageNavigationSelector
                        Layout.preferredWidth: 220
                        model: window.navigationItems
                        textRole: "title"
                        valueRole: "id"
                        currentIndex: {
                            for (let i = 0; i < window.navigationItems.length; ++i)
                                if (window.navigationItems[i].id === window.currentRoute) return i
                            return -1
                        }
                        Accessible.name: qsTr("Navigate to a page")
                        onActivated: window.navigateTo(currentValue)
                    }
                    Item { Layout.fillWidth: true }
                    Shared.StatusBadge {
                        text: appController.lifecycleState === "running" ? qsTr("Ready") : qsTr("Starting")
                        badgeColor: appController.lifecycleState === "running" ? ThemeModule.Theme.success : ThemeModule.Theme.warning
                    }
                    Shared.StatusBadge {
                        visible: automationRulesController.ready && automationRulesController.paused
                        text: qsTr("Automations paused")
                        badgeColor: ThemeModule.Theme.warning
                    }
                    Shared.AppButton {
                        visible: setupsController.launching
                        text: qsTr("Stop setup")
                        quiet: true
                        onClicked: setupsController.cancelLaunch()
                    }
                }
                ColumnLayout {
                    visible: window.currentRoute !== "dashboard"
                    Layout.fillWidth: true
                    Layout.leftMargin: 24
                    Layout.rightMargin: 24
                    spacing: 4
                    Label {
                        text: window.routeTitles[window.currentRoute] || qsTr("Something")
                        color: ThemeModule.Theme.textPrimary
                        font.family: ThemeModule.Theme.fontFamily
                        font.pixelSize: 30
                        font.bold: true
                    }
                    Label {
                        Layout.fillWidth: true
                        text: window.currentRoute === "fileExplorer" ? qsTr("Your drives, folders, and files in one place")
                            : window.currentRoute === "tasks" ? qsTr("Search, plan, and track task completion")
                            : window.currentRoute === "calendar" ? qsTr("Your schedule at a glance")
                            : window.currentRoute === "weather" ? qsTr("Your local forecast and city weather")
                            : window.currentRoute === "currencies" ? qsTr("Rates, conversions, and favorite pairs")
                            : window.currentRoute === "setups" ? qsTr("Launch your saved application groups")
                            : window.currentRoute === "applications" ? qsTr("Your favorite desktop applications")
                            : window.currentRoute === "gameUpdates" ? qsTr("Follow Steam game news independently from price tracking")
                            : ""
                        visible: text.length > 0
                        color: ThemeModule.Theme.textSecondary
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }
                }
                Shared.AppCard {
                    Layout.fillWidth: true
                    Layout.leftMargin: 24
                    Layout.rightMargin: 24
                    visible: appController.startupErrorMessage.length > 0
                    ColumnLayout {
                        width: parent.width
                        Label { text: qsTr("Startup could not complete"); color: ThemeModule.Theme.error; font.bold: true }
                        Label { Layout.fillWidth: true; text: appController.startupErrorMessage; color: ThemeModule.Theme.textSecondary; wrapMode: Text.Wrap }
                    }
                }
                Loader {
                    id: pageLoader
                    Layout.fillWidth: true
                    Layout.leftMargin: 24
                    Layout.rightMargin: 24
                    Layout.topMargin: window.currentRoute === "dashboard" ? 22 : 0
                    Layout.bottomMargin: 28
                    Layout.preferredHeight: item ? item.implicitHeight : 640
                    active: window.pageActive
                    asynchronous: true
                    opacity: status === Loader.Ready ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: ThemeModule.Theme.pageMotion; easing.type: Easing.OutCubic } }
                    sourceComponent: window.currentRoute === "automationRules" ? automationRulesPageComponent
                        : window.currentRoute === "settings" ? wallpaperPageComponent
                        : window.currentRoute === "tasks" ? tasksPageComponent
                        : window.currentRoute === "calendar" ? calendarPageComponent
                        : window.currentRoute === "dashboard" ? dashboardPageComponent
                        : window.currentRoute === "weather" ? weatherPageComponent
                        : window.currentRoute === "currencies" ? currenciesPageComponent
                        : window.currentRoute === "applications" ? desktopApplicationsPageComponent
                        : window.currentRoute === "runningApplications" ? runningApplicationsPageComponent
                        : window.currentRoute === "usageStatistics" ? applicationUsageStatisticsPageComponent
                        : window.currentRoute === "setups" ? setupsPageComponent
                        : window.currentRoute === "fileExplorer" ? fileExplorerPageComponent
                        : window.currentRoute === "gameUpdates" ? gameUpdatesPageComponent
                        : window.currentRoute === "steam" ? steamPageComponent
                        : (window.currentRoute === "telegram" || window.currentRoute === "youtube") ? favoritesPageComponent
                        : dashboardPageComponent
                    onLoaded: {
                        if (item && typeof item.restoreViewState === "function")
                            item.restoreViewState(window.routeState[window.currentRoute] || {})
                        shellScroll.contentItem.contentY = Number(window.routeScrollPositions[window.currentRoute] || 0)
                        Qt.callLater(window.dispatchPendingSearchResult)
                    }
                }
            }
        }
    }

    Connections {
        target: setupsController
        function onLaunchFinished(summary) {
            setupLaunchResult.summary = summary
            setupLaunchResult.open()
        }
    }

    Connections {
        target: backgroundController
        function onOpenUsageStatisticsRequested() { window.navigateTo("usageStatistics") }
    }

    Dialog {
        id: setupLaunchResult
        property var summary: ({ attempted: 0, launched: 0, cancelled: false, failures: [] })
        modal: true
        focus: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(560, parent ? parent.width - 32 : 520)
        padding: 20
        title: qsTr("Setup launch results")
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle { color: ThemeModule.Theme.raisedSurface; border.color: ThemeModule.Theme.strongBorder; radius: ThemeModule.Theme.panelRadius }
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                Layout.fillWidth: true
                text: qsTr("Launched %1 of %2 attempted applications.")
                    .arg(setupLaunchResult.summary.launched || 0)
                    .arg(setupLaunchResult.summary.attempted || 0)
                color: ThemeModule.Theme.textPrimary
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                visible: Boolean(setupLaunchResult.summary.cancelled)
                text: qsTr("The remaining launch attempts were cancelled. Applications already opened keep running.")
                color: ThemeModule.Theme.warning
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                visible: (setupLaunchResult.summary.failures || []).length > 0
                text: qsTr("Applications that could not be opened")
                color: ThemeModule.Theme.error
                font.weight: Font.DemiBold
            }
            Repeater {
                model: setupLaunchResult.summary.failures || []
                delegate: ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    Label {
                        Layout.fillWidth: true
                        text: modelData.applicationName || qsTr("Application")
                        textFormat: Text.PlainText
                        color: ThemeModule.Theme.textPrimary
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }
                    Label {
                        Layout.fillWidth: true
                        text: modelData.message
                        textFormat: Text.PlainText
                        color: ThemeModule.Theme.textSecondary
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
        footer: RowLayout {
            Item { Layout.fillWidth: true }
            Shared.AppButton { text: qsTr("Close"); onClicked: setupLaunchResult.close() }
        }
    }

    Shortcut {
        sequence: "Ctrl+`"
        context: Qt.WindowShortcut
        enabled: !window.shortcutIsBlocked()
        onActivated: window.navigateTo("terminal")
    }

    Shortcut {
        sequence: "Ctrl+K"
        context: Qt.ApplicationShortcut
        enabled: !window.shortcutIsBlocked() && !universalSearchDialog.visible
                 && !window.shuttingDown
        onActivated: window.openUniversalSearch()
    }

    Connections {
        target: universalSearchController
        function onResultActivated(result, action) { window.handleSearchResult(result, action) }
    }

    Connections {
        target: appController
        function onFullWindowRequested() { window.focusMainPage() }
    }

    Connections {
        target: terminalController
        function onRouteRequested(routeId) { window.navigateTo(routeId) }
    }

    Connections {
        target: window.trayIntegration
        function onOpenConsoleRequested() { consoleWindow.present() }
        function onOpenSettingsRequested() { window.navigateTo("settings") }
    }

    Shared.NotificationToast {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 20
        z: 100
        presentationEnabled: window.visible && window.active
        presentationKey: backgroundController.notificationSequence
        message: backgroundController.notificationMessage.length > 0
                 ? backgroundController.notificationMessage
                 : taskController.notification.length > 0
                 ? taskController.notification
                 : setupsController.errorMessage.length > 0
                   ? setupsController.errorMessage : wallpaperController.notification
        onDismissed: {
            if (backgroundController.notificationMessage.length > 0)
                backgroundController.clearNotificationMessage()
            else if (taskController.notification.length > 0)
                taskController.clearNotification()
            else if (setupsController.errorMessage.length > 0)
                setupsController.clearMessages()
            else
                wallpaperController.clearNotification()
        }
    }

    Shared.CursorTrail {
        parent: Overlay.overlay
        tracker: cursorTrailController
    }
}
