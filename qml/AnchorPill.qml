import QtQuick
import QtQuick.Controls
import "Theme"

// The resume-follow anchor pill (02-05, REND-05): ONE button floating over
// the list whenever the owning ChatView is live and not pinned. Accent fill
// with onAccent text 12/600 — the shared "new activity" accent token (D2-08);
// red stays reserved for the offline dot so the two trailing signals never
// blur. At zero unread it still offers "Resume follow"; positive copy caps
// at "99+" so the pill never grows with count and always fits the 360px
// minimum window.
//
// The owning ChatView owns visibility, drives `count` from the same
// contentRowsInserted signal that feeds the tab badge (the two counters
// agree, T-02-23), and owns the reset rules — click and scroll-back both
// clear and re-pin.
Button {
    id: pill

    // The owning tab's accrued new-content count.
    property int count: 0

    // The four contract copy forms, one source of truth for the label
    // and the tests: zero-count resume, singular, plain plural, capped
    // plural. ChatView alone decides whether the button is visible.
    readonly property string copyText:
        count === 0 ? "Resume follow"
        : count === 1 ? "1 new message"
        : count > 99 ? "99+ new messages"
                     : count + " new messages"

    // The whole pill is the button — one target, one action. It never
    // self-hides from the supplemental unread count.
    Accessible.name: "Jump to new messages"

    // 06-04 (UI-SPEC §7.13): 24px high (spacing.lg), pill radius 12, accent
    // fill, onAccent 12/600 copy, 8px horizontal padding. The focus boundary
    // is a 2px onAccent inset so it reads on the accent fill; the pill stays
    // out of the tab order (the shell's documented focus order lists the
    // list/current row, not the pill) but still accepts programmatic focus.
    implicitHeight: Theme.spacing.lg
    implicitWidth: pillLabel.implicitWidth + 2 * Theme.spacing.sm

    hoverEnabled: true
    focusPolicy: Qt.StrongFocus
    activeFocusOnTab: false

    background: Rectangle {
        radius: Theme.radius.pill
        color: pill.pressed ? Theme.accentPressed
               : pill.hovered ? Theme.accentHover
                              : Theme.accent
        border.width: pill.activeFocus ? Theme.geometry.focusRing : 0
        border.color: Theme.accentForeground
    }

    contentItem: Text {
        id: pillLabel
        text: pill.copyText
        color: Theme.accentForeground
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        textFormat: Text.PlainText
        font.family: Theme.font.family
        font.pixelSize: Theme.font.labelSize
        font.weight: Theme.font.headingWeight // the 600 weight
    }
}
