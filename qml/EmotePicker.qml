import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme"

// 03-04 Task 2 (EMOT-02), redesigned 2026-12-07: the emote picker surface.
// It is one Popup with two modes over the SAME C++ row model:
//
//  * browse mode — opened by the composer's smiley button. The search field
//    owns focus, the source tab strip filters the shared model, and the
//    "Frequently Used" recents grid sits above the full catalog.
//  * suggestion mode — opened by typing ':' in the composer. The composer
//    keeps keyboard focus, the tab filter is cleared (a typed token searches
//    every source), and the two-pixel accent marker follows the eight-item
//    keyboard window.
//
// The picker itself never parses chat text, builds a CDN URL or issues a
// request. Every row it shows comes from the C++ model, including the static
// frame URL and the source tag used to filter and label. Animated playback
// stays in the message delegates: this grid only ever displays stills.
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
    // 48x48 cells with an 8px gap: a 56px pitch gives seven columns inside the
    // 420px panel (minus padding) and matches the dense reference grid.
    readonly property int cellSize: Theme.spacing.xxl
    readonly property int cellPitch: cellSize + Theme.spacing.sm

    // "" (Recent / everything), "kick", "7tv-channel" or "7tv-global".
    // Kept in the picker because it is a presentation choice; the actual row
    // narrowing happens in EmotePickerModel::sourceFilter so the grid can
    // never disagree with the model count the composer reads.
    property string activeSource: ""

    signal emoteChosen(string name, string source, string id)

    // The composer drives these three: matchCount is the model's literal
    // prefix match count, visibleLimit caps the keyboard suggestion window at
    // eight (Enter/Tab/arrows never select past it), and highlightedIndex is
    // the row Enter/Tab will accept. The grid itself always shows every row.
    property alias matchCount: allGrid.count
    property int visibleLimit: 0
    property int highlightedIndex: 0

    // 261208-emote-hover: hovered picker cell + everything the ONE preview card
    // below needs. No cell owns a Popup.
    property Item hoveredCell: null
    property string hoveredName: ""
    property string hoveredKey: ""
    property string hoveredImage: ""
    readonly property alias emoteTooltip: pickerEmoteTooltip

    // The picker row's id is only made playable when it can pass the image
    // provider's whitelist, exactly like a chat segment's key.
    function previewKeyFor(id, source) {
        const raw = (id === undefined || id === null) ? "" : String(id)
        if (raw.length === 0) {
            return ""
        }
        if (source === "kick") {
            return /^[0-9]+$/.test(raw) ? "kick-" + raw : ""
        }
        return /^[0-9A-HJKMNP-TV-Z]{26}$/.test(raw) ? "7tv-" + raw : ""
    }

    function reportCellHover(cell, name, emoteKey, imageUrl) {
        if (cell === null || cell === undefined) {
            return
        }
        hoveredCell = cell
        hoveredName = (name === undefined || name === null) ? "" : String(name)
        hoveredKey = (emoteKey === undefined || emoteKey === null)
                     ? "" : String(emoteKey)
        hoveredImage = (imageUrl === undefined || imageUrl === null)
                       ? "" : String(imageUrl)
    }

    function releaseCellHover(cell) {
        if (hoveredCell !== cell) {
            return
        }
        hoveredCell = null
        hoveredName = ""
        hoveredKey = ""
        hoveredImage = ""
    }

    onClosed: {
        picker.browsing = false
        picker.hoveredCell = null
        picker.hoveredName = ""
        picker.hoveredKey = ""
        picker.hoveredImage = ""
        // The next open starts from a clean catalog: a search typed into the
        // browse field must not silently filter the reopen (or the next
        // suggestion run, which rewrites the search itself).
        picker.clearSearch()
    }

    function choose(name, source, id) {
        if (emoteModel && emoteModel.recordRecent) {
            emoteModel.recordRecent(source, id, name)
        }
        picker.emoteChosen(name, source, id)
        picker.close()
    }

    // The source filter is a model property; a plain array substitute (used by
    // the layout tests) simply ignores it.
    function applySourceFilter(source) {
        if (emoteModel && typeof emoteModel.sourceFilter !== "undefined") {
            emoteModel.sourceFilter = source
        }
    }

    function activateSource(source) {
        activeSource = source
        picker.applySourceFilter(source)
        // A tab activation is a new browsing position: keep the keyboard
        // highlight on the first row of the newly filtered set.
        picker.highlightedIndex = 0
    }

    // Browse mode is the keyboard-operable surface: the search field keeps
    // typing focus, arrows move the highlight through the visible rows, and
    // Enter (accepted) or Return chooses the highlighted emote.
    property bool browsing: false

    function moveBrowseHighlight(delta) {
        const total = emoteModel && Number.isFinite(emoteModel.count)
                    ? emoteModel.count : 0
        if (total <= 0) {
            return
        }
        const next = Math.max(0, Math.min(total - 1,
                                          picker.highlightedIndex + delta))
        picker.highlightedIndex = next
        allGrid.positionViewAtIndex(next, GridView.Contain)
    }

    function chooseBrowseHighlighted() {
        if (!picker.browsing || !emoteModel || !emoteModel.rowAt) {
            return
        }
        const row = emoteModel.rowAt(picker.highlightedIndex)
        if (!row || row.name === undefined || row.name === "") {
            return
        }
        picker.choose(String(row.name), String(row.source), String(row.id))
    }

    function clearSearch() {
        if (searchField.text.length === 0) {
            if (emoteModel && emoteModel.clearSearch) {
                emoteModel.clearSearch()
            }
            return
        }
        searchField.text = ""
    }

    // Browse mode: a fresh, unfiltered catalog with the search field focused.
    function beginBrowsing() {
        activeSource = ""
        picker.applySourceFilter("")
        picker.visibleLimit = 0
        picker.highlightedIndex = 0
        if (searchField.text.length > 0) {
            searchField.text = ""
        } else if (emoteModel && emoteModel.clearSearch) {
            emoteModel.clearSearch()
        }
        picker.open()
        searchField.forceActiveFocus()
        picker.browsing = true
    }

    // Suggestion mode: the composer owns the keyboard, the token is mirrored
    // into the search field, and every source is searched again.
    function beginSuggesting(prefix) {
        activeSource = ""
        picker.applySourceFilter("")
        picker.visibleLimit = 0
        picker.highlightedIndex = 0
        if (searchField.text !== prefix) {
            searchField.text = prefix
        } else if (emoteModel && emoteModel.search) {
            emoteModel.search(prefix)
        }
        picker.open()
        picker.focus = false
        picker.browsing = false
    }

    background: Rectangle {
        radius: Theme.radius.panel
        color: Theme.bg.raised
        border.width: Theme.geometry.hairline
        border.color: Theme.border.subtle
    }

    contentItem: ColumnLayout {
        objectName: "emotePickerContent"
        spacing: Theme.spacing.sm

        // A Popup is not an Item, so the Dialog role/name live on the surface
        // that actually carries content (§9.1).
        Accessible.role: Accessible.Dialog
        Accessible.name: "Emote picker"

        // ── Search header: drawn magnifier, field, clear control ──────────
        Item {
            id: searchRow
            objectName: "emoteSearchRow"
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.field.height

            Canvas {
                id: searchGlyph
                objectName: "emoteSearchIcon"
                width: Theme.geometry.searchGlyph
                height: Theme.geometry.searchGlyph
                anchors.left: parent.left
                anchors.leftMargin: Theme.spacing.sm
                anchors.verticalCenter: parent.verticalCenter
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.clearRect(0, 0, width, height)
                    ctx.strokeStyle = Theme.text.muted
                    ctx.lineWidth = 1.5
                    ctx.beginPath()
                    ctx.arc(5.5, 5.5, 4.5, 0, Math.PI * 2)
                    ctx.stroke()
                    ctx.beginPath()
                    ctx.moveTo(9, 9)
                    ctx.lineTo(13, 13)
                    ctx.stroke()
                }
            }

            TextField {
                id: searchField
                objectName: "emoteSearchField"
                anchors.fill: parent
                // Leave room for the glyph on the left and the clear control
                // on the right so typed text never runs under either.
                leftPadding: Theme.spacing.lg
                rightPadding: Theme.spacing.lg + Theme.spacing.sm
                placeholderText: "Search emotes…"
                placeholderTextColor: Theme.text.muted
                color: Theme.text.primary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.bodySize
                selectByMouse: true
                Accessible.name: "Search emotes"
                onAccepted: picker.chooseBrowseHighlighted()
                Keys.onPressed: function(event) {
                    if (!picker.browsing) {
                        return
                    }
                    if (event.key === Qt.Key_Down) {
                        picker.moveBrowseHighlight(1)
                        event.accepted = true
                    } else if (event.key === Qt.Key_Up) {
                        picker.moveBrowseHighlight(-1)
                        event.accepted = true
                    }
                }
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
                    // A search is global by definition: typing returns to every
                    // source instead of silently hiding matches in the tab.
                    if (text.length > 0 && picker.activeSource.length > 0) {
                        picker.activeSource = ""
                        picker.applySourceFilter("")
                    }
                    // The visible row set changed: the keyboard highlight
                    // restarts at the first match.
                    picker.highlightedIndex = 0
                }
            }

            ToolButton {
                id: searchClear
                objectName: "emoteSearchClear"
                width: Theme.spacing.lg
                height: Theme.spacing.lg
                anchors.right: parent.right
                anchors.rightMargin: Theme.spacing.xs
                anchors.verticalCenter: parent.verticalCenter
                padding: 0
                hoverEnabled: true
                Accessible.name: "Clear emote search"
                onClicked: {
                    searchField.text = ""
                    searchField.forceActiveFocus()
                }
                contentItem: Text {
                    text: "✕"
                    color: searchClear.hovered ? Theme.text.primary
                                               : Theme.text.muted
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }
                background: Rectangle {
                    radius: Theme.radius.control
                    color: searchClear.hovered ? Theme.bg.elevatedHover
                                               : Theme.transparent
                }
            }
        }

        // ── Source tab strip: active tab carries the accent underline ─────
        Row {
            id: sourceTabs
            objectName: "sourceTabs"
            Layout.fillWidth: true
            spacing: Theme.spacing.md

            Repeater {
                model: [
                    { "label": "Recent", "source": "" },
                    { "label": "Kick", "source": "kick" },
                    { "label": "7TV", "source": "7tv-channel" },
                    { "label": "Global", "source": "7tv-global" }
                ]
                delegate: Item {
                    objectName: "sourceTab"
                    width: tabLabel.implicitWidth + Theme.spacing.md
                    height: Theme.spacing.lg
                    activeFocusOnTab: true
                    Accessible.role: Accessible.Button
                    Accessible.name: modelData.label
                    Accessible.onPressAction: picker.activateSource(modelData.source)
                    readonly property bool active: picker.activeSource === modelData.source

                    // Consume the activation key: without accepting it the key
                    // keeps propagating into the popup-level handler chain and
                    // can double-fire (same contract as ChatComposer).
                    Keys.onReturnPressed: function(event) {
                        picker.activateSource(modelData.source)
                        event.accepted = true
                    }
                    Keys.onSpacePressed: function(event) {
                        picker.activateSource(modelData.source)
                        event.accepted = true
                    }

                    Text {
                        id: tabLabel
                        objectName: "sourceTabLabel"
                        anchors.centerIn: parent
                        text: modelData.label
                        color: parent.active ? Theme.text.primary
                             : tabHover.hovered ? Theme.text.secondary
                                                : Theme.text.muted
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: parent.active ? Theme.font.labelStrongWeight
                                                   : Theme.font.labelWeight
                        textFormat: Text.PlainText
                    }

                    Rectangle {
                        objectName: "sourceTabFocusRing"
                        anchors.fill: parent
                        radius: Theme.radius.control
                        color: Theme.transparent
                        border.width: Theme.geometry.focusRing
                        border.color: Theme.accent
                        visible: parent.activeFocus
                    }

                    Rectangle {
                        objectName: "sourceTabUnderline"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: Theme.geometry.focusRing
                        color: Theme.accent
                        visible: parent.active
                    }

                    HoverHandler {
                        id: tabHover
                    }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: picker.activateSource(modelData.source)
                    }
                }
            }
        }

        // ── Frequently Used: the recents grid, Recent tab only ────────────
        Item {
            id: recentsSection
            objectName: "recentsSection"
            Layout.fillWidth: true
            Layout.preferredHeight: visible
                                    ? recentsHeader.implicitHeight
                                      + recentsGrid.height + Theme.spacing.xs
                                    : 0
            visible: picker.activeSource.length === 0 && recentRepeater.count > 0

            Text {
                id: recentsHeader
                objectName: "recentsHeader"
                text: "Frequently Used"
                color: Theme.text.secondary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelStrongWeight
                textFormat: Text.PlainText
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
                spacing: Theme.spacing.sm
                Repeater {
                    id: recentRepeater
                    model: picker.emoteModel ? picker.emoteModel.recents : []
                    delegate: Item {
                        id: recentCellRoot
                        objectName: "recentCell"
                        width: picker.cellSize
                        height: picker.cellSize
                        Accessible.role: Accessible.Button
                        Accessible.name: "Insert " + (modelData.name || "")
                        // AT "activate" inserts the emote; there is no per-cell
                        // Tab stop (the grid can be huge), so this is the only
                        // assistive path to the same action the click performs.
                        Accessible.onPressAction:
                            picker.choose(modelData.name, modelData.source,
                                          modelData.id)
                        Component.onDestruction:
                            picker.releaseCellHover(recentCellRoot)

                        Rectangle {
                            anchors.fill: parent
                            radius: Theme.radius.control
                            color: recentHover.hovered ? Theme.bg.elevatedHover
                                                       : Theme.transparent
                            HoverHandler {
                                id: recentHover
                                onHoveredChanged: recentHover.hovered
                                    ? picker.reportCellHover(
                                          recentCellRoot,
                                          modelData.name || "",
                                          picker.previewKeyFor(modelData.id,
                                                               modelData.source),
                                          modelData.imageUrl || "")
                                    : picker.releaseCellHover(recentCellRoot)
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
                            // Emote names are user/CDN-authored text; render
                            // them literally so "&", "<" or ">" are never
                            // interpreted as markup (every other label here
                            // is PlainText for the same reason).
                            textFormat: Text.PlainText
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

        // ── All emotes for the selected source ────────────────────────────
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
                textFormat: Text.PlainText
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
                    id: emoteCellRoot
                    objectName: "emoteCell"
                    width: picker.cellSize
                    height: picker.cellSize
                    Accessible.role: Accessible.Button
                    Accessible.name: "Insert " + (model.name || "")
                    // AT "activate" inserts the emote (see recents above).
                    Accessible.onPressAction:
                        picker.choose(model.name, model.source, model.id)
                    Component.onDestruction:
                        picker.releaseCellHover(emoteCellRoot)
                    // Every row the model exposes is shown. The composer
                    // already filters the model by the typed token, and an
                    // empty token lists the whole catalog. `visibleLimit` caps
                    // only the keyboard suggestion window (Enter/Tab/arrows),
                    // never the browsable grid.

                    Rectangle {
                        anchors.fill: parent
                        radius: Theme.radius.control
                        readonly property bool selected: (picker.browsing || picker.visibleLimit > 0)
                                                         && index === picker.highlightedIndex
                        color: selected || cellHover.hovered
                               ? Theme.bg.elevatedHover : Theme.transparent

                        // The 2px accent marker follows the eight-item keyboard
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
                            onHoveredChanged: cellHover.hovered
                                ? picker.reportCellHover(
                                      emoteCellRoot,
                                      model.name || "",
                                      picker.previewKeyFor(model.id,
                                                           model.source),
                                      model.imageUrl || "")
                                : picker.releaseCellHover(emoteCellRoot)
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
                        // User/CDN-authored name: render literally, never as
                        // markup (see recentCellText above).
                        textFormat: Text.PlainText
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

    // 261208-emote-hover: the picker's ONE shared preview card. Every cell
    // reports its own root item as the anchor; a release from a different cell
    // is ignored.
    EmoteHoverPreview {
        id: pickerEmoteTooltip
        objectName: "emoteTooltip"
        anchorItem: picker.hoveredCell
        isHovered: picker.hoveredCell !== null && picker.hoveredName.length > 0
        name: picker.hoveredName
        emoteKey: picker.hoveredKey
        imageUrl: picker.hoveredImage
        clampItem: picker.contentItem
    }
}
