import QtQuick
import QtQuick.Controls
import QtQml.Models
import "Theme"

// The hand-written tab row (D2-01/D2-04): a Repeater of TabHeaders inside a
// horizontally scrollable strip, the inline add field, Ctrl+1..9 switching,
// and the drag-reorder insertion line. The 48px bar surface itself
// (bg.elevated + the 1px bottom rule) belongs to Main.qml; this row lives
// inside it. Stock TabBar/TabButton are deliberately not used — the locked
// interaction set (field swap, badge↔✕ slot, drag reorder, shrink-then-
// scroll) exceeds what they provide.
Item {
    id: bar

    // Plan 03: only `strip` clips. The standalone overflow scrollbar is a
    // root sibling below the 32px interactive row, never clipped by it.
    clip: false

    // Zero-tabs detection for Main.qml's empty panel (D-06).
    readonly property alias tabCount: tabs.count

    // Test seam (02-07): the QML drag suite reads delegate geometry through
    // this alias — tabRow.children[i] is the i-th TabHeader in row order.
    readonly property alias tabRow: rowRoot

    // Popups are not Items, so the tooltips are absent from every `children`
    // walk. Plan 03 exposes them explicitly for owner/test assertions.
    readonly property QtObject addButtonTip: addButtonTooltip
    readonly property QtObject invalidSlugTip: invalidSlugTooltip

    // True while the inline add field is swapped in for the "+".
    property bool fieldVisible: false
    // True while the field holds a locally-rejected slug (CONN-01: it
    // never crossed the ChatSource seam — destructive border + rule
    // ToolTip, text preserved, no tab created).
    property bool invalid: false
    // The field's measured width at open time — the 200px cap expands
    // toward the bar's right edge (D2-04). Measured imperatively so the
    // field's own width never feeds back into the row layout.
    property real fieldWidth: 200

    // Drag-reorder bookkeeping (D2-08): the dragged row index and the live
    // insertion point in reduced-list terms; -1 = no drag in flight.
    property int dragFrom: -1
    property int dragInsertion: -1
    property bool dragCanceled: false
    // The insertion line's x in content coordinates.
    property real insertLineX: 0

    // Guard for the pressed scrollbar → contentX write-back (§7.4).
    property bool syncingStrip: false

    readonly property bool dragging: dragFrom >= 0

    function openAddField() {
        if (fieldVisible) {
            addField.forceActiveFocus()
            return
        }
        const origin = addControl.mapToItem(bar, 0, 0)
        fieldWidth = Math.max(Theme.tab.minWidth,
                              Math.min(200, bar.width - origin.x - Theme.spacing.sm))
        fieldVisible = true
        addField.clear()
        addField.forceActiveFocus()
    }

    function closeAddField() {
        invalid = false
        fieldVisible = false
    }

    // Keep the active tab fully inside the strip. Appending or activating a
    // tab to the right of the viewport otherwise scrolls it out of sight, so
    // the add field just collapses with no visible change.
    function scrollActiveIntoView() {
        if (!tabModel || tabModel.activeRow < 0 || !tabs) {
            return
        }
        const item = tabs.itemAt(tabModel.activeRow)
        if (!item) {
            return
        }
        const margin = Theme.spacing.sm
        const maxX = Math.max(0, strip.contentWidth - strip.width)
        if (item.x < strip.contentX) {
            strip.contentX = Math.max(0, item.x - margin)
        } else if (item.x + item.width > strip.contentX + strip.width) {
            strip.contentX = Math.min(maxX,
                item.x + item.width - strip.width + margin)
        }
    }

    // --- drag-reorder: the bar owns the line and the moveRows commit -----
    function beginDrag(from, sceneX) {
        dragFrom = from
        dragCanceled = false
        updateDrag(from, sceneX)
    }

    function updateDrag(from, sceneX) {
        if (dragFrom < 0 || dragCanceled) {
            return
        }
        dragFrom = from
        dragInsertion = insertionAt(from, sceneX)
        // Line position in content coordinates: before the pre-move row
        // the drop displaces, or past the last tab for an append.
        const dest = dragInsertion > from ? dragInsertion + 1 : dragInsertion
        if (dest >= tabs.count) {
            const last = tabs.itemAt(tabs.count - 1)
            insertLineX = last.x + last.width + Theme.spacing.sm / 2
        } else {
            insertLineX = tabs.itemAt(dest).x - Theme.spacing.sm / 2
        }
    }

    // The reduced-list insertion point: the count of OTHER tabs whose
    // center sits left of the cursor (scene → bar → content coordinates).
    function insertionAt(from, sceneX) {
        const x = mapFromItem(null, sceneX, 0).x + strip.contentX
        let ins = 0
        for (let i = 0; i < tabs.count; ++i) {
            if (i === from) {
                continue
            }
            const item = tabs.itemAt(i)
            if (item && x < item.x + item.width / 2) {
                break
            }
            ++ins
        }
        return ins
    }

    function commitDrag(from, sceneX) {
        if (dragFrom < 0) {
            return
        }
        const ins = dragCanceled ? -1 : insertionAt(from, sceneX)
        endDrag()
        // Reduced-list rule: insertionAt excludes the dragged tab, so
        // ins === from is the only "dropped where it already was" value.
        // ins === from + 1 is a legitimate one-slot move right — Qt's
        // full-list no-op window does not apply to a reduced-list index.
        if (ins < 0 || ins === from) {
            return // canceled, or dropped where it already was
        }
        // Qt convention: destinationChild is the PRE-move insertion point —
        // moving down passes finalIndex + 1 (verified in TestTabModel).
        const dest = ins > from ? ins + 1 : ins
        // TabListModel is a flat registry: moveRows rejects any non-root
        // parent. index(-1, -1) is the invalid QModelIndex QML can build —
        // passing a real row index as the parent silently swallows EVERY
        // reorder (not just the rightward one).
        const root = tabModel.index(-1, -1)
        tabModel.moveRow(root, from, root, dest)
    }

    function endDrag() {
        dragFrom = -1
        dragInsertion = -1
        dragCanceled = false
    }

    function cancelDrag() {
        dragCanceled = true
        dragInsertion = -1
    }

    // --- shrink-then-scroll sizing (D2-04) -------------------------------
    // -1 renders each tab at its natural clamped width; a >= 80 value is
    // the uniform shrunk share once the natural widths stop fitting. Past
    // the 80px floor the strip scrolls horizontally.
    readonly property real shrinkTarget: {
        const n = tabs.count
        if (n === 0) {
            return -1
        }
        const footprint = (fieldVisible ? fieldWidth : Theme.tab.addButtonWidth)
                          + Theme.spacing.sm
        const avail = strip.width - footprint - (n - 1) * Theme.spacing.sm
        if (sumPreferred() <= avail) {
            return -1
        }
        return Math.max(Theme.tab.minWidth,
                        Math.min(Theme.tab.maxWidth, avail / n))
    }

    function sumPreferred() {
        let total = 0
        for (let i = 0; i < tabs.count; ++i) {
            const item = tabs.itemAt(i)
            total += item ? item.preferredWidth : 0
        }
        return total
    }

    // Zero tabs (D-06): the inline field auto-opens, focused. Deferred one
    // event-loop turn so the row layout has settled before the field's
    // width is measured.
    //
    // Both triggers defer and re-check: a Repeater over an already populated
    // model still reports count 0 during construction, and every model reset
    // briefly reports 0 too. Opening on either transient state left the field
    // open on any launch that restored tabs. The model's active-row pointer
    // is authoritative: a non-empty registry always has one active row, an
    // empty one reports -1.
    //
    // 05-08 (D5-21/D5-22): Application's launch restore owns the first paint.
    // Until it reports completion this claim is refused, and the binding is
    // re-evaluated (and the claim re-run) when the registry flips the flag —
    // a restored workspace always wins over the empty state.
    property bool launchRestoreReady: tabModel ? tabModel.launchRestoreComplete : true

    onLaunchRestoreReadyChanged: Qt.callLater(bootstrapFieldIfEmpty)

    function bootstrapFieldIfEmpty() {
        if (!launchRestoreReady) {
            return
        }
        const empty = !tabModel || tabModel.activeRow < 0
        if (empty && tabs.count === 0) {
            openAddField()
        }
    }

    Component.onCompleted: Qt.callLater(bootstrapFieldIfEmpty)
    onTabCountChanged: {
        Qt.callLater(bootstrapFieldIfEmpty)
        Qt.callLater(bar.scrollActiveIntoView)
    }

    Connections {
        target: tabModel
        function onActiveRowChanged() {
            Qt.callLater(bar.scrollActiveIntoView)
        }
    }

    Flickable {
        id: strip
        objectName: "tabStripFlickable"
        x: 0
        y: 0
        width: bar.width
        height: Theme.tab.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.HorizontalFlick
        contentWidth: rowRoot.width
        contentHeight: height

        // Wheel scrolls the row once it overflows (the standalone 8px
        // OverlayScrollBar below handles drag).
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onWheel: (wheel) => {
                strip.contentX = Math.max(
                    0, Math.min(strip.contentWidth - strip.width,
                                strip.contentX - wheel.angleDelta.y))
            }
        }

        Row {
            id: rowRoot
            y: 0
            spacing: Theme.spacing.sm

            Repeater {
                id: tabs
                model: tabModel
                delegate: TabHeader {
                    slug: model.slug
                    tabState: model.state
                    unreadCount: model.unread
                    isActive: model.active
                    // 05-15 (D5-07): the five status roles reach every
                    // delegate. Only statusKnown/live gate the background
                    // live mark; viewers/exactViewers/title stay bound data
                    // for the tab (the active strip owns their display).
                    statusKnown: model.statusKnown
                    live: model.live
                    viewers: model.viewers
                    exactViewers: model.exactViewers
                    title: model.title
                    forcedWidth: bar.shrinkTarget
                    suppressHover: bar.dragging

                    onDragStarted: (from, sceneX) => bar.beginDrag(from, sceneX)
                    onDragMoved: (from, sceneX) => bar.updateDrag(from, sceneX)
                    onDragFinished: (from, sceneX) => bar.commitDrag(from, sceneX)
                    onDragAborted: (from) => bar.endDrag()
                }
                onItemAdded: Qt.callLater(bar.scrollActiveIntoView)
            }

            // --- the add control: "+" swaps into the inline field --------
            Item {
                id: addControl
                objectName: "addControl"
                height: Theme.tab.height
                width: fieldVisible ? fieldWidth : Theme.tab.addButtonWidth

                ToolButton {
                    id: addButton
                    objectName: "addChannelButton"
                    visible: !bar.fieldVisible
                    anchors.fill: parent

                    Accessible.name: "Add channel"

                    contentItem: Text {
                        text: "+"
                        color: addButton.hovered ? Theme.text.primary
                                                : Theme.text.secondary
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.bodySize
                        font.weight: Theme.font.labelWeight
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: Theme.radius.control
                        color: addButton.hovered ? Theme.bg.elevatedHover
                                                 : Theme.transparent
                    }

                    HoverHandler {
                        id: addButtonHover
                        objectName: "addButtonHover"
                    }

                    onClicked: bar.openAddField()
                }

                TextField {
                    id: addField
                    objectName: "addChannelField"
                    visible: bar.fieldVisible
                    anchors.fill: parent
                    placeholderText: "Channel name…"
                    color: Theme.text.primary
                    placeholderTextColor: Theme.text.muted
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.bodySize
                    font.weight: Theme.font.bodyWeight
                    selectByMouse: true
                    Accessible.name: "Channel name"
                    Accessible.description: bar.invalid
                        ? "Channel names use lowercase letters, numbers, hyphens and underscores."
                        : ""
                    background: Rectangle {
                        radius: Theme.radius.sharp
                        color: Theme.bg.field
                        border.width: (bar.invalid || addField.activeFocus)
                                      ? Theme.geometry.focusRing
                                      : Theme.geometry.hairline
                        border.color: bar.invalid ? Theme.destructive
                                      : addField.activeFocus ? Theme.accent
                                      : addFieldHover.hovered ? Theme.border.handleHover
                                                              : Theme.border.control
                        HoverHandler {
                            id: addFieldHover
                        }
                    }

                    onAccepted: {
                        const raw = text.trim().toLowerCase()
                        if (raw === "") {
                            return // empty-after-trim: a no-op
                        }
                        if (tabModel.openChannel(raw)) {
                            addField.clear()
                            bar.closeAddField()
                        } else {
                            // CONN-01: the slug never crossed the seam —
                            // text stays, the border turns destructive, the
                            // validation-only tooltip states the rule, no tab
                            // is created. `invalid` drives showValidation().
                            bar.invalid = true
                        }
                    }
                    onTextChanged: {
                        bar.invalid = false
                    }
                    // Losing focus to another surface (the composer, settings,
                    // another control) collapses the field, matching the
                    // click-away expectation. A reopen starts fresh; the app
                    // keeps no hidden editing mode.
                    onActiveFocusChanged: {
                        if (!activeFocus && bar.fieldVisible) {
                            bar.closeAddField()
                        }
                    }
                    Keys.onEscapePressed: {
                        addField.clear()
                        bar.closeAddField()
                    }
                }
            }
        }

        // The 2px accent insertion line at the live drop index (D2-08),
        // inside the clipped strip at content coordinates.
        Rectangle {
            id: insertionLine
            objectName: "tabInsertionLine"
            visible: bar.dragging && bar.dragInsertion >= 0 && !bar.dragCanceled
            x: bar.insertLineX
            y: 0
            width: Theme.geometry.focusRing
            height: Theme.tab.height
            color: Theme.accent
        }
    }

    // The standalone horizontal overflow scrollbar (§7.4). A root sibling of
    // `strip`, never attached to or clipped by it: y=32..40, z=10.
    OverlayScrollBar {
        id: tabStripScrollBar
        objectName: "tabStripScrollBar"
        parent: bar
        x: 0
        y: Theme.tab.height
        width: bar.width
        height: Theme.spacing.sm
        z: 10
        orientation: Qt.Horizontal
        visible: strip.contentWidth > strip.width
        position: strip.visibleArea.xPosition
        size: strip.visibleArea.widthRatio

        // Pressed drag writes Flickable state; a guard keeps wheel/drag
        // changes flowing back through the bindings without a loop.
        onPositionChanged: {
            if (!bar.syncingStrip && pressed) {
                bar.syncingStrip = true
                strip.contentX = Math.max(0, position * (strip.contentWidth
                                                         - strip.width))
                bar.syncingStrip = false
            }
        }

        // ScrollBar writes `position` itself while its handle is dragged,
        // which severs the binding above. Restore it on release so the handle
        // always reports the Flickable's real position again.
        onPressedChanged: {
            if (!pressed) {
                position = Qt.binding(function() {
                    return strip.visibleArea.xPosition
                })
            }
        }
    }

    // Plan 03 tooltips: explicit HoverHandler sources, never `hovered`.
    AppToolTip {
        id: addButtonTooltip
        objectName: "addButtonTooltip"
        anchorItem: addButton
        isHovered: addButtonHover.hovered
        text: "Add channel"
    }

    // Validation-only: opens solely through showValidation() from a rejected
    // submit; focus/hover never open it, and clearing `invalid` cancels it.
    AppToolTip {
        id: invalidSlugTooltip
        objectName: "invalidSlugTooltip"
        anchorItem: addField
        validationOnly: true
        text: "Channel names use lowercase letters, numbers, hyphens and underscores."
    }

    onInvalidChanged: {
        if (invalid) {
            invalidSlugTooltip.showValidation()
        } else {
            invalidSlugTooltip.cancelValidation()
        }
    }

    // Esc mid-drag cancels to the origin index; the drop becomes a no-op.
    Shortcut {
        sequence: "Escape"
        enabled: bar.dragging
        onActivated: bar.cancelDrag()
    }

    // Ctrl+1..8 select tabs by current order; Ctrl+9 selects the last
    // (browser convention). Selection clears the badge like a click.
    // Instantiator (not Repeater) — the documented factory for non-visual
    // QObject delegates; Repeater is Item-only.
    Instantiator {
        model: 8
        delegate: Shortcut {
            required property int index
            sequence: "Ctrl+" + (index + 1)
            onActivated: {
                if (index < tabs.count) {
                    tabModel.select(index)
                    tabModel.clearUnread(index)
                }
            }
        }
    }

    Shortcut {
        sequence: "Ctrl+9"
        onActivated: {
            if (tabs.count > 0) {
                const last = tabs.count - 1
                tabModel.select(last)
                tabModel.clearUnread(last)
            }
        }
    }
}
