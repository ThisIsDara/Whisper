import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme"
import "BadgeLabels.js" as BadgeLabels

// 04-04 (MODR-01/MODR-02), restyled 06-06 (§4.6, §7.8, §9): the user card.
// A Popup every value of which is a plain property assigned by the OWNER
// (ChatView.openUserCard) from the clicked row's own roles, so the card holds
// no shared "current target" state and cannot act on a stale user (T-04-28).
//
// The card renders ONLY verified identity data: name, avatar, badges, sub
// months (when positive), the follow-age line (from the captured source or as
// one explicit unavailable line), and the recent-message list. No additional
// profile field is surfaced anywhere (T-04-27), and no at-sign/email text ever
// exists in this tree.
Popup {
    id: card
    objectName: "userCard"

    // 06-06 (§7.8): exactly 240px wide, 16px padding, 2px radius, bg.raised,
    // 1px strong edge and no shadow (the Controls Popup draws none).
    width: Theme.userCard.width
    padding: Theme.spacing.md
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    // Keyboard operability: the card contains the moderation verbs, so the
    // popup itself owns focus while open (Escape closes, Tab walks the verbs).
    focus: true

    // The owner binds this to contentFrame.height - 16 so the card always fits
    // 8px inside the pane's inset frame. DECLARED BEFORE any owner binding so
    // the default exists first (the plan's ordering rule).
    property int maxHeight: Theme.geometry.userCardDefaultMaxHeight

    // The content item is sized to the inner viewport (card height minus the
    // 2 x 16px padding), so the vertical ScrollView scrolls inside the frame.
    contentWidth: width - 2 * padding
    contentHeight: Math.max(0, height - 2 * padding)

    // Height is content-driven up to the owner's bound: short cards shrink,
    // long cards stop at maxHeight and scroll through userCardScrollBar.
    height: Math.min(contentColumn.implicitHeight + 2 * padding, maxHeight)

    property string displayName: ""
    property string avatarUrl: ""
    property var badges: []
    property int subMonths: 0
    property var recentRows: []
    property int senderId: 0

    // 261208-badge-preview: the card owns ONE enlarged badge preview; the badge
    // items report their anchor, the shared BadgeLabels text and their artwork.
    property Item badgePreviewAnchor: null
    property string badgePreviewText: ""
    property string badgePreviewImageUrl: ""
    readonly property alias badgePreview: badgePreviewItem

    // 06-06 (§7.8): the popup returns keyboard focus to its invoker on close.
    // This is an ITEM reference used ONLY for focus restoration — moderation
    // always targets the captured sender/message ids, never this fallback.
    property var focusFallback: null

    // Follow-age tri-state — 0 pending (render nothing at all), 1 proven (the
    // captured-source period), 2 unavailable (exactly one muted line). The
    // render below keys off THIS state only, never off the text being empty,
    // so pending and unavailable can never be confused.
    property int followAgeState: 0
    property string followAgeText: ""

    // The moderation gate is owned by ChatView (bound from the source's
    // tri-state role). False hides the whole moderation section; true shows
    // it — including while the role is unknown (fail-open, T-04-23).
    property bool modActionsVisible: false
    // 04-05: the menu's Timeout…/Ban… shortcut opens the card straight into its
    // moderation surface. This flag does NOT hide the section (the tri-state
    // gate alone owns visibility, per the 04-04 fail-open design); it focuses
    // it — the heading takes the accent colour so the menu-opened card lands
    // with moderation clearly in view. openForModeration() is the only setter.
    property bool modSectionExpanded: false
    // The ONE inline status line (success/refusal copy), set by the owner.
    property string statusText: ""
    // G-04-7: every verb acknowledges itself. The card shows a pending line the
    // instant a control is pressed and the seam's outcome when it settles.
    // A new explicit gesture supersedes the pending line; ChatView renders each
    // result only for the request/target/verb that owns it.
    property string pendingVerb: ""
    property int pendingMinutes: 0
    readonly property bool verbPending: pendingVerb.length > 0
    // The status line's tone: "pending" | "success" | "failure".
    property string statusKind: "pending"

    // Explicit-gesture requests — the card NEVER mutates the chat model
    // itself. ChatView forwards each to the source verb.
    signal deleteRequested(string messageId)
    signal banRequested(int minutes)
    signal unbanRequested()

    readonly property int customMinutesMax: 10080

    // 05-07 (D5-19): the Moderation setting seeds the custom-minutes field each
    // time a NEW card opens. It changes only the prefill — the presets and the
    // 1..10080 validation are unchanged.
    property int defaultTimeoutMinutes: 10

    function failureCopy(reason) {
        if (reason === "forbidden") {
            return "You do not have permission to moderate this channel."
        }
        if (reason === "rate-limited") {
            return "Kick is rate-limiting actions. Try again shortly."
        }
        if (reason === "unauthorized") {
            return "Your session expired. Sign in again to moderate."
        }
        if (reason === "invalid") {
            return "That target is no longer available."
        }
        if (reason === "rejected") {
            return "Kick rejected this action. The user may be a moderator or no longer available."
        }
        if (reason === "network") {
            return "The request could not reach Kick. Check your connection."
        }
        return "The action could not be completed."
    }

    function resetStatus() {
        pendingVerb = ""
        pendingMinutes = 0
        statusKind = "pending"
        statusText = ""
    }

    // 261208-badge-hover: the card's ONE badge tooltip, using the same shared
    // label vocabulary as chat and the detached window.
    function badgeLabel(badge) {
        return BadgeLabels.label(badge)
    }

    function showBadgePreview(anchor, text, imageUrl) {
        if (anchor === null || anchor === undefined) {
            return
        }
        const label = (text === undefined || text === null) ? "" : String(text)
        if (label.length === 0) {
            hideBadgePreview(null)
            return
        }
        badgePreviewAnchor = anchor
        badgePreviewText = label
        badgePreviewImageUrl =
            (imageUrl === undefined || imageUrl === null) ? "" : String(imageUrl)
    }

    function hideBadgePreview(anchor) {
        if (anchor !== null && anchor !== undefined
                && anchor !== badgePreviewAnchor) {
            return
        }
        badgePreviewAnchor = null
        badgePreviewText = ""
        badgePreviewImageUrl = ""
    }

    function showFailure(reason) {
        pendingVerb = ""
        pendingMinutes = 0
        statusKind = "failure"
        statusText = failureCopy(reason)
    }

    // The acknowledgement pair. The card owns this copy because it is the only
    // surface that knows WHICH verb the user pressed and for how long. A new
    // explicit press supersedes the previous pending line rather than being
    // refused: every explicit gesture reaches the seam, and ChatView settles
    // only the request-owned result for that gesture.
    function beginVerb(verb, minutes, label) {
        pendingVerb = verb
        pendingMinutes = minutes
        statusKind = "pending"
        statusText = label
        return true
    }

    function showSuccess() {
        const who = displayName.length > 0 ? displayName : "The user"
        if (pendingVerb === "ban") {
            statusText = who + " was banned permanently."
        } else if (pendingVerb === "timeout") {
            statusText = who + " was timed out for " + pendingMinutes
                       + (pendingMinutes === 1 ? " minute." : " minutes.")
        } else if (pendingVerb === "unban") {
            statusText = who + " was unbanned."
        } else if (pendingVerb === "delete") {
            statusText = "Message deleted."
        } else {
            statusText = "Done."
        }
        pendingVerb = ""
        pendingMinutes = 0
        statusKind = "success"
    }

    // 04-05: open with the moderation surface focused. Sets the same identity
    // and reveal state the owner already assigned, then opens — it fires no
    // moderation verb and requests nothing itself (the owner populated the
    // fields; T-04-31).
    function openForModeration() {
        modSectionExpanded = true
        open()
    }

    function applyCustomMinutes() {
        // WR-03: the field validator is advisory for pasted text. Accept only a
        // complete trimmed decimal integer before beginning any moderation verb.
        const raw = String(customMinutesField.text).trim()
        const minutes = /^[0-9]+$/.test(raw) ? Number(raw) : NaN
        if (!Number.isFinite(minutes) || !Number.isInteger(minutes)
                || minutes < 1 || minutes > customMinutesMax) {
            statusKind = "failure"
            statusText = "Enter a duration between 1 and 10080 minutes."
            customMinutesField.text = String(card.defaultTimeoutMinutes)
            return
        }
        if (!beginVerb("timeout", minutes, "Timing out for " + minutes + " minutes...")) {
            return
        }
        banRequested(minutes)
    }

    // 06-06 (§7.8): on close, restore keyboard focus to the invoking row/control
    // ONLY when that fallback still exists and is visible — Settings navigation
    // closes the card while the chat page is going away, and a hidden fallback
    // must never pull focus back onto a page the user has left.
    function restoreFocus() {
        if (focusFallback === null || !focusFallback.visible) {
            return
        }
        // The owning row is an Item container; its focusable delegate child
        // (the message row that DECLARES `rowFocusable`) is the row tab stop and
        // draws the 2px focus boundary. Restore there even when the row was
        // right-clicked while another row was current — the restored focus
        // belongs to the invoking row, not to the current one.
        const child = focusFallback.children.length > 0
                    ? focusFallback.children[0] : null
        const target = (child !== null && child.rowFocusable !== undefined)
                     ? child : focusFallback
        target.forceActiveFocus()
    }

    onClosed: {
        card.hideBadgePreview(null)
        card.restoreFocus()
    }

    // 05-07 (D5-19): a new card opens with the Moderation setting prefilled.
    // The field's own validator and applyCustomMinutes() remain the authority.
    onOpened: {
        if (customMinutesField !== null) {
            customMinutesField.text = String(card.defaultTimeoutMinutes)
        }
        // A moderation card opens ready for keyboard use: the custom-minutes
        // field is the first editable verb, so it takes focus. A viewer card
        // keeps the popup's own focus so Escape/Tab still work unaimed.
        if (card.modActionsVisible && card.modSectionExpanded
                && customMinutesField !== null) {
            customMinutesField.forceActiveFocus()
        }
    }

    BadgeHoverPreview {
        id: badgePreviewItem
        objectName: "userCardBadgePreview"
        anchorItem: card.badgePreviewAnchor
        isHovered: card.badgePreviewAnchor !== null
        text: card.badgePreviewText
        imageUrl: card.badgePreviewImageUrl
        clampItem: card.contentItem
    }

    readonly property bool hasAvatar: avatarUrl.length > 0
    readonly property bool hasBadges: badges !== undefined && badges !== null
                                      && badges.length > 0
    readonly property bool hasRecent: recentRows !== undefined && recentRows !== null
                                      && recentRows.length > 0

    background: Rectangle {
        radius: Theme.radius.panel
        color: Theme.bg.raised
        border.width: Theme.geometry.hairline
        border.color: Theme.border.strong
    }

    contentItem: ScrollView {
        id: cardScroll
        objectName: "userCardContent"
        clip: true
        contentWidth: availableWidth

        // A Popup is not an Item, so the Dialog role/name live on the surface
        // that actually carries content (§9.1).
        Accessible.role: Accessible.Dialog
        Accessible.name: "User card for " + card.displayName

        // 06-06 (§7.16): every scrollable surface uses the shared skin.
        ScrollBar.vertical: OverlayScrollBar {
            objectName: "userCardScrollBar"
        }

        ColumnLayout {
            id: contentColumn
            objectName: "userCardContentColumn"
            width: cardScroll.availableWidth
            spacing: Theme.spacing.sm

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spacing.sm

                // 06-06 (§7.8) avatar matrix. An empty URL creates NEITHER the
                // image NOR the fallback (a Loader with no component); the name
                // stays primary either way. Loading hides the image and shows
                // the 40x40 bg.field surface; Ready crops the literal artwork;
                // Error keeps the neutral surface with an honest accessible
                // name. No identity is ever invented.
                Loader {
                    id: avatarLoader
                    visible: card.hasAvatar
                    // An empty avatar collapses to zero width so the name keeps
                    // the whole row — the empty state invents no placeholder.
                    Layout.preferredWidth: card.hasAvatar
                                           ? Theme.avatar.size : 0
                    Layout.preferredHeight: card.hasAvatar
                                            ? Theme.avatar.size : 0
                    sourceComponent: card.hasAvatar ? avatarBoxComponent : null

                    Component {
                        id: avatarBoxComponent
                        Rectangle {
                            objectName: "userCardAvatarBox"
                            width: Theme.avatar.size
                            height: Theme.avatar.size
                            radius: Theme.radius.control
                            color: Theme.bg.canvas
                            clip: true

                            Image {
                                id: avatarImage
                                objectName: "userCardAvatar"
                                anchors.fill: parent
                                source: card.avatarUrl
                                sourceSize: Qt.size(Theme.avatar.size,
                                                    Theme.avatar.size)
                                fillMode: Image.PreserveAspectCrop
                                asynchronous: true
                                cache: true
                                visible: status === Image.Ready
                            }

                            Rectangle {
                                objectName: "userCardAvatarFallback"
                                anchors.fill: parent
                                color: Theme.bg.field
                                visible: avatarImage.status !== Image.Ready
                                Accessible.role: Accessible.Graphic
                                Accessible.name: avatarImage.status === Image.Error
                                                 ? "Avatar unavailable for "
                                                   + card.displayName
                                                 : ""
                            }
                        }
                    }
                }

                Text {
                    objectName: "userCardName"
                    Layout.fillWidth: true
                    text: card.displayName
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.headingSize
                    font.weight: Theme.font.headingWeight
                }
            }

            // The badge strip — the same image-or-text treatment the message
            // delegate uses (only an object with an imageUrl creates an Image).
            Row {
                objectName: "userCardBadges"
                visible: card.hasBadges
                spacing: Theme.spacing.xs
                Layout.fillWidth: true

                Repeater {
                    model: card.hasBadges ? card.badges : []
                    Loader {
                        readonly property bool hasImage: modelData.imageUrl !== undefined
                                                         && String(modelData.imageUrl).length > 0
                        sourceComponent: hasImage ? badgeImageComponent : badgeTextComponent

                        // 06-06 (§7.8/§7.6): an 18x18 box is reserved before the
                        // remote image resolves. Loading/Error show the supplied
                        // label; Ready shows only the literal artwork. An empty
                        // failed badge is named truthfully, never labelled.
                        Component {
                            id: badgeImageComponent
                            Item {
                                id: cardBadgeBox
                                objectName: "userCardBadgeBox"
                                width: Theme.badgeImage.size
                                height: Theme.badgeImage.size

                                HoverHandler {
                                    id: cardBadgeHover
                                    onHoveredChanged: {
                                        if (hovered) {
                                            card.showBadgePreview(
                                                cardBadgeBox,
                                                card.badgeLabel(modelData),
                                                modelData.imageUrl !== undefined
                                                ? String(modelData.imageUrl) : "")
                                        } else {
                                            card.hideBadgePreview(cardBadgeBox)
                                        }
                                    }
                                }

                                Component.onDestruction:
                                    if (cardBadgeHover.hovered)
                                        card.hideBadgePreview(cardBadgeBox)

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
                                    objectName: "userCardBadgeImage"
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
                                    objectName: "userCardBadgeImageFallback"
                                    anchors.fill: parent
                                    visible: badgeImage.status !== Image.Ready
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
                                id: cardBadgeText
                                objectName: "userCardBadgeText"
                                text: modelData.text !== undefined ? modelData.text : ""
                                color: Theme.text.muted
                                textFormat: Text.PlainText
                                font.family: Theme.font.family
                                font.pixelSize: Theme.font.labelSize
                                font.weight: Theme.font.labelWeight

                                HoverHandler {
                                    id: cardBadgeTextHover
                                    onHoveredChanged: {
                                        if (hovered) {
                                            card.showBadgePreview(
                                                cardBadgeText,
                                                card.badgeLabel(modelData),
                                                modelData.imageUrl !== undefined
                                                ? String(modelData.imageUrl) : "")
                                        } else {
                                            card.hideBadgePreview(cardBadgeText)
                                        }
                                    }
                                }

                                Component.onDestruction:
                                    if (cardBadgeTextHover.hovered)
                                        card.hideBadgePreview(cardBadgeText)
                            }
                        }
                    }
                }
            }

            // Sub months — rendered ONLY when the count is positive; a zero
            // count is not a fact about the user, so the line simply does not
            // exist.
            Text {
                objectName: "userCardSubMonths"
                visible: card.subMonths > 0
                Layout.fillWidth: true
                text: card.subMonths === 1
                      ? "Subscriber for 1 month"
                      : "Subscriber for " + card.subMonths + " months"
                color: Theme.text.secondary
                textFormat: Text.PlainText
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
            }

            // Follow age — exactly one of three states, keyed off followAgeState
            // alone. Pending renders NOTHING (an in-flight request is not a
            // verdict); proven renders the captured-source line; unavailable
            // renders exactly one muted line — never a fabricated date.
            Text {
                objectName: "userCardFollowAge"
                visible: card.followAgeState !== 0
                Layout.fillWidth: true
                text: card.followAgeState === 1 ? card.followAgeText
                      : (card.followAgeState === 2 ? "Follow age unavailable" : "")
                color: Theme.text.muted
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
            }

            Rectangle {
                visible: card.modActionsVisible
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            // Moderation (MODR-01) — hidden entirely unless the gate allows it.
            // Every action is an explicit gesture with its own control; nothing
            // here touches the chat model (the source verb does, server-side).
            ColumnLayout {
                objectName: "userCardModSection"
                visible: card.modActionsVisible
                Layout.fillWidth: true
                spacing: Theme.spacing.xs

                Text {
                    Layout.fillWidth: true
                    text: "Moderation"
                    color: card.modSectionExpanded ? Theme.accent : Theme.text.secondary
                    textFormat: Text.PlainText
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                    font.weight: Theme.font.headingWeight
                }

                // One segmented control, not four floating mini-cards. The shared
                // frame and dividers make the presets read as one decision.
                Item {
                    Layout.fillWidth: true
                    height: Theme.control.height

                    Rectangle {
                        anchors.fill: parent
                        radius: Theme.radius.sharp
                        color: Theme.bg.canvas
                        border.width: Theme.geometry.hairline
                        border.color: Theme.border.subtle
                    }

                    RowLayout {
                        anchors.fill: parent
                        spacing: 0

                        Repeater {
                            model: [1, 5, 10, 60]
                            Button {
                                objectName: "userCardPreset" + modelData
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                enabled: card.senderId > 0
                                text: modelData + "m"
                                Accessible.name: "Timeout " + modelData + " minutes"
                                onClicked: {
                                    if (card.beginVerb("timeout", modelData,
                                                       "Timing out for " + modelData + " minutes...")) {
                                        card.banRequested(modelData)
                                    }
                                }
                                background: Rectangle {
                                    radius: Theme.radius.square
                                    color: parent.enabled && presetHover.hovered
                                           ? Theme.bg.elevatedHover : Theme.transparent

                                    Rectangle {
                                        visible: index > 0
                                        anchors.left: parent.left
                                        anchors.top: parent.top
                                        anchors.bottom: parent.bottom
                                        width: Theme.geometry.hairline
                                        color: Theme.border.subtle
                                    }

                                    HoverHandler {
                                        id: presetHover
                                    }
                                }
                                contentItem: Text {
                                    text: parent.text
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                    color: parent.enabled ? Theme.text.primary
                                                          : Theme.text.disabled
                                    font.family: Theme.font.family
                                    font.pixelSize: Theme.font.labelSize
                                }
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing.xs

                    TextField {
                        id: customMinutesField
                        objectName: "userCardCustomMinutes"
                        Layout.fillWidth: true
                        implicitHeight: Theme.control.height
                        placeholderText: "Minutes (1-10080)"
                        placeholderTextColor: Theme.text.muted
                        color: Theme.text.primary
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        selectByMouse: true
                        validator: IntValidator { bottom: 1; top: 10080 }
                        Accessible.name: "Custom timeout minutes"
                        background: Rectangle {
                            radius: Theme.radius.sharp
                            color: Theme.bg.canvas
                            border.width: Theme.geometry.hairline
                            border.color: customMinutesField.activeFocus
                                          ? Theme.accent
                                          : customHover.hovered ? Theme.border.handleHover
                                                                : Theme.border.subtle
                            HoverHandler {
                                id: customHover
                            }
                        }
                    }

                    Button {
                        objectName: "userCardCustomApply"
                        implicitHeight: Theme.control.height
                        implicitWidth: Theme.spacing.xxl
                        enabled: card.senderId > 0
                        text: "Apply"
                        Accessible.name: "Apply custom timeout"
                        onClicked: card.applyCustomMinutes()
                        background: Rectangle {
                            radius: Theme.radius.sharp
                            color: parent.enabled && parent.hovered
                                   ? Theme.bg.elevatedHover : Theme.bg.canvas
                            border.width: Theme.geometry.hairline
                            border.color: parent.enabled && parent.hovered
                                          ? Theme.border.handleHover : Theme.border.subtle
                        }
                        contentItem: Text {
                            text: parent.text
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            color: parent.enabled ? Theme.text.primary
                                                  : Theme.text.disabled
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spacing.xs

                    Button {
                        objectName: "userCardBan"
                        Layout.fillWidth: true
                        implicitHeight: Theme.control.height
                        enabled: card.senderId > 0
                        text: "Ban"
                        Accessible.name: "Ban user permanently"
                        onClicked: {
                            if (card.beginVerb("ban", 0, "Banning...")) {
                                card.banRequested(0) // zero duration = permanent
                            }
                        }
                        background: Rectangle {
                            radius: Theme.radius.sharp
                            color: parent.enabled && parent.hovered
                                   ? Theme.bg.elevatedHover : Theme.bg.canvas
                            border.width: Theme.geometry.hairline
                            border.color: !parent.enabled ? Theme.border.subtle
                                          : parent.hovered ? Theme.destructive
                                                           : Theme.border.subtle
                        }
                        contentItem: Text {
                            text: parent.text
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            color: parent.enabled ? Theme.destructive
                                                  : Theme.text.disabled
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                            font.weight: Theme.font.labelStrongWeight
                        }
                    }

                    Button {
                        objectName: "userCardUnban"
                        Layout.fillWidth: true
                        implicitHeight: Theme.control.height
                        enabled: card.senderId > 0
                        text: "Unban"
                        Accessible.name: "Unban user"
                        onClicked: {
                            if (card.beginVerb("unban", 0, "Unbanning...")) {
                                card.unbanRequested()
                            }
                        }
                        background: Rectangle {
                            radius: Theme.radius.sharp
                            color: parent.enabled && parent.hovered
                                   ? Theme.bg.elevatedHover : Theme.bg.canvas
                            border.width: Theme.geometry.hairline
                            border.color: parent.enabled && parent.hovered
                                          ? Theme.border.handleHover : Theme.border.subtle
                        }
                        contentItem: Text {
                            text: parent.text
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            color: parent.enabled ? Theme.text.primary
                                                  : Theme.text.disabled
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                        }
                    }
                }

                Text {
                    objectName: "userCardModStatus"
                    Layout.fillWidth: true
                    visible: card.statusText.length > 0
                    text: card.statusText
                    color: card.statusKind === "failure" ? Theme.destructive
                         : (card.statusKind === "success" ? Theme.accent
                                                          : Theme.text.muted)
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.labelSize
                }
            }

            Rectangle {
                visible: card.hasRecent
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.geometry.hairline
                color: Theme.border.subtle
            }

            // Recent messages from this sender — plain text rows, built by the
            // local model filter (no request, no profile field). Each row carries
            // its OWN Delete action: the target is the row's message id, never a
            // shared "current target".
            Column {
                objectName: "userCardRecent"
                visible: card.hasRecent
                Layout.fillWidth: true
                spacing: Theme.spacing.xs

                Repeater {
                    model: card.hasRecent ? card.recentRows : []
                    RowLayout {
                        width: card.width - 2 * card.padding
                        spacing: Theme.spacing.xs

                        Text {
                            objectName: "userCardRecentRow"
                            Layout.fillWidth: true
                            text: (modelData.timeText !== undefined ? modelData.timeText + "  " : "")
                                  + (modelData.displayText !== undefined ? modelData.displayText : "")
                            color: Theme.text.secondary
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.labelSize
                            font.weight: Theme.font.labelWeight
                        }

                        Button {
                            objectName: "userCardDelete"
                            visible: card.modActionsVisible
                            implicitHeight: Theme.control.height
                            implicitWidth: Theme.spacing.xxl
                            enabled: card.senderId > 0
                                     && modelData.messageId !== undefined
                                     && String(modelData.messageId).length > 0
                            text: "Delete"
                            Accessible.name: "Delete this message"
                            onClicked: {
                                if (card.beginVerb("delete", 0, "Deleting...")) {
                                    card.deleteRequested(String(modelData.messageId))
                                }
                            }
                            background: Rectangle {
                                radius: Theme.radius.sharp
                                color: parent.enabled && parent.hovered
                                       ? Theme.bg.elevatedHover : Theme.bg.canvas
                                border.width: Theme.geometry.hairline
                                border.color: parent.enabled && parent.hovered
                                              ? Theme.border.handleHover
                                              : Theme.border.subtle
                            }
                            contentItem: Text {
                                text: parent.text
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                color: parent.enabled ? Theme.text.primary
                                                      : Theme.text.disabled
                                font.family: Theme.font.family
                                font.pixelSize: Theme.font.labelSize
                            }
                        }
                    }
                }
            }
        }
    }
}
