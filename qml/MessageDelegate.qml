import QtQuick
import QtQuick.Layouts
import "Theme"
import "BadgeLabels.js" as BadgeLabels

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
    // 261208-reply-emotes: the parent snippet split into text/emote runs by the
    // parser. Empty (the default, and every synthetic row) keeps the verbatim
    // snippet path so existing call sites render exactly as before.
    property var replySegments: []
    readonly property bool hasReplySegments:
        replySegments !== undefined && replySegments !== null
        && replySegments.length > 0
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
    // 261208-user-window: fromKeyboard separates the accessible U shortcut
    // (which keeps the in-pane profile card, per the keyboard contract) from
    // the pointer author tap (which opens the detached window).
    signal authorActivated(bool fromKeyboard)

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

    // --- 261207-89x: selectable body text -------------------------------
    // QtQuick's interactive text run is TextEdit, which has no
    // lineHeight/lineHeightMode. Qt's rich-text parser maps a percentage
    // `line-height` to QTextBlockFormat::ProportionalHeight — the same mode
    // `Text` uses with TextMode.ProportionalHeight.
    //
    // 261209-lhs: that mode is a multiple of the font's NATURAL line
    // spacing (FontMetrics.lineSpacing = 19px at 14px Segoe UI), NOT its pixel
    // size. The body role's 1.5 is a CSS-style ratio relative to the TYPE
    // SIZE (21px at 14px), so feeding the raw 150 inflated every wrapped line
    // to 28.5px — a visibly wasted gap between lines and between rows. Derive
    // the pitch from the type size and convert it through the live metrics;
    // the rich-text percentage then reproduces the intended 21px exactly at
    // every chat font size. `white-space: pre-wrap` preserves the message's
    // own runs of spaces and newlines; the escape keeps user text literal.
    readonly property FontMetrics bodyMetrics: FontMetrics {
        font.family: Theme.font.family
        font.pixelSize: root.effectiveChatFontSize
        font.weight: Theme.font.bodyWeight
    }

    readonly property real bodyLinePitch:
        Theme.font.bodyLineHeight * root.effectiveChatFontSize

    readonly property int bodyLineHeightPercent:
        Math.max(100, Math.round(100 * root.bodyLinePitch
                                  / Math.max(1, bodyMetrics.lineSpacing)))

    // 261210-wrap: the body's first line begins after the prefix overlay;
    // every later line begins at the row's start edge (left, or right for an
    // RTL row). prefix width + one spacing gap is the old first-line x, so
    // only continuation lines move.
    readonly property real bodyIndent: prefixRow.implicitWidth + Theme.spacing.sm

    // 261210-rtl: a row whose first strong character is right-to-left lays out
    // mirrored — the prefix sits at the right edge and the body's first line
    // is indented from that side. Qt applies rich-text `text-indent` at the
    // paragraph's start edge, so the one `bodyIndent` clears the prefix in
    // either direction. Without the mirror an RTL first line would start at the
    // left edge and paint underneath the time/badges/author.
    readonly property bool rightToLeft: {
        if (root.hasSegments) {
            // Emotes are neutral: the first text run with a strong character
            // decides, so "PogChamp سلام" is RTL.
            const runs = root.segments
            for (let i = 0; runs !== undefined && runs !== null
                            && i < runs.length; ++i) {
                const run = runs[i]
                if (!run || run.kind !== "text") {
                    continue
                }
                const direction = root.strongDirection(run.text)
                if (direction !== 0) {
                    return direction > 0
                }
            }
            return false
        }
        return root.strongDirection(root.displayText) > 0
    }

    // 1 = first strong character is RTL, -1 = LTR, 0 = none yet. Digits,
    // punctuation, spaces and emoji are neutral, matching the bidi rule Qt
    // uses to pick a paragraph's base direction.
    function strongDirection(value) {
        const text = String(value === undefined || value === null ? "" : value)
        for (let i = 0; i < text.length; ++i) {
            const codePoint = text.codePointAt(i)
            if (codePoint > 0xffff) {
                ++i
            }
            if (root.isRtlCodePoint(codePoint)) {
                return 1
            }
            if (root.isLtrCodePoint(codePoint)) {
                return -1
            }
        }
        return 0
    }

    function isRtlCodePoint(cp) {
        return (cp >= 0x0590 && cp <= 0x05ff)   // Hebrew
            || (cp >= 0x0600 && cp <= 0x06ff)   // Arabic
            || (cp >= 0x0700 && cp <= 0x074f)   // Syriac
            || (cp >= 0x0750 && cp <= 0x077f)   // Arabic Supplement
            || (cp >= 0x0780 && cp <= 0x07bf)   // Thaana
            || (cp >= 0x07c0 && cp <= 0x07ff)   // NKo
            || (cp >= 0x0800 && cp <= 0x085f)   // Samaritan, Mandaic
            || (cp >= 0x08a0 && cp <= 0x08ff)   // Arabic Extended-A
            || (cp >= 0xfb1d && cp <= 0xfb4f)   // Hebrew presentation forms
            || (cp >= 0xfb50 && cp <= 0xfdff)   // Arabic presentation forms A
            || (cp >= 0xfe70 && cp <= 0xfeff)   // Arabic presentation forms B
            || (cp >= 0x1e800 && cp <= 0x1e95f) // Mende Kikakui, Adlam
    }

    function isLtrCodePoint(cp) {
        return (cp >= 0x0041 && cp <= 0x005a)   // A-Z
            || (cp >= 0x0061 && cp <= 0x007a)   // a-z
            || (cp >= 0x00c0 && cp <= 0x00d6)
            || (cp >= 0x00d8 && cp <= 0x00f6)
            || (cp >= 0x00f8 && cp <= 0x02af)   // Latin-1, Latin Extended
            || (cp >= 0x0370 && cp <= 0x052f)   // Greek, Cyrillic
            || (cp >= 0x0530 && cp <= 0x058f)   // Armenian
            || (cp >= 0x0900 && cp <= 0x0dff)   // Indic scripts
            || (cp >= 0x0e00 && cp <= 0x0eff)   // Thai, Lao
            || (cp >= 0x0f00 && cp <= 0x109f)   // Tibetan, Myanmar
            || (cp >= 0x10a0 && cp <= 0x10ff)   // Georgian
            || (cp >= 0x1100 && cp <= 0x11ff)   // Hangul Jamo
            || (cp >= 0x1200 && cp <= 0x139f)   // Ethiopic
            || (cp >= 0x13a0 && cp <= 0x13ff)   // Cherokee
            || (cp >= 0x1400 && cp <= 0x167f)   // Canadian Aboriginal
            || (cp >= 0x1780 && cp <= 0x18af)   // Khmer, Mongolian
            || (cp >= 0x1a00 && cp <= 0x1cff)   // Buginese and neighbours
            || (cp >= 0x2e80 && cp <= 0x9fff)   // CJK
            || (cp >= 0xa000 && cp <= 0xa4cf)   // Yi
            || (cp >= 0xa960 && cp <= 0xa97f)   // Hangul Jamo Extended-A
            || (cp >= 0xac00 && cp <= 0xd7ff)   // Hangul, Jamo Extended-B
            || (cp >= 0xf900 && cp <= 0xfaff)   // CJK compatibility
            || (cp >= 0xfe30 && cp <= 0xfe4f)   // CJK compatibility forms
            || (cp >= 0xff21 && cp <= 0xff3a)
            || (cp >= 0xff41 && cp <= 0xff5a)   // fullwidth Latin
    }

    // The one opaque-key rule for reply runs (mirrors the body's Loader): QML
    // never builds a URL, only the provider's whitelisted key shape.
    function emoteKeyForSegment(segment) {
        if (segment === undefined || segment === null || segment.kind !== "emote") {
            return ""
        }
        const id = segment.emoteId === undefined || segment.emoteId === null
                   ? "" : String(segment.emoteId)
        if (segment.source === "7tv") {
            return /^[0-9A-HJKMNP-TV-Z]{26}$/.test(id) ? "7tv-" + id : ""
        }
        return /^[0-9]+$/.test(id) ? "kick-" + id : ""
    }

    function richTextFor(value, indent) {
        let escaped = String(value === undefined || value === null ? "" : value)
        escaped = escaped.replace(/&/g, "&amp;")
                         .replace(/</g, "&lt;")
                         .replace(/>/g, "&gt;")
        // 261210-wrap: indent the FIRST line only. The body spans the full
        // row width, so without this the first line would paint under the
        // time/author overlay; text-indent lets wrapped lines return to the
        // row's start edge. Segment runs pass no indent (the Flow spacer owns
        // their first-line offset).
        // 261210-rtl: for a mirrored row the paragraph direction is RTL, so
        // the same indent is measured from the right — Qt applies text-indent
        // at the paragraph's start edge, which is now the right one. Qt's rich
        // text importer ignores the CSS `direction` property but honors the
        // `dir` attribute, which matters when the run itself starts neutral
        // (digits, punctuation) and would otherwise auto-detect LTR.
        const indentStyle = indent > 0
            ? "text-indent:" + Math.round(indent) + "px;" : ""
        const directionAttr = root.rightToLeft ? " dir=\"rtl\"" : ""
        return "<div" + directionAttr + " style=\"line-height:"
            + root.bodyLineHeightPercent + "%;white-space:pre-wrap;"
            + indentStyle + "\">" + escaped + "</div>"
    }

    // The live selectable TextEdits in this row, registered by each run itself.
    // The registry is how the pane's row-level tap guard knows a press landed
    // on selectable text rather than the timestamp, author, badges or blank
    // row area (261207-89x).
    property var selectableRuns: []

    function registerSelectableRun(run) {
        if (run === undefined || run === null
                || selectableRuns.indexOf(run) !== -1) {
            return
        }
        const runs = selectableRuns.slice()
        runs.push(run)
        selectableRuns = runs
    }

    function unregisterSelectableRun(run) {
        const index = selectableRuns.indexOf(run)
        if (index === -1) {
            return
        }
        const runs = selectableRuns.slice()
        runs.splice(index, 1)
        selectableRuns = runs
    }

    function containsSelectableText(x, y) {
        const runs = selectableRuns
        for (let i = 0; i < runs.length; ++i) {
            const run = runs[i]
            if (!run || !run.visible || run.width <= 0 || run.height <= 0) {
                continue
            }
            const point = run.mapFromItem(root, x, y)
            // 261210-wrap: the body's first line is indented past the prefix
            // overlay; a press in that blank zone is a row press, not text.
            // 261210-rtl: on a mirrored row the blank zone is the mirror image
            // of that strip, at the run's right edge.
            if (run.firstLineInset > 0 && point.y < root.bodyLinePitch
                    && (root.rightToLeft
                        ? point.x > run.width - run.firstLineInset
                        : point.x < run.firstLineInset)) {
                continue
            }
            if (point.x >= 0 && point.x <= run.width
                    && point.y >= 0 && point.y <= run.height) {
                return true
            }
        }
        return false
    }

    // --- 06-04: keyboard access and pending dominance ----------------------
    // `rowFocusable` is DEFINED here before ChatView binds it to the list's
    // current index (the plan's define-then-bind ordering). Only the current
    // row is a tab stop; Up/Down move the list's current row through the
    // pane-owned navigation handlers.
    property bool rowFocusable: false

    signal navigateUp()
    signal navigateDown()

    // 261210-wrap: the blank strip the body's indented first line leaves for
    // the prefix is row surface, not text. A press there must repaint the
    // pane's "click the row to clear focus" gesture — the full-width TextEdit
    // lies underneath and would otherwise take focus instead.
    signal rowBackgroundTapped()

    // 261208-emote-hover: emote hover is routed OUT of the row to the pane's
    // single preview card. The row never owns a Popup; the anchor and the
    // opaque key travel so a stale end signal from a recycled delegate cannot
    // hide the next emote's card.
    signal emoteHoverStarted(var anchor, string name, string emoteKey)
    signal emoteHoverEnded(var anchor)

    // 261208-badge-preview: badge hover is routed OUT of the row to the pane's
    // single enlarged preview card, exactly like the emote preview. The row
    // reports its anchor, the shared human label and the badge's own artwork;
    // it never owns a Popup and never makes the badge a click target.
    signal badgeHoverStarted(var anchor, string text, string imageUrl)
    signal badgeHoverEnded(var anchor)

    // The one label rule every badge surface shares (BadgeLabels.js).
    function badgeLabel(badge) {
        return BadgeLabels.label(badge)
    }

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
            root.authorActivated(false)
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
            root.authorActivated(true)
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
    // 261210-wrap: a text run as the first segment can carry the first-line
    // indent inside itself; any other leading run needs the Flow spacer.
    readonly property bool firstSegmentText: {
        if (!root.hasSegments)
            return true
        const first = segments[0]
        return first === undefined || first === null || first.kind === "text"
    }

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
            // The header is a plate, not a control: expose one coherent phrase
            // instead of leaving the run Text items to announce piecemeal.
            Accessible.role: Accessible.StaticText
            Accessible.name: "Replying to " + root.replyAuthor
                + (root.replySnippet.length > 0
                   ? ": " + root.replySnippet : "")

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

            // 261208-reply-emotes: the snippet keeps the header's ONE line and
            // clip, but when the parser supplied runs its emotes render as
            // pictures instead of the raw [emote:<id>:<name>] token. With no
            // runs the verbatim snippet elides exactly as before.
            Item {
                id: replySnippetClip
                width: Math.max(0, replyHeader.width - replyPrefix.width
                                   - replyUser.width)
                height: replyPrefix.height
                clip: true

                Text {
                    objectName: "replySnippetText"
                    visible: !root.hasReplySegments
                    width: replySnippetClip.width
                    text: ": " + root.replySnippet
                    color: Theme.text.muted
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                    lineHeight: Theme.font.labelLineHeight
                    lineHeightMode: Text.ProportionalHeight
                }

                Row {
                    objectName: "replySnippetRuns"
                    visible: root.hasReplySegments
                    spacing: Theme.spacing.xxs

                    Text {
                        text: ":"
                        color: Theme.text.muted
                        textFormat: Text.PlainText
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                        lineHeight: Theme.font.labelLineHeight
                        lineHeightMode: Text.ProportionalHeight
                    }

                    Repeater {
                        model: root.hasReplySegments ? root.replySegments : []
                        Loader {
                            readonly property string replyEmoteKey:
                                root.emoteKeyForSegment(modelData)
                            sourceComponent:
                                modelData.kind !== "emote" ? replyTextComponent
                                : (replyEmoteKey !== "" ? replyEmoteComponent
                                                        : replyEmoteFallbackComponent)

                            Component {
                                id: replyTextComponent
                                Text {
                                    text: modelData.text === undefined
                                          || modelData.text === null
                                          ? "" : String(modelData.text)
                                    color: Theme.text.muted
                                    textFormat: Text.PlainText
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                    font.weight: Theme.font.labelWeight
                                }
                            }

                            Component {
                                id: replyEmoteComponent
                                EmoteItem {
                                    id: replyEmoteVisual
                                    objectName: "replyEmoteImage"
                                    emoteKey: replyEmoteKey
                                    height: Theme.emote.replyHeight
                                    readonly property string altName:
                                        modelData.text === undefined
                                        || modelData.text === null
                                        ? "" : String(modelData.text)

                                    Text {
                                        anchors.fill: parent
                                        text: parent.altName
                                        visible: !parent.hasFrame
                                        color: Theme.text.muted
                                        textFormat: Text.PlainText
                                        horizontalAlignment: Text.AlignHCenter
                                        verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideRight
                                        font.family: Theme.font.family
                                        font.pixelSize: Theme.font.labelSize
                                    }
                                }
                            }

                            Component {
                                id: replyEmoteFallbackComponent
                                Text {
                                    text: modelData.text === undefined
                                          || modelData.text === null
                                          ? "" : String(modelData.text)
                                    color: Theme.text.muted
                                    textFormat: Text.PlainText
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                    font.weight: Theme.font.labelWeight
                                }
                            }
                        }
                    }
                }
            }
        }

        RowLayout {
            id: layout
            width: parent.width

            // 261210-wrap: the time / badges / author prefix is no longer a
            // layout column — prefixRow paints it over the body's indented
            // first line. The body is this layout's only child, so it spans
            // the full row width and a wrapped line starts at the row's left
            // edge (bodyIndent).
            // 261207-89x: the run is a read-only RichText TextEdit so chat text
            // is mouse-selectable and Ctrl+C-copyable. It keeps the same font
            // metrics; the richTextFor wrapper supplies the 150% line height
            // TextEdit cannot express natively.
            TextEdit {
                id: messageBodyRun
                objectName: "messageBody"
                visible: !root.hasSegments
                readonly property string plainText: root.displayText
                // Read by the pane's selectable-focus copy path: a focused item
                // carrying this flag is a selectable chat run (261207-89x).
                property bool selectableRun: true
                // 261210-wrap: the blank strip the first line leaves for the
                // prefix is not selectable text (the pane's tap guard reads it).
                property real firstLineInset: root.bodyIndent
                readOnly: true
                selectByMouse: true
                selectByKeyboard: true
                persistentSelection: true
                activeFocusOnPress: true
                cursorVisible: false
                textFormat: TextEdit.RichText
                wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
                textMargin: 0
                padding: 0
                text: root.richTextFor(root.displayText, root.bodyIndent)
                color: Theme.text.primary
                selectionColor: Theme.selection.fill
                selectedTextColor: Theme.selection.text
                font.family: Theme.font.family
                font.pixelSize: root.effectiveChatFontSize
                font.weight: Theme.font.bodyWeight
                Layout.alignment: Qt.AlignTop
                Layout.fillWidth: true
                // A TextEdit wraps at width 0 (one character per line), so a
                // first layout pass would report a many-thousand-pixel height
                // and poison the ListView's delegate-height estimate. `Text`
                // reports one line at width 0; mirror that until the layout
                // gives the run a real width, then defer to the rich text.
                Layout.preferredHeight: messageBodyRun.width > 0
                    ? messageBodyRun.contentHeight
                    : root.bodyLinePitch

                Component.onCompleted: root.registerSelectableRun(messageBodyRun)
                Component.onDestruction: root.unregisterSelectableRun(messageBodyRun)
            }

            // With segments present, the same body slot carries an inline
            // Flow. Invisible for text-only rows, Qt Quick Layouts excludes
            // it from sizing entirely — the row stays byte-for-byte the
            // old shape. Components live inside the Repeater delegate so
            // each loaded item inherits `modelData` there.
            Flow {
                id: flow
                visible: root.hasSegments
                Layout.alignment: Qt.AlignTop
                Layout.fillWidth: true
                // 261210-rtl: a mirrored row flows its runs right to left, so
                // the leading run (and the indent spacer) starts at the right
                // edge and later runs continue leftwards.
                layoutDirection: root.rightToLeft
                                 ? Qt.RightToLeft : Qt.LeftToRight
                spacing: Theme.spacing.xs

                // 261210-wrap: the segment body starts at the row's left
                // edge. A leading TEXT run carries the first-line indent
                // itself (richTextFor's text-indent), so its wrapped lines
                // return to the left edge. A leading non-text run (emote)
                // needs this spacer instead: it claims only the prefix width
                // and is one hair tall, because Flow skips zero-size items.
                Item {
                    id: flowIndent
                    objectName: "flowIndent"
                    visible: !root.firstSegmentText
                    width: Math.max(0, root.bodyIndent - flow.spacing)
                    height: 1
                }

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
                            // 261207-89x: segment text is a read-only RichText
                            // TextEdit too, so a message built from runs is
                            // selectable end to end. It is a Flow child, never
                            // a RowLayout child, so it carries no Layout hint.
                            TextEdit {
                                id: segmentRun
                                objectName: "segmentText"
                                readonly property string plainText:
                                    modelData.text === undefined
                                    || modelData.text === null
                                    ? "" : String(modelData.text)
                                property bool selectableRun: true
                                // 261210-wrap: a leading text run owns the
                                // first-line indent; the blank strip it leaves
                                // is not selectable text (pane tap guard).
                                property real firstLineInset:
                                    index === 0 ? root.bodyIndent : 0
                                readOnly: true
                                selectByMouse: true
                                selectByKeyboard: true
                                persistentSelection: true
                                activeFocusOnPress: true
                                cursorVisible: false
                                textFormat: TextEdit.RichText
                                wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
                                textMargin: 0
                                padding: 0
                                text: root.richTextFor(modelData.text,
                                                      index === 0
                                                      ? root.bodyIndent : 0)
                                color: Theme.text.primary
                                selectionColor: Theme.selection.fill
                                selectedTextColor: Theme.selection.text
                                font.family: Theme.font.family
                                font.pixelSize: root.effectiveChatFontSize
                                font.weight: Theme.font.bodyWeight

                                // 261208-textwrap: a segment run is a Flow
                                // child with no Layout hint, so nothing used
                                // to constrain it — a text run wider than the
                                // row stayed at its natural width and was
                                // clipped at the right edge (worst while
                                // narrowing the window). Cap the run at the
                                // Flow's width so it wraps like the plain
                                // body; short runs keep their natural width
                                // and still flow inline beside emotes.
                                // 261210-rtl: with dir=rtl Qt leaves the
                                // first-line indent out of implicitWidth, so
                                // a short leading run would lose the indent
                                // entirely; add it back before capping.
                                readonly property real naturalWidth:
                                    segmentRun.implicitWidth
                                    + (root.rightToLeft
                                       && segmentRun.firstLineInset > 0
                                       ? segmentRun.firstLineInset : 0)
                                width: flow.width > 0
                                       ? Math.min(segmentRun.naturalWidth,
                                                  flow.width)
                                       : segmentRun.naturalWidth

                                Component.onCompleted: root.registerSelectableRun(segmentRun)
                                Component.onDestruction: root.unregisterSelectableRun(segmentRun)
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
                                id: emoteVisual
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

                                // 261208-emote-hover: hover reports this
                                // emote to the pane's one preview card. The
                                // anchor is the painted item, so placement
                                // follows the glyph; the opaque key lets the
                                // card replay the animation at preview size.
                                HoverHandler {
                                    id: emoteHover
                                    onHoveredChanged: {
                                        if (hovered) {
                                            root.emoteHoverStarted(
                                                emoteVisual,
                                                modelData.text === undefined
                                                || modelData.text === null
                                                ? "" : String(modelData.text),
                                                emoteKeyFor)
                                        } else {
                                            root.emoteHoverEnded(emoteVisual)
                                        }
                                    }
                                }

                                // A recycled or trimmed row must not leave the
                                // pane's tooltip anchored to a vanishing item.
                                Component.onDestruction: if (emoteHover.hovered)
                                    root.emoteHoverEnded(emoteVisual)
                            }
                        }

                        // The zero-frame fallback: the emote's own name, in
                        // the same PlainText run shape as a text segment.
                        Component {
                            id: emoteFallbackComponent
                            // The zero-frame fallback: the emote's own name as
                            // a selectable RichText run (261207-89x).
                            TextEdit {
                                id: fallbackRun
                                objectName: "segmentText"
                                readonly property string plainText:
                                    modelData.text === undefined
                                    || modelData.text === null
                                    ? "" : String(modelData.text)
                                property bool selectableRun: true
                                readOnly: true
                                selectByMouse: true
                                selectByKeyboard: true
                                persistentSelection: true
                                activeFocusOnPress: true
                                cursorVisible: false
                                textFormat: TextEdit.RichText
                                wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
                                textMargin: 0
                                padding: 0
                                text: root.richTextFor(modelData.text)
                                color: Theme.text.primary
                                selectionColor: Theme.selection.fill
                                selectedTextColor: Theme.selection.text
                                font.family: Theme.font.family
                                font.pixelSize: root.effectiveChatFontSize
                                font.weight: Theme.font.bodyWeight

                                Component.onCompleted: root.registerSelectableRun(fallbackRun)
                                Component.onDestruction: root.unregisterSelectableRun(fallbackRun)
                            }
                        }
                    }
                }
            }
        }
    }

    // 261210-wrap: the prefix (time / badges / author) paints over the
    // body's indented first line instead of owning a layout column. Its
    // width plus one spacing gap is `bodyIndent`, so the first line starts
    // exactly where it always did while every later line begins at the
    // row's start edge. z:2 keeps the author's click / hover targets above
    // the full-width body; the reply plate already sits above both.
    // 261210-rtl: a mirrored row parks the same block at the right edge and
    // flips its internal order, so the author still lands next to the body's
    // first glyph and the body's first-line indent clears the block.
    Row {
        id: prefixRow
        objectName: "messagePrefix"
        z: 2
        x: root.rightToLeft
           ? column.x + column.width - prefixRow.implicitWidth
           : column.x
        y: column.y + (replyHeader.visible
                       ? replyHeader.height + column.spacing : 0)
        layoutDirection: root.rightToLeft ? Qt.RightToLeft : Qt.LeftToRight
        spacing: Theme.spacing.sm

        Text {
            objectName: "messageTimestamp"
            text: root.timeText
            // 05-07 (D5-19): timestamp visibility is a live preference.
            // The row's metrics otherwise stay fixed; an invisible child is
            // excluded by the prefix Row, so the author/body shift left.
            visible: root.effectiveShowTimestamps
            color: Theme.text.muted
            textFormat: Text.PlainText
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
            lineHeight: Theme.font.labelLineHeight
            lineHeightMode: Text.ProportionalHeight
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
            width: Math.min(implicitWidth, root.width * 0.25)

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
                            id: badgeBox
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

                            // 261208-badge-preview: the label is the shared
                            // BadgeLabels vocabulary and the artwork is the
                            // badge's own; the pane enlarges both above the
                            // badge. Badges are display-only, never controls.
                            HoverHandler {
                                id: badgeHover
                                onHoveredChanged: {
                                    if (hovered) {
                                        root.badgeHoverStarted(
                                            badgeBox,
                                            root.badgeLabel(modelData),
                                            modelData.imageUrl !== undefined
                                            ? String(modelData.imageUrl) : "")
                                    } else {
                                        root.badgeHoverEnded(badgeBox)
                                    }
                                }
                            }

                            Component.onDestruction: if (badgeHover.hovered)
                                root.badgeHoverEnded(badgeBox)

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
                            id: badgeTextItem
                            objectName: "badgeText"
                            text: modelData.text !== undefined ? modelData.text : ""
                            color: Theme.text.muted
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                            font.weight: Theme.font.labelWeight

                            // Same hover contract as the image badge; the
                            // label itself is the artwork when there is no
                            // image, so the preview enlarges the text.
                            HoverHandler {
                                id: badgeTextHover
                                onHoveredChanged: {
                                    if (hovered) {
                                        root.badgeHoverStarted(
                                            badgeTextItem,
                                            root.badgeLabel(modelData),
                                            modelData.imageUrl !== undefined
                                            ? String(modelData.imageUrl) : "")
                                    } else {
                                        root.badgeHoverEnded(badgeTextItem)
                                    }
                                }
                            }

                            Component.onDestruction: if (badgeTextHover.hovered)
                                root.badgeHoverEnded(badgeTextItem)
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
            width: Math.min(implicitWidth, root.width * 0.4)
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
                onTapped: root.authorActivated(false)
            }
        }
    }

    // 261210-wrap: hit-only cover for the first-line indent strip. It sits
    // above the full-width body but below the prefix (z:1 vs z:2), so the
    // timestamp / badges / author keep their own handlers while any other
    // press in the strip clears focus to the pane like a blank row click.
    MouseArea {
        id: prefixSurface
        objectName: "messagePrefixSurface"
        x: root.rightToLeft
           ? column.x + column.width - root.bodyIndent
           : column.x
        y: prefixRow.y
        width: root.bodyIndent
        height: root.bodyLinePitch
        z: 1
        acceptedButtons: Qt.LeftButton
        onClicked: root.rowBackgroundTapped()
    }

    // --- 04-03 (SEND-04): the hover-only reply affordance -----------------
    // A small overlay at the row's right edge, never part of the layout
    // flow: the body/author text keeps its existing width caps and the
    // control's appearance cannot move a single glyph. Visibility is
    // `replyable` (the row's wire id) AND hover, so a synthetic row offers
    // literally nothing — not a dimmed control (T-04-17).
    Item {
        id: replyActionPlate
        objectName: "replyActionPlate"
        // 261210-rtl: the mirrored prefix owns the right edge, so the hover
        // affordance flips to the opposite side to keep clear of it.
        anchors.right: root.rightToLeft ? undefined : parent.right
        anchors.rightMargin: Theme.spacing.sm
        anchors.left: root.rightToLeft ? parent.left : undefined
        anchors.leftMargin: Theme.spacing.sm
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

    // 06-04 (UI-SPEC §9.2): a focused row shows a 2px accent inset boundary,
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

    // 261207-89x: any rebuild of the row's runs retires the pane tooltip; a
    // null anchor clears unconditionally, so a trim cannot strand it.
    onSegmentsChanged: root.emoteHoverEnded(null)
    Component.onDestruction: root.emoteHoverEnded(null)
}
