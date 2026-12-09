import QtQuick
import QtQuick.Layouts
import "Theme"

// A Kick event row (02-02): subscription / gifted-sub / host(raid).
// Full-width and left-aligned — events are content, not the centered muted
// system rows. The muted HH:MM timeText leads (D2-09/D-07 — formatted in
// C++, never in QML), the actor renders weight-600 in the category color,
// and the rest of the D2-14 copy in primary text wrapping like message
// text — the row never grows horizontally. Hover parity with message rows.
Rectangle {
    id: root

    property string actor
    // Role parity only: event rows color the actor by CATEGORY, never by
    // identity — the model's identityColor stays populated for the row
    // contract but no event delegate binds it.
    property color identityColor
    property string displayText
    property string timeText
    property int eventKind // EventKind: 1 Sub, 2 GiftedSub, 3 Host

    // Sub and gifted subs (1, 2) share the sub category; hosts (3) render
    // as raids. A RowKind::Event row always carries one of the three.
    readonly property bool isRaid: root.eventKind === 3
    readonly property color categoryColor: root.isRaid ? Theme.events.raid
                                                       : Theme.events.sub

    // The 4px SQUARE category bar (UI-SPEC §7.13: 4px, radius 0, inset 4px
    // top/bottom).
    readonly property int barWidth: Theme.events.barWidth

    // Hover parity with message rows (MessageDelegate's idiom): hovering
    // paints the rowHover background over the kind's tint.
    color: rowHover.hovered ? Theme.bg.rowHover
                            : (root.isRaid ? Theme.events.raidTint
                                           : Theme.events.subTint)

    implicitHeight: layout.implicitHeight + 2 * Theme.spacing.xs

    HoverHandler {
        id: rowHover
    }

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.topMargin: Theme.spacing.xs
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.spacing.xs
        width: root.barWidth
        radius: Theme.radius.square
        color: root.categoryColor
    }

    RowLayout {
        id: layout
        anchors.fill: parent
        anchors.leftMargin: Theme.spacing.sm + root.barWidth
        anchors.rightMargin: Theme.spacing.sm
        anchors.topMargin: Theme.spacing.xs
        anchors.bottomMargin: Theme.spacing.xs
        spacing: Theme.spacing.xs

        Text {
            text: root.timeText
            color: Theme.text.muted
            textFormat: Text.PlainText
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
            lineHeight: Theme.font.labelLineHeight
            lineHeightMode: Text.ProportionalHeight
            Layout.alignment: Qt.AlignTop
        }

        Text {
            text: root.actor
            color: root.categoryColor
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
            font.weight: Theme.font.headingWeight
            Layout.alignment: Qt.AlignTop
            Layout.maximumWidth: root.width * 0.4
        }

        // The rest of the copy; continuation lines wrap in this column.
        Text {
            text: root.displayText
            color: Theme.text.primary
            textFormat: Text.PlainText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
            font.weight: Theme.font.bodyWeight
            lineHeight: Theme.font.bodyProportionalLineHeight
            lineHeightMode: Text.ProportionalHeight
            Layout.alignment: Qt.AlignTop
            Layout.fillWidth: true
        }
    }
}
