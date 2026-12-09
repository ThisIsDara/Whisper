import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme"

// 03-04 Task 3 (EMOT-02): the standalone composer. It owns the text it has
// composed and exposes it as `composedText`; ':' plus a literal prefix opens
// the shared picker as the suggestion surface, and Tab/Enter insert 'name '
// (the alias, without the trigger colon) while keeping keyboard focus in this
// field. Token detection uses
// lastIndexOf(':') only: never a regex, per the picker search rule.
//
// 04-02 Task 3 (SEND-02), amended 04-05: the composer is also the ONE submit
// surface for the active tab. `sendTarget` is a ChatSource (bound by the shell
// to the active row); `submit()` asks that source to send and returns whether
// it did. The pending state is a BINDING to the seam's own `sendPending`,
// never a local latch — so a resolved send can never leave the composer stuck.
//
// Owner amendment (2026-11-24 — "send it instantly, gray it out and when its
// sent make it look normal"): an accepted submit CLEARS the field immediately
// (the seam inserts the dimmed pending row in the same turn). A failure
// restores the body the seam reports, only when the field is still empty —
// newer typing always wins. No row is inserted here: the seam owns the
// optimistic row.
//
// Second owner amendment (2026-11-24 — "I dont want the chat to have a
// cooldown, I want to be able to send multiple messages fast"): submit is
// never refused for being in flight. Several sends may be confirming at once,
// which is why the restore body comes from sendFailed's payload instead of a
// single "last submitted" latch, and why success never writes the field.
Rectangle {
    id: composer

    property var picker: null
    property string composedText: ""
    property bool suggestionsActive: false
    property int highlightedIndex: 0
    property int suggestionStart: -1
    property int maxSuggestions: 8
    // 2026-12-07: true only while the picker was opened by the smiley button,
    // so a close restores keyboard focus to the composer for browse mode but
    // never steals it from the field during suggestion mode.
    property bool browsingEmotes: false
    property alias input: field

    // Owner amendment (2026-12-02): the chat font preference now spans 10–24
    // px. The composer keeps its 88 px shell height at the default 14 px and
    // only grows when a larger font genuinely needs more room while a reply
    // strip is also present — the reply can never crush the field.
    readonly property int chatFontPixelSize:
        typeof appSettings !== "undefined" && appSettings !== null
        ? appSettings.chatFontSize : Theme.font.bodySize
    readonly property int inputHeight:
        hasReply
        ? Math.max(Theme.spacing.lg, chatFontPixelSize + Theme.spacing.xs)
        : Math.max(Theme.composer.contentHeight - 2 * Theme.spacing.xs
                   - Theme.composer.footerHeight,
                   chatFontPixelSize + Theme.spacing.xs)
    readonly property int replyStripHeight:
        hasReply ? Math.max(Theme.spacing.lg, chatFontPixelSize + Theme.spacing.xs) : 0
    implicitHeight: replyStripHeight + inputHeight
                    + Theme.composer.footerHeight + 2 * Theme.spacing.xs

    // 04-02: the send seam. sendTarget is the active tab's ChatSource (or
    // null); `sending` mirrors its sendPending property live. It is display
    // state ONLY — since the 2026-11-24 no-cooldown ruling it never refuses a
    // submit, so several sends can be confirming at once.
    property var sendTarget: null
    property string errorText: ""
    readonly property bool sending: composer.sendTarget
                                         ? composer.sendTarget.sendPending
                                         : false

    // 04-03 (SEND-04): the reply target. Read at SEND time from this state,
    // never captured at construction, so a dismiss or a tab switch always
    // wins (prohibition: "the reply id must never be captured at
    // construction"). hasReply drives the strip's presence and geometry.
    property string replyToId: ""
    property string replyToAuthor: ""
    property string replyToSnippet: ""
    readonly property bool hasReply: replyToAuthor.length > 0

    // CR-02: each logical send owns the reply target that was current at its
    // synchronous sendStarted. Empty string is a real owned value (a plain
    // send), so use an own-property check rather than truthiness. Entries are
    // discarded on success, failure, tab change, or source abandonment.
    property var pendingSendReplies: ({})

    readonly property int suggestionCount: picker ? Math.min(picker.matchCount,
                                                             maxSuggestions)
                                                  : 0

    // The counter reads the ONE limit definition (ComposeLimits delegates to
    // chat/MessageLimits.h); the cap itself is never spelled out in QML. The
    // byte cap is independent, so it gets its own reactive state and joins the
    // same overLimit flag that drives both footer feedback and submit refusal.
    readonly property int graphemeCount: ComposeLimits.graphemeCount(field.text)
    readonly property bool tooManyBytes: ComposeLimits.tooManyBytes(field.text)
    readonly property bool overLimit: composer.graphemeCount > ComposeLimits.maxGraphemes
                                     || composer.tooManyBytes

    // 06-05 (§7.7): presentation only. The root is a transparent host — the
    // shell supplies the surface and the input declares itself. Geometry is
    // fixed arithmetic, never derived from the reply state, so a reply can
    // never resize the shell or crush the field (G-04-8).
    color: Theme.transparent

    // Test seams: Popups are not Items, so a children walk cannot reach the
    // shared tooltip. The alias preserves the requested objectName hook.
    readonly property QtObject composerTooltip: composerTipItem
    readonly property alias composerHoverHandler: composerHover

    HoverHandler {
        id: composerHover
        objectName: "composerHover"
    }

    function closeSuggestions() {
        suggestionsActive = false
        suggestionStart = -1
        highlightedIndex = 0
        if (picker) {
            picker.highlightedIndex = 0
            if (picker.visible) {
                picker.close()
            }
        }
    }

    // 04-03 (SEND-04): drop the pending reply target. One implementation for
    // every trigger (the ✕ control, a successful send, a tab switch).
    function clearReply() {
        replyToId = ""
        replyToAuthor = ""
        replyToSnippet = ""
    }

    function refreshSuggestions() {
        const before = field.text.slice(0, field.cursorPosition)
        const colon = before.lastIndexOf(':')
        if (colon < 0) {
            closeSuggestions()
            return
        }
        const token = before.slice(colon + 1)
        // A token ends at the first whitespace; a trailing space (the normal
        // state right after a completed insertion) means "no active token".
        for (let i = 0; i < token.length; ++i) {
            const ch = token[i]
            if (ch === " " || ch === "\t" || ch === "\n" || ch === "\r") {
                closeSuggestions()
                return
            }
        }

        suggestionStart = colon
        if (!picker || !emotePickerModel) {
            suggestionsActive = false
            return
        }
        if (picker.beginSuggesting) {
            picker.beginSuggesting(token)
        } else {
            emotePickerModel.search(token)
            picker.open()
        }
        picker.visibleLimit = maxSuggestions
        picker.highlightedIndex = 0
        highlightedIndex = 0
        // The popup is a suggestion surface, not a focus target. A Popup
        // grabs active focus for its content on open, so restore it to the
        // field afterward — otherwise Tab/arrow/Enter never reach this
        // TextField's Keys handlers while the picker is visible.
        picker.focus = false
        field.forceActiveFocus()
        suggestionsActive = emotePickerModel.count > 0
        if (!suggestionsActive) {
            picker.close()
        }
    }

    // 2026-12-07: the mouse entry point. It opens the SAME picker the ':'
    // trigger uses, but in browse mode: search cleared, every source shown,
    // and the search field focused. The composed text is never touched.
    function openEmotePicker() {
        if (!picker) {
            return
        }
        browsingEmotes = true
        if (picker.beginBrowsing) {
            picker.beginBrowsing()
        } else {
            if (emotePickerModel) {
                emotePickerModel.clearSearch()
            }
            picker.visibleLimit = 0
            picker.open()
        }
    }

    function insertChoice(name, source, id) {
        if (!name) {
            return
        }
        // Insert the row's RESOLVABLE text, not its display name: a 7TV channel
        // alias can differ from data.name (63 of this channel's 985 emotes),
        // and the display name resolves to nothing. The ':' that opened the
        // suggestion is part of the replaced range — it is a trigger, not text.
        let text = name
        if (emotePickerModel && typeof emotePickerModel.insertTextFor === "function") {
            text = emotePickerModel.insertTextFor(name)
        }
        const start = suggestionStart >= 0 ? suggestionStart : field.cursorPosition
        const before = field.text.slice(0, start)
        const after = field.text.slice(field.cursorPosition)
        field.text = before + text + " " + after
        field.cursorPosition = before.length + text.length + 1
        if (source && id && emotePickerModel) {
            emotePickerModel.recordRecent(source, id, text)
        }
        closeSuggestions()
        field.forceActiveFocus()
    }

    function acceptHighlighted() {
        if (!suggestionsActive) {
            return false
        }
        const row = emotePickerModel.rowAt(highlightedIndex)
        if (!row || !row.name) {
            return false
        }
        insertChoice(row.name, row.source, row.id)
        return true
    }

    function moveHighlight(delta) {
        const n = suggestionCount
        if (!suggestionsActive || n <= 0) {
            return
        }
        highlightedIndex = (highlightedIndex + delta + n) % n
        picker.highlightedIndex = highlightedIndex
    }

    // 04-02/04-05: submit the composed body to the active tab's source.
    // Returns false when there is nothing to send or the body cannot be sent;
    // true only after the source was asked (it owns pending from that point).
    // No cooldown (owner ruling, 2026-11-24): a submit while another send is
    // still confirming is accepted immediately — the seam supports concurrent
    // sends and each settlement is independent.
    function submit() {
        if (!composer.sendTarget) {
            return false
        }
        const body = field.text
        if (body.trim().length === 0) {
            return false
        }
        if (composer.overLimit) {
            return false
        }
        // Sharp send: clear the field the instant the seam accepts the body.
        // Cleared BEFORE the call so a SYNCHRONOUS sendFailed (a local
        // preflight reject) already sees the empty field and restores the
        // body instead of losing it.
        composer.errorText = ""
        composer.input.text = ""
        composer.sendTarget.sendMessage(body, composer.replyToId)
        return true
    }

    // The seam's reason vocabulary -> copy. C++ never embeds UI sentences.
    function failureText(reason) {
        switch (reason) {
        case "rate-limited":
            return "You're sending too fast — wait a moment."
        case "forbidden":
            return "You can't post in this channel."
        case "unauthorized":
            return "Your session expired — sign in again."
        case "invalid":
            return "That message can't be sent."
        case "network":
            return "Message not sent — connection problem."
        case "unconfirmed":
            return "Message may not have reached chat."
        }
        return "Message not sent — connection problem."
    }

    // 04-03 (SEND-04): the reply target dies with its tab. The shell binds
    // `sendTarget` to the active row's source, so the moment that binding
    // retargets, a reply id belonging to the previous channel is discarded
    // (T-04-18). Runs for the initial bind too, when there is nothing to
    // clear; Main.qml's binding is untouched — the composer defends its own
    // state.
    onSendTargetChanged: {
        clearReply()
        pendingSendReplies = {}
    }

    onComposedTextChanged: {
        if (field.text !== composedText) {
            field.text = composedText
            field.cursorPosition = composedText.length
        }
    }

    // 04-02/04-05, amended 2026-11-24 (no cooldown): the send lifecycle.
    // The field was already cleared at submit. A failure restores THE FAILED
    // BODY the seam handed back — with several sends in flight it is not
    // necessarily the newest submit, so it must come from the signal, never
    // from a local latch. It is restored only when the field is still empty:
    // a body typed since then always wins, and two failures landing together
    // never stack two messages into one line. Success never edits the field —
    // clearing it here would wipe a message typed while a send was
    // confirming.
    Connections {
        target: composer.sendTarget
        function onSendStarted(requestId) {
            if (!requestId) {
                return
            }
            // Synchronous start precedes any preflight/I/O completion, so the
            // reply target is captured before a send can possibly settle.
            composer.pendingSendReplies[requestId] = composer.replyToId
        }
        function onSendSucceeded(requestId) {
            composer.errorText = ""
            const ownsReply = Object.prototype.hasOwnProperty.call(
                composer.pendingSendReplies, requestId)
            const ownedReply = ownsReply
                ? composer.pendingSendReplies[requestId] : undefined
            delete composer.pendingSendReplies[requestId]
            // Only the completing request can clear its own still-current
            // target. Unknown ids and plain sends own no newer reply.
            if (ownsReply && ownedReply === composer.replyToId) {
                composer.clearReply()
            }
            composer.closeSuggestions()
            // A settlement arrives hundreds of ms after the Enter: if the user
            // moved focus to a message or another field meanwhile, leave it
            // there. Only re-assert focus the composer already holds.
            if (composer.input.activeFocus) {
                composer.input.forceActiveFocus()
            }
        }
        function onSendFailed(requestId, reason, body) {
            delete composer.pendingSendReplies[requestId]
            composer.errorText = composer.failureText(reason)
            if (composer.input.text.length === 0 && body && body.length > 0) {
                composer.input.text = body
                composer.input.cursorPosition = composer.input.text.length
            }
            if (composer.input.activeFocus) {
                composer.input.forceActiveFocus()
            }
        }
        function onSendsAbandoned() {
            // The source session is gone. Keep the user's current reply text,
            // but no stale completion from that source owns it anymore.
            composer.pendingSendReplies = {}
        }
        // G-04-4: a send we reported as "unconfirmed" actually landed — the
        // echo arrived after the 15 s window. Take the restored body back so
        // the message never sits in chat AND in the input (a second Enter would
        // post a duplicate), and drop the now-false error line. Only an exact
        // match is touched, so anything the user typed since is left alone.
        function onSendConfirmedLate(body) {
            if (body && composer.input.text === body) {
                composer.input.text = ""
            }
            if (composer.errorText === composer.failureText("unconfirmed")) {
                composer.errorText = ""
            }
        }
    }

    Connections {
        target: composer.picker
        function onEmoteChosen(name, source, id) {
            composer.insertChoice(name, source, id)
        }
        // Browse mode gave the keyboard to the picker's search field; a close
        // (Escape, the clear control, a click outside or a chosen emote) hands
        // it back to the composer.
        function onClosed() {
            // The popup also closes itself on an outside press
            // (CloseOnPressOutside) without routing through closeSuggestions().
            // Leaving suggestionsActive armed would make the next Enter/Tab
            // insert an emote instead of sending / moving focus.
            composer.closeSuggestions()
            if (composer.browsingEmotes) {
                composer.browsingEmotes = false
                composer.input.forceActiveFocus()
            }
        }
    }

    // The column is exactly 64px inside the component's 72px at the default
    // font: 4px margins plus reply 24 + input 24 + footer 16 when replying, or
    // 48 + 16 at rest. A larger chat font raises those two heights and the
    // shell binding in Main grows the strip by exactly the difference.
    // Spacing is 0 — every pixel is owned by the three rows above.
    Column {
        id: composerColumn
        objectName: "composerColumn"
        anchors.fill: parent
        anchors.margins: Theme.spacing.xs
        spacing: 0

        // --- 04-03 (SEND-04): the reply strip -----------------------------
        // Exactly 24px while a reply target exists and zero-height otherwise,
        // so the resting geometry never moves. Every run is Text.PlainText
        // and every colour a Theme token — the snippet is display-only
        // context, never a URL or a tooltip (T-04-19).
        Item {
            id: replyStrip
            objectName: "replyStrip"
            width: parent.width
            height: composer.replyStripHeight
            visible: composer.hasReply

            // The 2×16px accent left rule, centered vertically.
            Rectangle {
                objectName: "replyRule"
                width: Theme.geometry.focusRing
                height: Theme.spacing.md
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                color: Theme.accent
            }

            RowLayout {
                id: replyTextLayout
                objectName: "replyTextLayout"
                // 2px rule + 4px gap on the left; the layout ends 4px before
                // the 24px dismiss button on the right (T-06-17).
                x: Theme.geometry.focusRing + Theme.spacing.xs
                height: parent.height
                width: Math.max(0, replyStrip.width - x - Theme.spacing.lg
                                   - Theme.spacing.xs)
                spacing: Theme.spacing.xs

                Text {
                    text: "Replying to "
                    color: Theme.text.muted
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }

                Text {
                    objectName: "replyAuthor"
                    text: composer.replyToAuthor
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.headingWeight
                    Layout.maximumWidth: replyTextLayout.width * 0.4
                }

                Text {
                    objectName: "replySnippet"
                    text: ": " + composer.replyToSnippet
                    color: Theme.text.muted
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                    Layout.fillWidth: true
                }
            }

            // A real 24×24 control occupying the strip's right edge. Keyboard
            // reachable (Space/Enter) and visibly focused — never a
            // pointer-only glyph (T-06-17).
            ToolButton {
                id: replyDismiss
                objectName: "replyDismiss"
                x: replyStrip.width - Theme.spacing.lg
                y: 0
                width: Theme.spacing.lg
                height: Theme.spacing.lg
                padding: 0
                activeFocusOnTab: true
                Accessible.name: "Cancel reply"
                hoverEnabled: true

                onClicked: composer.clearReply()

                contentItem: Text {
                    text: "✕"
                    color: replyDismiss.hovered || replyDismiss.activeFocus
                           ? Theme.text.primary : Theme.text.muted
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }

                background: Rectangle {
                    radius: Theme.radius.control
                    color: replyDismiss.hovered ? Theme.bg.elevatedHover
                                                : Theme.transparent
                    border.width: replyDismiss.activeFocus
                                  ? Theme.geometry.focusRing : 0
                    border.color: Theme.accent
                }
            }
        }

        TextField {
            id: field
            objectName: "composerInput"
            width: parent.width
            // The resting height is still exactly 48px and the reply height
            // exactly 24px at the default 14px font; a larger chat font grows
            // the input (and the shell strip) rather than clipping the text.
            height: composer.inputHeight
            placeholderText: "Type a message…"
            placeholderTextColor: Theme.text.muted
            color: Theme.text.primary
            font.family: Theme.font.family
            // 05-07 (D5-19): the composer input follows the same chat font
            // preference as message rows, with the Phase 6 default fallback.
            font.pixelSize: typeof appSettings !== "undefined" && appSettings !== null
                            ? appSettings.chatFontSize : Theme.font.bodySize
            font.weight: Theme.font.bodyWeight
            selectByMouse: true
            activeFocusOnTab: true
            // The smiley control sits at the field's right edge; reserve its
            // width so long text never runs underneath it.
            rightPadding: Theme.spacing.lg + Theme.spacing.xs
            Accessible.name: "Message"
            Accessible.description: "Type ':' for emotes, Tab to complete"
            background: Rectangle {
                radius: Theme.radius.control
                color: Theme.bg.field
                border.width: field.activeFocus ? Theme.geometry.focusRing
                                                : Theme.geometry.hairline
                border.color: field.activeFocus ? Theme.accent
                            : composerHover.hovered ? Theme.border.handleHover
                                                    : Theme.border.control
            }

            onTextChanged: {
                composer.composedText = text
                composer.refreshSuggestions()
            }

            Keys.onTabPressed: (event) => {
                // With no active suggestion the key stays unconsumed, so Tab
                // still moves focus normally.
                if (composer.acceptHighlighted()) {
                    event.accepted = true
                }
            }
            Keys.onEscapePressed: (event) => {
                if (composer.suggestionsActive) {
                    composer.closeSuggestions()
                    event.accepted = true
                }
            }
            Keys.onUpPressed: (event) => {
                composer.moveHighlight(-1)
                event.accepted = composer.suggestionsActive
            }
            Keys.onDownPressed: (event) => {
                composer.moveHighlight(1)
                event.accepted = composer.suggestionsActive
            }
            Keys.onReturnPressed: (event) => {
                // Suggestion acceptance stays FIRST: Enter never sends while
                // a suggestion is active (EMOT-02's rule, unchanged).
                if (composer.acceptHighlighted() || composer.submit()) {
                    event.accepted = true
                }
            }
            Keys.onEnterPressed: (event) => {
                if (composer.acceptHighlighted() || composer.submit()) {
                    event.accepted = true
                }
            }
        }

        // 06-05 (§7.7): the 16px footer keeps the failure line and the live
        // counter; its height is a token, never derived from the reply state.
        Item {
            id: footer
            objectName: "composerFooter"
            width: parent.width
            implicitHeight: Theme.composer.footerHeight
            height: implicitHeight

            // The failure line: vocabulary-mapped copy, Theme.destructive.
            Text {
                id: composerError
                objectName: "composeError"
                anchors.left: parent.left
                anchors.right: composerCounter.left
                anchors.rightMargin: Theme.spacing.sm
                anchors.verticalCenter: parent.verticalCenter
                text: composer.errorText
                visible: text.length > 0
                color: Theme.destructive
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                elide: Text.ElideRight
                textFormat: Text.PlainText
                Accessible.name: "Message error"
            }

            // The live counter: graphemes / cap, destructive when over.
            Text {
                id: composerCounter
                objectName: "composeCounter"
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: composer.graphemeCount + "/" + ComposeLimits.maxGraphemes
                // Quiet at rest; the counter appears when there is something
                // to count, a problem to report, or the field is engaged.
                visible: composer.graphemeCount > 0 || composer.overLimit
                         || composer.errorText.length > 0 || field.activeFocus
                color: composer.overLimit ? Theme.destructive : Theme.text.muted
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                textFormat: Text.PlainText
                Accessible.name: "Message length"
            }
        }
    }

    // 2026-12-07: the mouse entry point to the emote picker. It floats over
    // the field's right edge (the field reserves the space), so it never takes
    // a row in the fixed 88px composer arithmetic.
    ToolButton {
        id: emoteButton
        objectName: "emotePickerButton"
        width: Theme.spacing.lg
        height: Theme.spacing.lg
        // The composer column is inset by one spacing.xs, so the field's own
        // coordinates are offset by that same margin. Bindings (not anchors)
        // keep the control glued to the field through the reply-strip shift.
        x: Theme.spacing.xs + field.x + field.width - width - Theme.spacing.xs
        y: Theme.spacing.xs + field.y + (field.height - height) / 2
        padding: 0
        hoverEnabled: true
        activeFocusOnTab: false
        Accessible.name: "Open emote picker"
        onClicked: composer.openEmotePicker()

        contentItem: Text {
            text: "☺"
            color: emoteButton.hovered ? Theme.text.primary : Theme.text.muted
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
        }

        background: Rectangle {
            radius: Theme.radius.control
            color: emoteButton.hovered ? Theme.bg.elevatedHover
                                       : Theme.transparent
        }
    }

    // 06-05 (§7.17): the composer hint is the shared Popup tooltip with an
    // explicit hover source — never the attached Basic ToolTip. AppToolTip
    // reparents itself under the root Window contentItem, never takes focus,
    // and opens after 400ms of hover.
    //
    // Owner amendment (2026-12-01): the hint is discoverability copy for an
    // EMPTY, UNFOCUSED composer. Focus no longer opens it (openOnFocus false),
    // and hovering a field that already has text shows nothing — so it can
    // never sit over the line while the viewer is typing.
    AppToolTip {
        id: composerTipItem
        objectName: "composerTooltip"
        anchorItem: field
        openOnFocus: false
        isHovered: composerHover.hovered && !field.activeFocus && field.text.length === 0
        text: "Type ':' for emotes, Tab to complete"
    }
}
