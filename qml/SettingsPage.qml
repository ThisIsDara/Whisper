import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import "Theme"

// The real single-page Settings surface (D5-18). This plan ships the Alert
// section only: mention enabled, volume, a replaceable sound file, preview and
// removal. Every control writes through the existing `appSettings` façade
// immediately (no Apply/Save), and the sound transaction is Plan 05's
// MentionChime with Plan 20's AppSettings callbacks — this page never calls
// setCustomSoundPath/clearCustomSoundPath itself.
//
// The mention identity is the signed-in Kick display name (D5-09). Signed out
// there is nothing to match, so the controls are not instantiated at all and
// the page explains why instead of exposing dead toggles.
Item {
    id: settingsPage
    objectName: "settingsPage"

    // 05-07 (Task 3): Main snapshots/restores this switch's state as part of the
    // shared raw-frame transaction; the page itself never writes either store.
    readonly property alias rawFramesToggle: rawFramesSwitch

    // Qt 6.12's Accessible attached type exposes no Heading role, so headings
    // assign the stable QAccessible::Heading value (0x414) at completion. One
    // named constant keeps that magic number in a single place.
    readonly property int accessibleHeadingRole: 0x414

    // D5-09: production derives this from the one identity singleton. It stays
    // writable so the QML suite can exercise the signed-in surface over the
    // real context services without a credential store (authController is
    // intentionally null there). Production never assigns it.
    property bool signedIn: authController !== null && authController.signedIn

    // The one inline error line shared by the Alert controls. Empty = hidden.
    property string alertError: ""

    // D5-20/D5-23: each non-Alert section owns one inline error line. A
    // rejected commit reverts the control and surfaces the fixed AppSettings
    // vocabulary — never a silent clamp.
    property string chatDisplayError: ""
    property string moderationError: ""
    property string tabsError: ""
    property string debugError: ""
    // 05-22 (D5-24/D5-26/D5-27): the Network section's one status class line
    // and inline error. The class is exactly "Reachable" or "Failed" (empty
    // before any operation); the status text never claims endpoint health and
    // always carries the received HTTP status for a Reachable result.
    property string proxyStatusClass: ""
    property string proxyStatusText: ""
    property string proxyError: ""
    property bool proxyPending: false
    // "test" or "save" — distinguishes a read-only test from a committed
    // apply so the success copy is only used for the latter.
    property string proxyLastAction: ""

    // WR-04: user intent is separate from the field value. Only onTextEdited
    // marks a real edit; programmatic resets never turn a blank field into a
    // replacement request. Clear is one-shot and consumed by Test or Save.
    property bool proxyPasswordEdited: false
    property string proxyPasswordIntent: "preserve"

    // Mirrors AppSettings::invalidValueErrorMessage() for the one case the
    // setter cannot report itself: non-numeric text (parse failure never
    // reaches the façade).
    readonly property string invalidRangeCopy: "Value out of range."

    // The bounded numeric field width: 64 + 8, derived from spacing tokens.
    readonly property int numericFieldWidth: Theme.spacing.xxxl + Theme.spacing.sm

    // D5-09's exact signed-out explanation.
    readonly property string signedOutCopy:
        "Sign in to use your Kick name for mention alerts."

    // Task 3 (Plan 07): the Debug switch requests a transaction; Main owns the
    // recorder/setting commit and calls setRawFramesChecked() with the durable
    // truth. This page never writes either store directly.
    signal rawFramesCommitRequested(bool checked)

    function setRawFramesChecked(on) {
        rawFramesSwitch.checked = on
    }

    // WR-03: validators shape typing, but pasted text reaches the commit
    // boundary. Parse the COMPLETE trimmed string before calling any setter;
    // parseInt/parseFloat would accept a valid prefix such as 14junk or 1.2oops.
    function parseCompleteInteger(text) {
        const raw = String(text).trim()
        if (!/^[0-9]+$/.test(raw)) {
            return NaN
        }
        const value = Number(raw)
        return Number.isFinite(value) && Number.isInteger(value) ? value : NaN
    }

    function parseCompleteDecimal(text) {
        const raw = String(text).trim()
        if (!/^(?:[0-9]+(?:\.[0-9]+)?|\.[0-9]+)$/.test(raw)) {
            return NaN
        }
        const value = Number(raw)
        return Number.isFinite(value) ? value : NaN
    }

    // D5-23: numeric commits validate on editing-finished/Enter, write through
    // AppSettings, and on refusal restore the last persisted value with the
    // standard inline error.
    function commitEmoteScale() {
        const value = parseCompleteDecimal(emoteScaleField.text)
        const accepted = Number.isFinite(value) && appSettings.setEmoteScale(value)
        if (!accepted) {
            settingsPage.chatDisplayError =
                Number.isFinite(value) && appSettings.errorMessage.length > 0
                ? appSettings.errorMessage
                : settingsPage.invalidRangeCopy
            emoteScaleField.text = appSettings.emoteScale.toFixed(2)
            return
        }
        settingsPage.chatDisplayError = ""
        emoteScaleField.text = appSettings.emoteScale.toFixed(2)
    }

    function commitDefaultTimeout() {
        const value = parseCompleteInteger(defaultTimeoutField.text)
        const accepted = Number.isFinite(value) && appSettings.setDefaultTimeoutMinutes(value)
        if (!accepted) {
            settingsPage.moderationError =
                Number.isFinite(value) && appSettings.errorMessage.length > 0
                ? appSettings.errorMessage
                : settingsPage.invalidRangeCopy
            defaultTimeoutField.text = String(appSettings.defaultTimeoutMinutes)
            return
        }
        settingsPage.moderationError = ""
        defaultTimeoutField.text = String(appSettings.defaultTimeoutMinutes)
    }

    // Keep the section controls in step with external writes (another surface,
    // a restored session, or the test cleanup that resets defaults).
    Connections {
        target: appSettings
        function onShowTimestampsChanged(show) { showTimestampsSwitch.checked = show }
        function onEmoteScaleChanged(scale) { emoteScaleField.text = scale.toFixed(2) }
        function onDefaultTimeoutMinutesChanged(minutes) {
            defaultTimeoutField.text = String(minutes)
        }
        function onRestoreTabsOnLaunchChanged(restore) {
            restoreTabsSwitch.checked = restore
        }
        function onRawFramesEnabledChanged(enabled) {
            rawFramesSwitch.checked = enabled
        }
    }

    // Qt 6.12's FileDialog hands over a URL. MentionChime validates local
    // filesystem paths, so strip the file scheme; non-URL input passes through
    // (the QML suite drives a resource path directly).
    function localPathFromUrl(source) {
        const text = String(source)
        if (text.indexOf("file:///") === 0) {
            return decodeURIComponent(text.substring(8))
        }
        return text
    }

    // D5-15: run Plan 05's transaction. Only committed=true with a non-empty
    // installedPath is accepted; on refusal the prior selection is untouched
    // and the returned fixed error is shown inline.
    function applySoundSelection(source) {
        const result = mentionChime.chooseSoundFile(localPathFromUrl(source))
        if (result.committed === true && result.installedPath !== "") {
            alertError = ""
        } else {
            alertError = result.error && result.error.length > 0
                         ? result.error : mentionChime.selectionError
        }
        return result
    }

    // D5-15: removal is accepted only when the transaction commits AND no
    // installed path remains (the bundled chime is active).
    function removeCustomSound() {
        const result = mentionChime.removeCustomSound()
        if (result.committed === true && result.installedPath === "") {
            alertError = ""
        } else {
            alertError = result.error && result.error.length > 0
                         ? result.error : mentionChime.selectionError
        }
        return result
    }

    // D5-16: preview and every mention play at the persisted volume. Volume 0
    // is an audible mute, never a disabled alert.
    function syncChimeVolume() {
        mentionChime.setVolume(appSettings.alertVolume)
    }

    // D5-15: the selection line is truthful — a stored selection that could
    // not be used says so instead of claiming the custom file is playing.
    function selectionStatusText() {
        if (mentionChime.usingBundledFallback) {
            return "Bundled chime — custom sound unavailable"
        }
        if (mentionChime.customSoundPath.length > 0) {
            const parts = mentionChime.customSoundPath.split(/[\\/]/)
            return "Custom sound: " + parts[parts.length - 1]
        }
        return "Bundled chime"
    }

    // 05-22 (D5-24/D5-26/D5-27): the raw candidate map for ProxyController's
    // QVariantMap seam. QML never constructs ProxyConfig and never narrows the
    // port: legal signed integers such as -1/0/65536 stay numeric so the C++
    // validator judges them as themselves. Malformed text stays raw (trimmed)
    // for that same rejection path instead of becoming a valid numeric prefix.
    // An empty port is omitted (the disabled default). Preserve/clear never
    // carry plaintext; only a non-empty real user edit selects replace.
    function proxyCandidateMap() {
        let passwordIntent = settingsPage.proxyPasswordIntent
        if (passwordIntent !== "clear" && passwordIntent !== "replace") {
            passwordIntent = "preserve"
        }
        if (passwordIntent !== "clear" && settingsPage.proxyPasswordEdited
                && proxyPasswordField.text.length > 0) {
            passwordIntent = "replace"
        }
        const map = {
            "enabled": proxyEnabledSwitch.checked,
            "host": proxyHostField.text.trim(),
            "username": proxyUsernameField.text,
            "password": passwordIntent === "replace" ? proxyPasswordField.text : "",
            "passwordIntent": passwordIntent
        }
        const raw = proxyPortField.text.trim()
        if (raw.length === 0) {
            return map
        }
        if (!/^-?[0-9]+$/.test(raw)) {
            map.port = raw
            return map
        }
        const port = Number(raw)
        map.port = Number.isFinite(port) && Number.isInteger(port) ? port : raw
        return map
    }

    function clearStoredProxyPassword() {
        // This is the only action that turns an empty field into clear intent.
        // Assigning text programmatically does not emit onTextEdited.
        settingsPage.proxyPasswordIntent = "clear"
        settingsPage.proxyPasswordEdited = false
        proxyPasswordField.text = ""
    }

    function resetProxyPasswordAfterSave() {
        proxyPasswordField.text = ""
        settingsPage.proxyPasswordEdited = false
        settingsPage.proxyPasswordIntent = "preserve"
    }

    function testProxyConnection() {
        if (!proxyController) {
            proxyError = "Proxy support is unavailable in this build."
            return
        }
        const candidate = proxyCandidateMap()
        settingsPage.proxyPasswordIntent = "preserve"
        proxyLastAction = "test"
        proxyPending = true
        proxyError = ""
        proxyStatusClass = ""
        proxyStatusText = ""
        proxyController.testConnection(candidate)
    }

    function saveProxySettings() {
        if (!proxyController) {
            proxyError = "Proxy support is unavailable in this build."
            return
        }
        const candidate = proxyCandidateMap()
        settingsPage.proxyPasswordIntent = "preserve"
        proxyLastAction = "save"
        proxyPending = true
        proxyError = ""
        proxyStatusClass = ""
        proxyStatusText = ""
        proxyController.saveAndApply(candidate)
    }

    // The fixed failure vocabulary ProxyController::reasonKey emits.
    function proxyFailureCopy(reason) {
        if (reason === "auth") {
            return "Authentication failed. Check the proxy username and password."
        }
        if (reason === "refused") {
            return "Connection refused by the proxy."
        }
        if (reason === "timeout") {
            return "The proxy did not respond in time."
        }
        if (reason === "dns") {
            return "The proxy host name could not be resolved."
        }
        if (reason === "unsupported") {
            return "The proxy does not support the required method."
        }
        if (reason === "network") {
            return "Network error while contacting the proxy."
        }
        if (reason === "save-failed") {
            return "The proxy settings could not be saved."
        }
        if (reason === "superseded") {
            return "Superseded by a newer request."
        }
        if (reason === "invalid") {
            return "Invalid proxy settings. Check the host and the port (1-65535)."
        }
        return "Proxy test failed."
    }

    Connections {
        target: proxyController
        function onOperationFinished(reason, httpStatus, applied) {
            settingsPage.proxyPending = false
            const action = settingsPage.proxyLastAction
            settingsPage.proxyLastAction = ""

            if (reason === "reachable") {
                settingsPage.proxyStatusClass = "Reachable"
                settingsPage.proxyStatusText = httpStatus > 0
                    ? "Reachable (HTTP " + httpStatus + ")"
                    : "Reachable"
                settingsPage.proxyError = ""
                if (action === "save" && applied) {
                    // "reconnecting", never "connected": sockets are reopened
                    // asynchronously and may still be in flight.
                    settingsPage.proxyStatusText =
                        "Proxy applied; reconnecting "
                        + tabModel.openTabCount() + " tabs"
                    // The secret was sealed by the controller; never keep the
                    // plaintext on screen after a committed save. This reset is
                    // programmatic, so it does not mark the blank field edited.
                    settingsPage.resetProxyPasswordAfterSave()
                }
                return
            }

            if (reason === "disabled") {
                settingsPage.proxyStatusClass = ""
                settingsPage.proxyStatusText =
                    "No proxy (NoProxy). Connections use the direct route; "
                    + "the system proxy is never changed."
                settingsPage.proxyError = ""
                if (action === "save" && applied) {
                    settingsPage.resetProxyPasswordAfterSave()
                }
                return
            }

            // invalid, auth, refused, timeout, dns, unsupported, network,
            // save-failed, superseded: the previous route is untouched.
            if (reason === "invalid") {
                // The controller judged the complete candidate. Restore the
                // persisted port rather than leaving malformed pasted text in
                // the field or silently clamping it to a plausible value.
                proxyPortField.text = appSettings.proxyPort > 0
                    ? String(appSettings.proxyPort) : ""
            }
            settingsPage.proxyStatusClass = "Failed"
            settingsPage.proxyStatusText =
                "Failed — " + settingsPage.proxyFailureCopy(reason)
            settingsPage.proxyError =
                settingsPage.proxyFailureCopy(reason)
        }
    }


    // Qt 6.12 has no Accessible.Page role. PropertyPage is the native role for
    // a settings surface and keeps the page semantically exposed to AT clients.
    Accessible.role: Accessible.PropertyPage
    Accessible.name: "Settings"

    // Owner amendment (2026-12-01): a dead-space click inside Settings clears
    // keyboard focus. The handler rides ScrollView's contentItem - which IS the
    // Flickable - because that is the item this scroll surface delivers the
    // press through: a handler on an ancestor (the shell's, on the page stack)
    // never sees a tap over this scroll view. A press that lands inside the
    // item already holding focus is caret placement or a control focusing
    // itself, never dead space.
    TapHandler {
        objectName: "settingsDefocusTap"
        parent: settingsScroll.contentItem
        acceptedButtons: Qt.LeftButton
        onSingleTapped: (eventPoint) => {
            const focusWindow = settingsPage.Window.window
            const focusItem = focusWindow !== null
                             ? focusWindow.activeFocusItem : null
            if (focusItem === null) {
                return
            }
            const point = settingsPage.mapFromItem(settingsScroll.contentItem,
                                                   eventPoint.position.x,
                                                   eventPoint.position.y)
            if (focusItem.contains(
                    focusItem.mapFromItem(settingsPage, point.x, point.y))) {
                return
            }
            settingsPage.forceActiveFocus()
        }
    }

    // Keep the scrollbar's right edge at the window's side-resize boundary.
    // The content itself retains the specified 24px page padding.
    ScrollView {
        id: settingsScroll
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.rightMargin: Theme.resize.edge
        anchors.bottomMargin: Theme.resize.edge
        clip: true
        contentWidth: settingsScroll.width
        contentHeight: settingsColumn.implicitHeight + 2 * Theme.spacing.lg

        ScrollBar.vertical: OverlayScrollBar {
            objectName: "settingsScrollBar"
            // Own the geometry explicitly: Qt 6.12's attached ScrollView
            // layout left this custom skin at x=0, inside the left resize zone.
            parent: settingsScroll
            anchors.top: settingsScroll.top
            anchors.bottom: settingsScroll.bottom
            anchors.right: settingsScroll.right
        }

        Column {
            id: settingsColumn
            x: Theme.spacing.lg
            y: Theme.spacing.lg
            width: Math.min(Theme.settings.contentMaxWidth,
                            Math.max(0, settingsScroll.width - 2 * Theme.spacing.lg))
            spacing: Theme.spacing.md

            Rectangle {
                objectName: "settingsRule"
                width: Theme.settings.ruleWidth
                height: Theme.geometry.focusRing
                radius: Theme.radius.square
                color: Theme.accent
            }

            Text {
                id: heading
                objectName: "settingsHeading"
                width: parent.width
                text: "Settings"
                color: Theme.text.primary
                textFormat: Text.PlainText
                font.family: Theme.font.family
                font.pixelSize: Theme.font.headingSize
                font.weight: Theme.font.headingWeight
                Accessible.name: "Settings"
                // Qt 6.12 does not expose QAccessible::Heading through the QML
                // attached enum. Assign its stable role value at runtime.
                Component.onCompleted: Accessible.role = settingsPage.accessibleHeadingRole
            }

            // Signed out: no identity, so no control — only the honest why.
            Text {
                objectName: "alertSignedOutCopy"
                width: parent.width
                visible: !settingsPage.signedIn
                text: settingsPage.signedOutCopy
                color: Theme.text.secondary
                textFormat: Text.PlainText
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                font.family: Theme.font.family
                font.pixelSize: Theme.font.bodySize
                font.weight: Theme.font.bodyWeight
                lineHeight: Theme.font.bodyProportionalLineHeight
                lineHeightMode: Text.ProportionalHeight
            }

            // Signed in: instantiate the real controls. A Loader keeps them
            // genuinely absent (not merely invisible) while signed out.
            Loader {
                id: alertLoader
                objectName: "alertSectionLoader"
                width: parent.width
                active: settingsPage.signedIn
                sourceComponent: Component { AlertSection {} }
            }

            // ── Chat display (D5-19) ────────────────────────────────────────
            Rectangle {
                objectName: "chatDisplayDivider"
                width: parent.width
                height: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            Column {
                id: chatDisplaySection
                objectName: "chatDisplaySection"
                width: parent.width
                spacing: Theme.spacing.sm

                Text {
                    objectName: "chatDisplayHeading"
                    width: parent.width
                    text: "Chat display"
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.bodySize
                    font.weight: Theme.font.labelStrongWeight
                    Accessible.name: "Chat display"
                    Component.onCompleted: Accessible.role = settingsPage.accessibleHeadingRole
                }

                Row {
                    width: parent.width
                    spacing: Theme.spacing.sm

                    Text {
                        id: chatFontSizeLabel
                        objectName: "chatFontSizeLabel"
                        width: Theme.spacing.xxxl
                        height: Theme.field.height
                        text: "Font size"
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        verticalAlignment: Text.AlignVCenter
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    // Owner amendment (2026-12-02): a slider instead of a
                    // bounded number field, with a wider 10–24 px range.
                    Slider {
                        id: chatFontSizeSlider
                        objectName: "chatFontSizeSlider"

                        width: parent.width - chatFontSizeLabel.width
                               - chatFontSizeValue.width - 2 * parent.spacing
                        height: Theme.field.height
                        from: 10
                        to: 24
                        stepSize: 1
                        snapMode: Slider.SnapAlways
                        activeFocusOnTab: true
                        focusPolicy: Qt.StrongFocus
                        Accessible.name: "Chat font size"
                        Accessible.description:
                            "Font size for chat messages and the message box"

                        // The slider's own construction may clamp 0 to `from`
                        // before the stored value is applied; that transient is
                        // never a user edit and must not be persisted.
                        property bool ready: false
                        Component.onCompleted: {
                            value = appSettings.chatFontSize
                            ready = true
                        }

                        onValueChanged: {
                            if (!ready) {
                                return
                            }
                            const next = Math.round(value)
                            if (next === appSettings.chatFontSize) {
                                return
                            }
                            if (!appSettings.setChatFontSize(next)) {
                                settingsPage.chatDisplayError = appSettings.errorMessage
                                ready = false
                                value = appSettings.chatFontSize
                                ready = true
                                return
                            }
                            value = next
                            if (settingsPage.chatDisplayError.length > 0) {
                                settingsPage.chatDisplayError = ""
                            }
                        }

                        background: Rectangle {
                            x: chatFontSizeSlider.leftPadding
                            y: chatFontSizeSlider.topPadding
                               + chatFontSizeSlider.availableHeight / 2 - height / 2
                            width: chatFontSizeSlider.availableWidth
                            height: Theme.spacing.xs
                            radius: Theme.radius.control
                            color: Theme.bg.field
                            border.width: Theme.geometry.hairline
                            border.color: Theme.border.control

                            Rectangle {
                                width: chatFontSizeSlider.visualPosition * parent.width
                                height: parent.height
                                radius: parent.radius
                                color: Theme.accent
                            }
                        }

                        handle: Rectangle {
                            x: chatFontSizeSlider.leftPadding
                               + chatFontSizeSlider.visualPosition
                                 * (chatFontSizeSlider.availableWidth - width)
                            y: chatFontSizeSlider.topPadding
                               + chatFontSizeSlider.availableHeight / 2 - height / 2
                            implicitWidth: Theme.toggleSwitch.thumb
                            implicitHeight: Theme.toggleSwitch.thumb
                            radius: Theme.radius.control
                            color: chatFontSizeSlider.pressed ? Theme.accentPressed
                                                              : Theme.accent

                            Rectangle {
                                anchors.fill: parent
                                anchors.margins: -Theme.geometry.focusRing
                                visible: chatFontSizeSlider.activeFocus
                                radius: parent.radius + Theme.geometry.focusRing
                                color: Theme.transparent
                                border.width: Theme.geometry.focusRing
                                border.color: Theme.accent
                            }
                        }

                        Connections {
                            target: appSettings
                            function onChatFontSizeChanged(size) {
                                chatFontSizeSlider.ready = false
                                chatFontSizeSlider.value = size
                                chatFontSizeSlider.ready = true
                            }
                        }
                    }

                    Text {
                        id: chatFontSizeValue
                        objectName: "chatFontSizeValue"
                        width: Theme.spacing.xxl
                        height: Theme.field.height
                        text: Math.round(chatFontSizeSlider.value) + " px"
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        horizontalAlignment: Text.AlignRight
                        verticalAlignment: Text.AlignVCenter
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }
                }

                ToggleSwitch {
                    id: showTimestampsSwitch
                    objectName: "showTimestampsSwitch"
                    text: "Show timestamps"
                    Accessible.name: "Show timestamps"
                    Component.onCompleted: checked = appSettings.showTimestamps
                    onToggled: {
                        if (!appSettings.setShowTimestamps(checked)) {
                            settingsPage.chatDisplayError = appSettings.errorMessage
                            checked = appSettings.showTimestamps
                        } else if (settingsPage.chatDisplayError.length > 0) {
                            settingsPage.chatDisplayError = ""
                        }
                    }
                }

                Row {
                    width: parent.width
                    spacing: Theme.spacing.sm

                    Text {
                        id: emoteScaleLabel
                        objectName: "emoteScaleLabel"
                        width: parent.width - settingsPage.numericFieldWidth
                               - parent.spacing
                        height: Theme.field.height
                        text: "Emote scale"
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        verticalAlignment: Text.AlignVCenter
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    SettingField {
                        id: emoteScaleField
                        objectName: "emoteScaleField"
                        width: settingsPage.numericFieldWidth
                        Accessible.name: "Emote scale"
                        validator: DoubleValidator {
                            bottom: 0.8
                            top: 1.5
                            decimals: 2
                            notation: DoubleValidator.StandardNotation
                        }
                        Component.onCompleted: text = appSettings.emoteScale.toFixed(2)
                        onAccepted: settingsPage.commitEmoteScale()
                        onEditingFinished: settingsPage.commitEmoteScale()
                    }
                }

                Text {
                    objectName: "chatDisplayError"
                    width: parent.width
                    text: settingsPage.chatDisplayError
                    visible: text.length > 0
                    color: Theme.destructive
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                    Accessible.name: text
                }
            }

            // ── Moderation (D5-19) ──────────────────────────────────────────
            Rectangle {
                objectName: "moderationDivider"
                width: parent.width
                height: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            Column {
                id: moderationSection
                objectName: "moderationSection"
                width: parent.width
                spacing: Theme.spacing.sm

                Text {
                    objectName: "moderationHeading"
                    width: parent.width
                    text: "Moderation"
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.bodySize
                    font.weight: Theme.font.labelStrongWeight
                    Accessible.name: "Moderation"
                    Component.onCompleted: Accessible.role = settingsPage.accessibleHeadingRole
                }

                Row {
                    width: parent.width
                    spacing: Theme.spacing.sm

                    Text {
                        id: defaultTimeoutLabel
                        objectName: "defaultTimeoutLabel"
                        width: parent.width - settingsPage.numericFieldWidth
                               - parent.spacing
                        height: Theme.field.height
                        text: "Default timeout (minutes)"
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                        verticalAlignment: Text.AlignVCenter
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    SettingField {
                        id: defaultTimeoutField
                        objectName: "defaultTimeoutField"
                        width: settingsPage.numericFieldWidth
                        Accessible.name: "Default timeout in minutes"
                        validator: IntValidator { bottom: 1; top: 10080 }
                        Component.onCompleted: text = String(appSettings.defaultTimeoutMinutes)
                        onAccepted: settingsPage.commitDefaultTimeout()
                        onEditingFinished: settingsPage.commitDefaultTimeout()
                    }
                }

                Text {
                    objectName: "moderationError"
                    width: parent.width
                    text: settingsPage.moderationError
                    visible: text.length > 0
                    color: Theme.destructive
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                    Accessible.name: text
                }
            }

            // ── Tabs (D5-19) ────────────────────────────────────────────────
            Rectangle {
                objectName: "tabsDivider"
                width: parent.width
                height: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            Column {
                id: tabsSection
                objectName: "tabsSection"
                width: parent.width
                spacing: Theme.spacing.sm

                Text {
                    objectName: "tabsHeading"
                    width: parent.width
                    text: "Tabs"
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.bodySize
                    font.weight: Theme.font.labelStrongWeight
                    Accessible.name: "Tabs"
                    Component.onCompleted: Accessible.role = settingsPage.accessibleHeadingRole
                }

                ToggleSwitch {
                    id: restoreTabsSwitch
                    objectName: "restoreTabsSwitch"
                    text: "Restore tabs on launch"
                    Accessible.name: "Restore tabs on launch"
                    Component.onCompleted: checked = appSettings.restoreTabsOnLaunch
                    onToggled: {
                        if (!appSettings.setRestoreTabsOnLaunch(checked)) {
                            settingsPage.tabsError = appSettings.errorMessage
                            checked = appSettings.restoreTabsOnLaunch
                        } else if (settingsPage.tabsError.length > 0) {
                            settingsPage.tabsError = ""
                        }
                    }
                }

                Text {
                    objectName: "tabsError"
                    width: parent.width
                    text: settingsPage.tabsError
                    visible: text.length > 0
                    color: Theme.destructive
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                    Accessible.name: text
                }
            }

            // ── Network (D5-24/D5-26/D5-27) ─────────────────────────────────
            Rectangle {
                objectName: "networkDivider"
                width: parent.width
                height: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            Column {
                id: networkSection
                objectName: "networkSection"
                width: parent.width
                spacing: Theme.spacing.sm

                Text {
                    objectName: "networkHeading"
                    width: parent.width
                    text: "Network"
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.bodySize
                    font.weight: Theme.font.labelStrongWeight
                    Accessible.name: "Network"
                    Component.onCompleted: Accessible.role = settingsPage.accessibleHeadingRole
                }

                ToggleSwitch {
                    id: proxyEnabledSwitch
                    objectName: "proxyEnabledSwitch"
                    text: "Use a SOCKS5 proxy"
                    Accessible.name: "Use a SOCKS5 proxy"
                    Component.onCompleted: checked = appSettings.proxyEnabled
                    // D5-24: a toggle is only a candidate. Nothing is persisted
                    // until Test connection reports Reachable and Save proxy
                    // commits through the controller.
                    onToggled: {
                        settingsPage.proxyStatusClass = ""
                        settingsPage.proxyStatusText = ""
                        settingsPage.proxyError = ""
                    }
                    Connections {
                        target: appSettings
                        function onProxyEnabledChanged(enabled) {
                            proxyEnabledSwitch.checked = enabled
                        }
                    }
                }

                Row {
                    width: parent.width
                    spacing: Theme.spacing.sm

                    Text {
                        id: proxyHostLabel
                        objectName: "proxyHostLabel"
                        width: settingsPage.numericFieldWidth
                        height: Theme.field.height
                        text: "Host"
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        verticalAlignment: Text.AlignVCenter
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    SettingField {
                        id: proxyHostField
                        objectName: "proxyHostField"
                        width: parent.width - proxyHostLabel.width - parent.spacing
                        Accessible.name: "Proxy host"
                        placeholderText: "127.0.0.1"
                        Component.onCompleted: text = appSettings.proxyHost
                    }
                }

                Row {
                    width: parent.width
                    spacing: Theme.spacing.sm

                    Text {
                        id: proxyPortLabel
                        objectName: "proxyPortLabel"
                        width: settingsPage.numericFieldWidth
                        height: Theme.field.height
                        text: "Port"
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        verticalAlignment: Text.AlignVCenter
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    // D5-26: the RAW signed text is handed over unchanged. QML
                    // never clamps, never parses through quint16, and never
                    // builds a ProxyConfig; -1, 0 and 65536 must reach the C++
                    // validator as themselves.
                    SettingField {
                        id: proxyPortField
                        objectName: "proxyPortField"
                        width: parent.width - proxyPortLabel.width - parent.spacing
                        Accessible.name: "Proxy port, valid range 1 to 65535"
                        placeholderText: "1-65535"
                        inputMethodHints: Qt.ImhDigitsOnly
                        Component.onCompleted: {
                            text = appSettings.proxyPort > 0
                                   ? String(appSettings.proxyPort) : ""
                        }
                    }
                }

                Text {
                    objectName: "proxyPortRangeCopy"
                    width: parent.width
                    text: "Valid port range: 1-65535."
                    color: Theme.text.muted
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }

                Row {
                    width: parent.width
                    spacing: Theme.spacing.sm

                    Text {
                        id: proxyUsernameLabel
                        objectName: "proxyUsernameLabel"
                        width: settingsPage.numericFieldWidth
                        height: Theme.field.height
                        text: "Username"
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        verticalAlignment: Text.AlignVCenter
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    SettingField {
                        id: proxyUsernameField
                        objectName: "proxyUsernameField"
                        width: parent.width - proxyUsernameLabel.width - parent.spacing
                        Accessible.name: "Proxy username"
                        placeholderText: "Optional"
                        Component.onCompleted: text = appSettings.proxyUsername
                    }
                }

                Row {
                    width: parent.width
                    spacing: Theme.spacing.sm

                    Text {
                        id: proxyPasswordLabel
                        objectName: "proxyPasswordLabel"
                        width: settingsPage.numericFieldWidth
                        height: Theme.field.height
                        text: "Password"
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        verticalAlignment: Text.AlignVCenter
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    SettingField {
                        id: proxyPasswordField
                        objectName: "proxyPasswordField"
                        width: parent.width - proxyPasswordLabel.width - parent.spacing
                        Accessible.name: "Proxy password"
                        echoMode: TextInput.Password
                        placeholderText: appSettings.proxySecretUnavailable
                                         ? "Stored password unavailable - re-enter"
                                         : "Optional"
                        onTextEdited: {
                            settingsPage.proxyPasswordEdited = true
                            // A later real edit supersedes an unused clear.
                            settingsPage.proxyPasswordIntent = "preserve"
                        }
                    }
                }

                Text {
                    objectName: "proxyPasswordPreserveCopy"
                    width: parent.width
                    visible: proxyUsernameField.text.length > 0
                             && !appSettings.proxySecretUnavailable
                    text: "If a password is stored, leaving this blank keeps it. "
                          + "Use Clear stored password to remove it."
                    color: Theme.text.muted
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }

                // A stored secret this Windows profile cannot open (DPAPI) is
                // reported honestly instead of pretending the field is empty.
                Text {
                    objectName: "proxySecretUnavailableCopy"
                    width: parent.width
                    visible: appSettings.proxySecretUnavailable
                    text: "The stored proxy password cannot be opened on this "
                          + "profile. Re-enter it to use this proxy."
                    color: Theme.statusReconnecting
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }

                // D5-24: the honest off state. NoProxy means "direct route",
                // not "restore whatever the system proxy was".
                Text {
                    objectName: "proxyOffCopy"
                    width: parent.width
                    visible: !proxyEnabledSwitch.checked
                    text: "No proxy (NoProxy). Connections use the direct "
                          + "route; the system proxy is never changed."
                    color: Theme.text.secondary
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }

                Flow {
                    width: parent.width
                    spacing: Theme.spacing.sm

                    AlertButton {
                        id: clearProxyPasswordButton
                        objectName: "clearProxyPasswordButton"
                        text: "Clear stored password"
                        Accessible.name: "Clear stored proxy password"
                        enabled: !settingsPage.proxyPending
                        onClicked: settingsPage.clearStoredProxyPassword()
                    }

                    AlertButton {
                        id: proxyTestButton
                        objectName: "proxyTestButton"
                        text: "Test connection"
                        Accessible.name: "Test proxy connection"
                        enabled: !settingsPage.proxyPending
                        onClicked: settingsPage.testProxyConnection()
                    }

                    AlertButton {
                        id: proxySaveButton
                        objectName: "proxySaveButton"
                        text: "Save proxy"
                        Accessible.name: "Save proxy settings"
                        enabled: !settingsPage.proxyPending
                        onClicked: settingsPage.saveProxySettings()
                    }
                }

                // The fixed class line: "Reachable" carries the received HTTP
                // status; "Failed" carries the fixed failure class. Neither
                // ever claims that the endpoint itself is healthy.
                Text {
                    objectName: "proxyStatusLine"
                    width: parent.width
                    visible: text.length > 0
                    text: settingsPage.proxyStatusText
                    color: settingsPage.proxyStatusClass === "Failed"
                           ? Theme.destructive : Theme.text.secondary
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    Accessible.name: text
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }

                Text {
                    objectName: "proxyErrorLine"
                    width: parent.width
                    visible: text.length > 0
                    text: settingsPage.proxyError
                    color: Theme.destructive
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    Accessible.name: text
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                }
            }

            // ── Debug (D5-19) ───────────────────────────────────────────────
            Rectangle {
                objectName: "debugDivider"
                width: parent.width
                height: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            Column {
                id: debugSection
                objectName: "debugSection"
                width: parent.width
                spacing: Theme.spacing.sm

                Text {
                    objectName: "debugHeading"
                    width: parent.width
                    text: "Debug"
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.bodySize
                    font.weight: Theme.font.labelStrongWeight
                    Accessible.name: "Debug"
                    Component.onCompleted: Accessible.role = settingsPage.accessibleHeadingRole
                }

                ToggleSwitch {
                    id: rawFramesSwitch
                    objectName: "settingsRawFramesSwitch"
                    text: "Record raw chat frames"
                    Accessible.name: "Record raw chat frames"
                    Component.onCompleted: checked = appSettings.rawFramesEnabled
                    // Task 3: a request, never a direct write. Main commits the
                    // recorder and the persisted setting together.
                    onToggled: settingsPage.rawFramesCommitRequested(checked)
                }

                Text {
                    objectName: "debugError"
                    width: parent.width
                    text: settingsPage.debugError
                    visible: text.length > 0
                    color: Theme.destructive
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.labelWeight
                    Accessible.name: text
                }
            }
        }
    }

    // ── Alert section (D5-15/D5-16/D5-19) ─────────────────────────────────
    component AlertSection: Column {
        width: parent ? parent.width : Theme.settings.contentMaxWidth
        spacing: Theme.spacing.sm

        Text {
            objectName: "alertHeading"
            width: parent.width
            text: "Alert"
            color: Theme.text.primary
            textFormat: Text.PlainText
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
            font.weight: Theme.font.labelStrongWeight
            Accessible.name: "Alert"
            Component.onCompleted: Accessible.role = settingsPage.accessibleHeadingRole
        }

        Switch {
            id: enabledSwitch
            objectName: "alertEnabledSwitch"

            width: parent.width
            height: Theme.field.height
            text: "Play a sound for mentions"
            activeFocusOnTab: true
            focusPolicy: Qt.StrongFocus

            Accessible.name: "Play a sound for mentions"

            // Approved 36×20 custom indicator (Phase 6 §7.12 contract).
            indicator: Item {
                implicitWidth: Theme.toggleSwitch.width
                implicitHeight: Theme.toggleSwitch.height

                Rectangle {
                    objectName: "alertEnabledFocusBoundary"
                    anchors.fill: parent
                    anchors.margins: -Theme.geometry.focusRing
                    visible: enabledSwitch.activeFocus
                    radius: Theme.radius.control + Theme.geometry.focusRing
                    color: Theme.transparent
                    border.width: Theme.geometry.focusRing
                    border.color: Theme.accent
                }

                Rectangle {
                    objectName: "alertEnabledTrack"
                    anchors.fill: parent
                    radius: Theme.radius.control
                    color: enabledSwitch.checked ? Theme.accent : Theme.bg.field
                    border.width: Theme.geometry.hairline
                    border.color: enabledSwitch.checked ? Theme.accent
                                                        : Theme.border.control
                }

                Rectangle {
                    objectName: "alertEnabledThumb"
                    x: enabledSwitch.checked
                        ? parent.width - width - Theme.spacing.xs
                        : Theme.spacing.xs
                    anchors.verticalCenter: parent.verticalCenter
                    width: Theme.toggleSwitch.thumb
                    height: width
                    radius: Theme.radius.control
                    color: enabledSwitch.checked ? Theme.accentForeground
                                                 : Theme.text.muted
                }
            }

            contentItem: Text {
                text: enabledSwitch.text
                color: Theme.text.primary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
                verticalAlignment: Text.AlignVCenter
                leftPadding: enabledSwitch.indicator.width + Theme.spacing.sm
            }

            Component.onCompleted: checked = appSettings.alertEnabled

            // D5-20: writes immediately; a refused write reverts the control
            // and reports the fixed error instead of claiming a save.
            onToggled: {
                if (!appSettings.setAlertEnabled(checked)) {
                    settingsPage.alertError = appSettings.errorMessage
                    checked = appSettings.alertEnabled
                } else if (settingsPage.alertError.length > 0) {
                    settingsPage.alertError = ""
                }
            }

            Connections {
                target: appSettings
                function onAlertEnabledChanged(enabled) {
                    enabledSwitch.checked = enabled
                }
            }
        }

        Text {
            objectName: "alertVolumeLabel"
            width: parent.width
            text: "Volume"
            color: Theme.text.secondary
            textFormat: Text.PlainText
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
        }

        Row {
            width: parent.width
            spacing: Theme.spacing.sm

            Slider {
                id: volumeSlider
                objectName: "alertVolumeSlider"

                width: parent.width - volumeValue.width - parent.spacing
                height: Theme.field.height
                from: 0
                to: 100
                stepSize: 1
                snapMode: Slider.SnapAlways
                activeFocusOnTab: true
                focusPolicy: Qt.StrongFocus
                Accessible.name: "Alert volume"

                Component.onCompleted: value = appSettings.alertVolume

                // D5-16: 0..100 through miniaudio's volume; 0 is a true
                // audio mute that leaves alerts enabled.
                onMoved: {
                    const next = Math.round(value)
                    if (!appSettings.setAlertVolume(next)) {
                        settingsPage.alertError = appSettings.errorMessage
                        value = appSettings.alertVolume
                    } else {
                        value = next
                        if (settingsPage.alertError.length > 0) {
                            settingsPage.alertError = ""
                        }
                        settingsPage.syncChimeVolume()
                    }
                }

                background: Rectangle {
                    x: volumeSlider.leftPadding
                    y: volumeSlider.topPadding
                       + volumeSlider.availableHeight / 2 - height / 2
                    width: volumeSlider.availableWidth
                    height: Theme.spacing.xs
                    radius: Theme.radius.control
                    color: Theme.bg.field
                    border.width: Theme.geometry.hairline
                    border.color: Theme.border.control

                    Rectangle {
                        width: volumeSlider.visualPosition * parent.width
                        height: parent.height
                        radius: parent.radius
                        color: Theme.accent
                    }
                }

                handle: Rectangle {
                    x: volumeSlider.leftPadding
                       + volumeSlider.visualPosition
                         * (volumeSlider.availableWidth - width)
                    y: volumeSlider.topPadding
                       + volumeSlider.availableHeight / 2 - height / 2
                    implicitWidth: Theme.toggleSwitch.thumb
                    implicitHeight: Theme.toggleSwitch.thumb
                    radius: Theme.radius.control
                    color: volumeSlider.pressed ? Theme.accentPressed : Theme.accent

                    Rectangle {
                        anchors.fill: parent
                        anchors.margins: -Theme.geometry.focusRing
                        visible: volumeSlider.activeFocus
                        radius: parent.radius + Theme.geometry.focusRing
                        color: Theme.transparent
                        border.width: Theme.geometry.focusRing
                        border.color: Theme.accent
                    }
                }

                Connections {
                    target: appSettings
                    function onAlertVolumeChanged(volume) {
                        volumeSlider.value = volume
                    }
                }
            }

            Text {
                id: volumeValue
                objectName: "alertVolumeValue"
                width: Theme.spacing.xl
                height: Theme.field.height
                text: Math.round(volumeSlider.value)
                color: Theme.text.secondary
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignRight
                verticalAlignment: Text.AlignVCenter
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
            }
        }

        Text {
            objectName: "alertSelectionStatus"
            width: parent.width
            text: settingsPage.selectionStatusText()
            // A stored-but-unusable selection is an attention state, not an
            // error: amber is the contract's only non-destructive warning
            // tone, and no new token may be invented here.
            color: mentionChime.usingBundledFallback
                   ? Theme.statusReconnecting : Theme.text.secondary
            textFormat: Text.PlainText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
        }

        Flow {
            width: parent.width
            spacing: Theme.spacing.sm

            AlertButton {
                id: chooseButton
                objectName: "alertChooseButton"
                text: "Choose sound file"
                Accessible.name: "Choose sound file"
                onClicked: soundDialog.open()
            }

            AlertButton {
                id: previewButton
                objectName: "alertPreviewButton"
                text: "Preview"
                Accessible.name: "Preview mention sound"
                // D5-16: preview always plays the current selection, even
                // while alerts are disabled; volume 0 plays at zero gain.
                onClicked: {
                    settingsPage.syncChimeVolume()
                    mentionChime.preview()
                }
            }

            AlertButton {
                id: removeButton
                objectName: "alertRemoveButton"
                text: "Remove custom sound"
                Accessible.name: "Remove custom sound"
                // WR-06: a missing/undecodable stored file activates bundled
                // fallback and clears the active path, but the persisted
                // selection is still a valid removal target.
                enabled: mentionChime.customSoundPath.length > 0
                         || appSettings.customSoundPath.length > 0
                onClicked: settingsPage.removeCustomSound()
            }
        }

        Text {
            objectName: "alertError"
            width: parent.width
            text: settingsPage.alertError
            visible: text.length > 0
            color: Theme.destructive
            textFormat: Text.PlainText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
            Accessible.name: text
        }
    }

    // 05-07: the bounded numeric field skin. Token-only styling: field fill,
    // control border, 2px accent focus ring, 32px height, label type.
    component SettingField: TextField {
        id: settingField

        height: Theme.field.height
        color: Theme.text.primary
        placeholderTextColor: Theme.text.muted
        selectionColor: Theme.accent
        selectedTextColor: Theme.accentForeground
        font.family: Theme.font.family
        font.pixelSize: Theme.font.labelSize
        font.weight: Theme.font.labelWeight
        leftPadding: Theme.spacing.sm
        rightPadding: Theme.spacing.sm
        topPadding: 0
        bottomPadding: 0
        activeFocusOnTab: true
        focusPolicy: Qt.StrongFocus

        background: Rectangle {
            radius: Theme.radius.control
            color: Theme.bg.field
            border.width: settingField.activeFocus
                          ? Theme.geometry.focusRing : Theme.geometry.hairline
            border.color: settingField.activeFocus ? Theme.accent
                                                   : Theme.border.control
        }
    }

    // 05-07: the shared 36×20 switch skin (Phase 6 §7.12). No internal
    // objectNames: each instance is identified by its own objectName.
    component ToggleSwitch: Switch {
        id: toggle

        width: parent ? parent.width : 0
        height: Theme.field.height
        activeFocusOnTab: true
        focusPolicy: Qt.StrongFocus

        indicator: Item {
            implicitWidth: Theme.toggleSwitch.width
            implicitHeight: Theme.toggleSwitch.height

            Rectangle {
                anchors.fill: parent
                anchors.margins: -Theme.geometry.focusRing
                visible: toggle.activeFocus
                radius: Theme.radius.control + Theme.geometry.focusRing
                color: Theme.transparent
                border.width: Theme.geometry.focusRing
                border.color: Theme.accent
            }

            Rectangle {
                anchors.fill: parent
                radius: Theme.radius.control
                color: toggle.checked ? Theme.accent : Theme.bg.field
                border.width: Theme.geometry.hairline
                border.color: toggle.checked ? Theme.accent : Theme.border.control
            }

            Rectangle {
                x: toggle.checked
                    ? parent.width - width - Theme.spacing.xs
                    : Theme.spacing.xs
                anchors.verticalCenter: parent.verticalCenter
                width: Theme.toggleSwitch.thumb
                height: width
                radius: Theme.radius.control
                color: toggle.checked ? Theme.accentForeground : Theme.text.muted
            }
        }

        contentItem: Text {
            text: toggle.text
            color: Theme.text.primary
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
            verticalAlignment: Text.AlignVCenter
            leftPadding: toggle.indicator.width + Theme.spacing.sm
        }
    }

    // 05-06: the shared flat action skin. No new visual language — the same
    // field/edge/focus-ring tokens the rest of the page uses.
    component AlertButton: Button {
        id: alertButton

        implicitHeight: Theme.field.height
        leftPadding: Theme.spacing.md
        rightPadding: Theme.spacing.md
        activeFocusOnTab: true
        focusPolicy: Qt.StrongFocus

        Accessible.role: Accessible.Button

        background: Rectangle {
            radius: Theme.radius.control
            color: !alertButton.enabled ? Theme.bg.elevated
                   : alertButton.pressed ? Theme.bg.selected
                   : alertButton.hovered ? Theme.bg.elevatedHover
                                         : Theme.bg.field
            border.width: alertButton.activeFocus
                          ? Theme.geometry.focusRing : Theme.geometry.hairline
            border.color: alertButton.activeFocus ? Theme.accent
                                                  : Theme.border.control
        }

        contentItem: Text {
            text: alertButton.text
            color: alertButton.enabled ? Theme.text.primary : Theme.text.disabled
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelStrongWeight
        }
    }

    // D5-15: the picker only supplies a source path; the transaction (validate,
    // copy to the fixed destination, persist, activate) is MentionChime's.
    FileDialog {
        id: soundDialog
        title: "Choose mention sound"
        nameFilters: ["WAV audio (*.wav)"]
        fileMode: FileDialog.OpenFile
        onAccepted: settingsPage.applySoundSelection(soundDialog.selectedFile)
    }
}
