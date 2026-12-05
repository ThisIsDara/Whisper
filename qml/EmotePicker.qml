import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme"

// 03-04 Task 2 (EMOT-02), restyled 06-05 (§4.7, §7.10): the emote picker
// surface. A Popup by design — the owner positions it and opens it; the picker
// itself never parses chat text, builds a CDN URL or issues a request. Every
// row it shows comes from the C++ model, including the static frame URL and
// the source tag used to label sections. Animated playback stays in the
// message delegates from plans 01-03: this grid only ever displays static
// frames.
Popup {
    id: picker
    objectName: "emotePicker"

    width: Theme.picker.width
    height: Theme.picker.height
    padding: Theme.spacing.sm
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    // The app supplies the shared C++ model as a root-context property; the
    // QML suite substitutes a small seeded instance of the same model.
    property var emoteModel: emotePickerModel
    // 56x56 cells with a 4px gap: the pitch is what a Grid/GridView needs.
    readonly property int cellSize: Theme.spacing.xxl + Theme.spacing.sm
    readonly property int cellPitch: cellSize + Theme.spacing.xs

    signal emoteChosen(string name, string source, string id)

    // The composer drives these three: matchCount is the model's literal
    // prefix match count, visibleLimit caps the keyboard suggestion window at
    // eight (Enter/Tab/arrows never select past it), and highlightedIndex is
    // the row Enter/Tab will accept. The grid itself always shows every row.
    property alias matchCount: allGrid.count
    property int visibleLimit: 0
    property int highlightedIndex: 0

    function choose(name, source, id) {
        if (emoteModel && emoteModel.recordRecent) {
            emoteModel.recordRecent(source, id, name)
        }
        picker.emoteChosen(name, source, id)
        picker.close()
    }

    background: Rectangle {
        radius: Theme.radius.panel
        color: Theme.bg.raised
        border.width: Theme.geometry.hairline
        border.color: Theme.border.strong
    }

    contentItem: ColumnLayout {
        objectName: "emotePickerContent"
        spacing: Theme.spacing.sm

        // A Popup is not an Item, so the Dialog role/name live on the surface
        // that actually carries content (§9.1).
        Accessible.role: Accessible.Dialog
        Accessible.name: "Emote picker"

        TextField {
            id: searchField
            objectName: "emoteSearchField"
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.field.height
            placeholderText: "Search emotes…"
            placeholderTextColor: Theme.text.muted
            color: Theme.text.primary
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
            selectByMouse: true
            Accessible.name: "Search emotes"
            HoverHandler {
                id: searchHover
            }
            background: Rectangle {
                radius: Theme.radius.control
                color: Theme.bg.field
                border.width: searchField.activeFocus
                              ? Theme.geometry.focusRing
                              : Theme.geometry.hairline
                border.color: searchField.activeFocus ? Theme.accent
                            : searchHover.hovered ? Theme.border.handleHover
                                                  : Theme.border.control
            }
            onTextChanged: {
                if (picker.emoteModel && picker.emoteModel.search) {
                    picker.emoteModel.search(text)
                }
            }
        }

        // Recents render FIRST, from the model's persisted (source,id,name)
        // triples. A text-only recent still gets a cell with its alias.
        Item {
            id: recentsSection
            objectName: "recentsSection"
            Layout.fillWidth: true
            Layout.preferredHeight: visible
                                    ? recentsHeader.implicitHeight
                                      + recentsGrid.height + Theme.spacing.xs
                                    : 0
            visible: recentRepeater.count > 0

            Text {
                id: recentsHeader
                objectName: "recentsHeader"
                text: "Recents"
                color: Theme.text.secondary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelStrongWeight
            }

            Rectangle {
                anchors.left: recentsHeader.right
                anchors.leftMargin: Theme.spacing.sm
                anchors.right: parent.right
                anchors.verticalCenter: recentsHeader.verticalCenter
                height: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            Grid {
                id: recentsGrid
                objectName: "recentsGrid"
                anchors.top: recentsHeader.bottom
                anchors.topMargin: Theme.spacing.xs
                width: parent.width
                columns: Math.max(1, Math.floor(parent.width / picker.cellPitch))
                spacing: Theme.spacing.xs
                Repeater {
                    id: recentRepeater
                    model: picker.emoteModel ? picker.emoteModel.recents : []
                    delegate: Item {
                        objectName: "recentCell"
                        width: picker.cellSize
                        height: picker.cellSize
                        Accessible.role: Accessible.Button
                        Accessible.name: "Insert " + (modelData.name || "")

                        Rectangle {
                            anchors.fill: parent
                            radius: Theme.radius.control
                            color: recentHover.hovered ? Theme.bg.elevatedHover
                                                       : Theme.transparent
                            HoverHandler {
                                id: recentHover
                            }
                        }

                        Image {
                            id: recentImage
                            objectName: "recentCellImage"
                            anchors.centerIn: parent
                            width: picker.cellSize - Theme.spacing.sm
                            height: width
                            source: modelData.imageUrl || ""
                            asynchronous: true
                            cache: true
                            fillMode: Image.PreserveAspectFit
                            sourceSize.width: width
                            sourceSize.height: height
                            // Only a decoded frame may replace the label.
                            visible: source.toString() !== ""
                                     && status === Image.Ready
                        }
                        Text {
                            objectName: "recentCellText"
                            anchors.centerIn: parent
                            width: parent.width - Theme.spacing.xs
                            text: modelData.name || ""
                            horizontalAlignment: Text.AlignHCenter
                            elide: Text.ElideRight
                            color: Theme.text.primary
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                            visible: !recentImage.visible
                        }
                        MouseArea {
                            anchors.fill: parent
                            onClicked: picker.choose(modelData.name, modelData.source,
                                                     modelData.id)
                        }
                    }
                }
            }
        }

        Item {
            id: allSection
            objectName: "allSection"
            Layout.fillWidth: true
            Layout.fillHeight: true

            Text {
                id: allHeader
                objectName: "allHeader"
                text: "Emotes"
                color: Theme.text.secondary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelStrongWeight
            }

            Rectangle {
                anchors.left: allHeader.right
                anchors.leftMargin: Theme.spacing.sm
                anchors.right: parent.right
                anchors.verticalCenter: allHeader.verticalCenter
                height: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            GridView {
                id: allGrid
                objectName: "allGrid"
                anchors.top: allHeader.bottom
                anchors.topMargin: Theme.spacing.xs
                anchors.left: parent.left
                anchors.right: parent.right
                height: Math.max(0, parent.height - allHeader.height
                                    - Theme.spacing.xs)
                clip: true
                cellWidth: picker.cellPitch
                cellHeight: picker.cellPitch
                model: picker.emoteModel

                // The shared overlay scrollbar — no inline or custom skin.
                ScrollBar.vertical: OverlayScrollBar {
                    id: emotePickerScrollBar
                    objectName: "emotePickerScrollBar"
                }

                delegate: Item {
                    objectName: "emoteCell"
                    width: picker.cellSize
                    height: picker.cellSize
                    Accessible.role: Accessible.Button
                    Accessible.name: "Insert " + (model.name || "")
                    // 03.2: every row the model exposes is shown. The composer
                    // already filters the model by the typed token, and an
                    // empty token lists the whole catalog. `visibleLimit` caps
                    // only the keyboard suggestion window (Enter/Tab/arrows),
                    // never the browsable grid — hiding cells left a field of
                    // blank grid slots below eight emotes.

                    Rectangle {
                        anchors.fill: parent
                        radius: Theme.radius.control
                        readonly property bool selected: picker.visibleLimit > 0
                                                         && index === picker.highlightedIndex
                        color: selected || cellHover.hovered
                               ? Theme.bg.elevatedHover : Theme.transparent

                        // The 2px cyan marker follows the eight-item keyboard
                        // window; it never widens the cell.
                        Rectangle {
                            objectName: "emoteCellMarker"
                            visible: parent.selected
                            width: Theme.geometry.focusRing
                            height: parent.height
                            color: Theme.accent
                        }

                        HoverHandler {
                            id: cellHover
                        }
                    }

                    Image {
                        id: cellImage
                        objectName: "emoteCellImage"
                        anchors.centerIn: parent
                        width: picker.cellSize - Theme.spacing.sm
                        height: width
                        source: model.imageUrl || ""
                        asynchronous: true
                        cache: true
                        fillMode: Image.PreserveAspectFit
                        sourceSize.width: width
                        sourceSize.height: height
                        // Only reveal a decoded image. A still-loading or
                        // failed CDN decode must never blank the cell — the
                        // name label below takes over until (or unless) the
                        // image becomes ready.
                        visible: source.toString() !== "" && status === Image.Ready
                    }
                    Text {
                        objectName: "emoteCellText"
                        anchors.centerIn: parent
                        width: parent.width - Theme.spacing.xs
                        text: model.name || ""
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        color: Theme.text.primary
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        visible: !cellImage.visible
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: picker.choose(model.name, model.source, model.id)
                    }
                }
            }

            // Truthful empty state: only when the model really has no rows.
            Text {
                id: emoteEmptyState
                objectName: "emoteEmptyState"
                anchors.centerIn: allGrid
                width: Math.max(0, allGrid.width - 2 * Theme.spacing.md)
                visible: allGrid.count === 0
                text: "No emotes found"
                horizontalAlignment: Text.AlignHCenter
                color: Theme.text.muted
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
            }
        }
    }
}
