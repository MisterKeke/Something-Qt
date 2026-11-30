import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Something.App as ThemeModule

Button {
    id: root
    property var controller: weatherController
    readonly property bool hasForecast: controller.primaryForecast.count > 0
    signal weatherRequested()
    implicitHeight: Math.max(150, weatherContent.implicitHeight + 32)
    padding: 16
    Accessible.name: qsTr("Weather. Open forecast and city search.")
    onClicked: weatherRequested()
    Accessible.role: Accessible.Button
    background: Rectangle {
        radius: ThemeModule.Theme.panelRadius
        color: root.down ? ThemeModule.Theme.shadowBorder
               : root.hovered ? ThemeModule.Theme.hoverSurface : ThemeModule.Theme.panelSurface
        border.color: root.activeFocus ? ThemeModule.Theme.focusHighlight : ThemeModule.Theme.borderColor
        Behavior on color { ColorAnimation { duration: ThemeModule.Theme.controlMotion } }
        Behavior on border.color { ColorAnimation { duration: ThemeModule.Theme.controlMotion } }
    }
    contentItem: ColumnLayout {
        id: weatherContent
        spacing: 7
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: qsTr("Weather")
                color: ThemeModule.Theme.textPrimary
                font.family: ThemeModule.Theme.fontFamily
                font.pixelSize: 18
                font.bold: true
            }
            Label {
                text: root.hasForecast ? String(root.controller.primaryToday.date || "") : "›"
                textFormat: Text.PlainText
                color: ThemeModule.Theme.textSecondary
                font.pixelSize: 11
            }
        }
        Label {
            Layout.fillWidth: true
            text: root.hasForecast ? root.controller.primaryLocation : qsTr("Your local forecast")
            textFormat: Text.PlainText
            color: ThemeModule.Theme.textSecondary
            elide: Text.ElideRight
            font.pixelSize: 12
        }
        RowLayout {
            Layout.fillWidth: true
            Label { text: root.hasForecast ? root.controller.primaryCurrent.icon || "☼" : "☼"; textFormat: Text.PlainText; color: ThemeModule.Theme.textPrimary; font.pixelSize: 25 }
            Label {
                text: root.hasForecast && root.controller.primaryCurrent.hasTemperature
                    ? Math.round(root.controller.primaryCurrent.temperature) + "°" : "—"
                color: ThemeModule.Theme.textPrimary
                font.pixelSize: 26
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                text: root.hasForecast ? root.controller.primaryCurrent.condition || qsTr("Unavailable")
                                      : root.controller.primaryLoading ? qsTr("Loading…") : qsTr("Choose a city")
                textFormat: Text.PlainText
                color: ThemeModule.Theme.textPrimary
                font.pixelSize: 12
                wrapMode: Text.Wrap
            }
        }
        Label {
            Layout.fillWidth: true
            text: root.hasForecast ? qsTr("High %1° · Low %2°").arg(Math.round(root.controller.primaryToday.maximum)).arg(Math.round(root.controller.primaryToday.minimum))
                                  : qsTr("Open Weather to search for a city")
            textFormat: Text.PlainText
            color: ThemeModule.Theme.textSecondary
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            visible: root.hasForecast && root.controller.primaryError.length > 0
            text: root.controller.primaryStatus
            textFormat: Text.PlainText
            color: ThemeModule.Theme.warning
            font.pixelSize: 11
            wrapMode: Text.Wrap
        }
    }
}
