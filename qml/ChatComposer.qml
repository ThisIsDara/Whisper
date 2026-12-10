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
//
// 261209-mention-compose: typing '@' at the start of a word opens a second
// suggestion surface over the channel's recently active chatters (newest
// first), read from the active source's own chat model. Tab/Enter insert
// '@name ' and keep focus here; every completion is plain message text, the
// same form Kick's own web client sends.
Rectangle {
    id: composer

    property var picker: null
    property string composedText: ""
    property bool suggestionsActive: false
    property int highlightedIndex: 0
    property int suggestionStart: -1
    property int maxSuggestions: 8
    // 261209-mention-compose: the '@' suggestion state. mentionStart is the
    // index of the trigger '@'; mentionCandidates is the model's newest-first
    // {name, color} list for the token after it, capped at maxSuggestions.
    property bool mentionActive: false
    property int mentionStart: -1
    property int mentionHighlighted: 0
    property var mentionCandidates: []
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

    // 261209-mention-compose: the active tab's own chat model, which is the
    // ONLY source of mention candidates (no extra API, no profile request).
    // A QML test target without a `model` property simply gets no suggestions.
    readonly property var messageModel:
        composer.sendTarget !== null && composer.sendTarget !== undefined
        && typeof composer.sendTarget.model !== "undefined"
        ? composer.sendTarget.model : null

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
    // 261209-mention-compose: the mention popup is a Popup too (not an Item),
    // so the QML suite reaches it through this alias.
    readonly property alias mentionPopup: mentionPopup

    HoverHandler {
        id: composerHover
        objectName: "composerHover"
    }

    // Closes BOTH suggestion surfaces. Every old call site keeps its meaning:
    // after a send, a picker close or a tab switch, nothing may stay armed.
    function closeSuggestions() {
        closeEmoteSuggestions()
        closeMentionSuggestions()
    }

    function closeEmoteSuggestions() {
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

    function closeMentionSuggestions() {
        mentionActive = false
        mentionStart = -1
        mentionHighlighted = 0
        mentionCandidates = []
        if (typeof mentionPopup !== "undefined" && mentionPopup && mentionPopup.opened) {
            mentionPopup.close()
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
        if (updateMentionSuggestion()) {
            // Both surfaces must never be armed at once: ':name' does not
            // contain a mention token and '@name' does not contain a colon
            // token, but a body can hold both past tokens.
            closeEmoteSuggestions()
            return
        }
        closeMentionSuggestions()
        refreshEmoteSuggestions()
    }

    function refreshEmoteSuggestions() {
        const before = field.text.slice(0, field.cursorPosition)
        const colon = before.lastIndexOf(':')
        if (colon < 0) {
            closeEmoteSuggestions()
            return
        }
        const token = before.slice(colon + 1)
        // A token ends at the first whitespace; a trailing space (the normal
        // state right after a completed insertion) means "no active token".
        for (let i = 0; i < token.length; ++i) {
            const ch = token[i]
            if (ch === " " || ch === "\t" || ch === "\n" || ch === "\r") {
                closeEmoteSuggestions()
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

    // 261209-mention-compose: the token under the caret, or null. A mention
    // trigger is an '@' that starts a word (text start or whitespace) and is
    // followed by non-whitespace only up to the caret. Kept regex-free, like
    // the ':' token rule.
    function mentionTokenAtCursor() {
        const before = field.text.slice(0, field.cursorPosition)
        const at = before.lastIndexOf('@')
        if (at < 0) {
            return null
        }
        if (at > 0) {
            const previous = before.charAt(at - 1)
            if (previous !== " " && previous !== "\t"
                && previous !== "\n" && previous !== "\r") {
                return null
            }
        }
        const token = before.slice(at + 1)
        for (let i = 0; i < token.length; ++i) {
            const ch = token.charAt(i)
            if (ch === " " || ch === "\t" || ch === "\n" || ch === "\r") {
                return null
            }
        }
        return { "start": at, "token": token }
    }

    function updateMentionSuggestion() {
        const found = mentionTokenAtCursor()
        if (!found) {
            return false
        }
        const source = composer.messageModel
        if (!source || typeof source.mentionCandidates !== "function") {
            return false
        }
        const rows = source.mentionCandidates(found.token, composer.maxSuggestions)
        if (!rows || rows.length === 0) {
            return false
        }
        mentionStart = found.start
        mentionCandidates = rows
        if (!mentionActive) {
            mentionHighlighted = 0
            mentionActive = true
            mentionPopup.open()
        } else if (mentionHighlighted >= rows.length) {
            mentionHighlighted = rows.length - 1
        }
        // The popup never owns the keyboard; the field keeps it for Tab,
        // arrows, Escape and Enter.
        field.forceActiveFocus()
        return true
    }

    function moveMentionHighlight(delta) {
        const n = mentionCandidates.length
        if (!mentionActive || n <= 0) {
            return
        }
        mentionHighlighted = (mentionHighlighted + delta + n) % n
        mentionList.positionViewAtIndex(mentionHighlighted, ListView.Contain)
    }

    function acceptMention() {
        if (!mentionActive || mentionCandidates.length === 0) {
            return false
        }
        const row = mentionCandidates[mentionHighlighted]
        if (!row || !row.name || row.name.length === 0) {
            return false
        }
        const start = mentionStart >= 0 ? mentionStart : field.cursorPosition
        const before = field.text.slice(0, start)
        const after = field.text.slice(field.cursorPosition)
        // The '@' is only the trigger; the inserted text is '@name ' in the
        // exact form Kick's own client sends as plain message text.
        const inserted = "@" + row.name + " "
        field.text = before + inserted + after
        field.cursorPosition = before.length + inserted.length
        closeMentionSuggestions()
        field.forceActiveFocus()
        return true
    }

    function acceptMentionAt(index) {
        if (!mentionActive || index < 0 || index >= mentionCandidates.length) {
            return false
        }
        mentionHighlighted = index
        return acceptMention()
    }

    // 261209-tab-emote: the start index of the word under the caret, or -1
    // when the caret sits on whitespace. Regex-free, like the token rules.
    function wordStartAtCursor() {
        const before = field.text.slice(0, field.cursorPosition)
        let i = before.length - 1
        while (i >= 0) {
            const ch = before.charAt(i)
            if (ch === " " || ch === "\t" || ch === "\n" || ch === "\r") {
                break
            }
            --i
        }
        return i + 1
    }

    // Owner request (2026-12-09): Tab completes the CLOSEST emote for the
    // word at the caret, with or without the ':' trigger. Only a real prefix
    // match edits the field; otherwise Tab stays a plain focus move. The
    // inserted text is the row's resolvable alias (never its display name).
    function completeEmoteWord() {
        if (!emotePickerModel || typeof emotePickerModel.search !== "function"
            || typeof emotePickerModel.rowAt !== "function") {
            return false
        }
        const caret = field.cursorPosition
        // Only the word ENDING at the caret is completed. A caret parked in
        // the middle of a word is left alone rather than splicing a name into
        // it, so Tab keeps its plain focus meaning there.
        if (caret < field.text.length) {
            const next = field.text.charAt(caret)
            if (next !== " " && next !== "\t" && next !== "\n" && next !== "\r") {
                return false
            }
        }
        const start = wordStartAtCursor()
        let token = field.text.slice(start, caret)
        if (token.charAt(0) === ":") {
            token = token.slice(1)
        }
        if (token.length === 0) {
            return false
        }
        emotePickerModel.search(token)
        if (emotePickerModel.count <= 0) {
            return false
        }
        const row = emotePickerModel.rowAt(0)
        if (!row || !row.name) {
            return false
        }
        let text = row.name
        if (typeof emotePickerModel.insertTextFor === "function") {
            text = emotePickerModel.insertTextFor(row.name)
        }
        const before = field.text.slice(0, start)
        const after = field.text.slice(caret)
        field.text = before + text + " " + after
        field.cursorPosition = before.length + text.length + 1
        if (row.source && row.id
            && typeof emotePickerModel.recordRecent === "function") {
            emotePickerModel.recordRecent(row.source, row.id, text)
        }
        closeSuggestions()
        field.forceActiveFocus()
        return true
    }

    // 2026-12-07: the mouse entry point. It opens the SAME picker the ':'
    // trigger uses, but in browse mode: search cleared, every source shown,
    // and the search field focused. The composed text is never touched.
    function openEmotePicker() {
        if (!picker) {
            return
        }
        closeMentionSuggestions()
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
        closeSuggestions()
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
            Accessible.description: "Type '@' to mention, ':' for emotes, Tab to complete"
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
            // A caret move can enter or leave a token (clicking mid-line,
            // Home/End); the suggestion surface follows the caret, not just
            // inserted characters.
            onCursorPositionChanged: composer.refreshSuggestions()
            onActiveFocusChanged: {
                if (!activeFocus) {
                    // Deferred so a popup that momentarily re-targets focus
                    // while opening (and the immediate re-assert below) is
                    // not mistaken for the user leaving the field.
                    Qt.callLater(function() {
                        if (!field.activeFocus) {
                            composer.closeSuggestions()
                        }
                    })
                }
            }

            Keys.onTabPressed: (event) => {
                // With no active suggestion the key stays unconsumed, so Tab
                // still moves focus normally. The third arm is the owner's
                // plain-word emote completion: any current word that is a
                // real emote prefix completes to the closest emote.
                if (composer.acceptMention() || composer.acceptHighlighted()
                    || composer.completeEmoteWord()) {
                    event.accepted = true
                }
            }
            Keys.onEscapePressed: (event) => {
                if (composer.suggestionsActive || composer.mentionActive) {
                    composer.closeSuggestions()
                    event.accepted = true
                }
            }
            Keys.onUpPressed: (event) => {
                if (composer.mentionActive) {
                    composer.moveMentionHighlight(-1)
                } else {
                    composer.moveHighlight(-1)
                }
                event.accepted = composer.suggestionsActive
                                  || composer.mentionActive
            }
            Keys.onDownPressed: (event) => {
                if (composer.mentionActive) {
                    composer.moveMentionHighlight(1)
                } else {
                    composer.moveHighlight(1)
                }
                event.accepted = composer.suggestionsActive
                                  || composer.mentionActive
            }
            Keys.onReturnPressed: (event) => {
                // Suggestion acceptance stays FIRST: Enter never sends while
                // a suggestion is active (EMOT-02's rule, unchanged).
                if (composer.acceptMention() || composer.acceptHighlighted()
                    || composer.submit()) {
                    event.accepted = true
                }
            }
            Keys.onEnterPressed: (event) => {
                if (composer.acceptMention() || composer.acceptHighlighted()
                    || composer.submit()) {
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

    // 261209-mention-compose: the '@' suggestion list. It floats above the
    // field, never takes the keyboard (focus:false keeps Tab/arrows/Enter in
    // the field), and exists ONLY while a token is active — a completed
    // whitespace-terminated token, Escape, a send, or a tab switch closes it.
    Popup {
        id: mentionPopup
        objectName: "mentionPopup"
        parent: composer
        x: Theme.spacing.xs
        y: -height - Theme.spacing.xs
        width: Math.min(Theme.popover.width,
                        composer.width - 2 * Theme.spacing.xs)
        padding: Theme.spacing.xs
        focus: false
        closePolicy: Popup.NoAutoClose

        readonly property int rowHeight: Theme.spacing.xl
        readonly property int visibleRows:
            Math.min(composer.maxSuggestions, composer.mentionCandidates.length)
        // The panel is exactly as tall as its rows; the ListView never shows
        // more than maxSuggestions anyway.
        height: visibleRows * rowHeight + 2 * Theme.spacing.xs

        background: Rectangle {
            radius: Theme.radius.panel
            color: Theme.bg.raised
            border.width: Theme.geometry.hairline
            border.color: Theme.border.subtle
        }

        contentItem: ListView {
            id: mentionList
            objectName: "mentionList"
            clip: true
            model: composer.mentionCandidates
            interactive: false
            boundsBehavior: Flickable.StopAtBounds

            delegate: Rectangle {
                id: mentionRow
                objectName: "mentionRow"
                width: mentionList.width
                height: mentionPopup.rowHeight
                radius: Theme.radius.control
                color: index === composer.mentionHighlighted
                       ? Theme.bg.elevatedHover : Theme.transparent

                HoverHandler {
                    id: mentionRowHover
                    onHoveredChanged: {
                        if (mentionRowHover.hovered) {
                            composer.mentionHighlighted = index
                        }
                    }
                }

                Row {
                    anchors.left: parent.left
                    anchors.leftMargin: Theme.spacing.sm
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: Theme.spacing.sm

                    // The chatter's identity color, the same dot language the
                    // user card and tab surfaces use.
                    Rectangle {
                        objectName: "mentionRowDot"
                        width: Theme.stateDot.size
                        height: width
                        radius: width / 2
                        anchors.verticalCenter: parent.verticalCenter
                        color: modelData && modelData.color
                               ? modelData.color : Theme.text.muted
                    }

                    Text {
                        objectName: "mentionRowName"
                        anchors.verticalCenter: parent.verticalCenter
                        text: modelData && modelData.name ? modelData.name : ""
                        color: Theme.text.primary
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.bodySize
                        font.weight: Theme.font.bodyWeight
                    }
                }

                Accessible.role: Accessible.Button
                Accessible.name: "Mention "
                                + (modelData && modelData.name
                                   ? modelData.name : "")

                MouseArea {
                    anchors.fill: parent
                    onClicked: composer.acceptMentionAt(index)
                }
            }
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
        text: "Type '@' to mention, ':' for emotes, Tab to complete"
    }
}
