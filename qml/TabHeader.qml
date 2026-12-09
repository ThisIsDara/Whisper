import QtQuick
import QtQuick.Controls
import "Theme"

// One tab delegate (D2-02/D2-07): an 8px state dot, the slug, and one fixed
// 28x32 trailing slot that shows the accent unread badge and swaps to a
// close glyph on hover — the slot never changes width, so the badge→✕
// swap causes no layout shift. Click selects + clears the badge (the
// always-clears rule includes the active tab), middle-click closes, and a
// 4px-threshold DragHandler reports reorder progress to the bar through
// signals; the bar owns the insertion line and the moveRows commit.
//
// Plan 03 adds the compact Midnight surface (2px top corners, square
// bottom, accent active rule), a visible 2px accent focus boundary, Delete-on-
// focused-tab close, `Accessible.selected`, and Popup-based AppToolTips.
//
// Every value arrives as a binding from TabBar's Repeater delegate. The
// registry role named "state" binds to `tabState` because Item already
// owns a `state` property — the classic role-name injection would resolve
// against Item.state instead, so the delegate binds explicitly.
Rectangle {
    id: header

    property string slug: ""
    property int tabState: 0
    property int unreadCount: 0
    property bool isActive: false
    // -1 renders the natural clamped width; a >= 80 value is the bar's
    // shrink pass (D2-04).
    property real forcedWidth: -1
    // The bar sets this while any drag is in flight so hover feedback
    // never fights the dragged fill.
    property bool suppressHover: false

    // 05-15 (D5-07): the status roles the production TabBar delegate binds.
    // QML never formats a number (D5-08), so `viewers` is the pre-built
    // compact copy and `exactViewers` the raw qint64. Count and title stay
    // bound data on the tab; the ACTIVE strip is the only place they render.
    property bool statusKnown: false
    property bool live: false
    property string viewers: ""
    property double exactViewers: -1
    property string title: ""

    // D5-01: the background live mark. The ACTIVE tab deliberately shows no
    // tab mark — ChatView's 28px status strip owns that surface — so this is
    // strictly a background-tab signal.
    readonly property bool showLiveMark: header.statusKnown && header.live
        && !header.isActive
    // The slug (and the preferred width) shift by the mark plus its gap ONLY
    // while the background mark is visible, so an offline/unknown tab keeps
    // today's exact geometry.
    readonly property int liveMarkShift: header.showLiveMark
        ? Theme.tab.liveMarkSize + Theme.spacing.xs : 0

    // The tab's index in the Row positioner — the attached property
    // refreshes on every sibling-order change (rowsMoved included), which
    // the delegate's own context `index` is not guaranteed to do mid-move.
    readonly property int tabIndex: Positioner.index

    // Preferred width = 8px dot + 4px gap + (5px live mark + 4px gap while
    // the background mark shows) + natural slug + 8px gap + 28px slot +
    // 16px horizontal padding (D2-02); the bar clamps and shrinks from here
    // using the Theme.tab tokens.
    readonly property real preferredWidth: Theme.stateDot.size + Theme.spacing.xs
                                           + Theme.spacing.sm + Theme.tab.trailingSlot
                                           + 2 * Theme.spacing.sm
                                           + header.liveMarkShift
                                           + slugLabel.implicitWidth

    // D2-13 state vocabulary — the words live only in the tooltip.
    readonly property string stateLabel: {
        switch (tabState) {
        case stConnecting:
            return "Connecting";
        case stConnected:
            return "Connected";
        case stReconnecting:
            return "Reconnecting";
        case stOffline:
            return "Offline";
        default:
            return "Offline"; // Idle — an open is about to be in flight
        }
    }

    // WR-09: one textual description for tooltip and assistive technology.
    // Connection state stays authoritative; Live is a separate clause and
    // appears only for the same known-live background mark as the visual dot.
    readonly property string statusDescription: header.stateLabel
        + (header.showLiveMark ? " — Live" : "")

    // Raw drag-gesture reports (scene coordinates); TabBar computes the
    // drop index, draws the line, and commits the moveRows call.
    signal dragStarted(int from, real sceneX)
    signal dragMoved(int from, real sceneX)
    signal dragFinished(int from, real sceneX)
    signal dragAborted(int from)

    // ChatSource.State ints, as exposed through the registry's StateRole.
    readonly property int stConnecting: 1
    readonly property int stConnected: 2
    readonly property int stReconnecting: 3
    readonly property int stOffline: 4

    height: Theme.tab.height
    width: forcedWidth >= 0
           ? forcedWidth
           : Math.max(Theme.tab.minWidth,
                      Math.min(Theme.tab.maxWidth, preferredWidth))
    // Top corners 2px, bottom square (D2-02 / §7.4): the rounded fill plus a
    // same-color rectangle squaring off the bottom 2px.
    radius: Theme.radius.control
    color: dragHandler.active ? Theme.bg.elevatedHover
         : isActive ? Theme.bg.canvas
         : (headerHover.hovered && !suppressHover) ? Theme.bg.elevatedHover
         : Theme.transparent

    // Keyboard focus is a real, visible, non-color-only boundary (§9.2).
    focus: true
    activeFocusOnTab: true

    Rectangle {
        objectName: "tabBottomSquare"
        anchors.bottom: parent.bottom
        width: parent.width
        height: parent.radius
        color: parent.color
    }

    // The 2px accent active rule.
    Rectangle {
        objectName: "tabActiveRule"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: Theme.geometry.focusRing
        color: Theme.accent
        visible: header.isActive
    }

    // 2px accent inset focus boundary.
    Rectangle {
        objectName: "tabFocusBoundary"
        anchors.fill: parent
        color: Theme.transparent
        border.width: Theme.geometry.focusRing
        border.color: Theme.accent
        visible: header.activeFocus
    }

    // --- the 8px state dot (T-02-04: derives only from tabState) ---------
    Rectangle {
        id: dot
        objectName: "tabStateDot"
        x: Theme.spacing.sm
        anchors.verticalCenter: parent.verticalCenter
        width: Theme.stateDot.size
        height: Theme.stateDot.size
        radius: width / 2
        color: {
            switch (tabState) {
            case stConnecting:
            case stReconnecting:
                return Theme.statusReconnecting;
            case stConnected:
                return Theme.accent;
            case stOffline:
                return Theme.destructive;
            default:
                return Theme.text.muted; // Idle
            }
        }
    }

    // --- the background live mark (05-15, D5-01) -------------------------
    // One 5px solid accent dot BETWEEN the connection dot and the slug, and
    // only on a known-live background tab. Live is never colour-only on the
    // active tab: its strip carries the same dot plus the count and title.
    Rectangle {
        id: tabLiveMark
        objectName: "tabLiveMark"
        visible: header.showLiveMark
        x: dot.x + dot.width + Theme.spacing.xs
        anchors.verticalCenter: parent.verticalCenter
        width: Theme.tab.liveMarkSize
        height: Theme.tab.liveMarkSize
        radius: width / 2
        color: Theme.accent
    }

    Text {
        id: slugLabel
        objectName: "tabSlug"
        x: dot.x + dot.width + Theme.spacing.xs + header.liveMarkShift
        anchors.verticalCenter: parent.verticalCenter
        // Right of the slug: an 8px gap, the 28px slot, and 8px padding
        // (D2-02).
        width: parent.width - x - Theme.spacing.sm - Theme.tab.trailingSlot
               - Theme.spacing.sm
        text: header.slug
        color: header.isActive ? Theme.text.primary : Theme.text.secondary
        elide: Text.ElideRight
        textFormat: Text.PlainText
        font.family: Theme.font.family
        font.pixelSize: Theme.font.labelSize
        font.weight: Theme.font.labelWeight
    }

    // --- the fixed trailing slot: badge / hover-✕ / blank (D2-07) --------
    Item {
        id: trailingSlot
        objectName: "tabTrailingSlot"
        anchors.right: parent.right
        anchors.rightMargin: Theme.spacing.sm
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: Theme.tab.trailingSlot // fixed — never resizes

        Accessible.role: Accessible.Button
        // The unread count is drawn as a badge, not text, so fold it into the
        // announced name or a screen reader never learns it.
        Accessible.name: "Close " + header.slug
                         + (header.unreadCount > 0
                            ? ", " + header.unreadCount + " unread" : "")
        // AT "activate" closes the tab; Delete on the focused header does too.
        Accessible.onPressAction: tabModel.closeRow(header.tabIndex)

        // The accent badge: 16px pill, on-accent text 12/600, radius 8,
        // 4px horizontal padding; blank at count 0 — the slot never
        // collapses.
        Rectangle {
            id: badge
            objectName: "unreadBadge"
            visible: header.unreadCount > 0 && !trailingHover.hovered
            anchors.centerIn: parent
            height: Theme.badge.height
            width: badgeText.implicitWidth + 2 * Theme.spacing.xs
            radius: height / 2
            color: Theme.accent

            Text {
                id: badgeText
                anchors.centerIn: parent
                text: header.unreadCount > 99 ? "99+" : header.unreadCount
                color: Theme.accentForeground
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelStrongWeight // the 600 weight
            }
        }

        // Hover swaps the badge for the close glyph — no width change.
        Text {
            id: closeGlyph
            objectName: "tabCloseGlyph"
            visible: trailingHover.hovered
            anchors.centerIn: parent
            text: "✕"
            color: Theme.text.secondary
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
        }

        HoverHandler {
            id: trailingHover
            objectName: "trailingHover"
        }

        TapHandler {
            acceptedButtons: Qt.LeftButton
            onTapped: tabModel.closeRow(header.tabIndex)
        }
    }

    // --- selection: click = select + always-clear the badge -------------
    HoverHandler {
        id: headerHover
        objectName: "headerHover"
    }

    TapHandler {
        acceptedButtons: Qt.LeftButton
        onTapped: {
            tabModel.select(header.tabIndex)
            tabModel.clearUnread(header.tabIndex)
        }
    }

    // Middle click = close (browser convention).
    TapHandler {
        acceptedButtons: Qt.MiddleButton
        onTapped: tabModel.closeRow(header.tabIndex)
    }

    // Delete on a focused tab closes it (§9.3).
    Keys.onDeletePressed: tabModel.closeRow(header.tabIndex)

    // Enter/Space select the focused tab — keyboard parity with a click — and
    // assistive-tech "activate" does the same. Delete still closes.
    function activate() {
        tabModel.select(header.tabIndex)
        tabModel.clearUnread(header.tabIndex)
    }
    Keys.onReturnPressed: function(event) {
        header.activate()
        event.accepted = true
    }
    Keys.onSpacePressed: function(event) {
        header.activate()
        event.accepted = true
    }
    Accessible.onPressAction: header.activate()

    // --- drag-reorder: report only, never fire select/clear -------------
    DragHandler {
        id: dragHandler
        target: null
        dragThreshold: 4
        acceptedButtons: Qt.LeftButton
        cursorShape: Qt.SizeAllCursor

        onActiveChanged: {
            if (active) {
                header.dragStarted(header.tabIndex, centroid.scenePosition.x)
            } else {
                header.dragFinished(header.tabIndex, centroid.scenePosition.x)
            }
        }
        onActiveTranslationChanged: {
            if (active) {
                header.dragMoved(header.tabIndex, centroid.scenePosition.x)
            }
        }
        onCanceled: header.dragAborted(header.tabIndex)
    }

    // Popup-based tooltips (§7.4/§7.17): explicit hover sources; the binding
    // itself suppresses the tab tooltip over the trailing slot or mid-drag.
    AppToolTip {
        id: tabTooltip
        objectName: "tabTooltip"
        anchorItem: header
        isHovered: headerHover.hovered && !trailingHover.hovered
                   && !dragHandler.active
        text: header.slug + " — " + header.statusDescription
    }

    AppToolTip {
        id: tabCloseTooltip
        objectName: "tabCloseTooltip"
        anchorItem: trailingSlot
        isHovered: trailingHover.hovered
        text: "Close " + header.slug
    }

    // Popups are not Items, so a `children` walk cannot find the tooltips;
    // Plan 03 exposes them for owner/test assertions.
    readonly property QtObject tabTip: tabTooltip
    readonly property QtObject tabCloseTip: tabCloseTooltip

    Accessible.role: Accessible.PageTab
    Accessible.name: header.slug
    Accessible.description: header.statusDescription
    Accessible.selected: header.isActive
}
