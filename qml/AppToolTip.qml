import QtQuick
import QtQuick.Controls
import "Theme"

// The one Phase 6 tooltip surface. Owners supply explicit hover state; this
// component owns timing, validation, placement, skin and lifetime. It never
// takes focus and never changes the window's activeFocusItem.
Popup {
    id: tip
    objectName: "appToolTip"

    property Item anchorItem: null
    // QML aliases can only target ids, not properties. This read-only binding
    // preserves the requested targetItem API while keeping anchorItem assignable.
    readonly property Item targetItem: anchorItem
    property bool isHovered: false
    property bool validationOnly: false
    property bool forceVisible: false
    // Owner amendment (2026-12-01): focus may NOT be a trigger. A tooltip whose
    // anchor is a text field would then flash its hint on every click into the
    // field — the composer hint showed constantly while typing. Default stays
    // true so every other surface keeps its focus-open behavior.
    property bool openOnFocus: true
    property Item clampItem: null
    property string text: ""

    readonly property bool tipVisible: visible
    readonly property int hoverDelayMs: 400
    readonly property int focusDelayMs: 0
    readonly property int timeoutMs: 4000
    readonly property string placementSide: placement.side
    readonly property alias tipText: tipLabel

    // The attached Window lookup is not a binding: child objects are created
    // before QuickTest inserts the root into its window. Resolve it one event
    // turn later (and again if an owner retargets the anchor).
    //
    // `var`, not `Window`: `anchorItem.Window.window` is a QQuickWindow, which
    // a `Window`-typed property rejects whenever the host was not created from
    // the QML Window type (the QtTest harness, or any embedding that supplies
    // its own QQuickWindow). The tooltip then silently never opens.
    property var hostWindow: null
    parent: hostWindow ? hostWindow.contentItem : null
    popupType: Popup.Item
    focus: false
    modal: false
    dim: false
    closePolicy: Popup.NoAutoClose
    z: 1000
    enter: null
    exit: null
    verticalPadding: Theme.spacing.xs
    horizontalPadding: Theme.spacing.sm

    width: Math.max(0, Math.min(tipLabel.implicitWidth + 2 * horizontalPadding,
                                Theme.popover.width,
                                Math.max(0, placement.clampWidth - 2 * Theme.spacing.sm)))
    height: tipLabel.implicitHeight + 2 * verticalPadding

    QtObject {
        id: placement
        property string side: "below"
        property real clampWidth: hostWindow ? hostWindow.width : 0
    }

    Timer {
        id: hoverTimer
        interval: tip.hoverDelayMs
        repeat: false
        onTriggered: tip.openTip()
    }

    Timer {
        id: timeoutTimer
        interval: tip.timeoutMs
        repeat: false
        onTriggered: tip.close()
    }

    Timer {
        id: forceTimer
        interval: tip.timeoutMs
        repeat: false
        onTriggered: {
            tip.forceVisible = false
            tip.close()
        }
    }

    function resolveHostWindow() {
        hostWindow = anchorItem ? anchorItem.Window.window : null
        if (hostWindow !== null) {
            reevaluate()
        }
    }

    Component.onCompleted: Qt.callLater(resolveHostWindow)
    onAnchorItemChanged: Qt.callLater(resolveHostWindow)

    function clamp(value, low, high) {
        return Math.max(low, Math.min(value, Math.max(low, high)))
    }

    function openTip() {
        if (!anchorItem || anchorItem.visible === false || hostWindow === null) {
            close()
            return
        }
        recomputePlacement()
        if (!visible) {
            open()
            timeoutTimer.restart()
        }
    }

    function showValidation() {
        forceVisible = true
        forceTimer.restart()
        timeoutTimer.restart()
        openTip()
    }

    function cancelValidation() {
        forceVisible = false
        forceTimer.stop()
        timeoutTimer.stop()
        close()
    }

    function reevaluate() {
        hoverTimer.stop()
        if (!anchorItem || anchorItem.visible === false || hostWindow === null) {
            timeoutTimer.stop()
            close()
            return
        }
        if (forceVisible) {
            openTip()
            return
        }
        if (validationOnly) {
            close()
            return
        }
        if (tip.openOnFocus && anchorItem.activeFocus) {
            openTip()
        } else if (isHovered) {
            if (!visible) {
                hoverTimer.restart()
            }
        } else {
            timeoutTimer.stop()
            close()
        }
    }

    function recomputePlacement() {
        if (!anchorItem || hostWindow === null) {
            return
        }
        const coordinateRoot = hostWindow.contentItem
        const anchorPoint = anchorItem.mapToItem(coordinateRoot, 0, 0)
        const clampTarget = clampItem !== null ? clampItem : coordinateRoot
        const clampPoint = clampTarget.mapToItem(coordinateRoot, 0, 0)
        const inset = Theme.spacing.sm
        const safeLeft = clampPoint.x + inset
        const safeTop = clampPoint.y + inset
        const safeRight = clampPoint.x + clampTarget.width - inset
        const safeBottom = clampPoint.y + clampTarget.height - inset
        const anchorLeft = anchorPoint.x
        const anchorTop = anchorPoint.y
        const anchorBottom = anchorTop + anchorItem.height

        placement.clampWidth = clampTarget.width
        x = clamp(anchorLeft, safeLeft, safeRight - width)

        const belowY = anchorBottom + Theme.spacing.xs
        const aboveY = anchorTop - height - Theme.spacing.xs
        const belowFits = belowY + height <= safeBottom
        const aboveFits = aboveY >= safeTop
        if (belowFits) {
            placement.side = "below"
            y = belowY
        } else if (aboveFits) {
            placement.side = "above"
            y = aboveY
        } else {
            const belowRoom = Math.max(0, safeBottom - anchorBottom)
            const aboveRoom = Math.max(0, anchorTop - safeTop)
            placement.side = belowRoom >= aboveRoom ? "below" : "above"
            y = clamp(placement.side === "below" ? belowY : aboveY,
                      safeTop, safeBottom - height)
        }
    }

    onIsHoveredChanged: reevaluate()
    onValidationOnlyChanged: reevaluate()
    onForceVisibleChanged: {
        if (forceVisible) {
            forceTimer.restart()
            reevaluate()
        } else {
            forceTimer.stop()
            timeoutTimer.stop()
            close()
        }
    }
    onClampItemChanged: if (visible) recomputePlacement()
    onVisibleChanged: if (visible) recomputePlacement()
    onWidthChanged: if (visible) recomputePlacement()
    onHeightChanged: if (visible) recomputePlacement()
    onOpened: {
        recomputePlacement()
        timeoutTimer.restart()
    }

    Connections {
        target: tip.anchorItem
        function onXChanged() { if (tip.visible) tip.recomputePlacement() }
        function onYChanged() { if (tip.visible) tip.recomputePlacement() }
        function onWidthChanged() { if (tip.visible) tip.recomputePlacement() }
        function onHeightChanged() { if (tip.visible) tip.recomputePlacement() }
        function onVisibleChanged() { tip.reevaluate() }
        function onActiveFocusChanged() { tip.reevaluate() }
    }

    Connections {
        target: tip.clampItem
        function onXChanged() { if (tip.visible) tip.recomputePlacement() }
        function onYChanged() { if (tip.visible) tip.recomputePlacement() }
        function onWidthChanged() { if (tip.visible) tip.recomputePlacement() }
        function onHeightChanged() { if (tip.visible) tip.recomputePlacement() }
    }

    Connections {
        target: tip.hostWindow
        function onWidthChanged() { if (tip.visible) tip.recomputePlacement() }
        function onHeightChanged() { if (tip.visible) tip.recomputePlacement() }
    }

    background: Rectangle {
        radius: Theme.radius.control
        color: Theme.bg.raised
        border.width: Theme.geometry.hairline
        border.color: Theme.border.strong
    }

    contentItem: Text {
        id: tipLabel
        objectName: "appToolTipText"
        text: tip.text
        color: Theme.text.primary
        textFormat: Text.PlainText
        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
        font.family: Theme.font.family
        font.pixelSize: Theme.font.labelSize
        font.weight: Theme.font.labelWeight
        width: Math.max(0, tip.availableWidth)
        height: implicitHeight
    }
}
