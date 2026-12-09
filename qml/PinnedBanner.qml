import QtQuick
import "Theme"

// The pinned-message banner (02-03 Task 2): one full-width strip between
// the tab bar and the message list — Kick's pin state rendered as STATE,
// never a row (Pattern 4). It never scrolls with the flow, never lands in
// a row index, and never bumps the unread badge (a pin change is outside
// the locked enumeration). The display copy arrives PRE-BUILT from the
// source ("Pinned by {username}: {content}", or "Pinned: {content}" with no
// pinner — the UI-SPEC Copywriting Contract), so this component renders
// PlainText only and owns no string assembly. A new pin replaces content
// in place; a delete collapses the strip to height 0 — absent entirely,
// never a placeholder band. No dismiss control: Kick owns the pin state,
// the banner is display-only honesty.
Rectangle {
    id: root

    // Bound by ChatView: the owning tab's ChatSource.
    property var source: null

    // Absent vs present are the only two states (UI-SPEC): no in-flight
    // banner, no placeholder. Height 0 keeps the ListView's top anchor
    // flush with the pane when no pin exists.
    readonly property bool present: source !== null && source.hasPin

    height: present ? pinLabel.implicitHeight + 2 * Theme.spacing.xs : 0
    visible: present
    color: Theme.bg.elevated

    // The 1px bottom rule — the same surface idiom as the 40px chrome strip:
    // the banner reads as chrome above the message canvas (06-04 contract:
    // `bg.elevated`, 1px subtle rule, 8px horizontal / 4px vertical padding,
    // 12px secondary copy, two-line clamp, height 0 when absent).
    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: Theme.geometry.hairline
        color: Theme.border.subtle
    }

    // 2-line clamp with right elision on the second line (UI-SPEC
    // overflow row): WrapAtWordBoundaryOrAnywhere + maximumLineCount,
    // ElideRight truncates the LAST line — no horizontal growth ever.
    Text {
        id: pinLabel
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.leftMargin: Theme.spacing.sm
        anchors.rightMargin: Theme.spacing.sm
        anchors.topMargin: Theme.spacing.xs
        anchors.bottomMargin: Theme.spacing.xs
        text: root.source !== null ? root.source.pinnedText : ""
        color: Theme.text.secondary
        textFormat: Text.PlainText
        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
        maximumLineCount: 2
        elide: Text.ElideRight
        font.family: Theme.font.family
        font.pixelSize: Theme.font.labelSize
        font.weight: Theme.font.labelWeight
    }
}
