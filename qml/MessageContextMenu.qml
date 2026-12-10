import QtQuick
import QtQuick.Controls
import "Theme"

// 04-05 (MODR-03), restyled 04-06: the message context menu.
//
// The look follows the Chatterino message menu the owner asked for: a SQUARE,
// shadowless flat panel with a 1px near-black border, full-row hover that runs
// edge to edge, no icons, tight 24px rows, and separators between groups. The
// one addition is a 2px accent bar on the hovered row, which is our own note
// rather than a Chatterino one.
//
// Behaviour is unchanged from 04-05: every per-row value is assigned by the
// OWNER (ChatView.openMenu) from the clicked row's own roles at open time, so
// the menu holds no row index and no shared "current target" (T-04-30).
// Opening issues NOTHING (T-04-31): each verb fires only from a click on that
// specific row, and the menu closes BEFORE it emits.
Popup {
    id: menu
    objectName: "messageContextMenu"

    // Sized to the widest label ("Copy channel link"). The explicit HEIGHT is
    // what makes the pane's clamp honest: a Popup's content item is not sized
    // until the popup opens, so the owner measures this binding instead.
    readonly property int rowHeight: Theme.menu.rowHeight
    readonly property int separatorHeight: Theme.menu.separatorHeight
    // 06-06 (§4.8, §7.9): exactly 208px wide, zero padding, square corners.
    width: Theme.menu.width
    padding: 0
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    focus: true

    // Per-open data, assigned by ChatView.openMenu from the clicked row's own
    // roles. `slug` and `modActionsVisible` are BOUND by the pane (the channel
    // and the role are pane facts, not row facts), so the one open path leaves
    // no declared field unassigned.
    property string messageId: ""
    property string author: ""
    property string displayText: ""
    property int senderId: 0
    property string slug: ""
    property bool modActionsVisible: false

    // One signal per action. The pane handles each through an existing path;
    // this component never calls a source, copies anything, or opens the card.
    signal copyTextRequested()
    signal copyIdRequested()
    signal copyChannelLinkRequested()
    signal openProfileRequested()
    signal replyRequested()
    signal deleteRequested()
    signal timeoutRequested()
    signal banRequested()

    // Keyboard cursor: -1 means "none highlighted yet", so the first Down lands
    // on the first ENABLED row rather than skipping it.
    property int activeIndex: -1

    // The row list is DATA, declared once. Availability lives here — a row is
    // absent only when it could never apply to ANY row; otherwise it stays in
    // place and dims, so the menu's shape never jumps between rows. `separator`
    // entries are dividers, not actions, and carry no key.
    readonly property var rows: [
        { "key": "copyText", "label": "Copy text", "enabled": true },
        { "key": "copyId", "label": "Copy message id",
          "enabled": menu.messageId.length > 0 },
        { "key": "copyChannelLink", "label": "Copy channel link", "enabled": true },
        { "separator": true },
        { "key": "openProfile", "label": "Open profile",
          "enabled": menu.senderId > 0 },
        { "key": "reply", "label": "Reply",
          "enabled": menu.messageId.length > 0 },
        { "separator": true },
        { "key": "delete", "label": "Delete message",
          "enabled": menu.messageId.length > 0 && menu.modActionsVisible },
        { "key": "timeout", "label": "Timeout…",
          "enabled": menu.senderId > 0 && menu.modActionsVisible },
        { "key": "ban", "label": "Ban user…",
          "enabled": menu.senderId > 0 && menu.modActionsVisible }
    ]

    // The panel height is the sum of the declared rows, so the owner's clamp
    // measures exactly what will be drawn.
    readonly property int panelContentHeight: {
        let total = 0
        for (let i = 0; i < rows.length; ++i) {
            total += rows[i].separator === true ? separatorHeight : rowHeight
        }
        return total
    }
    height: panelContentHeight + 2 * Theme.geometry.hairline

    // 2026-12-08: rows are placed from this ONE height model instead of a
    // positioner. A Popup's content item is built while the popup is still out
    // of the window, and Qt 6.12 can skip the arrange pass of a Column created
    // that way: every row then sits at y=0 (the menu draws as one stacked line
    // and every click lands on the first row — Copy ID grabbed the message
    // text). Explicit offsets are deterministic and need no polish pass.
    function rowOffset(index) {
        let offset = 0
        for (let i = 0; i < index && i < rows.length; ++i) {
            offset += rows[i].separator === true ? separatorHeight : rowHeight
        }
        return offset
    }

    // The ONE activation path for every row. A disabled row swallows the click:
    // no action, no close, no fall-through to the chat row underneath.
    function activate(key) {
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            if (row.key !== key) {
                continue
            }
            if (row.enabled !== true) {
                return
            }
            close() // close FIRST: the popup never outlives its action
            if (key === "copyText") {
                menu.copyTextRequested()
            } else if (key === "copyId") {
                menu.copyIdRequested()
            } else if (key === "copyChannelLink") {
                menu.copyChannelLinkRequested()
            } else if (key === "openProfile") {
                menu.openProfileRequested()
            } else if (key === "reply") {
                menu.replyRequested()
            } else if (key === "delete") {
                menu.deleteRequested()
            } else if (key === "timeout") {
                menu.timeoutRequested()
            } else if (key === "ban") {
                menu.banRequested()
            }
            return
        }
    }

    // Next/previous ENABLED action, wrapping. Disabled rows and dividers are
    // stepped over, so the cursor never lands somewhere it cannot act.
    function step(direction) {
        const count = rows.length
        let index = activeIndex
        for (let step = 0; step < count; ++step) {
            index += direction
            if (index < 0) {
                index = count - 1
            } else if (index >= count) {
                index = 0
            }
            const row = rows[index]
            if (row.separator !== true && row.enabled === true) {
                activeIndex = index
                return
            }
        }
    }

    function activateActive() {
        if (activeIndex < 0 || activeIndex >= rows.length) {
            return
        }
        const row = rows[activeIndex]
        if (row.key !== undefined) {
            menu.activate(row.key)
        }
    }

    // Chatterino parity: the menu is keyboard-navigable as well as clickable.
    Keys.onPressed: function(event) {
        if (event.key === Qt.Key_Down) {
            menu.step(1)
            event.accepted = true
        } else if (event.key === Qt.Key_Up) {
            menu.step(-1)
            event.accepted = true
        } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                   || event.key === Qt.Key_Space) {
            menu.activateActive()
            event.accepted = true
        }
    }

    onOpened: activeIndex = -1

    background: Rectangle {
        // Square and flat on purpose: this is the Chatterino menu silhouette,
        // not one of the app's rounded panels.
        radius: 0
        color: Theme.menu.fill
        border.width: Theme.geometry.hairline
        border.color: Theme.menu.border
    }

    contentItem: Column {
        spacing: 0
        // Rows carry their own y; the Column only anchors and clips.
        height: menu.panelContentHeight

        // A Popup is not an Item: the menu role/name live on the surface that
        // carries the rows (§9). QAccessible's role for a popup menu is the
        // PopupMenu role; the rows below are MenuItems.
        Accessible.role: Accessible.PopupMenu
        Accessible.name: "Message actions"

        Repeater {
            model: menu.rows

            // ONE delegate for both kinds, because a Repeater drives exactly
            // one. A separator is a short centred hairline; an action is a
            // full-bleed hover row.
            Item {
                id: rowItem
                // The row's place in the panel, from the same model that sizes
                // it — never from a positioner the popup may never polish.
                y: menu.rowOffset(index)
                width: parent.width
                height: rowItem.isSeparator ? menu.separatorHeight : menu.rowHeight
                visible: true

                readonly property bool isSeparator: modelData.separator === true
                readonly property bool offered: modelData.enabled === true
                readonly property bool keyboardActive: menu.activeIndex === index
                readonly property bool highlighted: !isSeparator && offered
                                                    && (rowHover.hovered
                                                        || keyboardActive)

                // §9: a row is a menu item, disabled rows are DISABLED rather
                // than merely dim, so assistive tech (and the input system)
                // both see the truth. A disabled row swallows its clicks
                // because it never receives them.
                enabled: !isSeparator && offered
                objectName: isSeparator ? "" : "menuRow-" + modelData.key
                Accessible.role: isSeparator ? Accessible.Separator
                                             : Accessible.MenuItem
                Accessible.name: isSeparator ? "" : modelData.label
                // AT "activate" runs the row's action through the ONE shared
                // path (disabled rows still swallow it there). Without this a
                // screen-reader activation was a no-op — only the mouse and
                // the popup-level Keys handler could reach it.
                Accessible.onPressAction: {
                    if (!rowItem.isSeparator) {
                        menu.activate(modelData.key)
                    }
                }

                Rectangle {
                    visible: rowItem.isSeparator
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.leftMargin: Theme.spacing.sm
                    anchors.rightMargin: Theme.spacing.sm
                    height: Theme.geometry.hairline
                    color: Theme.menu.separator
                }

                Rectangle {
                    objectName: "menuRowHover"
                    anchors.fill: parent
                    visible: !rowItem.isSeparator
                    radius: 0
                    color: rowItem.highlighted ? Theme.menu.hoverFill : Theme.transparent

                    // The accent bar: only on the row under the pointer or the
                    // keyboard cursor, and only when that row can act.
                    Rectangle {
                        objectName: "menuActiveMarker"
                        visible: rowItem.highlighted
                        width: Theme.menu.accentBarWidth
                        height: parent.height
                        color: Theme.accent
                    }
                }

                Text {
                    objectName: "menuRowLabel"
                    visible: !rowItem.isSeparator
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.left: parent.left
                    anchors.leftMargin: Theme.menu.textInset
                    anchors.right: parent.right
                    anchors.rightMargin: Theme.spacing.sm
                    // A disabled row dims its label and stays where it is.
                    text: rowItem.isSeparator ? "" : modelData.label
                    color: rowItem.offered ? Theme.text.primary : Theme.text.muted
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.family: Theme.font.family
                    font.pixelSize: Theme.menu.fontSize
                    font.weight: Theme.font.bodyWeight
                }

                HoverHandler {
                    id: rowHover
                    enabled: !rowItem.isSeparator
                    // A pointer that arrives after keyboard navigation takes the
                    // cursor back from the keyboard.
                    onHoveredChanged: {
                        if (hovered) {
                            menu.activeIndex = -1
                        }
                    }
                }

                TapHandler {
                    acceptedButtons: Qt.LeftButton
                    enabled: !rowItem.isSeparator
                    onTapped: menu.activate(modelData.key)
                }
            }
        }
    }
}
