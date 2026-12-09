import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme"

// Whisper's frameless production shell. App-owned chrome emits intents to the
// root Window; Windows owns move, resize, minimize, maximize and snap. The
// outer appPages StackLayout keeps the complete chat shell alive while the
// honest Settings WIP page is current.
Window {
    id: root
    objectName: "mainWindow"

    flags: Qt.Window | Qt.FramelessWindowHint

    // Restored once from QSettings. Later native moves break these bindings by
    // design; Application::teardown() captures normal geometry on quit.
    x: ThemeController.windowX
    y: ThemeController.windowY
    width: Math.max(Theme.window.minimumWidth, ThemeController.windowWidth)
    height: Math.max(Theme.window.minimumHeight, ThemeController.windowHeight)
    visibility: ThemeController.windowVisibility === "maximized"
                ? Window.Maximized : Window.Windowed
    minimumWidth: Theme.window.minimumWidth
    minimumHeight: Theme.window.minimumHeight
    title: tabModel.activeSlug !== "" ? "Whisper — " + tabModel.activeSlug
                                      : "Whisper"
    color: Theme.bg.canvas

    // A separate top-level Settings window must not keep the process alive
    // after the shell exits (Qt quits when the last window closes).
    onClosing: settingsWindow.close()

    // Keep the floating emote picker glued to the composer when the shell is
    // resized while it is open (the resize edge zones are live under a Popup).
    onWidthChanged: if (emotePicker.visible) emotePicker.placeAboveComposer()
    onHeightChanged: if (emotePicker.visible) emotePicker.placeAboveComposer()

    property bool settingsOpen: settingsWindow.visible
    readonly property alias appPages: pages
    readonly property alias chatPage: chatPage
    readonly property alias windowChrome: chrome
    // The standalone Settings window (owner amendment 2026-12-02). Its page is
    // exposed under the same name Main used when Settings lived in the page
    // stack, so the shared raw-frame transaction keeps one seam.
    readonly property alias settingsWindow: settingsWindow
    readonly property alias settingsPage: settingsWindow.settingsPage
    // 05-08: the tab strip is reachable for the launch-restore readiness and
    // empty-state focus coverage (one alias, no behaviour change).
    readonly property alias tabBar: tabBar

    // Test seams: Popups are not Items, so they never appear in a children
    // walk. Exposing them by alias lets a suite assert the live bindings.
    readonly property QtObject exitTooltip: exitTooltipItem
    readonly property QtObject minimizeTooltip: minimizeTooltipItem
    readonly property QtObject settingsTooltip: settingsTooltipItem
    readonly property QtObject debugTooltip: debugTooltipItem
    // The emote picker is a Popup too: the suite reaches the live instance
    // through this seam instead of a children walk.
    readonly property alias emotePickerPopup: emotePicker

    // Plan 09 test seams: the debug popover is not an Item, so a children walk
    // cannot reach it. Its content is reached through `debugPopup.contentItem`
    // after the popover opens.
    readonly property alias debugPopup: debugPopover
    readonly property alias debugHoverHandler: debugHover

    // ChatSource.State — the registry's StateRole exposes enum values as ints.
    readonly property int stConnecting: 1
    readonly property int stConnected: 2

    // True while the raw-frame transaction failed. The popover's description
    // swaps to the verbatim error copy; the next successful toggle clears it.
    property bool rawFramesFailed: false
    // True only when the rollback itself could not restore both states. The
    // failure copy is shown either way; this makes the distinction observable
    // instead of claiming an atomic restore that did not happen.
    property bool rawFramesRestoreFailed: false
    // True for the full synchronous commit/rollback helper. Runtime signals
    // emitted by that transaction must not trigger a second durable write.
    property bool rawFrameTransactionInProgress: false

    readonly property string rawFrameStartFailureCopy:
        "Couldn't start recording — check disk access to the log folder."
    readonly property string rawFrameRestoreFailureCopy:
        "Couldn't restore raw-frame recording — check disk access to the log folder."
    readonly property string rawFrameShutdownSaveFailureCopy:
        "Couldn't save recording state — recording is off for this session and will retry on relaunch."

    // 05-07 (Task 3): BOTH raw-frame surfaces (the debug popover and Settings'
    // Debug switch) share this ONE transaction. The recorder and the persisted
    // setting either commit together or are both restored to their prior
    // values; a failed restoration is surfaced rather than claimed atomic.
    function setRawFrameSwitches(on) {
        if (rawFramesSwitch !== null) {
            rawFramesSwitch.checked = on
        }
        settingsPage.setRawFramesChecked(on)
    }

    function commitRawFrames(checked) {
        root.rawFrameTransactionInProgress = true
        root.rawFramesFailed = false
        root.rawFramesRestoreFailed = false
        settingsPage.debugError = ""
        const priorRecorder = tabModel.rawFrameRecordingEnabled
        const priorSetting = appSettings.rawFramesEnabled
        // onToggled fires AFTER the switch flips, so the switch's current
        // checked value is the requested one, not the prior. The durable
        // setting is the only trustworthy snapshot of both switches' prior
        // state (they are initialized from it and updated by its NOTIFY).
        const priorChecked = priorSetting

        const started = tabModel.setRawFrameRecordingEnabled(checked)
        // The setting is only attempted after the recorder accepted, so a
        // refused start never leaves a durable preference claiming recording.
        const committed = started && appSettings.setRawFramesEnabled(checked)
        if (started && committed) {
            settingsPage.debugError = ""
            setRawFrameSwitches(checked)
            root.rawFrameTransactionInProgress = false
            return true
        }

        // Roll back BOTH sides. Stopping first closes any half-open sink; the
        // forced durable restore writes the prior value even when the failed
        // base setter left the property unchanged.
        const recorderRestored =
            tabModel.setRawFrameRecordingEnabled(priorRecorder)
        const settingRestored =
            appSettings.restoreRawFramesEnabled(priorSetting)
        // Revert both switches to the prior durable state. If a restoration
        // itself failed the progress is already false; the existing failure
        // copy is still shown, never a claim of atomic success.
        if (rawFramesSwitch !== null) {
            rawFramesSwitch.checked = priorChecked
        }
        settingsPage.setRawFramesChecked(priorChecked)
        root.rawFramesFailed = true
        root.rawFramesRestoreFailed = !recorderRestored || !settingRestored
        settingsPage.debugError = root.rawFramesRestoreFailed
            ? root.rawFrameRestoreFailureCopy
            : root.rawFrameStartFailureCopy
        root.rawFrameTransactionInProgress = false
        return false
    }

    // WR-07/WR-08: recorder loss outside the user-toggle transaction is a
    // runtime event, not a new user request. Main owns exactly one checked
    // durable shutdown write. A refused save leaves the true preference and
    // both switches intact, while the fixed copy distinguishes runtime off
    // from durable intent and promises the relaunch retry honestly.
    Connections {
        target: tabModel
        function onRawFrameRecordingEnabledChanged() {
            if (root.rawFrameTransactionInProgress
                    || tabModel.rawFrameRecordingEnabled
                    || !appSettings.rawFramesEnabled) {
                return
            }
            settingsPage.debugError = ""
            if (!appSettings.setRawFramesEnabled(false)) {
                settingsPage.debugError = root.rawFrameShutdownSaveFailureCopy
            }
        }
    }

    function closeAllChatTransients() {
        for (const child of chatStack.children) {
            if (typeof child.closeTransients === "function") {
                child.closeTransients()
            }
        }
    }

    function openSettings() {
        if (settingsWindow.visible) {
            // Already open: bring it forward instead of stacking another.
            settingsWindow.requestActivate()
            return
        }
        composer.closeSuggestions()
        debugPopover.close()
        if (typeof authButton.closeMenu === "function") {
            authButton.closeMenu()
        }
        closeAllChatTransients()
        settingsWindow.openOver(root)
    }

    // Closing Settings returns keyboard focus to the control that opened it.
    // The chat page itself was never displaced, so there is no page to return
    // to (owner amendment 2026-12-02).
    function returnFocusToShell() {
        if (!root.visible) {
            return
        }
        // Settings is a standalone top-level surface, so closing it does not
        // guarantee the platform reactivates the shell. Raise it first, then
        // hand keyboard focus back to the control that opened Settings.
        root.requestActivate()
        Qt.callLater(function() {
            windowChrome.settingsButton.forceActiveFocus()
        })
    }

    // The D-17/D-18 debug popover: exactly one control, the raw-frame switch.
    // It routes through the tab registry so every source starts/stops its sink.
    Popup {
        id: debugPopover
        objectName: "debugPopover"
        parent: debugButton
        width: Theme.popover.width
        padding: Theme.spacing.md
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        // Right-aligned under the button, clamped so the popover never
        // leaves the window's 8px safe inset. Popup geometry is scene-
        // relative and mapToItem() takes no binding dependency, so the
        // position is computed on open (layout is complete by then).
        onAboutToShow: {
            const scene = debugButton.mapToItem(null, 0, 0)
            const win = debugButton.Window.window
            const maxLeft = win ? win.width - width - Theme.spacing.sm
                                : scene.x + debugButton.width - width
            x = Math.max(Theme.spacing.sm,
                         Math.min(scene.x + debugButton.width - width, maxLeft))
            y = scene.y + debugButton.height + Theme.spacing.sm
        }

        background: Rectangle {
            radius: Theme.radius.control
            color: Theme.bg.raised
            border.width: Theme.geometry.hairline
            border.color: Theme.border.strong
        }

        contentItem: ColumnLayout {
            spacing: Theme.spacing.xs

            Switch {
                id: rawFramesSwitch
                objectName: "rawFramesSwitch"

                text: "Record raw chat frames"
                Accessible.name: "Record raw chat frames"

                indicator: Item {
                    objectName: "rawFramesIndicator"
                    implicitWidth: Theme.toggleSwitch.width
                    implicitHeight: Theme.toggleSwitch.height

                    // The visible 2px accent boundary is a sibling so it also
                    // reads on the checked (accent) track.
                    Rectangle {
                        objectName: "rawFramesFocusBoundary"
                        anchors.fill: parent
                        anchors.margins: -Theme.geometry.focusRing
                        visible: rawFramesSwitch.activeFocus
                        radius: Theme.radius.control + Theme.geometry.focusRing
                        color: Theme.transparent
                        border.width: Theme.geometry.focusRing
                        border.color: Theme.accent
                    }

                    Rectangle {
                        objectName: "rawFramesTrack"
                        anchors.fill: parent
                        radius: Theme.radius.control
                        color: rawFramesSwitch.checked ? Theme.accent
                                                       : Theme.bg.field
                        border.width: Theme.geometry.hairline
                        border.color: rawFramesSwitch.checked ? Theme.accent
                                                              : Theme.border.control
                    }

                    Rectangle {
                        objectName: "rawFramesThumb"
                        x: rawFramesSwitch.checked
                            ? parent.width - width - Theme.spacing.xs
                            : Theme.spacing.xs
                        anchors.verticalCenter: parent.verticalCenter
                        width: Theme.toggleSwitch.thumb
                        height: width
                        radius: Theme.radius.control
                        color: rawFramesSwitch.checked ? Theme.accentForeground
                                                       : Theme.text.muted
                    }
                }

                contentItem: Text {
                    text: rawFramesSwitch.text
                    color: Theme.text.primary
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                    verticalAlignment: Text.AlignVCenter
                    leftPadding: rawFramesSwitch.indicator.width + Theme.spacing.sm
                }

                Component.onCompleted: checked = appSettings.rawFramesEnabled

                // 05-07 (Task 3): one shared transaction. The switch never
                // writes ThemeController or the recorder itself.
                onToggled: root.commitRawFrames(checked)

                Connections {
                    target: appSettings
                    function onRawFramesEnabledChanged(enabled) {
                        rawFramesSwitch.checked = enabled
                    }
                }
            }

            Text {
                id: debugDescription
                objectName: "debugDescription"
                Layout.fillWidth: true
                text: root.rawFramesFailed
                    ? (root.rawFramesRestoreFailed
                       ? root.rawFrameRestoreFailureCopy
                       : root.rawFrameStartFailureCopy)
                    : (settingsPage.debugError.length > 0
                       ? settingsPage.debugError
                       : "Debug capture of protocol traffic to disk (≈50 MB rolling cap, auto-deleted after 7 days). Off by default.")
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                color: Theme.text.secondary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
                lineHeight: Theme.font.labelLineHeight
            }
        }
    }

    // One picker overlay for the whole shell. 06-05 (§7.10): every open
    // recomputes the exact responsive geometry from the composer component's
    // own top edge in root coordinates — never stale arithmetic — so the picker
    // always sits above the composer inside the minimum 360x520 shell.
    EmotePicker {
        id: emotePicker
        x: Theme.spacing.sm
        y: Theme.geometry.chromeHeight + Theme.geometry.tabStripHeight

        // The exact responsive geometry, recomputed on EVERY open and on any
        // window resize while the picker is up. Writing x/y/width/height here
        // severs the bindings above by design; the native edge-resize zones
        // stay live while a Popup floats, so a resize must re-derive them or
        // the panel keeps the pixel rect from the size at open time and clips
        // off the right/bottom edge (or covers the composer).
        function placeAboveComposer() {
            const composerPoint = composer.mapToItem(root.contentItem, 0, 0)
            width = Math.min(Theme.picker.width,
                             root.width - 2 * Theme.spacing.sm)
            const headerFloor = Theme.geometry.chromeHeight
                                + Theme.geometry.tabStripHeight
                                + 2 * Theme.spacing.sm
            height = Math.min(Theme.picker.height,
                              Math.max(0, composerPoint.y - headerFloor))
            x = Math.max(Theme.spacing.sm,
                         Math.min(composerPoint.x,
                                  root.width - width - Theme.spacing.sm))
            y = composerPoint.y - height - Theme.spacing.sm
        }

        onOpened: placeAboveComposer()
    }

    WindowChrome {
        id: chrome
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        settingsActive: settingsWindow.visible

        onExitRequested: root.close()
        onMinimizeRequested: root.showMinimized()
        onSettingsRequested: root.openSettings()
        onDragStarted: root.startSystemMove()
        onMaximizeToggleRequested: root.visibility = root.visibility === Window.Maximized
                                                       ? Window.Windowed
                                                       : Window.Maximized
    }

    // The standalone Settings surface. It is a real top-level window: the chat
    // shell stays exactly where it was, visible and interactive.
    SettingsWindow {
        id: settingsWindow
        onRawFramesCommitRequested: function(checked) {
            root.commitRawFrames(checked)
        }
        onClosed: root.returnFocusToShell()
    }

    // Plan 03: the three window-control tooltips are Popup-based AppToolTips
    // living under the root contentItem (AppToolTip reparents itself there).
    // Each binds to its named HoverHandler in WindowChrome and never reads
    // `anchorItem.hovered`.
    AppToolTip {
        id: exitTooltipItem
        objectName: "exitTooltip"
        anchorItem: chrome.exitButton
        isHovered: chrome.exitHover.hovered
        text: "Exit Whisper"
    }

    AppToolTip {
        id: minimizeTooltipItem
        objectName: "minimizeTooltip"
        anchorItem: chrome.minimizeButton
        isHovered: chrome.minimizeHover.hovered
        text: "Minimize"
    }

    AppToolTip {
        id: settingsTooltipItem
        objectName: "settingsTooltip"
        anchorItem: chrome.settingsButton
        isHovered: chrome.settingsHover.hovered
        text: "Settings"
    }

    // Plan 09: the debug control's tooltip is the shared Popup tooltip,
    // bound to the button's own named HoverHandler.
    AppToolTip {
        id: debugTooltipItem
        objectName: "debugTooltip"
        anchorItem: debugButton
        isHovered: debugHover.hovered
        text: "Debug options"
    }

    StackLayout {
        id: pages
        objectName: "appPages"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: chrome.bottom
        anchors.bottom: parent.bottom

        // Owner amendment (2026-12-01): clicking dead space anywhere in the
        // app clears keyboard focus — leaving the window is no longer the only
        // way to de-select the composer, a tab, or a control. Passive by
        // design (TapHandler's default DragThreshold policy never blocks the
        // control's own click). Two clicks are never treated as dead space:
        // anything inside the composer (the whole surface is "the chat
        // input"), and anything that landed inside the item that now holds
        // focus (a text field placing its caret, a control that focused itself
        // on press) — that click belongs to the control, not to the shell.
        // Flickable surfaces (chat messages, the Settings scroll view) grab the
        // mouse on press and therefore never reach this ancestor; each one
        // carries its own handler instead.
        TapHandler {
            id: shellDefocusTap
            acceptedButtons: Qt.LeftButton
            onSingleTapped: (eventPoint) => {
                if (composer.contains(
                        composer.mapFromItem(pages, eventPoint.position.x,
                                             eventPoint.position.y))) {
                    return
                }
                const focusItem = root.activeFocusItem
                if (focusItem === null) {
                    return
                }
                if (focusItem.contains(
                        focusItem.mapFromItem(pages, eventPoint.position.x,
                                              eventPoint.position.y))) {
                    return
                }
                pages.forceActiveFocus()
            }
        }

        Item {
            id: chatPage
            objectName: "chatPage"

            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                Rectangle {
                    objectName: "tabStrip"
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.geometry.tabStripHeight
                    color: Theme.bg.elevated

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: Theme.geometry.hairline
                        color: Theme.border.subtle
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: Theme.spacing.md
                        anchors.rightMargin: Theme.spacing.md
                        spacing: Theme.spacing.sm

                        TabBar {
                            id: tabBar
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                        }

                        Rectangle {
                            Layout.preferredWidth: Theme.geometry.hairline
                            Layout.topMargin: Theme.spacing.md - Theme.spacing.xs
                            Layout.bottomMargin: Theme.spacing.md - Theme.spacing.xs
                            color: Theme.border.subtle
                        }

                        AuthButton {
                            id: authButton
                            auth: authController
                        }

                        ToolButton {
                            id: debugButton
                            objectName: "debugButton"
                            Layout.preferredHeight: Theme.spacing.xl
                            Layout.minimumHeight: Theme.spacing.xl
                            Layout.maximumHeight: Theme.spacing.xl
                            implicitWidth: Theme.spacing.xl
                            implicitHeight: Theme.spacing.xl

                            Accessible.name: "Debug options"

                            HoverHandler {
                                id: debugHover
                                objectName: "debugHover"
                            }

                            contentItem: Text {
                                text: "⋮"
                                color: debugButton.hovered || debugButton.activeFocus
                                       ? Theme.text.primary
                                       : Theme.text.secondary
                                font.family: Theme.font.family
                                font.pixelSize: Theme.font.bodySize
                                font.weight: Theme.font.labelWeight
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            background: Rectangle {
                                radius: Theme.radius.control
                                color: debugButton.hovered ? Theme.bg.elevatedHover
                                                           : Theme.transparent
                                border.width: debugButton.activeFocus
                                              ? Theme.geometry.focusRing : 0
                                border.color: Theme.accent
                            }

                            onClicked: debugPopover.open()
                        }
                    }
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    EmptyState {
                        anchors.centerIn: parent
                        visible: tabBar.tabCount === 0
                    }

                    // One kept-alive ChatView per open tab. The inner stack and
                    // every pane survive Settings navigation untouched.
                    StackLayout {
                        id: chatStack
                        objectName: "chatStack"
                        anchors.fill: parent
                        visible: tabBar.tabCount > 0
                        currentIndex: tabModel.activeRow

                        Repeater {
                            model: tabModel
                            ChatView {
                                source: model.source
                                slug: model.slug
                                onReplyRequested: (messageId, author, snippet) => {
                                    composer.replyToId = messageId
                                    composer.replyToAuthor = author
                                    composer.replyToSnippet = snippet
                                }
                            }
                        }
                    }
                }

                // The ONE standalone composer for the shell. At the default
                // font its 88px strip is stable with and without a reply; a
                // larger chat font grows it only as much as the reply strip
                // and input genuinely need.
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.max(
                        Theme.composer.stripHeight,
                        composer.implicitHeight + 2 * Theme.spacing.sm)
                    color: Theme.bg.elevated
                    visible: tabBar.tabCount > 0

                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        height: Theme.geometry.hairline
                        color: Theme.border.subtle
                    }

                    ChatComposer {
                        id: composer
                        objectName: "chatComposer"
                        anchors.fill: parent
                        anchors.margins: Theme.spacing.sm
                        picker: emotePicker
                        // A NOTIFY-ing property, never an invokable call: the
                        // binding must follow restored and later-selected tabs.
                        sendTarget: tabModel.activeSource
                    }
                }

                // 261209-bs8: the update strip sits below the composer, at the
                // shell's bottom edge. Absent (height 0 via visible) unless the
                // controller has an offer, progress, or failure to report.
                UpdateBar {
                    objectName: "updateBar"
                    Layout.fillWidth: true
                    controller: updateController
                }
            }
        }
    }

    // Owner amendment (2026-12-02): while the standalone Settings window is
    // open, the shell's content area recedes under a translucent veil. The
    // window is a separate top-level surface, so without this the two panels
    // read as one continuous UI. The chrome bar stays undimmed (the active
    // Settings button is there), the veil never covers the Settings window,
    // and it accepts no input of its own — chat stays usable behind it.
    Rectangle {
        id: settingsScrim
        objectName: "settingsScrim"
        anchors.fill: pages
        color: Theme.shellScrim
        visible: opacity > 0
        opacity: root.settingsOpen ? 1 : 0
        Behavior on opacity {
            NumberAnimation {
                duration: 140
                easing.type: Easing.OutCubic
            }
        }
    }

    WindowResizeZones {
        anchors.fill: parent
        windowed: root.visibility === Window.Windowed
        onResizeRequested: function(edges) { root.startSystemResize(edges) }
    }

    // The D-06 branded zero-tabs panel. The tab bar's inline field auto-opens
    // focused; this panel owns the empty moment and contains no duplicate CTA.
    component EmptyState: ColumnLayout {
        objectName: "emptyState"
        spacing: 0

        Rectangle {
            objectName: "emptyMark"
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: Theme.spacing.xxl
            Layout.preferredHeight: Theme.spacing.xxl
            radius: Theme.radius.square
            color: Theme.bg.elevated
            border.width: 0

            Text {
                objectName: "emptyBrandGlyph"
                anchors.centerIn: parent
                text: "W"
                color: Theme.accent
                font.family: Theme.font.family
                font.pixelSize: Theme.font.displaySize
                font.weight: Theme.font.displayWeight
            }

            Rectangle {
                objectName: "emptyRule"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: Theme.geometry.focusRing
                color: Theme.accent
            }
        }

        Text {
            objectName: "emptyHeading"
            Layout.topMargin: Theme.spacing.lg
            Layout.maximumWidth: root.width - 2 * Theme.spacing.lg
            horizontalAlignment: Text.AlignHCenter
            text: "Open a channel to start watching"
            color: Theme.text.primary
            textFormat: Text.PlainText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            font.family: Theme.font.family
            font.pixelSize: Theme.font.headingSize
            font.weight: Theme.font.headingWeight
        }

        Text {
            objectName: "emptyBody"
            Layout.topMargin: Theme.spacing.md
            Layout.maximumWidth: root.width - 2 * Theme.spacing.lg
            horizontalAlignment: Text.AlignHCenter
            text: "Type a Kick channel name and press Enter — its live chat opens in a new tab."
            color: Theme.text.secondary
            textFormat: Text.PlainText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
            font.weight: Theme.font.bodyWeight
            lineHeight: Theme.font.bodyProportionalLineHeight
            lineHeightMode: Text.ProportionalHeight
        }
    }
}
