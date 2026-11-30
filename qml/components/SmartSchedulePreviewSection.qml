import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components" as Shared
import Something.App as ThemeModule

ColumnLayout {
    id: root
    Layout.fillWidth: true
    width: parent ? parent.width : 0
    spacing: 10

    property bool loading: false
    property string errorMessage: ""
    property bool previewStale: false
    property string statusMessage: ""
    property bool previewAvailable: false
    property int acceptedCount: 0
    property int validCount: 0
    property bool canStage: false
    property bool canApply: false
    property var warnings: []
    property var recommendations: null
    property var daySummaries: null
    property bool settingsDirty: false

    signal acceptAllRequested()
    signal applyAcceptedRequested()
    signal recommendationAcceptanceRequested(double taskId, bool accepted)
    Shared.StatePanel {
        Layout.fillWidth: true
        visible: loading
        state: "loading"
        title: qsTranslate("TasksPage", "Preparing recommendations")
        message: qsTranslate("TasksPage", "Loading incomplete tasks and saved scheduling preferences.")
    }

    Label {
        Layout.fillWidth: true
        visible: errorMessage.length > 0
        text: errorMessage
        textFormat: Text.PlainText
        color: ThemeModule.Theme.error
        wrapMode: Text.Wrap
        font.family: ThemeModule.Theme.fontFamily
        Accessible.role: Accessible.AlertMessage
    }

    Label {
        Layout.fillWidth: true
        visible: previewStale
        text: statusMessage
        color: ThemeModule.Theme.warning
        wrapMode: Text.Wrap
        font.family: ThemeModule.Theme.fontFamily
        Accessible.role: Accessible.AlertMessage
    }

    RowLayout {
        Layout.fillWidth: true
        visible: previewAvailable
        Label {
            Layout.fillWidth: true
            text: qsTranslate("TasksPage", "%1 of %2 valid recommendations accepted · choices are in memory and not saved yet")
                  .arg(acceptedCount)
                  .arg(validCount)
            color: ThemeModule.Theme.textSecondary
            wrapMode: Text.Wrap
            font.family: ThemeModule.Theme.fontFamily
        }
        Shared.AppButton {
            text: qsTranslate("TasksPage", "Accept all valid")
            enabled: canStage
                     && !settingsDirty
                     && validCount > 0
            onClicked: root.acceptAllRequested()
        }
        Shared.AppButton {
            text: qsTranslate("TasksPage", "Apply accepted")
            enabled: canApply
                     && !settingsDirty
            onClicked: root.applyAcceptedRequested()
        }
    }

    Label {
        Layout.fillWidth: true
        visible: statusMessage.length > 0
                 && !previewStale
        text: statusMessage
        color: ThemeModule.Theme.accentCyanLight
        wrapMode: Text.Wrap
        font.family: ThemeModule.Theme.fontFamily
    }

    Label {
        Layout.fillWidth: true
        visible: previewAvailable
                 && warnings.length > 0
        text: warnings.join("\n")
        color: ThemeModule.Theme.warning
        wrapMode: Text.Wrap
        font.family: ThemeModule.Theme.fontFamily
        Accessible.role: Accessible.AlertMessage
    }

    Label {
        Layout.fillWidth: true
        visible: previewAvailable
        text: qsTranslate("TasksPage", "Recommendations")
        color: ThemeModule.Theme.textPrimary
        font.family: ThemeModule.Theme.fontFamily
        font.pixelSize: 16
        font.weight: Font.DemiBold
    }

    Shared.StatePanel {
        Layout.fillWidth: true
        visible: previewAvailable
                 && recommendations.count === 0
        state: "empty"
        title: qsTranslate("TasksPage", "No incomplete tasks to schedule")
        message: qsTranslate("TasksPage", "There is no scheduling work in the current snapshot.")
    }

    ListView {
        id: scheduleRecommendationList
        Layout.fillWidth: true
        Layout.preferredHeight: Math.min(430, Math.max(0, contentHeight))
        visible: previewAvailable
                 && recommendations.count > 0
        clip: true
        spacing: 8
        boundsBehavior: Flickable.StopAtBounds
        Accessible.name: qsTranslate("TasksPage", "Smart schedule recommendations")
        model: recommendations
        ScrollBar.vertical: ThemeModule.AppScrollBar { policy: ScrollBar.AsNeeded }

        delegate: Shared.AppCard {
            id: recommendationDelegate
            required property double taskId
            required property string title
            required property string dueDate
            required property string priority
            required property string difficulty
            required property int estimatedDurationMinutes
            required property string plannedDate
            required property string plannedStartTime
            required property string state
            required property bool overdue
            required property bool usedDefaultDuration
            required property bool retainedExistingSchedule
            required property bool hasConflict
            required property bool overloaded
            required property string reason
            required property var warnings
            required property bool canAccept
            required property bool accepted

            width: ListView.view.width
            height: implicitHeight
            padding: 12
            implicitHeight: recommendationContent.implicitHeight + padding * 2

            ColumnLayout {
                id: recommendationContent
                width: parent.width - parent.padding * 2
                spacing: 7

                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        Layout.fillWidth: true
                        text: title
                        textFormat: Text.PlainText
                        color: ThemeModule.Theme.textPrimary
                        font.family: ThemeModule.Theme.fontFamily
                        font.pixelSize: 15
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }
                    Shared.StatusBadge {
                        text: recommendationDelegate.state === "scheduled"
                              ? qsTranslate("TasksPage", "Scheduled") : qsTranslate("TasksPage", "Unscheduled")
                        badgeColor: recommendationDelegate.state === "scheduled"
                                    ? ThemeModule.Theme.success : ThemeModule.Theme.error
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTranslate("TasksPage", "Deadline: %1 · Priority: %2 · Difficulty: %3 · Estimate: %4 min%5")
                          .arg(dueDate.length > 0 ? dueDate : qsTranslate("TasksPage", "none"))
                          .arg(priority)
                          .arg(difficulty.length > 0 ? difficulty : qsTranslate("TasksPage", "not set"))
                          .arg(estimatedDurationMinutes)
                          .arg(usedDefaultDuration ? qsTranslate("TasksPage", " (default)") : "")
                    color: overdue ? ThemeModule.Theme.error : ThemeModule.Theme.textSecondary
                    wrapMode: Text.Wrap
                    font.family: ThemeModule.Theme.fontFamily
                    font.pixelSize: ThemeModule.Theme.metadataFontSize
                }

                Label {
                    Layout.fillWidth: true
                    text: recommendationDelegate.state === "scheduled"
                          ? qsTranslate("TasksPage", "Proposed: %1%2")
                            .arg(plannedDate)
                            .arg(plannedStartTime.length > 0
                                 ? qsTranslate("TasksPage", " at %1").arg(plannedStartTime) : qsTranslate("TasksPage", " · start time unspecified"))
                          : qsTranslate("TasksPage", "No available work block")
                    color: recommendationDelegate.state === "scheduled"
                           ? ThemeModule.Theme.accentCyanLight : ThemeModule.Theme.error
                    wrapMode: Text.Wrap
                    font.family: ThemeModule.Theme.fontFamily
                    font.weight: Font.DemiBold
                }

                Label {
                    Layout.fillWidth: true
                    text: reason
                    visible: reason.length > 0
                    color: ThemeModule.Theme.textSecondary
                    wrapMode: Text.Wrap
                    font.family: ThemeModule.Theme.fontFamily
                    font.pixelSize: ThemeModule.Theme.metadataFontSize
                }

                Label {
                    Layout.fillWidth: true
                    visible: warnings && warnings.length > 0
                    text: warnings ? warnings.join("\n") : ""
                    color: hasConflict || overloaded || overdue
                           ? ThemeModule.Theme.warning : ThemeModule.Theme.textSecondary
                    wrapMode: Text.Wrap
                    font.family: ThemeModule.Theme.fontFamily
                    font.pixelSize: ThemeModule.Theme.metadataFontSize
                    Accessible.role: Accessible.AlertMessage
                }

                RowLayout {
                    Layout.fillWidth: true
                    Shared.StatusBadge {
                        visible: retainedExistingSchedule
                        text: qsTranslate("TasksPage", "Existing plan kept")
                        badgeColor: ThemeModule.Theme.accentCyan
                    }
                    Shared.StatusBadge {
                        visible: hasConflict
                        text: qsTranslate("TasksPage", "Conflict")
                        badgeColor: ThemeModule.Theme.error
                    }
                    Shared.StatusBadge {
                        visible: overloaded
                        text: qsTranslate("TasksPage", "Over daily capacity")
                        badgeColor: ThemeModule.Theme.error
                    }
                    Item { Layout.fillWidth: true }
                    Shared.AppButton {
                        text: accepted ? qsTranslate("TasksPage", "Accepted") : qsTranslate("TasksPage", "Accept")
                        quiet: accepted
                        enabled: canStage && canAccept
                                 && !settingsDirty
                        Accessible.name: accepted
                                        ? qsTranslate("TasksPage", "Remove staged acceptance for %1").arg(title)
                                        : qsTranslate("TasksPage", "Accept recommendation for %1").arg(title)
                        onClicked: root.recommendationAcceptanceRequested(taskId, !accepted)
                    }
                }
            }
        }
    }

    Label {
        Layout.fillWidth: true
        visible: previewAvailable
        text: qsTranslate("TasksPage", "Daily workload · local dates")
        color: ThemeModule.Theme.textPrimary
        font.family: ThemeModule.Theme.fontFamily
        font.pixelSize: 16
        font.weight: Font.DemiBold
    }

    GridView {
        id: scheduleDaySummaries
        Layout.fillWidth: true
        Layout.preferredHeight: previewAvailable
                               ? Math.min(230, Math.max(84, contentHeight)) : 0
        visible: previewAvailable
        clip: true
        cellWidth: width > 840 ? width / 4 : width > 420 ? width / 2 : width
        cellHeight: 72
        model: daySummaries
        Accessible.name: qsTranslate("TasksPage", "Daily scheduled workload and capacity")
        ScrollBar.vertical: ThemeModule.AppScrollBar { policy: ScrollBar.AsNeeded }

        delegate: Rectangle {
            required property var modelData
            width: scheduleDaySummaries.cellWidth - 6
            height: 64
            radius: ThemeModule.Theme.panelRadius
            color: Boolean(modelData.overloaded) ? ThemeModule.Theme.errorSurface
                                                 : ThemeModule.Theme.insetSurface
            border.color: Boolean(modelData.overloaded) ? ThemeModule.Theme.error
                                                          : ThemeModule.Theme.borderColor
            border.width: ThemeModule.Theme.panelBorderWidth

            Column {
                anchors.fill: parent
                anchors.margins: 7
                spacing: 3
                Label {
                    width: parent.width
                    text: String(modelData.date || "")
                    color: ThemeModule.Theme.textPrimary
                    font.family: ThemeModule.Theme.fontFamily
                    font.weight: Font.DemiBold
                    font.pixelSize: ThemeModule.Theme.metadataFontSize
                }
                Label {
                    width: parent.width
                    text: qsTranslate("TasksPage", "%1 / %2 min planned")
                          .arg(Number(modelData.plannedMinutes || 0))
                          .arg(Number(modelData.capacityMinutes || 0))
                    color: Boolean(modelData.overloaded) ? ThemeModule.Theme.error
                                                         : ThemeModule.Theme.textSecondary
                    font.family: ThemeModule.Theme.fontFamily
                    font.pixelSize: ThemeModule.Theme.metadataFontSize
                }
                Label {
                    width: parent.width
                    visible: Boolean(modelData.hasUnspecifiedStartTime)
                             || Boolean(modelData.overloaded)
                    text: Boolean(modelData.overloaded) ? qsTranslate("TasksPage", "Over capacity")
                          : qsTranslate("TasksPage", "Start time unspecified")
                    color: ThemeModule.Theme.warning
                    font.family: ThemeModule.Theme.fontFamily
                    font.pixelSize: ThemeModule.Theme.metadataFontSize
                }
            }
        }
    }
}
