import QtQuick
import QtQuick.Controls
import "Theme"

// 261208-emote-hover: the hover preview card. ONE card serves a surface (the
// chat pane or the emote picker); the owner supplies the hovered item as the
// anchor plus the emote's opaque key, name and (picker) still image.
//
// The picture is played at preview size from the SAME decoded clip store the
// chat uses (EmoteItem + the shared animation clock), so an animated emote
// really animates. Until that clip decodes — or when the key cannot be played —
// the owner's still image is shown instead, so the card never opens blank.
// The name sits under the picture.
//
// It is a Popup only so it can float above the picker popup; it never takes
// focus, never animates in or out, and closes a beat after the owner stops
// reporting hover (so sweeping between two emotes retargets the card instead
// of blinking it). Placement prefers directly ABOVE the anchor, which keeps
// the card from ever sitting under the pointer and fighting the hover handler.
Popup {
    id: preview
    objectName: "emotePreview"

    property Item anchorItem: null
    property bool isHovered: false
    // "kick-<digits>" or "7tv-<ULID>"; empty means "no playable clip".
    property string emoteKey: ""
    property string name: ""
    // The picker row's still; the fallback until a clip decodes.
    property string imageUrl: ""
    property Item clampItem: null

    // Test/owner compatibility: the card's label is its name.
    property alias text: preview.name

    // A chat emote is 28px tall; the preview is deliberately bigger but still
    // a tooltip, not a panel.
    property int imageSize: Theme.emotePreview.imageSize
    property int maxWidth: Theme.emotePreview.maxWidth
    // 261208-emote-hover-later: the owner wants the card the instant the
    // pointer lands on an emote. The hide grace below still prevents a blink
    // when sweeping between two emotes.
    property int hoverDelayMs: 0
    // A retarget keeps the card alive across the gap between two anchors.
    property int hideDelayMs: 140

    // The attached Window lookup is not a binding: children are created before
    // QuickTest inserts the root into its window (the AppToolTip rule).
    property var hostWindow: null
    parent: hostWindow ? hostWindow.contentItem : null
    popupType: Popup.Item
    focus: false
    modal: false
    dim: false
    closePolicy: Popup.NoAutoClose
    // Above the picker popup (its overlay item sits at z 0); a later-opened
    // popup also wins the stacking order.
    z: 2000
    enter: null
    exit: null
    verticalPadding: Theme.spacing.sm
    horizontalPadding: Theme.spacing.sm

    width: Math.min(maxWidth,
                    Math.max(imageSize, nameMetrics.advanceWidth)
                    + 2 * horizontalPadding)
    height: card.implicitHeight + 2 * verticalPadding

    TextMetrics {
        id: nameMetrics
        text: preview.name
        font.family: Theme.font.family
        font.pixelSize: Theme.font.headingSize
        font.weight: Theme.font.headingWeight
    }

    Timer {
        id: hoverTimer
        interval: preview.hoverDelayMs
        repeat: false
        onTriggered: preview.openPreview()
    }

    Timer {
        id: hideTimer
        interval: preview.hideDelayMs
        repeat: false
        onTriggered: preview.close()
    }

    function resolveHostWindow() {
        hostWindow = anchorItem ? anchorItem.Window.window : null
        if (hostWindow !== null) {
            if (visible) {
                recomputePlacement()
            }
            reevaluate()
        }
    }

    Component.onCompleted: Qt.callLater(resolveHostWindow)
    onAnchorItemChanged: Qt.callLater(resolveHostWindow)

    function clamp(value, low, high) {
        return Math.max(low, Math.min(value, Math.max(low, high)))
    }

    function ready() {
        return anchorItem !== null && anchorItem !== undefined
            && anchorItem.visible !== false && hostWindow !== null
            && (name.length > 0 || emoteKey.length > 0 || imageUrl.length > 0)
    }

    function openPreview() {
        if (!ready()) {
            close()
            return
        }
        recomputePlacement()
        if (!visible) {
            open()
        }
    }

    function reevaluate() {
        if (isHovered && ready()) {
            hideTimer.stop()
            if (!visible) {
                hoverTimer.restart()
            }
            return
        }
        hoverTimer.stop()
        // Keep the card for a beat so a sweep between two anchors retargets it
        // rather than closing and re-opening.
        if (visible) {
            hideTimer.restart()
        } else {
            hideTimer.stop()
        }
    }

    // Directly above the anchor, centred on it — the owner asked for the
    // preview "on top of the emote", and above can never sit under the pointer
    // and fight the hover handler. Horizontal clamping stays inside the
    // owner's surface; vertical room is measured against the WINDOW so a
    // top-of-pane emote still previews upward instead of covering its
    // neighbours. Only a window-top anchor falls below.
    function recomputePlacement() {
        if (!anchorItem || hostWindow === null) {
            return
        }
        const coordinateRoot = hostWindow.contentItem
        const anchorPoint = anchorItem.mapToItem(coordinateRoot, 0, 0)
        const clampTarget = clampItem !== null ? clampItem : coordinateRoot
        const clampPoint = clampTarget.mapToItem(coordinateRoot, 0, 0)
        const inset = Theme.spacing.xs
        const safeLeft = clampPoint.x + inset
        const safeRight = clampPoint.x + clampTarget.width - inset
        const windowTop = inset
        const windowBottom = coordinateRoot.height - inset
        const anchorTop = anchorPoint.y
        const anchorBottom = anchorTop + anchorItem.height
        const anchorCenter = anchorPoint.x + anchorItem.width / 2
        const gap = Theme.spacing.xs

        x = clamp(anchorCenter - width / 2, safeLeft, safeRight - width)

        const aboveY = anchorTop - height - gap
        const belowY = anchorBottom + gap
        if (aboveY >= windowTop) {
            placement.side = "above"
            y = aboveY
        } else if (belowY + height <= windowBottom) {
            placement.side = "below"
            y = belowY
        } else {
            // A window shorter than the card: keep it on the side with more
            // room, clamped into the window.
            const aboveRoom = Math.max(0, anchorTop - windowTop)
            const belowRoom = Math.max(0, windowBottom - anchorBottom)
            placement.side = aboveRoom >= belowRoom ? "above" : "below"
            y = clamp(placement.side === "above" ? aboveY : belowY,
                      windowTop, windowBottom - height)
        }
    }

    QtObject {
        id: placement
        property string side: "above"
    }

    onIsHoveredChanged: reevaluate()
    onVisibleChanged: {
        if (!visible) {
            hoverTimer.stop()
            hideTimer.stop()
        }
    }
    onOpened: recomputePlacement()
    onWidthChanged: if (visible) recomputePlacement()
    onHeightChanged: if (visible) recomputePlacement()
    // A retarget can change both the card size and the picture; keep the card
    // glued to the new anchor.
    onNameChanged: if (visible) recomputePlacement()
    onEmoteKeyChanged: if (visible) recomputePlacement()
    onImageUrlChanged: if (visible) recomputePlacement()

    Connections {
        target: preview.anchorItem
        function onXChanged() { if (preview.visible) preview.recomputePlacement() }
        function onYChanged() { if (preview.visible) preview.recomputePlacement() }
        function onWidthChanged() { if (preview.visible) preview.recomputePlacement() }
        function onHeightChanged() { if (preview.visible) preview.recomputePlacement() }
        function onVisibleChanged() { preview.reevaluate() }
    }

    Connections {
        target: preview.clampItem
        function onXChanged() { if (preview.visible) preview.recomputePlacement() }
        function onYChanged() { if (preview.visible) preview.recomputePlacement() }
        function onWidthChanged() { if (preview.visible) preview.recomputePlacement() }
        function onHeightChanged() { if (preview.visible) preview.recomputePlacement() }
    }

    Connections {
        target: preview.hostWindow
        function onWidthChanged() { if (preview.visible) preview.recomputePlacement() }
        function onHeightChanged() { if (preview.visible) preview.recomputePlacement() }
    }

    // A real outline separates the card from busy chat/picker content behind
    // it — subtle is too quiet over animated emotes, so use the strong edge
    // the user card established for floating surfaces.
    background: Rectangle {
        radius: Theme.radius.pill
        color: Theme.bg.raised
        border.width: Theme.geometry.hairline
        border.color: Theme.border.strong
    }

    contentItem: Column {
        id: card
        spacing: Theme.spacing.xs

        Item {
            width: card.width
            height: preview.imageSize

            EmoteItem {
                id: previewEmote
                objectName: "previewEmote"
                anchors.fill: parent
                emoteKey: preview.emoteKey
                visible: preview.emoteKey.length > 0
            }

            // The owner's still (the picker) until the animated clip decodes.
            // Chat emotes are already decoded, so this stays hidden there.
            Image {
                id: previewStill
                objectName: "previewStill"
                anchors.fill: parent
                source: preview.imageUrl
                asynchronous: true
                cache: true
                fillMode: Image.PreserveAspectFit
                sourceSize.width: preview.imageSize
                sourceSize.height: preview.imageSize
                visible: source.toString() !== "" && status === Image.Ready
                         && !previewEmote.hasFrame
            }
        }

        Text {
            id: nameLabel
            objectName: "emotePreviewName"
            width: card.width
            text: preview.name
            color: Theme.text.primary
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            maximumLineCount: 1
            font.family: Theme.font.family
            font.pixelSize: Theme.font.headingSize
            font.weight: Theme.font.headingWeight
        }
    }
}
