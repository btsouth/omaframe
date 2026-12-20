import QtQuick
import QtQuick.Layouts

Item {
    id: meter
    property var channel: ({state: "Off", device: "", db: -60, held: -60, clip: false})
    property string label: "Microphone"
    property bool detailed: false
    property bool railOnly: false
    property bool muted: false
    property bool toggleable: false
    property bool showIcon: false
    signal toggled()
    readonly property string status: muted ? "Muted"
        : channel.clip ? "Clip risk"
        : channel.state === "Quiet" ? "Quiet"
        : channel.state === "Level" ? Math.round(channel.db) + " dB"
        : channel.state
    implicitWidth: railOnly ? 32 : 210
    implicitHeight: railOnly ? 4 : detailed ? (channel.state === "Off" ? 36 : 64) : 20
    readonly property bool clipRisk: !muted && channel.clip
    onClipRiskChanged: if (clipRisk) Accessible.announce(label + " clip risk", Accessible.Polite)
    Accessible.ignored: railOnly
    Accessible.role: toggleable ? Accessible.Button : Accessible.ProgressBar
    Accessible.name: toggleable
        ? (muted ? "Unmute " : "Mute ") + label.toLowerCase() + " in recording"
        : label + " level" + (channel.device ? ", " + channel.device : "")
    Accessible.description: status + (!muted && channel.clip ? ", " + Math.round(channel.db) + " dBFS" : "") + (!muted && channel.state === "Quiet" && label === "Computer sound" ? ". No sound on this output" : "")
    Accessible.onPressAction: if (toggleable) meter.toggled()
    Rectangle {
        visible: meter.toggleable && !meter.railOnly && !meter.detailed
        anchors.fill: parent
        anchors.leftMargin: -4
        anchors.rightMargin: -4
        radius: theme.radius
        color: toggleArea.pressed ? theme.pressedFill : toggleArea.containsMouse ? theme.hoverFill : "transparent"
    }
    ColumnLayout {
        anchors.fill: parent
        spacing: 3
        Text {
            visible: meter.detailed
            Layout.fillWidth: true
            text: meter.label + (meter.channel.device ? " · " + meter.channel.device : "")
            elide: Text.ElideRight
            color: theme.text
            font.family: theme.fontFamily
            font.pixelSize: 12
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: 5
            Glyph {
                visible: (meter.showIcon || meter.toggleable) && !meter.railOnly && !meter.detailed
                name: meter.label === "Microphone"
                    ? (meter.muted ? "mic-off" : "mic")
                    : (meter.muted ? "mute" : "volume")
                ink: !meter.toggleable ? theme.faint : meter.muted ? theme.urgent : theme.accent
                opacity: meter.toggleable ? 1 : 0.6
                Layout.preferredWidth: 12
                Layout.preferredHeight: 12
            }
            Text {
                visible: !meter.railOnly && !meter.detailed
                text: meter.label === "Microphone" ? "Mic" : "Sound"
                color: meter.muted ? theme.urgent : theme.muted
                font.family: theme.fontFamily; font.pixelSize: 11
                Layout.preferredWidth: 36
            }
            Rectangle {
                Layout.fillWidth: true
                Layout.minimumWidth: 12
                height: meter.railOnly ? 4 : 8
                radius: theme.radius > 0 ? 3 : 0
                color: theme.well
                opacity: meter.muted ? 0.45 : 1
                border.width: 1; border.color: theme.controlBorder
                Rectangle {
                    x: 1; y: 1; height: meter.railOnly ? 2 : 6
                    width: Math.max(0, (parent.width - 2) * (meter.channel.db + 60) / 60)
                    radius: parent.radius
                    color: meter.channel.clip ? theme.urgent : theme.accent
                    visible: !meter.muted && meter.channel.state === "Level"
                }
                Rectangle {
                    x: Math.min(parent.width - 2, Math.max(1, (parent.width - 2) * (meter.channel.held + 60) / 60))
                    y: 1; width: 1; height: meter.railOnly ? 2 : 6
                    color: meter.channel.clip ? theme.urgent : theme.text
                    visible: !meter.muted && (meter.channel.state === "Level" || meter.channel.state === "Quiet") && meter.channel.held > -60
                }
            }
            Text {
                text: meter.status
                Layout.preferredWidth: (meter.showIcon || meter.toggleable) ? 62 : 82
                visible: !meter.railOnly
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideRight
                color: meter.muted || meter.channel.clip ? theme.urgent : theme.muted
                font.family: theme.fontFamily; font.pixelSize: 11
            }
        }
        Item {
            visible: meter.detailed && meter.channel.state !== "Off"
            Layout.fillWidth: true
            implicitHeight: 12
            Repeater {
                model: [-60, -30, -12, 0]
                Text {
                    required property int modelData
                    x: Math.max(0, Math.min(parent.width - width, parent.width * (modelData + 60) / 60 - width / 2))
                    text: modelData === 0 ? "0 dBFS" : modelData
                    color: theme.muted; font.family: theme.fontFamily; font.pixelSize: 9
                }
            }
        }
    }
    MouseArea {
        id: toggleArea
        anchors.fill: parent
        enabled: meter.toggleable && !meter.railOnly && !meter.detailed
        hoverEnabled: enabled
        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: meter.toggled()
    }
}
