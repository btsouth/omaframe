import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import QtQuick.Effects
import QtMultimedia

// The clip editor: one stage, one transport row, and one timeline where the
// filmstrip, trim handles, removed parts and playhead live together.
// Clicking the filmstrip moves the playhead. Dragging across it selects a
// part, which can then be removed. While paused, G and R draw a blur or a
// redaction over the video, and A, B, T and N an arrow, a box, a label or a
// numbered step. Nothing here changes the source file.
Item {
    id: pane
    signal aiExportRequested()
    property bool shortcutsAllowed: true
    property bool savedCurrent: false
    property bool muted: false
    readonly property bool compact: height < 440
    property real clipStart: 0
    property real clipEnd: 0
    property var cuts: []
    property var undoStack: []
    property var redoStack: []
    property bool hasSelection: false
    property real selStart: 0
    property real selEnd: 0
    property int selectedCut: -1
    property string notice: ""
    // Taken when a trim handle is grabbed; pushed on the first real change.
    property var pendingUndo: null
    // Opening restores backend state before loaded, even after busy clears.
    // Keep draft writes stopped until the pane has copied the whole edit.
    property bool loadingEditState: true
    property bool editStateInitialized: false
    readonly property bool loaded: video.source.toString().length > 0
    // Giving a player the source it already has stops it, and video's
    // changed signal covers much more than its sources. These notify only
    // when the source itself changes.
    readonly property url playerSource: video.playbackSource
    onPlayerSourceChanged: {
        if (!loadingEditState && editStateInitialized && loaded) {
            player.resumeAfterReload = playing;
            if (head > 0)
                heldPosition = Math.round(head * 1000);
        } else {
            player.resumeAfterReload = false;
        }
    }
    readonly property url cameraPlayerSource: video.cameraSource
    readonly property bool editable: loaded && !video.busy && !loadingEditState
    readonly property bool playing: player.playbackState === MediaPlayer.PlayingState
    readonly property string cutsJson: JSON.stringify(cuts.map(c => [c.start.toFixed(3), c.end.toFixed(3)]))
    readonly property string frameJson: JSON.stringify([video.frameEnabled, video.frameStyle, video.frameAspect, video.framePadding.toFixed(3), video.maxOutputHeight, video.targetSizeMb, video.voiceBalance.toFixed(2), video.backdropIdentity])
    readonly property string marksJson: JSON.stringify(video.marks.annotations) + "," + JSON.stringify(video.marks.cropBounds) + "," + JSON.stringify(video.cameraLayout) + "," + frameJson
    readonly property string signature: "[" + JSON.stringify(clipStart.toFixed(3)) + "," + JSON.stringify(clipEnd.toFixed(3)) + "," + (muted ? "true" : "false") + "," + cutsJson + "," + marksJson + "]"
    // The mark tool: select, blur, redact, arrow, box, text or step.
    property string tool: "select"
    readonly property bool typing: markCanvas.typing || startField.activeFocus || endField.activeFocus
        || markStartField.activeFocus || markEndField.activeFocus || partStartField.activeFocus || partEndField.activeFocus
    readonly property var selectedMark: video.marks.selectedAnnotation
    readonly property bool markSelected: selectedMark.type !== undefined
    readonly property bool hasMarks: video.marks.annotations.length > 0
    // What the bar above the timeline describes.
    readonly property string barMode: markSelected ? "mark" : tool !== "select" ? "tool" : hasSelection ? "part" : selectedCut >= 0 ? "cut" : "none"
    // Set while undo or redo replays a mark change, so it is not recorded again.
    property bool replaying: false
    readonly property real outputDuration: {
        let remaining = clipEnd - clipStart;
        for (const cut of cuts)
            remaining -= Math.max(0, Math.min(clipEnd, cut.end) - Math.max(clipStart, cut.start));
        return Math.max(0, remaining);
    }
    // The playhead in seconds, advanced every frame between the player's
    // coarser position updates so it glides instead of stepping.
    property real head: 0
    property real anchorTime: 0
    property real anchorClock: 0

    function time(seconds) {
        let n = Math.round(Math.max(0, seconds) * 10) / 10;
        return Math.floor(n / 60).toString().padStart(2, "0") + ":" + (n % 60).toFixed(1).padStart(4, "0");
    }
    function pause() {
        player.pause();
    }
    // Where the editor last put the player, in milliseconds. Qt 6.12 reports
    // a late position of 0 just after a video loads, which would undo a seek
    // made in that moment, so the player is sent back here instead.
    property real heldPosition: -1
    function place(ms) {
        heldPosition = ms;
        player.position = ms;
    }
    function restoreHeld() {
        if (player.playbackState === MediaPlayer.PlayingState || player.position !== 0 || heldPosition <= 0)
            return false;
        player.position = heldPosition;
        return true;
    }
    function seek(seconds) {
        let target = Math.max(0, Math.min(video.duration, seconds));
        for (const cut of cuts) {
            if (target >= cut.start && target < cut.end) {
                target = cut.end;
                break;
            }
        }
        place(Math.min(video.duration, target) * 1000);
    }
    function togglePlay() {
        if (!editable)
            return;
        if (playing)
            player.pause();
        else {
            if (player.position < clipStart * 1000 || player.position >= clipEnd * 1000)
                player.position = clipStart * 1000;
            player.play();
        }
    }
    // Every change to the edit (trim, removed parts, sound, frame) can be undone.
    function snapshot() {
        return {
            clipStart: clipStart,
            clipEnd: clipEnd,
            muted: muted,
            cuts: cuts.slice(),
            cameraLayout: Object.assign({}, video.cameraLayout),
            frameEnabled: video.frameEnabled,
            frameStyle: video.frameStyle,
            frameAspect: video.frameAspect,
            framePadding: video.framePadding,
            voiceBalance: video.voiceBalance
        };
    }
    function syncDraft() {
        if (editable && clipEnd - clipStart >= 0.1)
            video.setEditState(Object.assign(snapshot(), { signature: signature }));
    }
    onSignatureChanged: syncDraft()
    function loadEditState() {
        loadingEditState = true;
        markLane.cancel();
        pendingUndo = null;
        const state = video.editState;
        clipStart = state.clipStart || 0;
        clipEnd = state.clipEnd || video.duration;
        muted = state.muted || false;
        cuts = state.cuts || [];
        player.pause();
        place(clipStart * 1000);
        head = clipStart;
        undoStack = [];
        redoStack = [];
        tool = "select";
        clearSelection();
        editStateInitialized = true;
        loadingEditState = false;
        syncDraft();
    }
    Component.onCompleted: {
        if (loaded && !video.busy) loadEditState();
        else if (!video.busy) loadingEditState = false;
    }
    function changeCamera(layout) {
        if (Object.keys(layout).every(key => video.cameraLayout[key] === layout[key]))
            return;
        pushUndo();
        video.setCameraLayout(Object.assign({}, video.cameraLayout, layout));
    }
    function pushUndo() {
        undoStack = undoStack.concat([snapshot()]);
        redoStack = [];
    }
    function restore(state) {
        clipStart = state.clipStart;
        clipEnd = state.clipEnd;
        muted = state.muted;
        cuts = state.cuts;
        if (state.cameraLayout) video.setCameraLayout(state.cameraLayout);
        if (state.frameStyle !== undefined) video.frameStyle = state.frameStyle;
        if (state.frameEnabled !== undefined) video.frameEnabled = state.frameEnabled;
        if (state.frameAspect !== undefined) video.frameAspect = state.frameAspect;
        if (state.framePadding !== undefined) video.framePadding = state.framePadding;
        if (state.voiceBalance !== undefined) video.voiceBalance = state.voiceBalance;
        clearSelection();
    }
    // Marks keep their own history. Their place in the order is recorded
    // here as a "marks" entry, so one Ctrl+Z steps back through both.
    function undo() {
        if (undoStack.length === 0)
            return;
        const last = undoStack[undoStack.length - 1];
        if (last === "marks") {
            redoStack = redoStack.concat(["marks"]);
            replaying = true;
            video.marks.undo();
            replaying = false;
        } else {
            redoStack = redoStack.concat([snapshot()]);
            restore(last);
        }
        undoStack = undoStack.slice(0, -1);
    }
    function redo() {
        if (redoStack.length === 0)
            return;
        const next = redoStack[redoStack.length - 1];
        if (next === "marks") {
            undoStack = undoStack.concat(["marks"]);
            replaying = true;
            video.marks.redo();
            replaying = false;
        } else {
            undoStack = undoStack.concat([snapshot()]);
            restore(next);
        }
        redoStack = redoStack.slice(0, -1);
    }
    function closeStylePanel() { videoStyle.close(); }
    function commitText() {
        markCanvas.commitText();
    }
    // Whether a mark is on at the playhead. One that runs to the end of the
    // clip is still on at its last frame.
    function shows(start, end) {
        return head >= start && (head < end || end >= video.duration);
    }
    function markName(type) {
        return ({ redact: "Redaction", blur: "Blur", arrow: "Arrow", box: "Box", text: "Label", step: "Step", spotlight: "Spotlight", zoom: "Zoom" })[type] || "Mark";
    }
    function useTool(key) {
        if (!editable)
            return;
        player.pause();
        clearSelection();
        video.marks.clearSelection();
        tool = key;
    }
    // Esc steps back one layer: a drag, the selected mark, the mark tool,
    // then the selected part of the timeline.
    property bool framePanelOpen: false
    function stepBack() {
        if (markLane.dragging) markLane.cancel();
        else if (markCanvas.dragging) markCanvas.cancelDrag();
        else if (markSelected) video.marks.clearSelection();
        else if (tool !== "select") tool = "select";
        else if (hasSelection || selectedCut >= 0) clearSelection();
        else if (framePanelOpen) framePanelOpen = false;
    }
    function deleteSelected() {
        if (markSelected) video.marks.deleteSelected();
        else removeSelection();
    }
    // With a mark selected, I and O set when it shows instead of trimming.
    function setIn() {
        if (markSelected) video.marks.setSelectedTimes(head, selectedMark.end);
        else setStart(player.position / 1000, true);
    }
    function setOut() {
        if (markSelected) video.marks.setSelectedTimes(selectedMark.start, head);
        else setEnd(player.position / 1000, true);
    }
    function selectMark(index, start, end) {
        player.pause();
        if (!shows(start, end))
            seek(start);
        video.marks.select(index);
    }
    function takePendingUndo() {
        if (!pendingUndo)
            return;
        undoStack = undoStack.concat([pendingUndo]);
        redoStack = [];
        pendingUndo = null;
    }
    function setStart(seconds, record) {
        const next = Math.max(0, Math.min(clipEnd - 0.1, seconds));
        if (Math.abs(next - clipStart) < 0.0005)
            return;
        if (record)
            pushUndo();
        else
            takePendingUndo();
        player.pause();
        clipStart = next;
        seek(clipStart);
    }
    function setEnd(seconds, record) {
        const next = Math.min(video.duration, Math.max(clipStart + 0.1, seconds));
        if (Math.abs(next - clipEnd) < 0.0005)
            return;
        if (record)
            pushUndo();
        else
            takePendingUndo();
        player.pause();
        clipEnd = next;
        seek(Math.max(clipStart, clipEnd - 0.1));
    }
    function toggleSound() {
        pushUndo();
        muted = !muted;
    }
    function nudge(seconds) {
        player.pause();
        seek(player.position / 1000 + seconds);
    }
    function clearSelection() {
        hasSelection = false;
        selectedCut = -1;
        notice = "";
    }
    function select(from, to) {
        video.marks.clearSelection();
        selStart = Math.max(clipStart, Math.min(from, to));
        selEnd = Math.min(clipEnd, Math.max(from, to));
        hasSelection = selEnd - selStart >= 0.1;
        selectedCut = -1;
        notice = "";
    }
    function setSelectionStart(seconds) {
        select(Math.min(seconds, selEnd - 0.1), selEnd);
    }
    function setSelectionEnd(seconds) {
        select(selStart, Math.max(seconds, selStart + 0.1));
    }
    // Removed parts are merged when they touch, so the list stays simple.
    function withCut(list, start, end) {
        let merged = { start: start, end: end };
        const kept = [];
        for (const cut of list) {
            if (cut.end < merged.start - 0.0005 || cut.start > merged.end + 0.0005)
                kept.push(cut);
            else
                merged = { start: Math.min(cut.start, merged.start), end: Math.max(cut.end, merged.end) };
        }
        kept.push(merged);
        kept.sort((a, b) => a.start - b.start);
        return kept;
    }
    function keptAfter(list) {
        let remaining = clipEnd - clipStart;
        for (const cut of list)
            remaining -= Math.max(0, Math.min(clipEnd, cut.end) - Math.max(clipStart, cut.start));
        return remaining;
    }
    function removeSelection() {
        if (!editable || !hasSelection)
            return;
        const updated = withCut(cuts, selStart, selEnd);
        if (keptAfter(updated) + 0.000001 < 0.1) {
            notice = "Keep at least 0.1 seconds of the clip.";
            return;
        }
        pushUndo();
        cuts = updated;
        const end = selEnd;
        clearSelection();
        seek(end);
    }
    function selectCut(index) {
        video.marks.clearSelection();
        hasSelection = false;
        selectedCut = index;
        notice = "";
        player.pause();
        seek(Math.max(clipStart, cuts[index].start - 0.05));
    }
    function restoreCut(index) {
        if (index < 0 || index >= cuts.length)
            return;
        pushUndo();
        const updated = cuts.slice();
        updated.splice(index, 1);
        cuts = updated;
        clearSelection();
    }
    function setCutTimes(index, start, end) {
        if (index < 0 || index >= cuts.length)
            return;
        start = Math.max(clipStart, Math.min(start, end - 0.1));
        end = Math.min(clipEnd, Math.max(end, start + 0.1));
        const others = cuts.slice();
        others.splice(index, 1);
        const updated = withCut(others, start, end);
        if (keptAfter(updated) + 0.000001 < 0.1) {
            notice = "Keep at least 0.1 seconds of the clip.";
            return;
        }
        pushUndo();
        cuts = updated;
        for (let i = 0; i < cuts.length; ++i)
            if (cuts[i].start <= start + 0.0005 && cuts[i].end >= end - 0.0005)
                selectedCut = i;
    }
    function cutAt(seconds) {
        for (let i = 0; i < cuts.length; ++i)
            if (seconds >= cuts[i].start && seconds <= cuts[i].end)
                return i;
        return -1;
    }
    function skipRemoved(seconds) {
        for (const cut of cuts) {
            if (seconds >= cut.start && seconds < cut.end) {
                player.position = cut.end * 1000;
                head = cut.end;
                anchorTime = cut.end;
                anchorClock = Date.now();
                return true;
            }
        }
        return false;
    }

    onVisibleChanged: if (!visible) { player.pause(); markLane.cancel(); videoStyle.close(); }
    onMarkSelectedChanged: if (markSelected) {
        hasSelection = false;
        selectedCut = -1;
        notice = "";
    }
    // A mark whose outline is hidden lets go of the keys: while playing, or
    // once the playhead leaves its time, I, O, Delete and the arrows are
    // back on the clip.
    onPlayingChanged: if (playing) {
        tool = "select";
        markCanvas.commitText();
        video.marks.clearSelection();
    }
    // A twentieth of a second of slack: a seek can land a frame early.
    onHeadChanged: if (!markLane.dragging && markSelected && (head < selectedMark.start - 0.05 || (head > selectedMark.end + 0.05 && selectedMark.end < video.duration)))
        video.marks.clearSelection()
    Binding { target: video.marks; property: "playhead"; value: pane.head }
    Connections {
        target: video.marks
        function onEdited(modified) {
            if (modified && !pane.replaying) {
                // The marks keep their last 100 steps. Past that, drop the
                // oldest entry here too so every Ctrl+Z still undoes one.
                const stack = pane.undoStack.concat(["marks"]);
                if (stack.filter(entry => entry === "marks").length > 100)
                    stack.splice(stack.indexOf("marks"), 1);
                pane.undoStack = stack;
                pane.redoStack = [];
            }
        }
    }
    MediaPlayer {
        id: player
        objectName: "videoPlayer"
        property bool resumeAfterReload: false
        source: pane.playerSource
        videoOutput: output
        audioOutput: AudioOutput {
            muted: pane.muted
        }
        // A stopped player draws nothing. Pausing it where the editor put it
        // shows that frame until playback starts.
        onMediaStatusChanged: {
            if (mediaStatus === MediaPlayer.LoadedMedia && playbackState === MediaPlayer.StoppedState) {
                const target = Math.max(0, pane.heldPosition);
                if (resumeAfterReload) {
                    resumeAfterReload = false;
                    position = target;
                    play();
                } else {
                    pause();
                    // Qt 6 FFmpeg backend can leave VideoOutput blank if position
                    // stays at 0 across a source swap (e.g. dual-audio proxy load);
                    // nudging ensures the paused frame decodes immediately.
                    position = target > 0 ? target : 1;
                    if (target === 0)
                        Qt.callLater(function() {
                            if (player.playbackState === MediaPlayer.PausedState && pane.heldPosition <= 0)
                                player.position = 0;
                        });
                }
            }
        }
        onPositionChanged: function() {
            if (pane.restoreHeld())
                return;
            if (playbackState === MediaPlayer.PlayingState && pane.skipRemoved(position / 1000))
                return;
            if (playbackState === MediaPlayer.PlayingState && position >= pane.clipEnd * 1000) {
                pause();
                pane.place(pane.clipStart * 1000);
            }
            pane.anchorTime = position / 1000;
            pane.anchorClock = Date.now();
            if (playbackState !== MediaPlayer.PlayingState)
                pane.head = pane.anchorTime;
        }
        onPlaybackStateChanged: {
            // Playing moves on from wherever the editor last put it.
            if (playbackState === MediaPlayer.PlayingState)
                pane.heldPosition = -1;
            else if (pane.restoreHeld())
                return;
            pane.anchorTime = position / 1000;
            pane.anchorClock = Date.now();
            pane.head = pane.anchorTime;
        }
    }
    FrameAnimation {
        running: pane.playing && pane.visible
        onTriggered: {
            const next = Math.min(pane.clipEnd, pane.anchorTime + (Date.now() - pane.anchorClock) / 1000);
            if (!pane.skipRemoved(next))
                pane.head = next;
        }
    }
    Connections {
        target: video
        function onOpening() {
            pane.loadingEditState = true;
            pane.framePanelOpen = false;
            markLane.cancel();
            pane.pendingUndo = null;
        }
        function onLoaded() { pane.loadEditState(); }
        function onChanged() {
            // A failed open has no loaded signal. Defer until backend work
            // returns so intermediate restoration notifications cannot unlock
            // draft writes. A successful loaded signal already clears the guard.
            if (pane.loadingEditState && !video.busy)
                Qt.callLater(function() {
                    if (pane.loadingEditState && !video.busy) {
                        if (!pane.editStateInitialized && pane.loaded)
                            pane.loadEditState();
                        else
                            pane.loadingEditState = false;
                    }
                });
        }
        function onSilencesSuggested(ranges) {
            if (!ranges || ranges.length === 0)
                return;
            if (!pane.editable) {
                pane.pendingSilences = ranges;
                return;
            }
            pane.applySuggestedSilences(ranges);
        }
    }
    property var pendingSilences: null
    onEditableChanged: if (editable && pendingSilences) {
        const pending = pendingSilences;
        pendingSilences = null;
        applySuggestedSilences(pending);
    }
    function applySuggestedSilences(ranges) {
        let updated = pane.cuts.slice();
        let addedAny = false;
        for (const r of ranges) {
            const s = Math.max(pane.clipStart, r.start);
            const e = Math.min(pane.clipEnd, r.end);
            if (e - s >= 0.1) {
                const candidate = withCut(updated, s, e);
                if (candidate.length <= 1000 && keptAfter(candidate) + 0.000001 >= 0.1) {
                    updated = candidate;
                    addedAny = true;
                }
            }
        }
        if (!addedAny)
            return;
        pane.pause();
        pane.pushUndo();
        pane.cuts = updated;
        pane.clearSelection();
    }

    readonly property bool popupOpen: cameraMenu.opened || videoStyle.opened || soundMenu.opened || frameAspectChoice.popup.visible || frameResChoice.popup.visible || frameSizeChoice.popup.visible
    readonly property bool keys: visible && editable && shortcutsAllowed && !typing && !popupOpen && !markCanvas.dragging && !markLane.dragging
    Shortcut { sequence: "Space"; enabled: pane.keys; onActivated: pane.togglePlay() }
    Shortcut { sequence: "F"; enabled: pane.keys; onActivated: pane.framePanelOpen = !pane.framePanelOpen }
    Repeater {
        model: 9
        Item {
            required property int index
            Shortcut {
                sequence: String(index + 1)
                enabled: pane.keys
                onActivated: { pane.pushUndo(); video.frameStyle = index; }
            }
        }
    }
    Shortcut { sequence: "I"; enabled: pane.keys; onActivated: pane.setIn() }
    Shortcut { sequence: "O"; enabled: pane.keys; onActivated: pane.setOut() }
    Shortcut { sequence: "Escape"; enabled: (pane.keys || markCanvas.dragging || markLane.dragging) && (pane.barMode !== "none" || pane.framePanelOpen || markCanvas.dragging || markLane.dragging); onActivated: pane.stepBack() }
    Shortcut { sequences: ["Delete", "Backspace"]; enabled: pane.keys && (pane.hasSelection || pane.markSelected); onActivated: pane.deleteSelected() }
    Shortcut { sequence: "C"; enabled: pane.keys; onActivated: pane.useTool("crop") }
    Shortcut { sequence: "Z"; enabled: pane.keys; onActivated: pane.useTool("zoom") }
    Shortcut { sequence: "S"; enabled: pane.keys; onActivated: pane.useTool("spotlight") }
    Shortcut { sequence: "G"; enabled: pane.keys; onActivated: pane.useTool("blur") }
    Shortcut { sequence: "R"; enabled: pane.keys; onActivated: pane.useTool("redact") }
    Shortcut { sequence: "A"; enabled: pane.keys; onActivated: pane.useTool("arrow") }
    Shortcut { sequence: "B"; enabled: pane.keys; onActivated: pane.useTool("box") }
    Shortcut { sequence: "T"; enabled: pane.keys; onActivated: pane.useTool("text") }
    Shortcut { sequence: "N"; enabled: pane.keys; onActivated: pane.useTool("step") }
    Shortcut {
        sequence: "V"
        enabled: pane.keys
        onActivated: {
            if (pane.markSelected && pane.selectedMark.type === "zoom")
                video.marks.clearSelection();
            pane.tool = "select";
        }
    }
    // Marks only: copies stay inside Omaframe, and a paste starts at the playhead.
    Shortcut { sequence: "Ctrl+C"; enabled: pane.keys && pane.markSelected; onActivated: video.marks.copySelected() }
    Shortcut { sequence: "Ctrl+X"; enabled: pane.keys && pane.markSelected; onActivated: video.marks.cutSelected() }
    Shortcut { sequence: "Ctrl+D"; enabled: pane.keys && pane.markSelected; onActivated: video.marks.duplicateSelected() }
    Shortcut { sequence: "Ctrl+V"; enabled: pane.keys && video.marks.canPaste; onActivated: { pane.pause(); pane.tool = "select"; video.marks.paste(); } }
    // Arrow keys move a selected mark, like the screenshot editor, and
    // otherwise step through time (unless the Frame padding slider is focused).
    readonly property bool arrowKeys: pane.keys && !framePaddingSlider.activeFocus
    Shortcut { sequence: "Left"; enabled: pane.arrowKeys; onActivated: pane.markSelected ? video.marks.nudgeSelected(-1, 0) : pane.nudge(-0.1) }
    Shortcut { sequence: "Right"; enabled: pane.arrowKeys; onActivated: pane.markSelected ? video.marks.nudgeSelected(1, 0) : pane.nudge(0.1) }
    Shortcut { sequence: "Shift+Left"; enabled: pane.arrowKeys; onActivated: pane.markSelected ? video.marks.nudgeSelected(-10, 0) : pane.nudge(-1) }
    Shortcut { sequence: "Shift+Right"; enabled: pane.arrowKeys; onActivated: pane.markSelected ? video.marks.nudgeSelected(10, 0) : pane.nudge(1) }
    Shortcut { sequence: "Up"; enabled: pane.arrowKeys && pane.markSelected; onActivated: video.marks.nudgeSelected(0, -1) }
    Shortcut { sequence: "Down"; enabled: pane.arrowKeys && pane.markSelected; onActivated: video.marks.nudgeSelected(0, 1) }
    Shortcut { sequence: "Shift+Up"; enabled: pane.arrowKeys && pane.markSelected; onActivated: video.marks.nudgeSelected(0, -10) }
    Shortcut { sequence: "Shift+Down"; enabled: pane.arrowKeys && pane.markSelected; onActivated: video.marks.nudgeSelected(0, 10) }
    Shortcut { sequence: "Home"; enabled: pane.arrowKeys; onActivated: { player.pause(); pane.seek(pane.clipStart); } }
    Shortcut { sequence: "End"; enabled: pane.arrowKeys; onActivated: { player.pause(); pane.seek(Math.max(pane.clipStart, pane.clipEnd - 0.1)); } }
    Shortcut { sequence: "Ctrl+Z"; enabled: pane.keys && pane.undoStack.length > 0; onActivated: pane.undo() }
    Shortcut { sequences: ["Ctrl+Shift+Z", "Ctrl+Y"]; enabled: pane.keys && pane.redoStack.length > 0; onActivated: pane.redo() }

    // Inline components do not see this file's ids; they get what they need
    // through properties.
    component Caption: Text {
        font.family: theme.fontFamily
        font.pixelSize: 10
        font.letterSpacing: 0.8
        color: theme.muted
    }
    component TimeField: TextField {
        id: field
        property string display
        property string label: "Time"
        signal committed(real seconds)
        implicitWidth: 84
        implicitHeight: 32
        text: display
        selectByMouse: true
        horizontalAlignment: TextInput.AlignHCenter
        font.family: theme.fontFamily
        font.pixelSize: 12
        color: theme.text
        selectionColor: theme.alpha(theme.accent, 0.4)
        selectedTextColor: theme.text
        padding: 6
        hoverEnabled: true
        opacity: enabled ? 1 : 0.5
        Accessible.name: label
        onActiveFocusChanged: if (activeFocus)
            selectAll()
        onAccepted: focus = false
        Keys.onEscapePressed: { text = Qt.binding(() => field.display); focus = false; }
        // Accepts "12.5", "1:04" or "01:04.2".
        onEditingFinished: {
            const m = text.trim().match(/^(?:(\d+):)?(\d+(?:\.\d*)?)$/);
            if (m)
                committed((m[1] ? Number(m[1]) * 60 : 0) + Number(m[2]));
            text = Qt.binding(() => field.display);
        }
        background: Rectangle {
            radius: theme.radius
            color: field.activeFocus ? theme.controlFill : field.hovered ? theme.hoverFill : theme.controlFill
            border.width: field.activeFocus ? 2 : 1
            border.color: field.activeFocus ? theme.focusBorder : field.hovered ? theme.hoverBorder : theme.controlBorder
        }
    }
    component TrimHandle: Rectangle {
        id: handle
        required property Item lane
        // The clip edge this handle drags, in track coordinates.
        property real edge
        property string label
        signal dragged(real edge)
        signal grabbed()
        signal released()
        signal canceled()
        height: lane.height
        y: lane.y
        radius: theme.radius
        color: grab.pressed || grab.containsMouse ? theme.mix(theme.accent, theme.text, 0.18) : theme.accent
        Accessible.role: Accessible.Slider
        Accessible.name: label
        Rectangle {
            anchors.centerIn: parent
            width: 2
            height: 18
            radius: 1
            color: theme.onAccent
            opacity: 0.8
        }
        MouseArea {
            id: grab
            objectName: "trimHandleGrab"
            property real offset: 0
            anchors.fill: parent
            anchors.leftMargin: -4
            anchors.rightMargin: -4
            hoverEnabled: true
            preventStealing: true
            cursorShape: Qt.SizeHorCursor
            onPressed: mouse => {
                offset = handle.edge - mapToItem(handle.lane, mouse.x, 0).x;
                handle.grabbed();
            }
            onPositionChanged: mouse => {
                if (pressed)
                    handle.dragged(mapToItem(handle.lane, mouse.x, 0).x + offset);
            }
            onReleased: handle.released()
            onCanceled: handle.canceled()
        }
    }
    component Divider: Rectangle {
        Layout.preferredWidth: 1
        Layout.preferredHeight: 22
        color: theme.separator
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 22
        anchors.rightMargin: 22
        anchors.topMargin: pane.compact ? 8 : 16
        anchors.bottomMargin: pane.compact ? 8 : 14
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.bottomMargin: pane.compact ? 6 : 12
            spacing: 14
            Text {
                text: pane.loaded ? video.name : "No video open"
                font.pixelSize: 14
                font.weight: Font.Medium
                color: theme.text
                elide: Text.ElideMiddle
                Layout.fillWidth: true
                Layout.minimumWidth: 0
            }
            Rectangle {
                visible: pane.savedCurrent
                implicitWidth: savedRow.implicitWidth + 18
                Layout.maximumWidth: pane.width * 0.65
                implicitHeight: 26
                radius: theme.radius
                color: theme.alpha(theme.accent, 0.14)
                border.width: 1
                border.color: theme.alpha(theme.accent, 0.5)
                RowLayout {
                    id: savedRow
                    anchors.fill: parent
                    anchors.margins: 9
                    anchors.topMargin: 6
                    anchors.bottomMargin: 6
                    spacing: 6
                    Glyph { name: "check"; ink: theme.selectedText; Layout.preferredWidth: 14; Layout.preferredHeight: 14 }
                    Text { Layout.fillWidth: true; text: "Saved " + video.savedName + (video.savedSummary.length ? " · " + video.savedSummary : ""); color: theme.selectedText; font.pixelSize: 11; elide: Text.ElideMiddle }
                }
            }
            Text {
                objectName: "cameraWarning"
                visible: video.cameraWarning.length > 0
                text: video.cameraWarning
                Layout.maximumWidth: pane.width * 0.45
                font.pixelSize: 11
                color: theme.urgent
                wrapMode: Text.Wrap
            }
            StudioButton {
                id: cameraMenuButton
                visible: video.cameraSource.toString().length > 0
                text: "Camera"; quiet: true; glyph: "record"; enabled: pane.editable
                onClicked: cameraMenu.opened ? cameraMenu.close() : cameraMenu.open()
                Popup {
                    id: cameraMenu
                    y: parent.height + 6
                    x: Math.min(0, pane.width - cameraMenuButton.x - width - 22)
                    width: 280; padding: 16; modal: true; focus: true
                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
                    background: Rectangle { color: theme.alpha(theme.background, 1); radius: theme.radius; border.width: 2; border.color: theme.frame }
                    contentItem: ColumnLayout {
                        spacing: 10
                        Text { text: "Camera overlay"; color: theme.text; font.pixelSize: 14; font.weight: Font.Medium }
                        RecordToggle {
                            Layout.fillWidth: true; text: "Show camera"; checked: video.cameraLayout.visible
                            onToggled: pane.changeCamera({ visible: checked })
                        }
                        Caption { text: "SHAPE" }
                        Choice {
                            Layout.fillWidth: true; model: ["Rectangle", "Rounded", "Squircle", "Circle"]
                            currentIndex: Math.max(0, ["rect", "rounded", "squircle", "circle"].indexOf(video.cameraLayout.shape || "rect"))
                            enabled: video.cameraLayout.visible
                            onActivated: pane.changeCamera({ shape: ["rect", "rounded", "squircle", "circle"][currentIndex] })
                        }
                        RecordToggle {
                            Layout.fillWidth: true; text: "Mirror camera"; checked: !!video.cameraLayout.mirror
                            enabled: video.cameraLayout.visible
                            onToggled: pane.changeCamera({ mirror: checked })
                        }
                        Caption { text: "SIZE" }
                        Choice {
                            Layout.fillWidth: true; model: ["Small", "Medium", "Large"]
                            currentIndex: video.cameraLayout.width <= 0.2 ? 0 : video.cameraLayout.width <= 0.3 ? 1 : 2
                            enabled: video.cameraLayout.visible
                            onActivated: pane.changeCamera({ width: [0.18, 0.24, 0.34][currentIndex] })
                        }
                        Caption { text: "MOVE TO CORNER" }
                        Choice {
                            Layout.fillWidth: true; model: ["Bottom right", "Bottom left", "Top right", "Top left"]
                            currentIndex: -1; displayText: "Choose a corner…"; enabled: video.cameraLayout.visible
                            onActivated: pane.changeCamera({
                                x: currentIndex % 2 ? 0.02 : 0.98 - video.cameraBounds.width,
                                y: currentIndex < 2 ? 0.98 - video.cameraBounds.height : 0.02
                            })
                        }
                        Text { Layout.fillWidth: true; text: "Pause playback, then drag the camera to move it. Changes can be undone."; color: theme.muted; font.pixelSize: 11; wrapMode: Text.Wrap }
                    }
                }
            }
            Text {
                visible: pane.loaded && !pane.savedCurrent
                Layout.maximumWidth: pane.width * 0.45
                elide: Text.ElideMiddle
                text: [video.marks.hasCrop ? video.outputSize.width + " × " + video.outputSize.height : video.dimensions, pane.time(video.duration), video.audioTracks === 0 ? "No sound" : video.audioTracks === 1 ? "Sound" : video.audioTracks + " sound tracks"].join("   ·   ")
                font.pixelSize: 11
                color: theme.muted
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12

        Rectangle {
            id: stage
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: theme.radius
            color: theme.well
            clip: true
            readonly property rect crop: pane.tool === "crop" ? Qt.rect(0, 0, 1, 1) : video.cropBounds
            readonly property bool showFrame: video.frameActive && pane.tool !== "crop"
            readonly property real aspect: showFrame
                ? video.framedCanvasSize.width / Math.max(1, video.framedCanvasSize.height)
                : video.frameSize.width * crop.width / Math.max(1, video.frameSize.height * crop.height)
            Item {
                id: canvasBox
                z: 1
                width: Math.min(stage.width, stage.height * stage.aspect)
                height: width / Math.max(0.01, stage.aspect)
                anchors.centerIn: parent
                clip: true
                Item {
                    id: viewport
                    z: 1
                    x: stage.showFrame ? video.framedCardRect.x * canvasBox.width : 0
                    y: stage.showFrame ? video.framedCardRect.y * canvasBox.height : 0
                    width: stage.showFrame ? video.framedCardRect.width * canvasBox.width : canvasBox.width
                    height: stage.showFrame ? video.framedCardRect.height * canvasBox.height : canvasBox.height
                    readonly property bool editingZoom: pane.tool === "crop" || pane.tool === "zoom" || (pane.markSelected && pane.selectedMark.type === "zoom")
                    readonly property rect zoomRect: {
                        void(video.marks.annotations);
                        void(video.cropBounds);
                        return editingZoom ? Qt.rect(0, 0, 1, 1) : video.zoomViewportAt(pane.head);
                    }
                    readonly property real effCropX: stage.crop.x + zoomRect.x * stage.crop.width
                    readonly property real effCropY: stage.crop.y + zoomRect.y * stage.crop.height
                    readonly property real effCropW: Math.max(0.0001, zoomRect.width * stage.crop.width)
                    readonly property real effCropH: Math.max(0.0001, zoomRect.height * stage.crop.height)
                    clip: true
                    VideoOutput {
                        id: output
                        x: -viewport.effCropX * width
                        y: -viewport.effCropY * height
                        width: viewport.width / viewport.effCropW
                        height: viewport.height / viewport.effCropH
                        fillMode: VideoOutput.Stretch
                    }
                }
                Image {
                    id: frameOverlayImage
                    z: 3
                    anchors.fill: parent
                    visible: stage.showFrame && pane.loaded
                    source: visible ? ("image://videomarks/frame-overlay?" + video.frameRevision) : ""
                    fillMode: Image.Stretch
                    cache: false
                    smooth: true
                }
            }
            MouseArea {
                id: stageMouse
                anchors.fill: parent
                enabled: pane.editable
                hoverEnabled: true
                cursorShape: pane.editable ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: pane.togglePlay()
            }
            // The picture itself, inside the letterbox. Marks are placed in it.
            Item {
                id: picture
                parent: viewport
                x: output.x
                y: output.y
                width: output.width
                height: output.height
                visible: pane.loaded
                // What the saved video will show: blur and redactions while
                // they are on at the playhead.
                Repeater {
                    model: video.marks.annotations
                    Item {
                        id: preview
                        required property var modelData
                        x: modelData.x1 * picture.width
                        y: modelData.y1 * picture.height
                        width: Math.max(1, (modelData.x2 - modelData.x1) * picture.width)
                        height: Math.max(1, (modelData.y2 - modelData.y1) * picture.height)
                        visible: pane.shows(modelData.start, modelData.end)
                        Rectangle {
                            anchors.fill: parent
                            visible: preview.modelData.type === "redact"
                            color: "#151a20"
                        }
                        Rectangle {
                            anchors.fill: parent
                            visible: preview.modelData.type === "zoom" && viewport.editingZoom
                            color: theme.alpha(theme.accent, 0.12)
                            border.width: 2
                            border.color: theme.accent
                        }
                        Loader {
                            anchors.fill: parent
                            active: preview.modelData.type === "blur" && preview.visible
                            sourceComponent: Item {
                                ShaderEffectSource {
                                    id: area
                                    anchors.fill: parent
                                    visible: false
                                    live: true
                                    sourceItem: output
                                    sourceRect: Qt.rect(preview.x, preview.y, preview.width, preview.height)
                                }
                                MultiEffect {
                                    anchors.fill: parent
                                    source: area
                                    autoPaddingEnabled: false
                                    blurEnabled: true
                                    blurMax: 64
                                    blur: 1
                                }
                            }
                        }
                    }
                }
                // Arrows, boxes, labels and steps, drawn by the same renderer
                // as the saved video.
                Repeater {
                    model: video.overlays
                    Image {
                        required property var modelData
                        x: modelData.x * picture.width
                        y: modelData.y * picture.height
                        width: modelData.w * picture.width
                        height: modelData.h * picture.height
                        visible: pane.shows(modelData.start, modelData.end)
                        source: modelData.source
                        cache: false
                        smooth: true
                        mipmap: true
                    }
                }
                MarkCanvas {
                    id: markCanvas
                    objectName: "videoMarkCanvas"
                    parent: viewport
                    x: -viewport.zoomRect.x * width
                    y: -viewport.zoomRect.y * height
                    width: viewport.width / Math.max(0.0001, viewport.zoomRect.width)
                    height: viewport.height / Math.max(0.0001, viewport.zoomRect.height)
                    feedbackViewport: Qt.rect(viewport.zoomRect.x * width,
                                              viewport.zoomRect.y * height,
                                              viewport.zoomRect.width * width,
                                              viewport.zoomRect.height * height)
                    skipZoomMarks: !viewport.editingZoom
                    visible: pane.editable && !pane.playing
                    doc: video.marks
                    tool: pane.tool
                    locked: video.busy
                    workingSize: pane.tool === "crop" ? video.frameSize : video.outputSize
                    sourceSize: video.frameSize
                    time: pane.head
                    duration: video.duration
                    onToolRequested: key => pane.tool = key
                    onEmptyClicked: hadSelection => { if (!hadSelection) pane.togglePlay(); }
                }
            }
            Item {
                id: cameraOverlay
                parent: canvasBox
                z: 4
                x: video.cameraBounds.x * canvasBox.width
                y: video.cameraBounds.y * canvasBox.height
                width: video.cameraBounds.width * canvasBox.width
                height: video.cameraBounds.height * canvasBox.height
                visible: video.cameraSource.toString().length > 0 && video.cameraLayout.visible && pane.head < video.cameraDuration && pane.tool !== "crop"
                readonly property string shape: video.cameraLayout.shape || "rect"
                readonly property real cornerRadius: shape === "circle" ? Math.min(width, height) / 2
                    : shape === "squircle" ? Math.min(width, height) * 0.28
                    : shape === "rounded" ? Math.min(width, height) * 0.14 : 0
                clip: true
                MediaPlayer {
                    id: cameraPlayer
                    source: pane.cameraPlayerSource
                    videoOutput: cameraOutput
                    onMediaStatusChanged: if (mediaStatus === MediaPlayer.LoadedMedia) position = player.position
                }
                Item {
                    id: cameraSourceItem
                    anchors.fill: parent
                    visible: cameraOverlay.shape === "rect"
                    layer.enabled: cameraOverlay.shape !== "rect"
                    layer.smooth: true
                    VideoOutput {
                        id: cameraOutput
                        anchors.fill: parent
                        fillMode: (cameraOverlay.shape === "circle" || cameraOverlay.shape === "squircle")
                            ? VideoOutput.PreserveAspectCrop : VideoOutput.Stretch
                        transform: Scale {
                            origin.x: cameraOutput.width / 2
                            xScale: video.cameraLayout.mirror ? -1 : 1
                        }
                    }
                }
                Item {
                    id: cameraMaskItem
                    anchors.fill: parent
                    visible: false
                    layer.enabled: cameraOverlay.shape !== "rect"
                    layer.smooth: true
                    Rectangle {
                        anchors.fill: parent
                        radius: cameraOverlay.cornerRadius
                        color: "white"
                    }
                }
                MultiEffect {
                    anchors.fill: parent
                    visible: cameraOverlay.shape !== "rect"
                    source: cameraSourceItem
                    maskEnabled: true
                    maskSource: cameraMaskItem
                }
                Connections {
                    target: player
                    function onPositionChanged() {
                        if (!pane.playing || Math.abs(cameraPlayer.position - player.position) > 150)
                            cameraPlayer.position = player.position;
                    }
                    function onPlaybackStateChanged() {
                        cameraPlayer.position = player.position;
                        if (pane.playing) cameraPlayer.play(); else cameraPlayer.pause();
                    }
                }
                Rectangle {
                    anchors.fill: parent
                    radius: cameraOverlay.cornerRadius
                    color: "transparent"
                    border.width: cameraDrag.containsMouse ? 2 : (cameraOverlay.shape !== "rect" ? 2 : 0)
                    border.color: cameraDrag.containsMouse ? theme.accent : Qt.rgba(1, 1, 1, 0.55)
                }
                MouseArea {
                    id: cameraDrag
                    anchors.fill: parent
                    enabled: pane.editable && !pane.playing
                    hoverEnabled: true
                    cursorShape: Qt.SizeAllCursor
                    property real startX
                    property real startY
                    property real layoutX
                    property real layoutY
                    property bool moved: false
                    onPressed: mouse => {
                        moved = false;
                        const point = mapToItem(canvasBox, mouse.x, mouse.y);
                        startX = point.x; startY = point.y;
                        layoutX = video.cameraBounds.x; layoutY = video.cameraBounds.y;
                    }
                    onPositionChanged: mouse => {
                        if (!pressed) return;
                        const point = mapToItem(canvasBox, mouse.x, mouse.y);
                        if (!moved) {
                            if (Math.hypot(point.x - startX, point.y - startY) < 3) return;
                            pane.pushUndo();
                            moved = true;
                        }
                        video.setCameraLayout(Object.assign({}, video.cameraLayout, {
                            x: layoutX + (point.x - startX) / canvasBox.width,
                            y: layoutY + (point.y - startY) / canvasBox.height
                        }));
                    }
                }
            }
            Rectangle {
                anchors.centerIn: parent
                width: 64
                z: 3
                height: 64
                radius: theme.radius > 0 ? 32 : 0
                color: theme.alpha(theme.background, 0.78)
                border.width: 1
                border.color: theme.alpha(theme.text, 0.14)
                opacity: pane.editable && !pane.playing && pane.tool === "select" && !markCanvas.dragging && (stageMouse.containsMouse || markCanvas.hovered) ? 1 : 0
                visible: opacity > 0
                Behavior on opacity {
                    NumberAnimation { duration: 140 }
                }
                Glyph {
                    anchors.centerIn: parent
                    anchors.horizontalCenterOffset: 2
                    name: "play"
                    width: 26
                    height: 26
                    ink: theme.text
                }
            }
            Column {
                anchors.centerIn: parent
                visible: !pane.loaded
                spacing: 8
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: video.busy ? "Opening your video…" : "Open a video to edit it."
                    color: theme.text
                    font.pixelSize: 15
                }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "MP4 · WebM · MOV · MKV · M4V · AVI"
                    color: theme.faint
                    font.pixelSize: 11
                }
            }
            Rectangle {
                visible: player.error !== MediaPlayer.NoError
                z: 5
                anchors.centerIn: parent
                width: parent.width - 80
                height: Math.min(stage.height - 24, playbackError.implicitHeight + 30)
                radius: theme.radius
                color: theme.alpha(theme.urgent, 0.1)
                border.width: 1
                border.color: theme.alpha(theme.urgent, 0.4)
                Text {
                    id: playbackError
                    anchors.fill: parent
                    anchors.margins: 15
                    text: "Playback unavailable: " + player.errorString
                    color: theme.urgent
                    wrapMode: Text.Wrap
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                    font.pixelSize: 12
                }
            }
            Rectangle {
                anchors.fill: parent
                z: 10
                visible: video.exporting
                color: theme.alpha(theme.background, 0.82)
                MouseArea {
                    anchors.fill: parent
                }
                ColumnLayout {
                    anchors.centerIn: parent
                    width: Math.min(280, stage.width - 32)
                    spacing: pane.compact ? 8 : 14
                    Text {
                        Layout.fillWidth: true
                        text: video.status
                        color: theme.text
                        font.pixelSize: 15
                        font.weight: Font.Medium
                        wrapMode: Text.Wrap
                        horizontalAlignment: Text.AlignHCenter
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 4
                        radius: theme.radius > 0 ? 2 : 0
                        color: theme.controlBorder
                        Rectangle {
                            width: parent.width * video.progress
                            height: parent.height
                            radius: parent.radius
                            color: theme.accent
                            Behavior on width {
                                NumberAnimation { duration: 180 }
                            }
                        }
                    }
                    Text {
                        Layout.alignment: Qt.AlignHCenter
                        text: Math.round(video.progress * 100) + "%   ·   " + pane.time(pane.outputDuration) + " long"
                        color: theme.muted
                        font.pixelSize: 11
                    }
                    StudioButton {
                        Layout.alignment: Qt.AlignHCenter
                        text: "Cancel"
                        quiet: true
                        implicitHeight: 32
                        onClicked: video.cancel()
                    }
                }
            }
        }

        // Visual right-hand Frame & export side panel (matches screenshot finish rail)
        Rectangle {
            id: framePanel
            objectName: "videoFramePanel"
            visible: pane.framePanelOpen && pane.loaded
            Layout.preferredWidth: Math.min(284, Math.max(230, Math.round(pane.width * 0.27)))
            Layout.fillHeight: true
            radius: theme.radius
            color: theme.alpha(theme.background, 1)
            border.width: 1
            border.color: theme.controlBorder
            clip: true

            ScrollView {
                id: framePanelScroll
                anchors.fill: parent
                clip: true
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                enabled: pane.editable

                ColumnLayout {
                    width: framePanelScroll.availableWidth
                    spacing: 12

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 14
                        Layout.rightMargin: 10
                        Layout.topMargin: 12
                        Caption { text: "FRAME & EXPORT"; Layout.fillWidth: true }
                        StudioButton {
                            glyph: "close"
                            quiet: true
                            implicitWidth: 26
                            implicitHeight: 26
                            hint: "Close Frame panel · F or Esc"
                            onClicked: pane.framePanelOpen = false
                        }
                    }

                    GridLayout {
                        Layout.leftMargin: 12
                        Layout.rightMargin: 12
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 8
                        rowSpacing: 8
                        Repeater {
                            model: 8
                            Item {
                                id: vFinishTile
                                objectName: "videoFinishTile"
                                required property int index
                                readonly property bool chosen: video.frameActive && video.frameStyle === index
                                Layout.fillWidth: true
                                Layout.preferredHeight: 82

                                Rectangle {
                                    anchors.left: parent.left
                                    anchors.right: parent.right
                                    height: 62
                                    radius: theme.radius
                                    color: vTileMouse.containsMouse ? theme.hoverFill : theme.well
                                    border.width: vFinishTile.chosen || vFinishTile.activeFocus ? 2 : 1
                                    border.color: vFinishTile.activeFocus ? theme.focusBorder
                                        : vFinishTile.chosen ? theme.selectedText
                                        : vTileMouse.containsMouse ? theme.hoverBorder : theme.controlBorder
                                    Image {
                                        anchors.fill: parent
                                        anchors.margins: 4
                                        source: pane.loaded && video.finishThumbRevision > 0
                                            ? ("image://videomarks/vfinish" + index + "?" + video.finishThumbRevision)
                                            : ""
                                        fillMode: Image.PreserveAspectFit
                                        cache: false
                                        asynchronous: true
                                        retainWhileLoading: true
                                    }
                                    Rectangle {
                                        visible: vFinishTile.chosen
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        anchors.margins: 4
                                        width: 16
                                        height: 16
                                        radius: theme.radius
                                        color: theme.accent
                                        Glyph {
                                            anchors.centerIn: parent
                                            name: "check"
                                            width: 12
                                            height: 12
                                            ink: theme.onAccent
                                        }
                                    }
                                }
                                RowLayout {
                                    y: 66
                                    width: parent.width
                                    spacing: 4
                                    Text {
                                        text: video.frameStyles[index]
                                        color: vFinishTile.chosen ? theme.selectedText : theme.muted
                                        font.pixelSize: 11
                                        font.weight: vFinishTile.chosen ? Font.DemiBold : Font.Normal
                                        Layout.fillWidth: true
                                        elide: Text.ElideRight
                                    }
                                    Text {
                                        text: String(index + 1)
                                        color: theme.faint
                                        font.pixelSize: 10
                                    }
                                }
                                MouseArea {
                                    id: vTileMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        pane.pushUndo();
                                        video.frameStyle = index;
                                    }
                                }
                                Accessible.role: Accessible.Button
                                Accessible.name: video.frameStyles[index] + " video finish"
                                Accessible.onPressAction: { pane.pushUndo(); video.frameStyle = index; }
                                activeFocusOnTab: true
                                Keys.onReturnPressed: { pane.pushUndo(); video.frameStyle = index; }
                                Keys.onSpacePressed: { pane.pushUndo(); video.frameStyle = index; }
                            }
                        }
                    }

                    StudioButton {
                        Layout.leftMargin: 12
                        Layout.rightMargin: 12
                        Layout.fillWidth: true
                        text: "Raw · no border (9)"
                        glyph: "image"
                        selected: !video.frameActive
                        quiet: video.frameActive
                        implicitHeight: 32
                        hint: "Keep the video unframed without a border · 9"
                        onClicked: { pane.pushUndo(); video.frameEnabled = false; }
                    }

                    Rectangle { Layout.leftMargin: 12; Layout.rightMargin: 12; Layout.fillWidth: true; height: 1; color: theme.separator }

                    ColumnLayout {
                        Layout.leftMargin: 12
                        Layout.rightMargin: 12
                        Layout.fillWidth: true
                        spacing: 8
                        enabled: video.frameActive
                        opacity: enabled ? 1 : 0.45
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "Padding"; font.pixelSize: 12; color: theme.text; Layout.fillWidth: true }
                            Text { text: Math.round(video.framePadding * 100) + "%"; font.pixelSize: 11; color: theme.selectedText }
                        }
                        ThemedSlider {
                            id: framePaddingSlider
                            Layout.fillWidth: true
                            from: 0.02; to: 0.22; stepSize: 0.01
                            value: video.framePadding
                            property bool undoRecorded: false
                            onPressedChanged: if (!pressed) undoRecorded = false
                            onMoved: {
                                if (!undoRecorded) {
                                    pane.pushUndo();
                                    undoRecorded = true;
                                }
                                video.framePadding = value;
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "Canvas"; font.pixelSize: 12; color: theme.text; Layout.fillWidth: true }
                            Choice {
                                id: frameAspectChoice
                                model: ["Auto", "1:1 square", "16:9", "4:3", "9:16"]
                                currentIndex: video.frameAspect
                                implicitWidth: 120
                                implicitHeight: 30
                                font.pixelSize: 11
                                onActivated: { pane.pushUndo(); video.frameAspect = currentIndex; }
                            }
                        }
                    }

                    Rectangle { Layout.leftMargin: 12; Layout.rightMargin: 12; Layout.fillWidth: true; height: 1; color: theme.separator }

                    ColumnLayout {
                        Layout.leftMargin: 12
                        Layout.rightMargin: 12
                        Layout.fillWidth: true
                        spacing: 8
                        Caption { text: "OUTPUT SIZE & SHARING" }
                        Choice {
                            id: frameResChoice
                            Layout.fillWidth: true
                            model: ["Original resolution", "Cap at 1080p"]
                            currentIndex: video.maxOutputHeight === 1080 ? 1 : 0
                            onActivated: video.maxOutputHeight = currentIndex === 1 ? 1080 : 0
                        }
                        Choice {
                            id: frameSizeChoice
                            Layout.fillWidth: true
                            model: ["Best quality (CRF 16)", "Fit under 10 MB (Discord / GitHub)", "Fit under 25 MB (Email / X)"]
                            currentIndex: video.targetSizeMb === 10 ? 1 : video.targetSizeMb === 25 ? 2 : 0
                            onActivated: video.targetSizeMb = [0, 10, 25][currentIndex]
                        }
                        StudioButton {
                            objectName: "panelExportAiButton"
                            Layout.fillWidth: true
                            implicitHeight: 32
                            text: "Export for AI"
                            glyph: "spark"
                            quiet: false
                            enabled: !video.busy && pane.outputDuration >= 0.1
                            hint: "Save an AREC 1.4 bundle for coding agents · Ctrl+Shift+E"
                            onClicked: pane.aiExportRequested()
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6
                            StudioButton {
                                Layout.fillWidth: true
                                implicitHeight: 30
                                text: "Screenshot frame"
                                glyph: "image"
                                quiet: true
                                hint: "Open the current paused frame in the screenshot editor"
                                onClicked: { pane.pause(); video.grabFrame(pane.head); }
                            }
                            StudioButton {
                                visible: video.hasOmacut
                                implicitHeight: 30
                                text: "Omacut"
                                quiet: true
                                hint: "Open this video in Omacut"
                                onClicked: video.openInOmacut()
                            }
                        }
                    }
                    Item { Layout.preferredHeight: 8 }
                }
            }
        }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: pane.compact ? 8 : 14
            spacing: 10
            StudioButton {
                glyph: pane.playing ? "pause" : "play"
                primary: true
                implicitWidth: 40
                implicitHeight: 40
                enabled: pane.editable
                hint: (pane.playing ? "Pause" : "Play") + " · Space"
                onClicked: pane.togglePlay()
            }
            Row {
                Layout.leftMargin: 4
                spacing: 8
                Text {
                    id: clock
                    text: pane.time(pane.head)
                    color: theme.text
                    font.pixelSize: 15
                    font.weight: Font.Medium
                }
                Text {
                    anchors.baseline: clock.baseline
                    text: "/ " + pane.time(video.duration)
                    color: theme.faint
                    font.pixelSize: 12
                }
            }
            Item {
                Layout.fillWidth: true
            }
            Caption {
                text: "START"
            }
            TimeField {
                id: startField
                label: "Video start"
                display: pane.time(pane.clipStart)
                enabled: pane.editable
                onCommitted: seconds => pane.setStart(seconds, true)
                ToolTip.visible: hovered && !activeFocus
                ToolTip.delay: 600
                ToolTip.text: "Where the video begins · I sets it at the playhead"
            }
            Caption {
                Layout.leftMargin: 4
                text: "END"
            }
            TimeField {
                id: endField
                label: "Video end"
                display: pane.time(pane.clipEnd)
                enabled: pane.editable
                onCommitted: seconds => pane.setEnd(seconds, true)
                ToolTip.visible: hovered && !activeFocus
                ToolTip.delay: 600
                ToolTip.text: "Where the video ends · O sets it at the playhead"
            }
            Divider {
                Layout.leftMargin: 4
                Layout.rightMargin: 4
            }
            Caption {
                text: "LENGTH"
            }
            Text {
                text: pane.time(pane.outputDuration)
                color: theme.selectedText
                font.pixelSize: 13
                font.weight: Font.Medium
            }
            Divider {
                Layout.leftMargin: 4
                Layout.rightMargin: 2
            }
            StudioButton {
                readonly property bool silent: pane.muted || video.audioTracks === 0
                text: video.audioTracks === 0 ? "No sound" : pane.muted ? "Sound off" : "Sound on"
                glyph: silent ? "mute" : "volume"
                quiet: true
                implicitHeight: 36
                enabled: pane.editable && video.audioTracks > 0
                hint: video.audioTracks === 0 ? "This video has no audio track."
                    : pane.muted ? "The saved video will be silent. Click to keep the sound." : "Click to save the video without sound"
                onClicked: pane.toggleSound()
            }
            StudioButton {
                id: soundMenuButton
                visible: video.audioTracks > 0
                text: video.detectingSilences ? "Scanning…" : (video.hasDualAudio ? "Mix" : "Silences")
                quiet: true
                implicitHeight: 36
                enabled: pane.editable && !video.detectingSilences
                hint: video.hasDualAudio ? "Adjust voice/computer balance or suggest silence cuts" : "Find silent pauses and suggest cuts (undoable)"
                onClicked: {
                    if (video.hasDualAudio)
                        soundMenu.opened ? soundMenu.close() : soundMenu.open();
                    else
                        video.detectSilences();
                }
                Popup {
                    id: soundMenu
                    y: -height - 8
                    x: Math.min(0, parent.width - width)
                    width: 280; padding: 16; modal: true; focus: true
                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
                    background: Rectangle { color: theme.alpha(theme.background, 1); radius: theme.radius; border.width: 2; border.color: theme.frame }
                    contentItem: ColumnLayout {
                        spacing: 10
                        Text { text: "Sound balance"; color: theme.text; font.pixelSize: 14; font.weight: Font.Medium }
                        RowLayout {
                            Layout.fillWidth: true
                            Caption { text: "COMPUTER" }
                            Item { Layout.fillWidth: true }
                            Text {
                                text: Math.abs(video.voiceBalance) < 0.05 ? "Balanced" : (video.voiceBalance > 0 ? "More voice" : "More computer")
                                color: theme.selectedText; font.pixelSize: 11
                            }
                            Item { Layout.fillWidth: true }
                            Caption { text: "VOICE" }
                        }
                        ThemedSlider {
                            Layout.fillWidth: true
                            Accessible.name: "Sound balance"
                            Accessible.description: Math.abs(video.voiceBalance) < 0.05 ? "Balanced computer and voice" : (video.voiceBalance > 0 ? "More voice" : "More computer")
                            from: -1; to: 1; stepSize: 0.05
                            value: video.voiceBalance
                            property bool undoRecorded: false
                            onPressedChanged: if (!pressed) undoRecorded = false
                            onMoved: {
                                if (!undoRecorded) {
                                    pane.pushUndo();
                                    undoRecorded = true;
                                }
                                video.voiceBalance = value;
                            }
                        }
                        StudioButton {
                            Layout.fillWidth: true
                            implicitHeight: 30
                            text: video.detectingSilences ? "Scanning…" : "Suggest silence cuts"
                            glyph: "cut"
                            quiet: true
                            enabled: !video.detectingSilences
                            onClicked: { soundMenu.close(); video.detectSilences(); }
                        }
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 6
            spacing: 6
            StudioButton {
                id: framePanelButton
                objectName: "videoFrameButton"
                text: video.frameActive ? ("Frame · " + video.frameStyles[video.frameStyle]) : "Frame"
                glyph: "spark"
                selected: pane.framePanelOpen || video.frameActive
                quiet: !selected
                implicitHeight: 36
                enabled: pane.editable
                hint: "Open visual finishes, aspect ratio, and size controls · F / 1–9"
                onClicked: pane.framePanelOpen = !pane.framePanelOpen
            }
            StudioButton {
                text: "Crop"; glyph: "crop"; selected: pane.tool === "crop"; quiet: !selected
                implicitHeight: 36; enabled: pane.editable
                hint: "Drag a rectangle to keep that part of the video · C"
                onClicked: pane.tool === "crop" ? pane.tool = "select" : pane.useTool("crop")
            }
            StudioButton {
                text: "Zoom"; glyph: "zoom"; selected: pane.tool === "zoom"; quiet: !selected
                implicitHeight: 36; enabled: pane.editable
                hint: "Drag a focus area to smoothly zoom in and out · Z · I/O sets timing"
                onClicked: pane.tool === "zoom" ? pane.tool = "select" : pane.useTool("zoom")
            }
            StudioButton {
                visible: video.hasPointerTrack
                text: "Suggest zooms"; glyph: "spark"; quiet: true
                implicitHeight: 36; enabled: pane.editable
                hint: "Propose editable zoom regions from recorded pointer activity (Ctrl+Z undoes all)"
                onClicked: {
                    pane.pause();
                    const count = video.suggestZooms();
                    if (count > 0 && pane.markSelected && !pane.shows(pane.selectedMark.start, pane.selectedMark.end))
                        pane.seek(pane.selectedMark.start);
                }
            }
            StudioButton {
                text: "Spotlight"; glyph: "spotlight"; selected: pane.tool === "spotlight"; quiet: !selected
                implicitHeight: 36; enabled: pane.editable
                hint: "Drag an area to keep bright while dimming the rest · S"
                onClicked: pane.tool === "spotlight" ? pane.tool = "select" : pane.useTool("spotlight")
            }
            StudioButton {
                visible: video.marks.hasCrop
                text: "Reset crop"; quiet: true; implicitHeight: 36; enabled: pane.editable
                onClicked: video.marks.clearCrop()
            }
            StudioButton {
                text: "Blur"
                glyph: "blur"
                quiet: pane.tool !== "blur"
                selected: pane.tool === "blur"
                implicitHeight: 36
                enabled: pane.editable
                hint: "Drag to blur · G · Hold Shift for a square."
                onClicked: pane.tool === "blur" ? pane.tool = "select" : pane.useTool("blur")
            }
            StudioButton {
                text: "Redact"
                glyph: "redact"
                quiet: pane.tool !== "redact"
                selected: pane.tool === "redact"
                implicitHeight: 36
                enabled: pane.editable
                hint: "Drag to redact · R · Hold Shift for a square."
                onClicked: pane.tool === "redact" ? pane.tool = "select" : pane.useTool("redact")
            }
            Repeater {
                model: [
                    { key: "arrow", label: "Arrow", hint: "Arrow · A · Hold Shift for 45-degree angles." }, { key: "box", label: "Box", hint: "Box · B · Hold Shift for a square." },
                    { key: "text", label: "Label", hint: "Label · T" }, { key: "step", label: "Steps", hint: "Numbered step · N" }
                ]
                StudioButton {
                    required property var modelData
                    glyph: modelData.key
                    text: modelData.label
                    quiet: pane.tool !== modelData.key
                    selected: pane.tool === modelData.key
                    implicitHeight: 36
                    enabled: pane.editable
                    hint: modelData.hint
                    onClicked: pane.tool === modelData.key ? pane.tool = "select" : pane.useTool(modelData.key)
                }
            }
            Item { Layout.fillWidth: true }
        }

        // One fixed-height bar that describes the selection, so choosing a
        // part never shifts the timeline.
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: pane.compact ? 6 : 10
            Layout.preferredHeight: 36
            spacing: 8
            Text {
                visible: pane.barMode === "tool"
                Layout.fillWidth: true
                text: ({
                        crop: "Drag to crop the whole clip. Move the frame or adjust its handles. Press V to preview; Reset crop restores the full frame.",
                        zoom: "Drag over what to focus on. Press I and O to adjust timing; press V to preview the smooth zoom.",
                        spotlight: "Drag over what to keep bright while dimming the rest. Press I and O to adjust timing.",
                        blur: "Drag over what to blur. It stays blurred for the whole clip; I and O change that. Use Redact for anything private.",
                        redact: "Drag over what to cover. It is covered for the whole clip; I and O change that.",
                        arrow: "Drag from the tail to the tip. It shows from here to the end of the clip.",
                        box: "Drag to draw a box. It shows from here to the end of the clip.",
                        text: "Click to type a label. Drag sides for box size, corners for font size. It shows from here to the end.",
                        step: "Click to place the next number. It shows from here to the end of the clip."
                    })[pane.tool] || ""
                color: theme.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }
            Caption {
                visible: pane.barMode === "mark"
                text: pane.markName(pane.selectedMark.type).toUpperCase()
                color: theme.selectedText
            }
            TimeField {
                id: markStartField
                label: "Mark start"
                visible: pane.barMode === "mark"
                display: pane.time(pane.selectedMark.start || 0)
                enabled: pane.editable
                onCommitted: seconds => video.marks.setSelectedTimes(seconds, pane.selectedMark.end)
                ToolTip.visible: hovered && !activeFocus
                ToolTip.delay: 600
                ToolTip.text: "When it starts · I sets it at the playhead"
            }
            Text {
                visible: pane.barMode === "mark"
                text: "to"
                color: theme.muted
                font.pixelSize: 12
            }
            TimeField {
                id: markEndField
                label: "Mark end"
                visible: pane.barMode === "mark"
                display: pane.time(pane.selectedMark.end || 0)
                enabled: pane.editable
                onCommitted: seconds => video.marks.setSelectedTimes(pane.selectedMark.start, seconds)
                ToolTip.visible: hovered && !activeFocus
                ToolTip.delay: 600
                ToolTip.text: "When it ends · O sets it at the playhead"
            }
            Text {
                visible: pane.barMode === "mark"
                Layout.fillWidth: true
                readonly property bool toEnd: pane.selectedMark.end >= video.duration - 0.0005
                readonly property bool hides: pane.selectedMark.type === "blur" || pane.selectedMark.type === "redact"
                text: hides && toEnd && pane.selectedMark.start <= 0.0005 ? "Covers the whole clip. I and O set where it starts and ends."
                    : !hides && toEnd ? "Shows until the end. Press O to end it here."
                    : "(" + ((pane.selectedMark.end || 0) - (pane.selectedMark.start || 0)).toFixed(1) + " s)"
                color: theme.faint
                font.pixelSize: 11
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }
            ToolStyleButton {
                id: videoStyle
                Layout.minimumWidth: implicitWidth
                kind: pane.selectedMark.type || pane.tool
                visible: supported
                doc: video.marks
                enabled: pane.editable && !pane.playing
                implicitHeight: 32
                onBeforeOpen: { markCanvas.commitText(); player.pause(); }
            }
            StudioButton {
                visible: pane.barMode === "mark"
                text: "Delete"
                glyph: "trash"
                implicitHeight: 32
                enabled: pane.editable
                hint: "Take this mark off the video · Delete"
                onClicked: video.marks.deleteSelected()
            }
            StudioButton {
                visible: pane.barMode === "mark"
                glyph: "close"
                quiet: true
                implicitHeight: 32
                hint: "Clear the selection · Esc"
                onClicked: video.marks.clearSelection()
            }
            Text {
                visible: pane.barMode === "none"
                Layout.fillWidth: true
                text: pane.notice.length ? pane.notice
                    : pane.cuts.length ? pane.cuts.length + (pane.cuts.length === 1 ? " part removed. Click it on the filmstrip to change or restore it." : " parts removed. Click one on the filmstrip to change or restore it.")
                    : "Drag the ends of the filmstrip to trim. Drag across it to select a part to remove."
                color: pane.notice.length ? theme.urgent : theme.muted
                font.pixelSize: 12
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }
            Caption {
                visible: pane.barMode === "part" || pane.barMode === "cut"
                text: pane.hasSelection ? "SELECTED" : "REMOVED PART"
                color: pane.hasSelection ? theme.selectedText : theme.urgent
            }
            TimeField {
                id: partStartField
                label: pane.hasSelection ? "Selected part start" : "Removed part start"
                visible: pane.barMode === "part" || pane.barMode === "cut"
                display: pane.time(pane.hasSelection ? pane.selStart : pane.selectedCut >= 0 ? pane.cuts[pane.selectedCut].start : 0)
                enabled: pane.editable
                onCommitted: seconds => pane.hasSelection ? pane.setSelectionStart(seconds) : pane.setCutTimes(pane.selectedCut, seconds, pane.cuts[pane.selectedCut].end)
            }
            Text {
                visible: pane.barMode === "part" || pane.barMode === "cut"
                text: "to"
                color: theme.muted
                font.pixelSize: 12
            }
            TimeField {
                id: partEndField
                label: pane.hasSelection ? "Selected part end" : "Removed part end"
                visible: pane.barMode === "part" || pane.barMode === "cut"
                display: pane.time(pane.hasSelection ? pane.selEnd : pane.selectedCut >= 0 ? pane.cuts[pane.selectedCut].end : 0)
                enabled: pane.editable
                onCommitted: seconds => pane.hasSelection ? pane.setSelectionEnd(seconds) : pane.setCutTimes(pane.selectedCut, pane.cuts[pane.selectedCut].start, seconds)
            }
            Text {
                visible: pane.barMode === "part" || pane.barMode === "cut"
                text: "(" + ((pane.hasSelection ? pane.selEnd - pane.selStart : pane.selectedCut >= 0 ? pane.cuts[pane.selectedCut].end - pane.cuts[pane.selectedCut].start : 0)).toFixed(1) + " s)"
                color: theme.faint
                font.pixelSize: 11
            }
            StudioButton {
                visible: pane.barMode === "part"
                text: "Remove this part"
                glyph: "cut"
                implicitHeight: 32
                enabled: pane.editable
                hint: "The rest joins together in the saved video · Delete"
                onClicked: pane.removeSelection()
            }
            StudioButton {
                visible: pane.barMode === "cut"
                text: "Restore"
                glyph: "undo"
                implicitHeight: 32
                enabled: pane.editable
                hint: "Put this part back in the video"
                onClicked: pane.restoreCut(pane.selectedCut)
            }
            StudioButton {
                visible: pane.barMode === "part" || pane.barMode === "cut"
                glyph: "close"
                quiet: true
                implicitHeight: 32
                hint: "Clear the selection · Esc"
                onClicked: pane.clearSelection()
            }
            Text {
                visible: pane.notice.length > 0 && (pane.barMode === "part" || pane.barMode === "cut")
                Layout.fillWidth: true
                text: pane.notice
                color: theme.urgent
                font.pixelSize: 11
                elide: Text.ElideRight
            }
            Item { Layout.fillWidth: pane.barMode === "part" || pane.barMode === "cut" }
            StudioButton {
                glyph: "undo"
                quiet: true
                implicitHeight: 32
                enabled: pane.editable && pane.undoStack.length > 0
                hint: "Undo · Ctrl+Z"
                onClicked: pane.undo()
            }
            StudioButton {
                glyph: "redo"
                quiet: true
                implicitHeight: 32
                enabled: pane.editable && pane.redoStack.length > 0
                hint: "Redo · Ctrl+Shift+Z"
                onClicked: pane.redo()
            }
        }

        Item {
            id: timeline
            readonly property real gutter: 12
            Layout.fillWidth: true
            Layout.topMargin: pane.compact ? 4 : 8
            Layout.preferredHeight: ruler.y + ruler.height + 2
            enabled: pane.editable
            opacity: pane.loaded ? 1 : 0.35

            Item {
                id: track
                objectName: "videoTimelineTrack"
                x: timeline.gutter
                y: 8
                width: timeline.width - 2 * timeline.gutter
                height: pane.compact ? 42 : 58
                function xFor(seconds) {
                    return video.duration > 0 ? seconds / video.duration * width : 0;
                }
                function secondsAt(x) {
                    return video.duration > 0 ? Math.max(0, Math.min(video.duration, x / width * video.duration)) : 0;
                }
                Rectangle {
                    anchors.fill: parent
                    radius: theme.radius
                    color: theme.well
                    clip: true
                    Row {
                        anchors.fill: parent
                        Repeater {
                            model: video.thumbnails
                            Image {
                                required property string modelData
                                width: track.width / Math.max(1, video.thumbnails.length)
                                height: track.height
                                source: modelData
                                sourceSize.height: 120
                                fillMode: Image.PreserveAspectCrop
                                asynchronous: true
                                cache: false
                                clip: true
                                opacity: status === Image.Ready ? 1 : 0
                                Behavior on opacity {
                                    NumberAnimation { duration: 220 }
                                }
                            }
                        }
                    }
                    // Subtle audio waveform along the bottom of the filmstrip.
                    Canvas {
                        id: waveformCanvas
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: Math.round(parent.height * 0.42)
                        visible: video.waveform.length > 0 && !pane.muted
                        onVisibleChanged: if (visible) requestPaint()
                        onWidthChanged: if (visible) requestPaint()
                        Connections {
                            target: video
                            function onChanged() { if (waveformCanvas.visible) waveformCanvas.requestPaint(); }
                        }
                        onPaint: {
                            let c = getContext("2d");
                            c.reset();
                            const peaks = video.waveform;
                            if (!peaks || peaks.length === 0) return;
                            c.fillStyle = theme.alpha(theme.accent, 0.55);
                            const barW = width / peaks.length;
                            for (let i = 0; i < peaks.length; ++i) {
                                const h = Math.max(2, peaks[i] * (height - 2));
                                c.fillRect(i * barW, height - h, Math.max(1, barW - 1), h);
                            }
                        }
                    }
                    // A light band sweeps the strip while its frames are made.
                    Rectangle {
                        id: sweep
                        visible: video.thumbnailsLoading
                        width: parent.width * 0.3
                        height: parent.height
                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0; color: "transparent" }
                            GradientStop { position: 0.5; color: theme.alpha(theme.text, 0.07) }
                            GradientStop { position: 1; color: "transparent" }
                        }
                        NumberAnimation on x {
                            running: sweep.visible && pane.visible
                            from: -sweep.width
                            to: track.width
                            duration: 1200
                            loops: Animation.Infinite
                            easing.type: Easing.InOutSine
                        }
                    }
                    Text {
                        anchors.centerIn: parent
                        visible: video.thumbnailsLoading
                        text: "Loading filmstrip…"
                        color: theme.muted
                        font.pixelSize: 11
                    }
                }
                MouseArea {
                    id: scrub
                    anchors.fill: parent
                    hoverEnabled: true
                    preventStealing: true
                    cursorShape: Qt.IBeamCursor
                    property real anchor: 0
                    property real pressX: 0
                    property bool dragging: false
                    onPressed: mouse => {
                        player.pause();
                        pressX = mouse.x;
                        dragging = false;
                        anchor = track.secondsAt(mouse.x);
                    }
                    onPositionChanged: mouse => {
                        if (!pressed)
                            return;
                        if (!dragging && Math.abs(mouse.x - pressX) > 4)
                            dragging = true;
                        if (dragging) {
                            const at = track.secondsAt(mouse.x);
                            pane.select(anchor, at);
                            pane.place(Math.max(pane.clipStart, Math.min(pane.clipEnd, at)) * 1000);
                        }
                    }
                    onReleased: mouse => {
                        if (dragging) {
                            if (!pane.hasSelection)
                                pane.notice = "Drag across at least a tenth of a second.";
                            return;
                        }
                        const at = track.secondsAt(mouse.x);
                        const cut = pane.cutAt(at);
                        if (cut >= 0)
                            pane.selectCut(cut);
                        else {
                            pane.clearSelection();
                            video.marks.clearSelection();
                            pane.seek(at);
                        }
                    }
                }
                Rectangle {
                    width: track.xFor(pane.clipStart)
                    height: parent.height
                    color: theme.alpha(theme.background, 0.74)
                }
                Rectangle {
                    x: track.xFor(pane.clipEnd)
                    width: parent.width - x
                    height: parent.height
                    color: theme.alpha(theme.background, 0.74)
                }
                Repeater {
                    model: pane.cuts.length
                    Rectangle {
                        required property int index
                        x: track.xFor(pane.cuts[index].start)
                        width: Math.max(2, track.xFor(pane.cuts[index].end) - x)
                        height: track.height
                        color: theme.alpha(theme.background, 0.62)
                        border.width: pane.selectedCut === index ? 2 : 1
                        border.color: theme.urgent
                        clip: true
                        Canvas {
                            anchors.fill: parent
                            onWidthChanged: requestPaint()
                            onPaint: {
                                const c = getContext("2d");
                                c.reset();
                                c.strokeStyle = theme.alpha(theme.urgent, 0.55);
                                c.lineWidth = 2;
                                for (let x = -height; x < width; x += 10) {
                                    c.beginPath();
                                    c.moveTo(x, height);
                                    c.lineTo(x + height, 0);
                                    c.stroke();
                                }
                            }
                        }
                        Rectangle {
                            anchors.centerIn: parent
                            visible: parent.width > 80
                            width: removedLabel.implicitWidth + 12
                            height: 18
                            radius: theme.radius
                            color: theme.alpha(theme.background, 0.9)
                            border.width: 1
                            border.color: theme.urgent
                            Text {
                                id: removedLabel
                                anchors.centerIn: parent
                                text: "REMOVED"
                                color: theme.urgent
                                font.family: theme.fontFamily
                                font.pixelSize: 10
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                }
                Rectangle {
                    visible: pane.hasSelection
                    x: track.xFor(pane.selStart)
                    width: Math.max(2, track.xFor(pane.selEnd) - x)
                    height: track.height
                    color: theme.alpha(theme.background, 0.45)
                    border.width: 3
                    border.color: theme.accent
                    Rectangle {
                        anchors.centerIn: parent
                        visible: parent.width > 80
                        width: selectedLabel.implicitWidth + 12
                        height: 18
                        radius: theme.radius
                        color: theme.accent
                        Text {
                            id: selectedLabel
                            anchors.centerIn: parent
                            text: "SELECTED"
                            color: theme.onAccent
                            font.family: theme.fontFamily
                            font.pixelSize: 10
                            font.weight: Font.DemiBold
                        }
                    }
                }
                Rectangle {
                    x: track.xFor(pane.clipStart)
                    width: track.xFor(pane.clipEnd) - x
                    height: parent.height
                    color: "transparent"
                    border.width: 2
                    border.color: theme.accent
                }
                Rectangle {
                    visible: scrub.containsMouse && !scrub.pressed
                    x: Math.max(0, Math.min(track.width, scrub.mouseX))
                    width: 1
                    height: parent.height
                    color: theme.alpha(theme.text, 0.4)
                }
                Item {
                    x: track.xFor(pane.head)
                    height: parent.height
                    Rectangle {
                        x: -1
                        y: -4
                        width: 2
                        height: track.height + 8
                        color: theme.text
                    }
                    Rectangle {
                        x: -5
                        y: -8
                        width: 10
                        height: 6
                        radius: theme.radius > 0 ? 2 : 0
                        color: theme.text
                    }
                }
            }

            TrimHandle {
                lane: track
                label: "Video start"
                edge: track.xFor(pane.clipStart)
                x: track.x + edge - width
                width: timeline.gutter
                onGrabbed: pane.pendingUndo = pane.snapshot()
                onDragged: edge => pane.setStart(Math.round(track.secondsAt(edge) * 10) / 10, false)
                onReleased: pane.pendingUndo = null
                onCanceled: pane.pendingUndo = null
            }
            TrimHandle {
                lane: track
                label: "Video end"
                edge: track.xFor(pane.clipEnd)
                x: track.x + edge
                width: timeline.gutter
                onGrabbed: pane.pendingUndo = pane.snapshot()
                onDragged: edge => pane.setEnd(Math.round(track.secondsAt(edge) * 10) / 10, false)
                onReleased: pane.pendingUndo = null
                onCanceled: pane.pendingUndo = null
            }

            // One bar per mark, for when it shows. Click one to select it; the
            // selected one has handles.
            Item {
                id: markLane
                objectName: "videoMarkLane"
                x: track.x
                y: track.y + track.height + 6
                width: track.width
                height: pane.hasMarks ? 12 : 0
                visible: pane.hasMarks
                // The new times while a handle is dragged, applied on release
                // so the whole drag is one undo step.
                property real draftStart: -1
                property real draftEnd: -1
                property int draftMark: -1
                readonly property bool dragging: draftMark >= 0
                readonly property real shownStart: draftStart >= 0 ? draftStart : pane.selectedMark.start || 0
                readonly property real shownEnd: draftEnd >= 0 ? draftEnd : pane.selectedMark.end || 0
                function grab() {
                    if (!pane.editable || !pane.markSelected)
                        return;
                    draftMark = pane.selectedMark.index;
                    player.pause();
                    draftStart = pane.selectedMark.start;
                    draftEnd = pane.selectedMark.end;
                }
                function commit() {
                    if (dragging && pane.editable && pane.selectedMark.index === draftMark)
                        video.marks.setSelectedTimes(draftStart, draftEnd);
                    cancel();
                }
                function cancel() {
                    draftStart = draftEnd = -1;
                    draftMark = -1;
                }
                Repeater {
                    model: video.marks.annotations
                    Rectangle {
                        required property var modelData
                        readonly property bool chosen: modelData.index === pane.selectedMark.index
                        x: track.xFor(chosen ? markLane.shownStart : modelData.start)
                        width: Math.max(4, track.xFor(chosen ? markLane.shownEnd : modelData.end) - x)
                        height: markLane.height
                        radius: theme.radius > 0 ? height / 2 : 0
                        z: chosen ? 1 : 0
                        color: chosen ? theme.accent : modelData.type === "zoom" ? theme.alpha(theme.accent, 0.45) : theme.alpha(theme.text, 0.22)
                        border.width: 1
                        border.color: chosen ? theme.accent : theme.alpha(theme.background, 0.8)
                        Accessible.role: Accessible.Button
                        Accessible.name: pane.markName(modelData.type) + " from " + pane.time(modelData.start) + " to " + pane.time(modelData.end)
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: pane.selectMark(parent.modelData.index, parent.modelData.start, parent.modelData.end)
                        }
                    }
                }
            }
            TrimHandle {
                objectName: "videoMarkStartHandle"
                lane: markLane
                visible: pane.markSelected
                label: "Mark start"
                edge: track.xFor(markLane.shownStart)
                x: markLane.x + edge - width
                width: 10
                onGrabbed: markLane.grab()
                onDragged: edge => {
                    if (!markLane.dragging) return;
                    markLane.draftStart = Math.max(0, Math.min(markLane.draftEnd - 0.1, Math.round(track.secondsAt(edge) * 10) / 10));
                    pane.seek(markLane.draftStart);
                }
                onReleased: markLane.commit()
                onCanceled: markLane.cancel()
            }
            TrimHandle {
                objectName: "videoMarkEndHandle"
                lane: markLane
                visible: pane.markSelected
                label: "Mark end"
                edge: track.xFor(markLane.shownEnd)
                x: markLane.x + edge
                width: 10
                onGrabbed: markLane.grab()
                onDragged: edge => {
                    if (!markLane.dragging) return;
                    markLane.draftEnd = Math.min(video.duration, Math.max(markLane.draftStart + 0.1, Math.round(track.secondsAt(edge) * 10) / 10));
                    pane.seek(Math.max(markLane.draftStart, markLane.draftEnd - 0.1));
                }
                onReleased: markLane.commit()
                onCanceled: markLane.cancel()
            }

            // The time ruler doubles as a scrub strip.
            Item {
                id: ruler
                x: track.x
                y: markLane.y + markLane.height + (pane.hasMarks ? 4 : -2)
                width: track.width
                height: 20
                readonly property real step: {
                    const fit = Math.max(1, width / 84);
                    for (const s of [0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800])
                        if (video.duration / s <= fit)
                            return s;
                    return 3600;
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.SizeHorCursor
                    preventStealing: true
                    onPressed: mouse => { player.pause(); pane.seek(track.secondsAt(mouse.x)); }
                    onPositionChanged: mouse => { if (pressed) pane.seek(track.secondsAt(mouse.x)); }
                }
                Repeater {
                    model: video.duration > 0 ? Math.floor(video.duration / ruler.step) + 1 : 0
                    Item {
                        required property int index
                        readonly property real seconds: index * ruler.step
                        x: track.xFor(seconds)
                        Rectangle {
                            width: 1
                            height: 4
                            color: theme.faint
                        }
                        Text {
                            x: index === 0 ? 0 : parent.x + width / 2 > ruler.width ? -width : -width / 2
                            y: 5
                            text: Math.floor(parent.seconds / 60) + ":" + Math.floor(parent.seconds % 60).toString().padStart(2, "0") + (parent.seconds % 1 ? ".5" : "")
                            color: theme.faint
                            font.pixelSize: 10
                        }
                    }
                }
            }
        }
    }
}
