import QtQuick
import QtQuick.Layouts
import "Theme"

// A chat line: low-contrast HH:MM timestamp, identity-colored author (weight
// 600), and the message text — Text.PlainText only, never rich. A reply
// (02-04) grows ONE header line above the columns: "Replying to {username}:
// {snippet}" — single line, elided at the row width, display-only (no jump,
// D2-18), hidden entirely when the resolution came up empty (the dual miss:
// a plain chat line remains, never a broken header).
Rectangle {
    id: root

    property string author
    property color identityColor
    property string displayText
    property string timeText
    property string replyAuthor
    property string replySnippet
    property color replyColor

    // 04-03 (SEND-04): the row's WIRE id is the only reply-addressability
    // signal. An empty id is a synthetic/local row, so the affordance does
    // not exist at all (never a disabled ghost) and no invented id can ever
    // reach the send seam (T-04-17). The delegate is instantiated for EVERY
    // row and merely hidden for non-chat kinds, so this gate — not the
    // delegate's existence — is what keeps event/hint rows unreplyable.
    property string messageId: ""
    readonly property bool replyable: messageId.length > 0

    // 04-04: the row's moderation/identity target. A positive id means the
    // author line is clickable; 0 means the wire gave no sender id, so the
    // affordance does not exist (never a control targeting user 0, T-04-22).
    property int senderId: 0
    signal authorActivated()

    signal replyRequested()

    // 04-05 (MODR-03): the row's own right-click, reported in THIS row's
    // coordinates. The pane maps the point and opens the menu with the row's
    // own values, so the menu never needs an index that a trim could
    // invalidate (T-04-30). The handler coexists with the hover handler and
    // the author tap (which accepts the left button only).
    signal contextMenuRequested(real x, real y)

    // 04-05 (SEND-02 amendment): an optimistic send row awaiting its echo.
    // It renders dimmed — the owner's "gray it out" — and offers no context
    // menu: there is no wire id yet, so no action on it is addressable
    // (T-04-17 extends to the pending window). The echo flips it to normal.
    property bool pending: false

    // 05-19 (MENT-01, D5-11): the STORED mention boolean, classified once at
    // the model's enqueue boundary (Plan 04). The delegate only renders this
    // bit — it never scans text, never compares identities, and never asks the
    // model for anything else (D5-17: the value is immutable for the row's
    // life, so scrolling/recycling cannot change it).
    property bool mention: false

    // 05-07 (D5-19): the display preferences. Each reads the AppSettings
    // context object with the Phase 6 default as a fallback, so a delegate
    // rendered outside the app shell (or before settings exist) keeps today's
    // 14px/visible/1.0 behavior. These are bindings, so a Settings commit
    // repaints live rows in place.
    readonly property int effectiveChatFontSize:
        typeof appSettings !== "undefined" && appSettings !== null
        ? appSettings.chatFontSize : Theme.font.bodySize
    readonly property bool effectiveShowTimestamps:
        typeof appSettings !== "undefined" && appSettings !== null
        ? appSettings.showTimestamps : true
    readonly property real effectiveEmoteScale:
        typeof appSettings !== "undefined" && appSettings !== null
        ? appSettings.emoteScale : 1.0

    // --- 06-04: keyboard access and pending dominance ----------------------
    // `rowFocusable` is DEFINED here before ChatView binds it to the list's
    // current index (the plan's define-then-bind ordering). Only the current
    // row is a tab stop; Up/Down move the list's current row through the
    // pane-owned navigation handlers.
    property bool rowFocusable: false

    signal navigateUp()
    signal navigateDown()

    // Pending is the DOMINANT suppression flag: it outranks a positive
    // sender id and a non-empty message id, so a local identity can never
    // make an unconfirmed row addressable (T-06-14).
    readonly property bool canOpenProfile: !root.pending && root.senderId > 0
    readonly property bool canReply: !root.pending && root.replyable
    readonly property bool canOpenMenu: !root.pending

    readonly property string accessibleRowName:
        "Message from " + root.author + " at " + root.timeText + ": "
        + root.displayText

    function openProfile() {
        if (root.canOpenProfile) {
            root.authorActivated()
        }
    }

    function openReply() {
        if (root.canReply) {
            root.replyRequested()
        }
    }

    function openContextMenuFromKeyboard() {
        if (root.canOpenMenu) {
            root.contextMenuRequested(root.width / 2, root.height / 2)
        }
    }

    focus: root.rowFocusable
    activeFocusOnTab: root.rowFocusable
    Accessible.role: Accessible.ListItem
    Accessible.name: root.accessibleRowName
    // Keep the UI-SPEC row name verbatim; mention state is a separate
    // description so it survives hover/recycling without changing layout.
    Accessible.description: root.mention ? "Mentions you" : ""

    Keys.onUpPressed: root.navigateUp()
    Keys.onDownPressed: root.navigateDown()
    Keys.onPressed: (event) => {
        if (event.key === Qt.Key_U && root.canOpenProfile) {
            root.authorActivated()
            event.accepted = true
        } else if (event.key === Qt.Key_R && root.canReply) {
            root.replyRequested()
            event.accepted = true
        } else if (event.key === Qt.Key_Menu
                   || (event.key === Qt.Key_F10
                       && (event.modifiers & Qt.ShiftModifier) === Qt.ShiftModifier)) {
            root.openContextMenuFromKeyboard()
            event.accepted = true
        }
    }

    TapHandler {
        acceptedButtons: Qt.RightButton
        enabled: root.canOpenMenu
        onSingleTapped: (eventPoint) => root.contextMenuRequested(eventPoint.position.x,
                                                                   eventPoint.position.y)
    }

    // Phase 3 (REND-01): the frozen Phase 2 roles. `badges` now renders a
    // compact strip ahead of the author; `segments` drives the inline Flow
    // below. When either is absent or empty the verbatim displayText renders
    // exactly as before — no extra image elements are created.
    property var badges
    property var segments
    readonly property bool hasBadges: badges !== undefined && badges !== null
                                      && badges.length > 0
    readonly property bool hasSegments: segments !== undefined && segments !== null
                                        && segments.length > 0

    // 05-19 (D5-11): the mention tint is the row surface. Mention outranks
    // hover, so floating over a highlighted row can never erase the tint.
    color: root.mention ? Theme.mention.tint
                        : (rowHover.hovered ? Theme.bg.rowHover : Theme.transparent)

    // 04-05 (SEND-02 amendment): a pending send row is dimmed so the viewer
    // reads it as "on its way" — the echo restores full opacity.
    opacity: root.pending ? 0.55 : 1.0

    // The header's height adds to the row when it renders (02-04); the
    // hidden Row contributes nothing to the column's implicit height.
    implicitHeight: column.implicitHeight + 2 * Theme.spacing.xs

    HoverHandler {
        id: rowHover
    }

    Column {
        id: column
        anchors.fill: parent
        anchors.leftMargin: Theme.spacing.sm
        anchors.rightMargin: Theme.spacing.sm
        anchors.topMargin: Theme.spacing.xs
        anchors.bottomMargin: Theme.spacing.xs
        spacing: Theme.spacing.xs

        // ONE non-wrapping line: three PlainText runs — the literal
        // prefix and the snippet stay text-muted; the username runs at
        // weight 600 in the parent's floored identity color on a cache
        // hit (replyColor valid) and text-muted on the in-band fallback.
        // The invalid color IS the fallback signal — no second flag.
        Row {
            id: replyHeader
            visible: root.replyAuthor.length > 0
            width: parent.width

            Text {
                id: replyPrefix
                text: "Replying to "
                color: Theme.text.muted
                textFormat: Text.PlainText
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
                lineHeight: Theme.font.labelLineHeight
                lineHeightMode: Text.ProportionalHeight
            }

            Text {
                id: replyUser
                text: root.replyAuthor
                color: root.replyColor.valid ? root.replyColor : Theme.text.muted
                textFormat: Text.PlainText
                elide: Text.ElideRight
                width: Math.min(implicitWidth, replyHeader.width * 0.4)
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.headingWeight
                lineHeight: Theme.font.labelLineHeight
                lineHeightMode: Text.ProportionalHeight
            }

            // The snippet elides HERE — the header is context, never a
            // wall of text and never horizontal growth.
            Text {
                text: ": " + root.replySnippet
                color: Theme.text.muted
                textFormat: Text.PlainText
                elide: Text.ElideRight
                width: Math.max(0, replyHeader.width - replyPrefix.width - replyUser.width)
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
                lineHeight: Theme.font.labelLineHeight
                lineHeightMode: Text.ProportionalHeight
            }
        }

        RowLayout {
            id: layout
            width: parent.width
            spacing: Theme.spacing.sm

            Text {
                objectName: "messageTimestamp"
                text: root.timeText
                // 05-07 (D5-19): timestamp visibility is a live preference.
                // The row's metrics otherwise stay fixed; an invisible child is
                // excluded by the RowLayout, so the author/body shift left.
                visible: root.effectiveShowTimestamps
                color: Theme.text.muted
                textFormat: Text.PlainText
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
                lineHeight: Theme.font.labelLineHeight
                lineHeightMode: Text.ProportionalHeight
                Layout.alignment: Qt.AlignTop
            }

            // 03-02 (REND-01): the compact badge strip. A Repeater keeps the
            // parser's order stable; only an allowlisted imageUrl creates an
            // Image, every other entry stays a PlainText run. Guarding the
            // model means an empty/null badges role creates NO delegates at
            // all (no fabricated visual), and an invisible Row contributes
            // nothing to the row layout.
            Row {
                id: badgeStrip
                visible: root.hasBadges
                spacing: Theme.spacing.xs
                Layout.alignment: Qt.AlignTop
                Layout.maximumWidth: root.width * 0.25

                Repeater {
                    model: root.hasBadges ? root.badges : []
                    Loader {
                        readonly property bool hasImage: modelData.imageUrl !== undefined
                                                         && String(modelData.imageUrl).length > 0
                        sourceComponent: hasImage ? badgeImageComponent : badgeTextComponent

                        Component {
                            id: badgeImageComponent
                            // 06-04: the 18×18 box is reserved before the
                            // remote image resolves, so a badge never shifts
                            // the row. Loading shows the supplied label;
                            // Ready shows only the literal artwork; Error
                            // restores the supplied label, or leaves the box
                            // empty with the truthful accessible name. No
                            // label is ever invented (T-06-16).
                            Item {
                                objectName: "badgeImageBox"
                                width: Theme.badgeImage.size
                                height: Theme.badgeImage.size

                                readonly property string suppliedText:
                                    modelData.text !== undefined
                                        ? String(modelData.text) : ""
                                readonly property bool failed:
                                    badgeImage.status === Image.Error

                                Accessible.role: Accessible.Graphic
                                Accessible.name: failed && suppliedText.length === 0
                                                 ? "Badge unavailable"
                                                 : suppliedText

                                Image {
                                    id: badgeImage
                                    objectName: "badgeImage"
                                    anchors.fill: parent
                                    source: modelData.imageUrl
                                    sourceSize: Qt.size(Theme.badgeImage.size,
                                                        Theme.badgeImage.size)
                                    fillMode: Image.PreserveAspectFit
                                    asynchronous: true
                                    cache: true
                                    visible: status === Image.Ready
                                }

                                Text {
                                    objectName: "badgeImageFallback"
                                    anchors.fill: parent
                                    visible: !badgeImage.visible
                                             && suppliedText.length > 0
                                    text: suppliedText
                                    color: Theme.text.muted
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    verticalAlignment: Text.AlignVCenter
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                    font.weight: Theme.font.labelWeight
                                }
                            }
                        }

                        Component {
                            id: badgeTextComponent
                            Text {
                                objectName: "badgeText"
                                text: modelData.text !== undefined ? modelData.text : ""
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
            }

            Text {
                id: authorLabel
                objectName: "authorLabel"
                text: root.author
                color: root.identityColor
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.family: Theme.font.family
                font.pixelSize: root.effectiveChatFontSize
                font.weight: Theme.font.headingWeight
                Layout.alignment: Qt.AlignTop
                Layout.maximumWidth: root.width * 0.4
                // 06-04 (§9): the author shortcut is a POINTER affordance —
                // never a tab stop of its own; the row owns the keyboard.
                activeFocusOnTab: false

                // 04-04: clicking the author opens the user card — only when
                // the row carries a real target. Layout is unchanged (the
                // gesture adds no glyph and no reserved space). 06-04: a
                // pending row is never addressable (pending dominates).
                Accessible.name: "Open user card for " + root.author
                TapHandler {
                    acceptedButtons: Qt.LeftButton
                    enabled: root.canOpenProfile
                    onTapped: root.authorActivated()
                }
            }

            // The body run keeps the EXACT pre-Phase-3 layout path (a direct
            // Layout.fillWidth child of the RowLayout) when there are no
            // segments. The view-level suites' height-estimate refinement
            // depends on that path; a wrapper positioner makes the initial
            // width resolve to 0 and transiently wraps every word.
            Text {
                objectName: "messageBody"
                visible: !root.hasSegments
                text: root.displayText
                color: Theme.text.primary
                textFormat: Text.PlainText
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                font.family: Theme.font.family
                font.pixelSize: root.effectiveChatFontSize
                font.weight: Theme.font.bodyWeight
                lineHeight: Theme.font.bodyLineHeight
                lineHeightMode: Text.ProportionalHeight
                Layout.alignment: Qt.AlignTop
                Layout.fillWidth: true
            }

            // With segments present, the same body slot carries an inline
            // Flow. Invisible for text-only rows, Qt Quick Layouts excludes
            // it from sizing entirely — the row stays byte-for-byte the
            // old shape. Components live inside the Repeater delegate so
            // each loaded item inherits `modelData` there.
            Flow {
                visible: root.hasSegments
                Layout.alignment: Qt.AlignTop
                Layout.fillWidth: true
                spacing: Theme.spacing.xs

                Repeater {
                    model: root.segments
                    Loader {
                        // 03-03 Task 3: the only URL knowledge QML has is this
                        // OPAQUE key. The source tag comes from the C++ segment
                        // map; no alias matching and no URL is built here.
                        // `kick-<digits>` for native, `7tv-<ULID>` for catalog
                        // emotes. Anything else renders as PlainText.
                        readonly property string emoteKeyFor: {
                            if (modelData === undefined || modelData.kind !== "emote")
                                return ""
                            const id = modelData.emoteId === undefined
                                       ? "" : String(modelData.emoteId)
                            if (modelData.source === "7tv")
                                return /^[0-9A-HJKMNP-TV-Z]{26}$/.test(id)
                                       ? "7tv-" + id : ""
                            return /^[0-9]+$/.test(id) ? "kick-" + id : ""
                        }
                        // A key that cannot pass the provider's whitelist can
                        // never yield a decodable frame. Render the name as
                        // PlainText directly — no Image element, no per-delegate
                        // decode and no timer. Valid keys keep the normal Image
                        // path (including its alt text for a CDN failure).
                        readonly property bool decodableKey: emoteKeyFor !== ""
                        sourceComponent: modelData.kind !== "emote" ? textComponent
                                         : (decodableKey ? emoteComponent
                                                         : emoteFallbackComponent)

                        Component {
                            id: textComponent
                            Text {
                                objectName: "segmentText"
                                text: modelData.text
                                color: Theme.text.primary
                                textFormat: Text.PlainText
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                                font.family: Theme.font.family
                                font.pixelSize: root.effectiveChatFontSize
                                font.weight: Theme.font.bodyWeight
                                lineHeight: Theme.font.bodyLineHeight
                                lineHeightMode: Text.ProportionalHeight
                            }
                        }

                        // 03.3: the emote is PAINTED from the decoded clip by
                        // EmoteItem, not loaded through image://. A per-frame
                        // image:// URL made the QML image reader re-fetch and
                        // re-decode every 20 ms, so the emote vanished whenever
                        // the reply was in flight — the flicker. EmoteItem
                        // caches each frame's texture once and swaps it on the
                        // shared clock, so it can never blink. The name rides as
                        // PlainText until (or unless) a frame decodes.
                        Component {
                            id: emoteComponent
                            EmoteItem {
                                objectName: "emoteImage"
                                emoteKey: emoteKeyFor
                                // 03.4: height only. The item sets its own
                                // implicit width from the clip's aspect ratio,
                                // so a 96x21 emote renders wide instead of
                                // being squeezed into a 28x28 box. 05-07:
                                // the preference scales that height live; the
                                // aspect-derived width follows (EmoteItem
                                // recomputes it on height change).
                                height: Theme.emote.height * root.effectiveEmoteScale

                                Text {
                                    objectName: "emoteAltText"
                                    anchors.fill: parent
                                    text: modelData.text
                                    color: Theme.text.muted
                                    textFormat: Text.PlainText
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                    elide: Text.ElideRight
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                    // No decoded frame (missing clip, undecodable
                                    // bytes, or a CDN failure) reports hasFrame
                                    // false: show the emote's own name, never a
                                    // silent 28x28 hole.
                                    visible: !parent.hasFrame
                                }
                            }
                        }

                        // The zero-frame fallback: the emote's own name, in
                        // the same PlainText run shape as a text segment.
                        Component {
                            id: emoteFallbackComponent
                            Text {
                                objectName: "segmentText"
                                text: modelData.text
                                color: Theme.text.primary
                                textFormat: Text.PlainText
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                                font.family: Theme.font.family
                                font.pixelSize: root.effectiveChatFontSize
                                font.weight: Theme.font.bodyWeight
                                lineHeight: Theme.font.bodyLineHeight
                                lineHeightMode: Text.ProportionalHeight
                            }
                        }
                    }
                }
            }
        }
    }

    // --- 04-03 (SEND-04): the hover-only reply affordance -----------------
    // A small overlay at the row's right edge, never part of the layout
    // flow: the body/author text keeps its existing Layout.maximumWidth and
    // the control's appearance cannot move a single glyph. Visibility is
    // `replyable` (the row's wire id) AND hover, so a synthetic row offers
    // literally nothing — not a dimmed control (T-04-17).
    Item {
        id: replyActionPlate
        objectName: "replyActionPlate"
        anchors.right: parent.right
        anchors.rightMargin: Theme.spacing.sm
        anchors.top: parent.top
        anchors.topMargin: Theme.spacing.xs
        width: Theme.spacing.xxl + Theme.spacing.xs // 52
        height: Theme.geometry.controlHeight // 24
        visible: root.replyable && !root.pending && rowHover.hovered

        Rectangle {
            anchors.fill: parent
            radius: Theme.radius.sharp
            color: replyActionHover.hovered ? Theme.menu.hoverFill
                                            : Theme.menu.fill
            border.width: Theme.geometry.hairline
            border.color: Theme.menu.border
        }

        Text {
            id: replyAction
            objectName: "replyAction"
            anchors.centerIn: parent
            text: "Reply"
            color: replyActionHover.hovered ? Theme.text.primary
                                            : Theme.text.secondary
            textFormat: Text.PlainText
            font.family: Theme.font.family
            font.pixelSize: Theme.menu.fontSize
            font.weight: Theme.font.bodyWeight

            Accessible.name: "Reply to message"
        }

        HoverHandler {
            id: replyActionHover
        }

        TapHandler {
            acceptedButtons: Qt.LeftButton
            onTapped: root.replyRequested()
        }
    }

    // 05-19 (D5-11): the 2px accent bar at the row's left edge. It is part of
    // EVERY row (visible only for a mention) so the child order and every
    // layout metric are identical with and without a mention — the bar is an
    // anchored overlay, never a layout participant, and x=0 consumes no width
    // the text could claim. The width/colour are the locked Theme tokens.
    Rectangle {
        objectName: "mentionBar"
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: Theme.mention.barWidth
        color: Theme.accent
        visible: root.mention
        z: 1
    }

    // 06-04 (UI-SPEC §9.2): a focused row shows a 2px cyan inset boundary,
    // never colour alone. It is a visual overlay only — no handlers, no tab
    // stop of its own — and sits inside the delegate so it can never become
    // a sibling before MessageDelegate in rowRoot.children.
    Rectangle {
        objectName: "rowFocusBoundary"
        anchors.fill: parent
        color: Theme.transparent
        border.width: Theme.geometry.focusRing
        border.color: Theme.accent
        visible: root.activeFocus
        z: 1
    }
}
