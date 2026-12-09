import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme"
import "BadgeLabels.js" as BadgeLabels

// 261208-user-window: the Chatterino-style detached user card. Left-clicking an
// author opens THIS top-level window — a real OS window (movable, resizable,
// closable) that is deliberately not attached to the chat pane, so it can be
// moved to another monitor and read while the main window stays put.
//
// The window draws its own chrome (the main shell is frameless too), so there
// is no Windows title bar to clash with the charcoal + green surface. Windows
// owns move/resize through the native system gesture, exactly like Main.qml.
//
// It is a snapshot-plus-refresh view: the owner hands it the sender's rows from
// the local chat model and asks for a refresh on a slow tick while visible. No
// request is issued and no profile field is invented. Moderation is the same
// explicit-gesture contract the in-pane card uses: every control emits an
// intent, and the owner settles it with the correlated result.
Window {
    id: window
    objectName: "userWindow"

    // Frameless: the app-owned chrome below IS the title bar. Not
    // transient-for the main window — it stands on its own.
    flags: Qt.Window | Qt.FramelessWindowHint
    color: Theme.bg.canvas
    title: (displayName.length > 0 ? displayName : "User") + " — Whisper"
    width: Theme.userWindow.width
    height: Theme.userWindow.height
    minimumWidth: Theme.userWindow.minimumWidth
    minimumHeight: Theme.userWindow.minimumHeight

    // The owner-supplied identity. senderId keys the window in the pane's
    // registry (repeat clicks raise this same window) and feeds the refresh.
    property int senderId: 0
    property string displayName: ""
    property string avatarUrl: ""
    property var badges: []
    property int subMonths: 0
    property string channelSlug: ""
    // Each row: {messageId, displayText, timeText, segments}, chronological —
    // oldest first, newest at the bottom.
    property var rows: []
    // The transcript follows the newest row unless the viewer scrolled up.
    property bool followTail: true

    // The moderation gate is owned by the pane (bound from the source's
    // tri-state role). False hides the whole section; true shows it —
    // including while the role is unknown (fail-open, same as the card).
    property bool modActionsVisible: false
    // The same single inline status line the card uses, set by the owner.
    property string statusText: ""
    property string statusKind: "pending"
    property string pendingVerb: ""
    property int pendingMinutes: 0
    readonly property bool verbPending: pendingVerb.length > 0
    // Seeds the custom-minutes field each time a NEW window is populated.
    property int defaultTimeoutMinutes: 10

    readonly property int customMinutesMax: 10080

    readonly property bool hasBadges: badges !== undefined && badges !== null
                                      && badges.length > 0
    readonly property bool hasRows: rows !== undefined && rows !== null
                                    && rows.length > 0
    readonly property bool hasAvatar: avatarUrl.length > 0

    // 261208-badge-preview: the window owns ONE enlarged badge preview and ONE
    // emote preview, exactly like the chat pane — badges report their own
    // anchor, the shared label and their artwork; emotes report their anchor,
    // name and opaque key. Badges stay display-only.
    property Item badgePreviewAnchor: null
    property string badgePreviewText: ""
    property string badgePreviewImageUrl: ""
    property Item emotePreviewAnchor: null
    property string emotePreviewName: ""
    property string emotePreviewKey: ""
    readonly property alias badgePreview: badgePreviewItem
    readonly property alias emotePreview: emotePreviewItem

    // The owner re-reads its model and reassigns rows.
    signal refreshRequested()
    // Explicit gestures — the window never mutates chat state itself.
    signal deleteRequested(string messageId)
    signal banRequested(int minutes)
    signal unbanRequested()

    Timer {
        interval: 1500
        repeat: true
        running: window.visible
        onTriggered: window.refreshRequested()
    }

    // The window's shared hover surfaces. Both reparent themselves under the
    // host window's contentItem, so they float above the transcript without
    // taking focus.
    BadgeHoverPreview {
        id: badgePreviewItem
        objectName: "userWindowBadgePreview"
        anchorItem: window.badgePreviewAnchor
        isHovered: window.badgePreviewAnchor !== null
        text: window.badgePreviewText
        imageUrl: window.badgePreviewImageUrl
        clampItem: surface
    }

    EmoteHoverPreview {
        id: emotePreviewItem
        objectName: "userWindowEmotePreview"
        anchorItem: window.emotePreviewAnchor
        isHovered: window.emotePreviewAnchor !== null
        name: window.emotePreviewName
        emoteKey: window.emotePreviewKey
        clampItem: surface
    }

    // The same opaque-key rule the chat delegate uses.
    function emoteKeyForSegment(segment) {
        if (segment === undefined || segment === null || segment.kind !== "emote") {
            return ""
        }
        const id = segment.emoteId === undefined || segment.emoteId === null
                   ? "" : String(segment.emoteId)
        if (segment.source === "7tv") {
            return /^[0-9A-HJKMNP-TV-Z]{26}$/.test(id) ? "7tv-" + id : ""
        }
        return /^[0-9]+$/.test(id) ? "kick-" + id : ""
    }

    // The same label rule the chat row and card use (BadgeLabels.js).
    function badgeLabel(badge) {
        return BadgeLabels.label(badge)
    }

    function showBadgePreview(anchor, text, imageUrl) {
        if (anchor === null || anchor === undefined) {
            return
        }
        const label = (text === undefined || text === null) ? "" : String(text)
        if (label.length === 0) {
            hideBadgePreview(null)
            return
        }
        badgePreviewAnchor = anchor
        badgePreviewText = label
        badgePreviewImageUrl =
            (imageUrl === undefined || imageUrl === null) ? "" : String(imageUrl)
    }

    function hideBadgePreview(anchor) {
        if (anchor !== null && anchor !== undefined
                && anchor !== badgePreviewAnchor) {
            return
        }
        badgePreviewAnchor = null
        badgePreviewText = ""
        badgePreviewImageUrl = ""
    }

    function showEmotePreview(anchor, name, emoteKey) {
        if (anchor === null || anchor === undefined) {
            return
        }
        const label = (name === undefined || name === null) ? "" : String(name)
        if (label.length === 0) {
            hideEmotePreview(null)
            return
        }
        emotePreviewAnchor = anchor
        emotePreviewName = label
        emotePreviewKey = (emoteKey === undefined || emoteKey === null)
                         ? "" : String(emoteKey)
    }

    function hideEmotePreview(anchor) {
        if (anchor !== null && anchor !== undefined
                && anchor !== emotePreviewAnchor) {
            return
        }
        emotePreviewAnchor = null
        emotePreviewName = ""
        emotePreviewKey = ""
    }

    function failureCopy(reason) {
        if (reason === "forbidden") {
            return "You do not have permission to moderate this channel."
        }
        if (reason === "rate-limited") {
            return "Kick is rate-limiting actions. Try again shortly."
        }
        if (reason === "unauthorized") {
            return "Your session expired. Sign in again to moderate."
        }
        if (reason === "invalid") {
            return "That target is no longer available."
        }
        if (reason === "rejected") {
            return "Kick rejected this action. The user may be a moderator or no longer available."
        }
        if (reason === "network") {
            return "The request could not reach Kick. Check your connection."
        }
        return "The action could not be completed."
    }

    function resetStatus() {
        pendingVerb = ""
        pendingMinutes = 0
        statusKind = "pending"
        statusText = ""
    }

    function showFailure(reason) {
        pendingVerb = ""
        pendingMinutes = 0
        statusKind = "failure"
        statusText = failureCopy(reason)
    }

    function beginVerb(verb, minutes, label) {
        pendingVerb = verb
        pendingMinutes = minutes
        statusKind = "pending"
        statusText = label
        return true
    }

    function showSuccess() {
        const who = displayName.length > 0 ? displayName : "The user"
        if (pendingVerb === "ban") {
            statusText = who + " was banned permanently."
        } else if (pendingVerb === "timeout") {
            statusText = who + " was timed out for " + pendingMinutes
                       + (pendingMinutes === 1 ? " minute." : " minutes.")
        } else if (pendingVerb === "unban") {
            statusText = who + " was unbanned."
        } else if (pendingVerb === "delete") {
            statusText = "Message deleted."
        } else {
            statusText = "Done."
        }
        pendingVerb = ""
        pendingMinutes = 0
        statusKind = "success"
    }

    function applyCustomMinutes() {
        const raw = String(customMinutesField.text).trim()
        const minutes = /^[0-9]+$/.test(raw) ? Number(raw) : NaN
        if (!Number.isFinite(minutes) || !Number.isInteger(minutes)
                || minutes < 1 || minutes > customMinutesMax) {
            statusKind = "failure"
            statusText = "Enter a duration between 1 and 10080 minutes."
            customMinutesField.text = String(window.defaultTimeoutMinutes)
            return
        }
        if (!beginVerb("timeout", minutes, "Timing out for " + minutes + " minutes...")) {
            return
        }
        banRequested(minutes)
    }

    // The chrome's window control, matching Main.qml's ChromeButton: a 32px
    // ToolButton that paints only on hover/focus.
    component ChromeButton: ToolButton {
        id: control
        property string glyph

        implicitWidth: Theme.windowControl.size
        implicitHeight: Theme.windowControl.size
        activeFocusOnTab: true
        focusPolicy: Qt.StrongFocus

        contentItem: Text {
            text: control.glyph
            color: control.hovered || control.pressed
                   ? Theme.text.primary : Theme.text.secondary
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }

        background: Rectangle {
            radius: Theme.radius.control
            color: control.pressed ? Theme.bg.selected
                   : control.hovered ? Theme.bg.elevatedHover
                                     : Theme.transparent
            border.width: control.activeFocus ? Theme.geometry.focusRing : 0
            border.color: control.activeFocus ? Theme.accent : Theme.transparent
        }
    }

    Rectangle {
        id: surface
        anchors.fill: parent
        // A lifted, active surface: a lighter charcoal body. The green frame
        // that marks this as the focused utility surface is the top-most
        // `userWindowFrame` overlay below — painting it here would let the
        // full-bleed title bar cover the top edge.
        color: Theme.bg.elevated

        // Escape closes only while this window has focus. A bubbled Keys handler
        // (not a window Shortcut) — a global Shortcut here would also claim Esc
        // for the main window's popups.
        focus: true
        Keys.onEscapePressed: window.close()

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // ── app-owned title bar ─────────────────────────────────────
            Rectangle {
                id: chromeBar
                objectName: "userWindowChrome"
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.geometry.chromeHeight
                color: Theme.bg.raised
                radius: Theme.radius.chrome

                Row {
                    id: windowControls
                    anchors.right: parent.right
                    anchors.rightMargin: Theme.spacing.md
                    y: (chromeBar.height - Theme.windowControl.size) / 2
                    spacing: Theme.spacing.xs
                    z: 2

                    ChromeButton {
                        objectName: "userWindowMinimize"
                        glyph: "−"
                        Accessible.name: "Minimize user window"
                        onClicked: window.showMinimized()
                    }

                    ChromeButton {
                        objectName: "userWindowClose"
                        glyph: "✕"
                        Accessible.name: "Close user window"
                        onClicked: window.close()
                    }
                }

                // Sibling of the buttons (never their parent), like Main's
                // chrome: press anywhere on the bar and Windows takes over the
                // move gesture.
                MouseArea {
                    id: dragRegion
                    objectName: "userWindowDragRegion"
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    width: Math.max(0, windowControls.x - Theme.spacing.xs)
                    acceptedButtons: Qt.LeftButton
                    hoverEnabled: true
                    preventStealing: true
                    focusPolicy: Qt.NoFocus
                    cursorShape: Qt.ArrowCursor
                    onPressed: function(mouse) {
                        if (mouse.button === Qt.LeftButton) {
                            window.startSystemMove()
                        }
                    }
                }

                Text {
                    objectName: "userWindowTitle"
                    anchors.left: parent.left
                    anchors.leftMargin: Theme.spacing.md
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(0, dragRegion.width - 2 * Theme.spacing.md)
                    text: window.displayName.length > 0
                          ? window.displayName : "User"
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelStrongWeight
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: Theme.geometry.hairline
                    color: Theme.border.subtle
                }
            }

            // ── identity + messages ─────────────────────────────────────
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.margins: Theme.spacing.md
                spacing: Theme.spacing.sm

                // identity row: avatar, name, badges, sub months, channel
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing.sm

                    Rectangle {
                        objectName: "userWindowAvatarBox"
                        visible: window.hasAvatar
                        Layout.preferredWidth: window.hasAvatar
                                               ? Theme.avatar.size : 0
                        Layout.preferredHeight: window.hasAvatar
                                                ? Theme.avatar.size : 0
                        radius: Theme.radius.control
                        color: Theme.bg.field
                        clip: true

                        Image {
                            id: avatarImage
                            objectName: "userWindowAvatar"
                            anchors.fill: parent
                            source: window.avatarUrl
                            sourceSize: Qt.size(Theme.avatar.size, Theme.avatar.size)
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: true
                            visible: status === Image.Ready
                        }
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spacing.xs

                        Text {
                            objectName: "userWindowName"
                            Layout.fillWidth: true
                            text: window.displayName
                            color: Theme.text.primary
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.headingSize + Theme.spacing.xs
                            font.weight: Theme.font.headingWeight
                        }

                        Row {
                            objectName: "userWindowBadges"
                            visible: window.hasBadges
                            spacing: Theme.spacing.xs

                            Repeater {
                                model: window.hasBadges ? window.badges : []
                                Loader {
                                    readonly property bool hasImage:
                                        modelData.imageUrl !== undefined
                                        && String(modelData.imageUrl).length > 0
                                    sourceComponent: hasImage ? badgeImageComponent
                                                              : badgeTextComponent

                                    Component {
                                        id: badgeImageComponent
                                        Item {
                                            id: windowBadgeBox
                                            objectName: "userWindowBadgeImageBox"
                                            width: Theme.badgeImage.boxSize
                                            height: Theme.badgeImage.boxSize
                                            readonly property string suppliedText:
                                                modelData.text !== undefined
                                                ? String(modelData.text) : ""

                                            HoverHandler {
                                                id: windowBadgeHover
                                                onHoveredChanged: {
                                                    if (hovered) {
                                                        window.showBadgePreview(
                                                            windowBadgeBox,
                                                            window.badgeLabel(modelData),
                                                            modelData.imageUrl !== undefined
                                                            ? String(modelData.imageUrl) : "")
                                                    } else {
                                                        window.hideBadgePreview(windowBadgeBox)
                                                    }
                                                }
                                            }

                                            Component.onDestruction:
                                                if (windowBadgeHover.hovered)
                                                    window.hideBadgePreview(windowBadgeBox)

                                            Image {
                                                id: badgeImage
                                                anchors.fill: parent
                                                source: modelData.imageUrl
                                                sourceSize: Qt.size(Theme.badgeImage.size,
                                                                    Theme.badgeImage.size)
                                                fillMode: Image.PreserveAspectFit
                                                asynchronous: true
                                                cache: true
                                                visible: status === Image.Ready
                                            }

                                            Text {
                                                anchors.fill: parent
                                                visible: badgeImage.status !== Image.Ready
                                                         && parent.suppliedText.length > 0
                                                text: parent.suppliedText
                                                color: Theme.text.muted
                                                textFormat: Text.PlainText
                                                elide: Text.ElideRight
                                                verticalAlignment: Text.AlignVCenter
                                                font.family: Theme.font.family
                                                font.pixelSize: Theme.font.labelSize
                                            }
                                        }
                                    }

                                    Component {
                                        id: badgeTextComponent
                                        Text {
                                            id: windowBadgeText
                                            objectName: "userWindowBadgeText"
                                            text: modelData.text !== undefined
                                                  ? String(modelData.text) : ""
                                            color: Theme.text.muted
                                            textFormat: Text.PlainText
                                            font.family: Theme.font.family
                                            font.pixelSize: Theme.font.labelSize

                                            HoverHandler {
                                                id: windowBadgeTextHover
                                                onHoveredChanged: {
                                                    if (hovered) {
                                                        window.showBadgePreview(
                                                            windowBadgeText,
                                                            window.badgeLabel(modelData),
                                                            modelData.imageUrl !== undefined
                                                            ? String(modelData.imageUrl) : "")
                                                    } else {
                                                        window.hideBadgePreview(windowBadgeText)
                                                    }
                                                }
                                            }

                                            Component.onDestruction:
                                                if (windowBadgeTextHover.hovered)
                                                    window.hideBadgePreview(windowBadgeText)
                                        }
                                    }
                                }
                            }
                        }

                        Text {
                            objectName: "userWindowSubMonths"
                            visible: window.subMonths > 0
                            Layout.fillWidth: true
                            text: window.subMonths === 1
                                  ? "Subscriber for 1 month"
                                  : "Subscriber for " + window.subMonths + " months"
                            color: Theme.text.secondary
                            textFormat: Text.PlainText
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                        }

                        Text {
                            Layout.fillWidth: true
                            visible: window.channelSlug.length > 0
                            text: "#" + window.channelSlug
                            color: Theme.text.muted
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.geometry.hairline
                    color: Theme.border.subtle
                }

                // ── moderation ──────────────────────────────────────────
                // Same explicit-gesture contract as the in-pane card: hidden
                // entirely unless the pane's role gate allows it, every
                // control targets THIS window's sender id, and the owner
                // settles the correlated result into statusText.
                Rectangle {
                    objectName: "userWindowModSection"
                    visible: window.modActionsVisible
                    Layout.fillWidth: true
                    implicitHeight: modColumn.implicitHeight + 2 * Theme.spacing.sm
                    radius: Theme.radius.panel
                    color: Theme.bg.raised
                    border.width: Theme.geometry.hairline
                    border.color: Theme.border.subtle

                    ColumnLayout {
                        id: modColumn
                        anchors.fill: parent
                        anchors.margins: Theme.spacing.sm
                        spacing: Theme.spacing.xs

                        Text {
                            Layout.fillWidth: true
                            text: "Moderation"
                            color: Theme.text.secondary
                            textFormat: Text.PlainText
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                            font.weight: Theme.font.headingWeight
                        }

                        // One segmented control, not four floating buttons.
                        Item {
                            Layout.fillWidth: true
                            height: Theme.control.height

                            Rectangle {
                                anchors.fill: parent
                                radius: Theme.radius.sharp
                                color: Theme.bg.canvas
                                border.width: Theme.geometry.hairline
                                border.color: Theme.border.subtle
                            }

                            RowLayout {
                                anchors.fill: parent
                                spacing: 0

                                Repeater {
                                    model: [1, 5, 10, 60]
                                    Button {
                                        objectName: "userWindowPreset" + modelData
                                        Layout.fillWidth: true
                                        Layout.fillHeight: true
                                        enabled: window.senderId > 0
                                        text: modelData + "m"
                                        Accessible.name: "Timeout " + modelData + " minutes"
                                        onClicked: {
                                            if (window.beginVerb("timeout", modelData,
                                                                 "Timing out for " + modelData
                                                                 + " minutes...")) {
                                                window.banRequested(modelData)
                                            }
                                        }
                                        background: Rectangle {
                                            radius: Theme.radius.square
                                            color: parent.enabled && presetHover.hovered
                                                   ? Theme.bg.elevatedHover : Theme.transparent

                                            Rectangle {
                                                visible: index > 0
                                                anchors.left: parent.left
                                                anchors.top: parent.top
                                                anchors.bottom: parent.bottom
                                                width: Theme.geometry.hairline
                                                color: Theme.border.subtle
                                            }

                                            HoverHandler {
                                                id: presetHover
                                            }
                                        }
                                        contentItem: Text {
                                            text: parent.text
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                            color: parent.enabled ? Theme.text.primary
                                                                  : Theme.text.disabled
                                            font.family: Theme.font.family
                                            font.pixelSize: Theme.font.labelSize
                                        }
                                    }
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.spacing.xs

                            TextField {
                                id: customMinutesField
                                objectName: "userWindowCustomMinutes"
                                Layout.fillWidth: true
                                implicitHeight: Theme.control.height
                                placeholderText: "Minutes (1-10080)"
                                placeholderTextColor: Theme.text.muted
                                color: Theme.text.primary
                                font.family: Theme.font.family
                                font.pixelSize: Theme.font.labelSize
                                selectByMouse: true
                                validator: IntValidator { bottom: 1; top: 10080 }
                                Accessible.name: "Custom timeout minutes"
                                background: Rectangle {
                                    radius: Theme.radius.sharp
                                    color: Theme.bg.canvas
                                    border.width: Theme.geometry.hairline
                                    border.color: customMinutesField.activeFocus
                                                  ? Theme.accent
                                                  : customHover.hovered
                                                    ? Theme.border.handleHover
                                                    : Theme.border.subtle
                                    HoverHandler {
                                        id: customHover
                                    }
                                }
                            }

                            Button {
                                objectName: "userWindowCustomApply"
                                implicitHeight: Theme.control.height
                                implicitWidth: Theme.spacing.xxl
                                enabled: window.senderId > 0
                                text: "Apply"
                                Accessible.name: "Apply custom timeout"
                                onClicked: window.applyCustomMinutes()
                                background: Rectangle {
                                    radius: Theme.radius.sharp
                                    color: parent.enabled && parent.hovered
                                           ? Theme.bg.elevatedHover : Theme.bg.canvas
                                    border.width: Theme.geometry.hairline
                                    border.color: parent.enabled && parent.hovered
                                                  ? Theme.border.handleHover
                                                  : Theme.border.subtle
                                }
                                contentItem: Text {
                                    text: parent.text
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                    color: parent.enabled ? Theme.text.primary
                                                          : Theme.text.disabled
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                }
                            }

                            Button {
                                objectName: "userWindowBan"
                                implicitHeight: Theme.control.height
                                implicitWidth: Theme.spacing.xxl
                                enabled: window.senderId > 0
                                text: "Ban"
                                Accessible.name: "Ban user permanently"
                                onClicked: {
                                    if (window.beginVerb("ban", 0, "Banning...")) {
                                        window.banRequested(0)
                                    }
                                }
                                background: Rectangle {
                                    radius: Theme.radius.sharp
                                    color: parent.enabled && parent.hovered
                                           ? Theme.bg.elevatedHover : Theme.bg.canvas
                                    border.width: Theme.geometry.hairline
                                    border.color: !parent.enabled ? Theme.border.subtle
                                                  : parent.hovered ? Theme.destructive
                                                                   : Theme.border.subtle
                                }
                                contentItem: Text {
                                    text: parent.text
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                    color: parent.enabled ? Theme.destructive
                                                          : Theme.text.disabled
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                    font.weight: Theme.font.labelStrongWeight
                                }
                            }

                            Button {
                                objectName: "userWindowUnban"
                                implicitHeight: Theme.control.height
                                implicitWidth: Theme.spacing.xxl
                                enabled: window.senderId > 0
                                text: "Unban"
                                Accessible.name: "Unban user"
                                onClicked: {
                                    if (window.beginVerb("unban", 0, "Unbanning...")) {
                                        window.unbanRequested()
                                    }
                                }
                                background: Rectangle {
                                    radius: Theme.radius.sharp
                                    color: parent.enabled && parent.hovered
                                           ? Theme.bg.elevatedHover : Theme.bg.canvas
                                    border.width: Theme.geometry.hairline
                                    border.color: parent.enabled && parent.hovered
                                                  ? Theme.border.handleHover
                                                  : Theme.border.subtle
                                }
                                contentItem: Text {
                                    text: parent.text
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                    color: parent.enabled ? Theme.text.primary
                                                          : Theme.text.disabled
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                }
                            }
                        }

                        Text {
                            objectName: "userWindowModStatus"
                            Layout.fillWidth: true
                            visible: window.statusText.length > 0
                            text: window.statusText
                            color: window.statusKind === "failure" ? Theme.destructive
                                 : (window.statusKind === "success" ? Theme.accent
                                                                    : Theme.text.muted)
                            textFormat: Text.PlainText
                            wrapMode: Text.WordWrap
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                        }
                    }
                }

                Text {
                    Layout.fillWidth: true
                    text: "Recent messages"
                    color: Theme.text.secondary
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.headingWeight
                }

                // ── the sender's messages ───────────────────────────────
                // A recessed transcript panel inside the lifted window body:
                // the darker inset is what makes the elevated frame read as
                // highlighted rather than another flat charcoal rectangle.
                Rectangle {
                    id: messagesPanel
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    color: Theme.bg.canvas
                    radius: Theme.radius.panel
                    border.width: Theme.geometry.hairline
                    border.color: Theme.border.subtle

                    ListView {
                        id: messageList
                        objectName: "userWindowMessages"
                        anchors.fill: parent
                        anchors.margins: Theme.spacing.sm
                        clip: true
                        model: window.hasRows ? window.rows : []
                        spacing: Theme.spacing.xs
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: OverlayScrollBar { }
                        // Oldest at the top, newest at the bottom. The view
                        // rides the tail unless the viewer scrolled away.
                        onContentHeightChanged: if (window.followTail) positionViewAtEnd()
                        onMovementEnded: window.followTail = atYEnd

                        delegate: Item {
                            width: messageList.width
                            implicitHeight: rowLayout.implicitHeight + Theme.spacing.xs

                            RowLayout {
                                id: rowLayout
                                width: parent.width
                                spacing: Theme.spacing.xs

                                Text {
                                    Layout.alignment: Qt.AlignTop
                                    Layout.preferredWidth: Theme.spacing.xxl
                                    text: modelData.timeText !== undefined
                                          ? modelData.timeText : ""
                                    color: Theme.text.muted
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                }

                                Flow {
                                    id: transcriptFlow
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignTop
                                    spacing: Theme.spacing.xs

                                    Repeater {
                                        model: modelData.segments !== undefined
                                               && modelData.segments !== null
                                               && modelData.segments.length > 0
                                               ? modelData.segments
                                               : [{kind: "text",
                                                   text: modelData.displayText !== undefined
                                                         ? modelData.displayText : ""}]
                                        Loader {
                                            readonly property string key:
                                                window.emoteKeyForSegment(modelData)
                                            sourceComponent: modelData.kind !== "emote"
                                                             ? messageTextComponent
                                                             : (key !== ""
                                                                ? messageEmoteComponent
                                                                : messageEmoteFallbackComponent)

                                            Component {
                                                id: messageTextComponent
                                                Text {
                                                    text: modelData.text === undefined
                                                          || modelData.text === null
                                                          ? "" : String(modelData.text)
                                                    color: Theme.text.primary
                                                    textFormat: Text.PlainText
                                                    font.family: Theme.font.family
                                                    font.pixelSize: Theme.font.bodySize
                                                    // 261208-textwrap: cap a run
                                                    // at the flow so a long
                                                    // message wraps instead of
                                                    // being clipped at the right
                                                    // edge of the window.
                                                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                                                    width: transcriptFlow.width > 0
                                                           ? Math.min(implicitWidth,
                                                                      transcriptFlow.width)
                                                           : implicitWidth
                                                }
                                            }

                                            Component {
                                                id: messageEmoteComponent
                                                EmoteItem {
                                                    id: windowEmote
                                                    objectName: "userWindowEmote"
                                                    emoteKey: key
                                                    height: Theme.emote.height
                                                    readonly property string altName:
                                                        modelData.text === undefined
                                                        || modelData.text === null
                                                        ? "" : String(modelData.text)

                                                    // 261208-badge-hover: the window
                                                    // replays the same animated
                                                    // preview card chat does.
                                                    HoverHandler {
                                                        id: windowEmoteHover
                                                        onHoveredChanged: {
                                                            if (hovered) {
                                                                window.showEmotePreview(
                                                                    windowEmote,
                                                                    altName, key)
                                                            } else {
                                                                window.hideEmotePreview(windowEmote)
                                                            }
                                                        }
                                                    }

                                                    Component.onDestruction:
                                                        if (windowEmoteHover.hovered)
                                                            window.hideEmotePreview(windowEmote)

                                                    Text {
                                                        anchors.fill: parent
                                                        text: parent.altName
                                                        visible: !parent.hasFrame
                                                        color: Theme.text.muted
                                                        textFormat: Text.PlainText
                                                        horizontalAlignment: Text.AlignHCenter
                                                        verticalAlignment: Text.AlignVCenter
                                                        elide: Text.ElideRight
                                                        font.family: Theme.font.family
                                                        font.pixelSize: Theme.font.labelSize
                                                    }
                                                }
                                            }

                                            Component {
                                                id: messageEmoteFallbackComponent
                                                Text {
                                                    text: modelData.text === undefined
                                                          || modelData.text === null
                                                          ? "" : String(modelData.text)
                                                    color: Theme.text.primary
                                                    textFormat: Text.PlainText
                                                    font.family: Theme.font.family
                                                    font.pixelSize: Theme.font.bodySize
                                                }
                                            }
                                        }
                                    }
                                }

                                Button {
                                    objectName: "userWindowDelete"
                                    Layout.alignment: Qt.AlignTop
                                    visible: window.modActionsVisible
                                    implicitHeight: Theme.control.height
                                    implicitWidth: Theme.spacing.xxl
                                    enabled: window.senderId > 0
                                             && modelData.messageId !== undefined
                                             && String(modelData.messageId).length > 0
                                    text: "Delete"
                                    Accessible.name: "Delete this message"
                                    onClicked: {
                                        if (window.beginVerb("delete", 0, "Deleting...")) {
                                            window.deleteRequested(String(modelData.messageId))
                                        }
                                    }
                                    background: Rectangle {
                                        radius: Theme.radius.sharp
                                        color: parent.enabled && parent.hovered
                                               ? Theme.bg.elevatedHover : Theme.bg.elevated
                                        border.width: Theme.geometry.hairline
                                        border.color: parent.enabled && parent.hovered
                                                      ? Theme.border.handleHover
                                                      : Theme.border.subtle
                                    }
                                    contentItem: Text {
                                        text: parent.text
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                        color: parent.enabled ? Theme.text.primary
                                                              : Theme.text.disabled
                                        font.family: Theme.font.family
                                        font.pixelSize: Theme.font.labelSize
                                    }
                                }
                            }
                        }
                    }

                    Text {
                        anchors.centerIn: parent
                        width: Math.max(0, parent.width - 2 * Theme.spacing.md)
                        visible: !window.hasRows
                        horizontalAlignment: Text.AlignHCenter
                        text: "No recent messages from this user in this channel."
                        color: Theme.text.muted
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                    }
                }
            }
        }

        // Native resize hit-testing for a frameless window. Windows owns the
        // actual resize; these zones only report the requested edges.
        WindowResizeZones {
            objectName: "userWindowResizeZones"
            anchors.fill: parent
            windowed: window.visibility === Window.Windowed
            onResizeRequested: function(edges) {
                window.startSystemResize(edges)
            }
        }

        // The highlight frame is painted LAST so it wraps the ENTIRE window —
        // title bar and corners included. Drawn on `surface` it vanished behind
        // the full-bleed chrome bar. It has no input handlers, so clicks still
        // reach the chrome controls and the resize zones underneath.
        Rectangle {
            id: windowFrame
            objectName: "userWindowFrame"
            anchors.fill: parent
            z: 1000
            color: Theme.transparent
            border.width: Theme.geometry.focusRing
            border.color: Theme.accent
        }
    }

    // A new window opens with the Moderation setting prefill, and the
    // transcript starts parked at the newest row.
    onVisibleChanged: {
        if (visible && customMinutesField !== null) {
            customMinutesField.text = String(window.defaultTimeoutMinutes)
        }
        if (visible) {
            window.followTail = true
            if (messageList !== null && messageList !== undefined) {
                Qt.callLater(function() { messageList.positionViewAtEnd() })
            }
        } else {
            // A hidden window never leaves a preview anchored to a row that is
            // about to be destroyed with it.
            hideBadgePreview(null)
            hideEmotePreview(null)
        }
    }

    // Every refresh replaces the row list. When the viewer is riding the tail
    // (the default), keep the newest message visible after the rebuild.
    onRowsChanged: {
        if (followTail && messageList !== null && messageList !== undefined) {
            Qt.callLater(function() { messageList.positionViewAtEnd() })
        }
    }
}
