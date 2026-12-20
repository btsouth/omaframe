import QtQuick
import QtQuick.Window
import QtQuick.Controls.Basic
import QtQuick.Layouts

Window {
    id: cardWindow
    visible: false
    width: 316
    height: cardContent.implicitHeight + 24
    color: "transparent"
    flags: Qt.FramelessWindowHint | Qt.WindowDoesNotAcceptFocus
    title: "Omaframe finish card"

    HoverHandler {
        onHoveredChanged: quickCard.hovered = hovered
    }

    Rectangle {
        anchors.fill: parent
        radius: theme.radius
        color: theme.alpha(theme.background, 0.96)
        border.width: 2
        border.color: quickCard.secretCount > 0 ? theme.urgent : theme.popupFrame

        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            property int pendingDelta: 0
            onWheel: function(event) {
                // Require Shift so stray page scrolling underneath the corner
                // card never rewrites the clipboard or saved screenshot.
                if (!(event.modifiers & Qt.ShiftModifier) || event.angleDelta.y === 0) {
                    pendingDelta = 0
                    return
                }
                if ((pendingDelta > 0 && event.angleDelta.y < 0) || (pendingDelta < 0 && event.angleDelta.y > 0))
                    pendingDelta = 0
                pendingDelta += event.angleDelta.y
                if (Math.abs(pendingDelta) >= 120) {
                    const dir = pendingDelta > 0 ? -1 : 1
                    pendingDelta = 0
                    quickCard.cycleStyle(dir)
                }
            }
        }

        ColumnLayout {
            id: cardContent
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 12
            spacing: 8

            // Draggable thumbnail preview
            Rectangle {
                id: thumbFrame
                Layout.fillWidth: true
                Layout.preferredHeight: 168
                radius: Math.max(0, theme.radius - 2)
                color: theme.well
                border.width: 1
                border.color: theme.controlBorder
                clip: true

                Image {
                    anchors.fill: parent
                    anchors.margins: 4
                    source: quickCard.active ? ("image://frames/quickcard?" + quickCard.revision) : ""
                    fillMode: Image.PreserveAspectFit
                    asynchronous: false
                    cache: false
                }

                // Drag hint pill on hover
                Rectangle {
                    visible: thumbMouse.containsMouse && !quickCard.busy
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.margins: 6
                    radius: Math.max(2, theme.radius - 2)
                    color: theme.alpha(theme.background, 0.85)
                    border.width: 1
                    border.color: theme.controlBorder
                    implicitWidth: dragHint.implicitWidth + 12
                    implicitHeight: dragHint.implicitHeight + 6
                    Text {
                        id: dragHint
                        anchors.centerIn: parent
                        text: "Drag to drop · Shift+wheel for finish"
                        color: theme.muted
                        font.family: theme.fontFamily
                        font.pixelSize: 10
                    }
                }

                MouseArea {
                    id: thumbMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                    property real pressX: 0
                    property real pressY: 0
                    property bool dragStarted: false
                    onPressed: function(mouse) {
                        pressX = mouse.x
                        pressY = mouse.y
                        dragStarted = false
                    }
                    onPositionChanged: function(mouse) {
                        if (!pressed || dragStarted || quickCard.busy)
                            return
                        if (Math.hypot(mouse.x - pressX, mouse.y - pressY) >= Qt.styleHints.startDragDistance) {
                            dragStarted = true
                            quickCard.startDrag(thumbFrame)
                        }
                    }
                    onClicked: {
                        if (!dragStarted)
                            quickCard.edit()
                    }
                }
            }

            // Secret warning banner (appears asynchronously when OCR finishes)
            StudioButton {
                visible: quickCard.secretCount > 0
                Layout.fillWidth: true
                implicitHeight: 30
                primary: true
                glyph: "redact"
                enabled: !quickCard.busy
                text: "Hide " + quickCard.secretCount + (quickCard.secretCount === 1 ? " possible secret" : " possible secrets")
                hint: "Redact detected secrets and update clipboard"
                onClicked: quickCard.hideSecrets()
            }

            // Finish switcher & status
            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                StudioButton {
                    text: "‹"
                    quiet: true
                    implicitWidth: 26
                    implicitHeight: 26
                    enabled: !quickCard.busy
                    hint: "Previous finish"
                    onClicked: quickCard.cycleStyle(-1)
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 1
                    Text {
                        Layout.fillWidth: true
                        text: quickCard.busy ? "Updating finish…" : quickCard.summary
                        color: theme.text
                        font.family: theme.fontFamily
                        font.pixelSize: 11
                        elide: Text.ElideMiddle
                    }
                    Text {
                        visible: quickCard.statusNote.length > 0
                        Layout.fillWidth: true
                        text: quickCard.statusNote
                        color: theme.muted
                        font.family: theme.fontFamily
                        font.pixelSize: 10
                        elide: Text.ElideRight
                    }
                }
                StudioButton {
                    text: "›"
                    quiet: true
                    implicitWidth: 26
                    implicitHeight: 26
                    enabled: !quickCard.busy
                    hint: "Next finish"
                    onClicked: quickCard.cycleStyle(1)
                }
            }

            // Primary actions
            RowLayout {
                Layout.fillWidth: true
                spacing: 6
                StudioButton {
                    Layout.fillWidth: true
                    implicitHeight: 28
                    text: "Edit"
                    glyph: "crop"
                    enabled: !quickCard.busy
                    onClicked: quickCard.edit()
                }
                StudioButton {
                    Layout.fillWidth: true
                    implicitHeight: 28
                    text: "Pin"
                    glyph: "pin"
                    quiet: true
                    enabled: !quickCard.busy
                    hint: "Pin screenshot (Shift+click keeps finish)"
                    onClicked: quickCard.pinInteractive()
                }
                StudioButton {
                    visible: quickCard.saved
                    implicitHeight: 28
                    glyph: "trash"
                    quiet: true
                    enabled: !quickCard.busy
                    hint: "Move saved screenshot to Trash"
                    onClicked: quickCard.trash()
                }
                StudioButton {
                    implicitHeight: 28
                    glyph: "close"
                    quiet: true
                    hint: "Dismiss"
                    onClicked: quickCard.dismiss()
                }
            }
        }
    }
}
