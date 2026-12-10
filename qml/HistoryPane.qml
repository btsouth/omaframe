import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts

ColumnLayout {
    id: pane
    spacing: 12
    property bool popupOpen: actions.opened || confirmation.opened
    signal homeRequested()
    function visibleRows() {
        if (!visible || list.count === 0) { history.setVisibleRange(0, -1); return; }
        let first = -1, last = -1;
        // Cards are 184px tall (section headers 32px, spacing 6px). Stepping
        // by 90px plus both viewport edges hits every visible card without
        // probing every few pixels.
        const top = list.contentY + 2;
        const bottom = list.contentY + Math.max(2, list.height - 2);
        const probe = y => {
            const index = list.indexAt(8, y);
            if (index >= 0) { if (first < 0) first = index; last = index; }
        };
        for (let y = top; y < bottom; y += 90)
            probe(y);
        probe(bottom);
        history.setVisibleRange(first, last);
    }
    function select(index) {
        list.currentIndex = Math.max(0, Math.min(list.count - 1, index));
        list.positionViewAtIndex(list.currentIndex, ListView.Contain);
        list.forceActiveFocus();
    }
    function act(action) { history.action(list.currentIndex, action, history.keyAt(list.currentIndex)); }
    function openRow() { act(history.canEditAt(list.currentIndex) ? "edit" : "external"); }
    function confirmDelete(row, key, path, draft) {
        if (row === undefined) {
            row = list.currentIndex; key = history.keyAt(row);
            path = history.pathAt(row); draft = history.isDraftAt(row);
        }
        if (row < 0) return;
        confirmation.row = row;
        confirmation.key = key;
        confirmation.isDraft = draft;
        confirmation.message = (confirmation.isDraft ? "Delete this editable draft? Saved exports stay in place.\n" : "Move this one saved file to Trash? Drafts and camera files stay in place.\n") + path;
        confirmation.open();
    }
    Component.onCompleted: { history.refresh(); list.forceActiveFocus(); }
    Component.onDestruction: history.setVisibleRange(0, -1)
    onVisibleChanged: { if (!visible) history.setVisibleRange(0, -1); }
    Connections {
        target: history
        function onModelReset() { list.currentIndex = Math.min(Math.max(0, list.currentIndex), list.count - 1); Qt.callLater(pane.visibleRows); }
    }
    RowLayout {
        Layout.fillWidth: true
        Text { text: "History"; color: theme.text; font.family: theme.fontFamily; font.pixelSize: 24; font.weight: Font.Medium }
        Item { Layout.fillWidth: true }
        StudioButton { text: "Refresh"; quiet: true; enabled: !history.busy; onClicked: history.refresh() }
        StudioButton { text: "Back"; quiet: true; onClicked: pane.homeRequested() }
    }
    RowLayout {
        Layout.fillWidth: true
        Repeater {
            model: ["All", "Screenshots", "Recordings", "Drafts"]
            StudioButton {
                required property string modelData
                text: modelData
                selected: history.filter === modelData
                quiet: !selected
                implicitHeight: 32
                onClicked: history.filter = modelData
            }
        }
        Item { Layout.fillWidth: true }
        Timer {
            id: searchDebounce
            interval: 120
            onTriggered: history.search = searchField.text
        }
        Connections {
            target: history
            function onChanged() {
                if (!searchDebounce.running && searchField.text !== history.search)
                    searchField.text = history.search;
            }
        }
        TextField {
            id: searchField
            Layout.preferredWidth: Math.max(120, Math.min(280, pane.width / 3))
            placeholderText: "Search filenames"
            Accessible.name: "Search History filenames"
            Component.onCompleted: text = history.search
            onTextChanged: {
                if (text === history.search) { searchDebounce.stop(); return; }
                if (text.length === 0) { searchDebounce.stop(); history.search = ""; }
                else searchDebounce.restart();
            }
            Keys.onDownPressed: pane.select(0)
        }
    }
    Text { visible: history.busy || history.status.length > 0; text: history.busy ? "Looking for saved captures…" : history.status; color: theme.muted; Layout.fillWidth: true; wrapMode: Text.Wrap }
    ListView {
        id: list
        objectName: "historyList"
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        model: history
        cacheBuffer: 0
        reuseItems: true
        spacing: 6
        activeFocusOnTab: true
        Accessible.name: "Saved captures and editable drafts"
        keyNavigationEnabled: false
        section.property: "day"
        section.criteria: ViewSection.FullString
        section.delegate: Text {
            required property string section
            width: list.width; height: 32
            text: section; color: theme.muted; font.family: theme.fontFamily; font.pixelSize: 12
            verticalAlignment: Text.AlignVCenter
        }
        onContentYChanged: Qt.callLater(pane.visibleRows)
        onHeightChanged: Qt.callLater(pane.visibleRows)
        Keys.onPressed: event => {
            if (pane.popupOpen) return;
            if (event.key === Qt.Key_Down || event.key === Qt.Key_Right) pane.select(currentIndex + 1);
            else if (event.key === Qt.Key_Up || event.key === Qt.Key_Left) pane.select(currentIndex - 1);
            else if (event.key === Qt.Key_Home) pane.select(0);
            else if (event.key === Qt.Key_End) pane.select(count - 1);
            else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) pane.openRow();
            else if (event.key === Qt.Key_C && (event.modifiers & Qt.ControlModifier)) pane.act("copy");
            else if (event.key === Qt.Key_Delete) pane.confirmDelete();
            else if (event.key === Qt.Key_P && !event.modifiers && !history.isDraftAt(currentIndex) && history.kindAt(currentIndex) === "Screenshot") pane.act("pin");
            else if (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier)) actions.showFor(currentIndex);
            else if (event.key === Qt.Key_Escape) { currentIndex = -1; pane.homeRequested(); }
            else return;
            event.accepted = true;
        }
        ScrollBar.vertical: ScrollBar {}
        delegate: Rectangle {
            id: card
            required property int index
            required property string captureName
            required property string kind
            required property string when
            required property string duration
            required property bool canEdit
            required property string detail
            required property string thumbnail
            required property bool incomplete
            required property bool draft
            required property bool hasDraft
            width: list.width - 14
            height: 184
            radius: theme.radius
            color: list.currentIndex === index ? theme.selectedFill : mouse.containsMouse ? theme.hoverFill : theme.controlFill
            border.width: list.currentIndex === index && list.activeFocus ? 2 : 1
            border.color: list.currentIndex === index ? theme.focusBorder : theme.controlBorder
            Accessible.role: Accessible.ListItem
            Accessible.name: captureName + ", " + kind + ", " + when + (incomplete ? ", Incomplete" : "") + (hasDraft ? ", Editable draft available" : "")
            Accessible.onPressAction: { pane.select(index); pane.openRow(); }
            MouseArea {
                id: mouse
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onClicked: event => { pane.select(card.index); if (event.button === Qt.RightButton) actions.showFor(card.index); }
                onDoubleClicked: { pane.select(card.index); pane.openRow(); }
            }
            RowLayout {
                anchors.fill: parent; anchors.margins: 10; spacing: 14
                Rectangle {
                    Layout.preferredWidth: pane.width < 1000 ? 200 : 264
                    Layout.fillHeight: true
                    color: theme.well; radius: theme.radius
                    Image { id: preview; anchors.fill: parent; anchors.margins: 4; source: card.thumbnail; cache: false; asynchronous: true; fillMode: Image.PreserveAspectFit }
                    Glyph { anchors.centerIn: parent; visible: preview.status !== Image.Ready; name: card.kind === "Screenshot" ? "image" : "record"; width: 32; height: 32; ink: theme.muted }
                }
                ColumnLayout {
                    Layout.fillWidth: true; Layout.fillHeight: true; spacing: 7
                    Item { Layout.fillHeight: true }
                    Text {
                        Layout.fillWidth: true
                        text: card.kind + " · " + card.when + (card.duration.length ? " · " + card.duration : "")
                        elide: Text.ElideRight; color: theme.text; font.family: theme.fontFamily; font.pixelSize: 17; font.weight: Font.Medium
                    }
                    Text { Layout.fillWidth: true; text: card.captureName; elide: Text.ElideMiddle; color: theme.muted; font.family: theme.fontFamily; font.pixelSize: 12 }
                    RowLayout {
                        spacing: 6
                        Repeater {
                            model: [ { label: "Incomplete", show: card.incomplete, ink: theme.urgent }, { label: "Draft", show: card.hasDraft, ink: theme.accent } ]
                            Rectangle {
                                required property var modelData
                                visible: modelData.show
                                implicitWidth: badge.implicitWidth + 14; implicitHeight: 23; radius: 5
                                color: theme.mix(modelData.ink, theme.controlFill, 0.88)
                                border.color: theme.mix(modelData.ink, theme.controlFill, 0.5)
                                Text { id: badge; anchors.centerIn: parent; text: modelData.label; color: theme.text; font.family: theme.fontFamily; font.pixelSize: 11; font.weight: Font.Medium }
                            }
                        }
                    }
                    RowLayout {
                        spacing: 6
                        StudioButton { text: "Copy"; primary: true; visible: !card.draft; Accessible.name: "Copy " + card.captureName; onClicked: { pane.select(card.index); pane.act("copy"); } }
                        StudioButton { text: card.draft ? "Resume" : "Open"; quiet: true; visible: card.canEdit; onClicked: { pane.select(card.index); pane.openRow(); } }
                        StudioButton { text: "Pin"; glyph: "pin"; quiet: true; visible: !card.draft && card.kind === "Screenshot"; hint: "Keep it on screen to refer to · P"; Accessible.name: "Pin " + card.captureName; onClicked: { pane.select(card.index); pane.act("pin"); } }
                        StudioButton { text: "Actions"; quiet: true; Accessible.name: "Actions for " + card.captureName; onClicked: { pane.select(card.index); actions.showFor(card.index); } }
                    }
                    Item { Layout.fillHeight: true }
                }
            }
        }
        Text {
            anchors.centerIn: parent
            width: Math.min(440, parent.width - 40)
            visible: list.count === 0 && !history.busy
            text: history.search.length > 0 ? "No matching captures." : "Saved captures appear here. Clipboard-only copies are not added."
            color: theme.muted; font.family: theme.fontFamily; font.pixelSize: 15; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter
        }
    }
    Menu {
        id: actions
        property int row: -1
        property string key: ""
        property string path: ""
        property bool draft: false
        property bool hasDraft: false
        property bool canEdit: false
        property bool screenshot: false
        function showFor(index) {
            if (index < 0) return;
            row = index; key = history.keyAt(index); path = history.pathAt(index); draft = history.isDraftAt(index); hasDraft = history.hasDraftAt(index); canEdit = history.canEditAt(index);
            screenshot = !draft && history.kindAt(index) === "Screenshot";
            popup(pane, Math.max(0, pane.width - width - 20), 130);
        }
        function act(action) { history.action(row, action, key); }
        MenuItem { text: actions.draft ? "Resume" : "Open in editor"; visible: actions.canEdit; height: visible ? implicitHeight : 0; onTriggered: actions.act("edit") }
        MenuItem { text: "Resume draft"; visible: !actions.draft && actions.hasDraft; height: visible ? implicitHeight : 0; onTriggered: actions.act("resume") }
        MenuItem { text: "Copy again"; enabled: !actions.draft; onTriggered: actions.act("copy") }
        MenuItem { text: "Pin to screen"; visible: actions.screenshot; height: visible ? implicitHeight : 0; onTriggered: actions.act("pin") }
        MenuItem { text: "Open externally"; enabled: !actions.draft; onTriggered: actions.act("external") }
        MenuItem { text: "Reveal in folder"; enabled: !actions.draft; onTriggered: actions.act("reveal") }
        MenuItem { text: actions.draft ? "Delete draft…" : "Move to Trash…"; onTriggered: pane.confirmDelete(actions.row, actions.key, actions.path, actions.draft) }
        onClosed: list.forceActiveFocus()
    }
    ConfirmDialog {
        id: confirmation
        property int row: -1
        property string key: ""
        property bool isDraft: false
        title: isDraft ? "Delete draft?" : "Move to Trash?"
        confirmText: isDraft ? "Delete draft" : "Move to Trash"
        onConfirmed: { history.action(row, isDraft ? "delete-draft" : "trash", key); list.forceActiveFocus(); }
        onClosed: list.forceActiveFocus()
    }
}
