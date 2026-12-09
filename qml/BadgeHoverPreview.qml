import QtQuick
import QtQuick.Controls
import "Theme"

// 261208-badge-preview: the badge hover preview card, the badge twin of
// EmoteHoverPreview. A badge is 18px in the chat row — too small to read — so
// hovering shows the SAME artwork enlarged above the badge, with the shared
// BadgeLabels name under it. A text-only badge enlarges its label instead, so
// the card is never blank.
//
// It is display-only: badges are NOT controls, so the card never offers a
// click target and the card itself takes no input. It is a Popup only so it
// can float above chat/picker content; it never takes focus and closes a beat
// after the owner stops reporting hover (so sweeping between two badges
// retargets instead of blinking).
Popup {
    id: preview
    objectName: "badgePreview"

    property Item anchorItem: null
    property bool isHovered: false
    // The shared BadgeLabels label (already assembled by the owner).
    property string text: ""
    // The badge's own artwork; empty for a legacy text-only badge.
    property string imageUrl: ""
    property Item clampItem: null

    // A chat badge is 18px; the preview is deliberately bigger but still a
    // tooltip, not a panel.
    property int imageSize: Theme.badgePreview.imageSize
    property int maxWidth: Theme.badgePreview.maxWidth
    property int hoverDelayMs: 0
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
    z: 2000
    enter: null
    exit: null
    verticalPadding: Theme.spacing.sm
    horizontalPadding: Theme.spacing.sm

    width: Math.min(maxWidth,
                    Math.max(imageSize, labelMetrics.advanceWidth)
                    + 2 * horizontalPadding)
    height: card.implicitHeight + 2 * verticalPadding

    TextMetrics {
        id: labelMetrics
        text: preview.text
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
            && (text.length > 0 || imageUrl.length > 0)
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
        // Keep the card for a beat so a sweep between two badges retargets it
        // rather than closing and re-opening.
        if (visible) {
            hideTimer.restart()
        } else {
            hideTimer.stop()
        }
    }

    // Directly above the anchor, centred on it — never under the pointer, so
    // it can never fight the hover handler. Clamping keeps it horizontally
    // inside the owner's surface; a window-top anchor falls below instead.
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
    onTextChanged: if (visible) recomputePlacement()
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

            Image {
                id: badgePicture
                objectName: "badgePreviewImage"
                anchors.fill: parent
                source: preview.imageUrl
                asynchronous: true
                cache: true
                fillMode: Image.PreserveAspectFit
                sourceSize.width: preview.imageSize
                sourceSize.height: preview.imageSize
                visible: source.toString() !== "" && status === Image.Ready
            }

            // A text-only badge (or artwork that failed) enlarges its label so
            // the card still explains what was hovered.
            Text {
                id: badgeFallback
                objectName: "badgePreviewText"
                anchors.fill: parent
                visible: !badgePicture.visible && preview.text.length > 0
                text: preview.text
                color: Theme.text.primary
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                elide: Text.ElideRight
                maximumLineCount: 2
                font.family: Theme.font.family
                font.pixelSize: Theme.font.headingSize
                font.weight: Theme.font.headingWeight
            }
        }

        Text {
            id: label
            objectName: "badgePreviewName"
            width: card.width
            // Only used when the artwork is showing (picture + name). A
            // text-only badge is enlarged once, in the box above.
            visible: badgePicture.visible
            text: preview.text
            color: Theme.text.primary
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
            maximumLineCount: 1
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
        }
    }
}
