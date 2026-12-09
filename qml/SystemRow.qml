import QtQuick
import "Theme"

// A centered system event row (gap / sustained loss) or the quiet-channel
// hint. Text.PlainText, wrapping at the full row width so long copy never
// clips or horizontal-scrolls.
//
// 06-05 (§7.13): the quiet hint is only a centered 4px accent dot plus 12px
// muted text — no filled or bordered chip. Gap/loss rows stay centered 12px
// secondary over the full row width. Copy, counting and source-state rules are
// untouched: this component never composes text, it only renders what the
// source layer supplied.
Item {
    id: root

    property string systemText
    property bool muted: false
    property bool hint: false

    implicitHeight: (root.hint ? hintRow.implicitHeight
                              : label.implicitHeight) + 2 * Theme.spacing.xs

    // The quiet-channel hint: a 4px accent dot and the source's own text. It
    // says "the room is live, there is simply no traffic yet" without
    // drawing a surface around itself.
    Row {
        id: hintRow
        objectName: "hintRow"
        visible: root.hint
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: Theme.spacing.xs
        spacing: Theme.spacing.xs

        Rectangle {
            objectName: "hintDot"
            width: Theme.spacing.xs
            height: Theme.spacing.xs
            radius: width / 2
            color: Theme.accent
            anchors.verticalCenter: parent.verticalCenter
        }

        Text {
            id: hintLabel
            width: Math.max(0, root.width - 3 * Theme.spacing.md)
            text: root.systemText
            color: Theme.text.muted
            textFormat: Text.PlainText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            horizontalAlignment: Text.AlignHCenter
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
            lineHeight: Theme.font.labelLineHeight
            lineHeightMode: Text.ProportionalHeight
        }
    }

    Text {
        id: label
        objectName: "systemRowText"
        visible: !root.hint
        anchors.top: parent.top
        anchors.topMargin: Theme.spacing.xs
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.max(0, parent.width - 2 * Theme.spacing.sm)
        horizontalAlignment: Text.AlignHCenter
        text: root.systemText
        color: root.muted ? Theme.text.muted : Theme.text.secondary
        textFormat: Text.PlainText
        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
        font.family: Theme.font.family
        font.pixelSize: Theme.font.labelSize
        font.weight: Theme.font.labelWeight
        lineHeight: Theme.font.labelLineHeight
        lineHeightMode: Text.ProportionalHeight
    }
}
