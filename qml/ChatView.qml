import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme"

// The per-tab view container (02-01): the kept-alive message flow over the
// owning tab's ChatSource, plus that tab's own connecting placeholder and
// failure panel. Every overlay decision is local — failure (this tab's own
// source-reported reason) > connecting (the tab's state) > live — so tabs
// render independently inside their own StackLayout page. The flow keeps
// stay-at-bottom pinning (D-05) and the shared 8px overlay scrollbar.
Item {
    id: pane

    // The per-tab ChatSource and its slug, bound by Main.qml's
    // StackLayout Repeater (classic model-object access; the registry's
    // roles are source/slug/state/unread/active).
    property var source: null
    property string slug: ""

    // 04-03 (SEND-04): the pane-level re-emit of a row's reply intent. The
    // pane never stores reply state — Main.qml writes it onto the single
    // composer, so no view can hold a reply id that outlives its tab.
    signal replyRequested(string messageId, string author, string snippet)

    // --- 02-05 anchor-pill state (per tab; kept-alive views persist it
    // across tab switches by construction) ---------------------------------
    // Accrued new content that landed below the user's scrolled-up
    // position — driven by the same contentRowsInserted signal that
    // feeds the tab badge (T-02-23), regardless of window focus.
    // Cleared by the pill click and by scrolling back within the 32px
    // threshold — one rule, two triggers (UI-SPEC).
    property int newMessageCount: 0
    // The anchor captured on rowsTrimmed, live only between rowsTrimmed
    // and the matching rowsRemoved inside one flush.
    property var trimAnchor: null
    // The follow decision at the trim signal is the flush's schedule-time
    // authority. Synchronous insert/remove layout can transiently change
    // contentY (and therefore pinned) before rowsRemoved; latching the
    // decision here prevents that transient from dropping the promised
    // bottom seat. Unpinned trims still take the anchor-restore path.
    property bool followSeatAfterTrim: false

    // 06-06: the transient Item that receives keyboard focus when a card opened
    // from the context menu closes. Set by the row's context handler (the
    // invoking row) or by a direct openMenu caller (current row/pane). Used
    // ONLY for focus restoration — it is never an action target and no row
    // index or moderation target is derived from it.
    property var focusFallback: null

    // 261208-user-window: one detached author window per sender id, created
    // lazily on the first author activation and raised on every repeat click.
    // Windows are QObject children of this pane, so closing a tab closes its
    // windows; the left-click path never touches the popup card above.
    property var userWindows: ({})
    readonly property int userWindowHistoryLimit: 50

    // The flow view itself — read-only introspection for the QuickTest
    // suite, which drives the shipping delegate stack and must observe
    // list geometry (contentY, contentHeight, pinned). No test-only
    // branch lives in the shipping code; this is ordinary public state.
    readonly property alias flow: view
    // 04-05: the same read-only introspection for the two pane-owned overlays
    // (the card and the message context menu) — the suite asserts their state
    // through the shipping instances, never through a test-only copy.
    readonly property alias card: userCard
    readonly property alias contextMenu: messageMenu
    // 04-07: the shipping, pane-owned outcome surface for menu deletes. It is
    // deliberately outside the ListView and the user card.
    readonly property alias deleteNotice: deleteNoticeItem

    // 06-04: the inset message frame — 16px gutters on each side. Pinned
    // banner, flow, overlays, pill, card and menu all live against it, so
    // the scrollbar stops 8px clear of the native right resize zone.
    readonly property alias contentFrame: frameItem
    // 06-04: read-only introspection for the persistent pane surfaces and
    // the shared scrollbar — the suite asserts the shipping instances.
    readonly property alias messageList: view
    readonly property alias pinnedBanner: pinnedBannerItem
    // 05-01: the live status strip and its tooltip, asserted through the
    // shipping instances (no test-only copy).
    readonly property alias statusStrip: statusStripItem
    readonly property alias statusTooltip: statusTooltipItem
    // 05-01 (D5-03): the non-repeating 2000ms offline-hold timer, exposed for
    // the suite to assert the exact interval and the non-repeating contract.
    readonly property alias statusHoldTimer: statusOfflineHold
    readonly property alias anchorPill: anchorPillItem
    readonly property alias chatScrollBar: chatScrollBarItem
    readonly property alias connectingState: connectingStateItem
    readonly property alias failurePanel: failurePanelItem

    // The frame's dimensions, mirrored as plain values so the inline
    // components below (their own component scope) can size themselves
    // without reaching for an id.
    readonly property int contentWidth: Math.max(0, width - 2 * Theme.spacing.md)
    readonly property int contentHeight: height

    // 04-05 (MODR-03): the ONE role gate, bound by both the card and the menu.
    // Only a POSITIVELY known non-moderator hides moderation affordances;
    // while the role is unknown they stay visible and the server's 403 is the
    // authority (the 04-04 fail-open decision, T-04-23/T-04-34).
    readonly property bool modActionsVisible: source
        ? (!source.modPowersKnown || source.isModerator)
        : true

    // 04-07 (G-04-12): delete settlement is request-owned. The UI records the
    // initiating surface immediately before the void source call; the
    // synchronous start signal consumes that owner and maps it to the unique
    // request id. Card and menu requests may overlap, but only their own
    // correlated result can settle them.
    property string initiatingDeleteOwner: ""
    property var deleteRequestOwners: ({})
    property string contextMenuDeleteRequestId: ""
    property string cardDeleteRequestId: ""
    property bool ignoreNextLegacyModerationFailure: false
    // CR-01: non-delete card settlement is request-owned. The initiating flag
    // is set immediately before the source call and consumed by the synchronous
    // start signal; a legacy-only source clears the unconsumed flag next turn.
    property bool initiatingCardModeration: false
    property string cardModerationRequestId: ""
    property var cardModerationUserId: 0
    property string cardModerationVerb: ""
    property bool ignoreNextLegacyModerationOutcome: false
    // 261208-user-window: detached windows are a second moderation surface.
    // Their requests are tracked by request id exactly like the card's, so a
    // result can never settle a different user or a different window.
    property string initiatingWindowModerationKey: ""
    property var windowModerationRequests: ({})
    property string initiatingWindowDeleteKey: ""
    property var windowDeleteRequests: ({})
    property string deleteNoticeText: ""
    property string deleteNoticeKind: "pending"

    function clearDeleteNotice() {
        deleteNoticeTimer.stop()
        pane.deleteNoticeText = ""
        pane.deleteNoticeKind = "pending"
    }

    function showDeleteNotice(text, kind) {
        pane.deleteNoticeText = text
        pane.deleteNoticeKind = kind
        if (kind === "pending") {
            deleteNoticeTimer.stop()
        } else {
            deleteNoticeTimer.restart()
        }
    }

    // 04-05: the public CHANNEL page — a user-facing URL, not an endpoint
    // (T-04-33). No per-message permalink is verified, so none is fabricated.
    //
    // This is the public channel page copied by "Copy channel link" — a
    // user-facing URL, not an API endpoint; it is the single URL literal
    // permitted under qml/ (04-05 PLAN line 48).
    readonly property string channelLinkUrl: slug.length > 0 ? "https://kick.com/" + slug : ""

    // ChatSource.State — the seam exposes enum values as ints. Only the
    // overlay-relevant states are named.
    readonly property int stConnecting: 1
    readonly property int stConnected: 2

    // Per-tab failure bookkeeping, formerly window-global in Phase 1.
    // "" | "notfound" | "blocked" | "connect"
    property string failureReason: ""
    // True while a manual chatroom-ID open is in flight.
    property bool manualIdInFlight: false
    // Inline invalid-ID error state under the chatroom-ID field.
    property bool idFieldError: false

    readonly property string overlay: {
        if (failureReason !== "") {
            return "failure"
        }
        if (source && source.state === stConnecting) {
            return "connecting"
        }
        return "live"
    }

    // The source drives every overlay transition — identical wiring for
    // the mock now and the real kick/ source per row.
    Connections {
        target: pane.source

        function onStateChanged(newState) {
            if (newState === pane.stConnected) {
                pane.failureReason = ""
                pane.manualIdInFlight = false
                pane.idFieldError = false
            }
        }

        // 05-01 (D5-03): the strip's 2-second offline dwell is driven by the
        // source's ONE status signal — the same seam the live strip binds.
        function onStatusChanged() {
            pane.refreshStatusDwell()
        }

        function onLookupFailed(reason) {
            if (pane.manualIdInFlight) {
                // A manual chatroom-ID attempt failed: the blocked panel
                // stays, the inline field error appears, and the CTA
                // re-enables the moment the field is edited.
                pane.manualIdInFlight = false
                pane.idFieldError = true
                return
            }
            pane.failureReason = reason // "notfound" | "blocked" | "connect"
        }

        // --- 04-04: the user card's identity answers ---------------------
        // Each handler FIRST checks the answer targets the card's current
        // sender. A late reply for a previously-opened user must never write
        // onto the card that replaced it (the cross-target guard, T-04-28).
        function onUserProfileReady(userId, name, avatarUrl) {
            // 261208-user-window: the detached window enriches from the same
            // answer (it targets this sender id only). The card branch keeps
            // its own cross-target guard.
            for (const winKey in pane.userWindows) {
                const win = pane.userWindows[winKey]
                if (win && win.senderId === userId) {
                    if (name.length > 0) {
                        win.displayName = name
                    }
                    win.avatarUrl = avatarUrl
                }
            }
            if (userId !== userCard.senderId) {
                return
            }
            if (name.length > 0) {
                userCard.displayName = name // the server's name wins
            }
            userCard.avatarUrl = avatarUrl
        }

        function onUserProfileFailed(userId, reason) {
            if (userId !== userCard.senderId) {
                return
            }
            // Wire values stay in place: no placeholder row, no error dialog.
            // A failed enrichment is a silent degrade, never a broken card.
        }

        // Follow age: the SAME signal that carries the date sets the proven
        // state, so state 1 is reachable and can never be a stale flag.
        function onFollowAgeReady(userId, text) {
            if (userId !== userCard.senderId) {
                return
            }
            userCard.followAgeText = text
            userCard.followAgeState = 1
        }

        function onFollowAgeUnavailable(userId) {
            if (userId !== userCard.senderId) {
                return
            }
            userCard.followAgeText = ""
            userCard.followAgeState = 2
        }

        // --- 04-04/04-07/CR-01: moderation outcomes ------------------------
        // Delete is settled ONLY by its correlated result. Non-delete results
        // require the exact request/target/verb that owns the current card; the
        // legacy signal that follows is always consumed without double-settling.
        function onModerationStarted(requestId, userId, verb) {
            // 261208-user-window: a detached window's request. The key is
            // consumed synchronously, so the card branch below never sees it.
            const windowKey = pane.initiatingWindowModerationKey
            pane.initiatingWindowModerationKey = ""
            if (windowKey.length > 0) {
                const win = pane.userWindows[windowKey]
                if (!win || requestId.length === 0 || verb === "delete") {
                    return
                }
                if (userId !== win.senderId || verb !== win.pendingVerb) {
                    return
                }
                pane.windowModerationRequests[requestId] = {
                    key: windowKey, userId: userId, verb: verb
                }
                return
            }
            const initiating = pane.initiatingCardModeration
            pane.initiatingCardModeration = false
            if (!initiating || requestId.length === 0 || verb === "delete") {
                return
            }
            if (userId !== userCard.senderId || verb !== userCard.pendingVerb) {
                return
            }
            pane.cardModerationRequestId = requestId
            pane.cardModerationUserId = userId
            pane.cardModerationVerb = verb
        }

        function onModerationResolved(requestId, userId, verb, ok, reason) {
            // 261208-user-window: a window-owned result settles only the
            // window still registered under that key and still pending the
            // same verb. The legacy signal that follows is consumed.
            const windowRequest = pane.windowModerationRequests[requestId]
            if (windowRequest) {
                delete pane.windowModerationRequests[requestId]
                pane.ignoreNextLegacyModerationOutcome = true
                const win = pane.userWindows[windowRequest.key]
                if (win && windowRequest.userId === win.senderId
                        && windowRequest.verb === win.pendingVerb) {
                    if (ok) {
                        win.showSuccess()
                    } else {
                        win.showFailure(reason)
                    }
                }
                return
            }
            // The source emits this immediately before its legacy signal. Eat
            // that signal even when this result is stale for the current card.
            pane.ignoreNextLegacyModerationOutcome = true
            const ownsCard = requestId.length > 0
                             && requestId === pane.cardModerationRequestId
                             && userId === pane.cardModerationUserId
                             && userId === userCard.senderId
                             && verb === pane.cardModerationVerb
                             && verb === userCard.pendingVerb
                             && verb !== "delete"
            if (!ownsCard) {
                return
            }
            // Clear ownership before rendering so re-entrant UI work cannot
            // observe a settled request as pending.
            pane.cardModerationRequestId = ""
            pane.cardModerationUserId = 0
            pane.cardModerationVerb = ""
            if (ok) {
                userCard.showSuccess()
            } else {
                userCard.showFailure(reason)
            }
        }

        function onDeleteMessageStarted(requestId, messageId) {
            const owner = pane.initiatingDeleteOwner
            pane.initiatingDeleteOwner = ""
            if (owner === "") {
                return
            }
            pane.deleteRequestOwners[requestId] = owner
            if (owner === "context-menu") {
                pane.contextMenuDeleteRequestId = requestId
                pane.showDeleteNotice("Deleting...", "pending")
            } else if (owner === "card") {
                pane.cardDeleteRequestId = requestId
            } else if (owner === "window") {
                // 261208-user-window: the key names the window that asked.
                pane.windowDeleteRequests[requestId] = pane.initiatingWindowDeleteKey
                pane.initiatingWindowDeleteKey = ""
            }
        }

        function onDeleteMessageResolved(requestId, removed, reason) {
            const owner = pane.deleteRequestOwners[requestId]
            delete pane.deleteRequestOwners[requestId]
            if (owner === "context-menu" || owner === "card") {
                // The source emits this immediately before its legacy delete
                // signal; consume that signal's failure without touching UI.
                pane.ignoreNextLegacyModerationFailure = true
            }

            // 261208-user-window: settle the window that initiated this exact
            // request, after rebuilding its rows from the live model.
            if (owner === "window") {
                pane.ignoreNextLegacyModerationFailure = true
                const key = pane.windowDeleteRequests[requestId]
                delete pane.windowDeleteRequests[requestId]
                const win = pane.userWindows[key]
                if (win) {
                    win.rows = pane.recentWindowRows(win.senderId)
                    if (removed) {
                        win.showSuccess()
                    } else {
                        win.showFailure(reason)
                    }
                }
                return
            }

            if (owner === "context-menu"
                    && requestId === pane.contextMenuDeleteRequestId) {
                pane.contextMenuDeleteRequestId = ""
                pane.showDeleteNotice(
                    removed ? "Message deleted." : userCard.failureCopy(reason),
                    removed ? "success" : "failure")
            }

            if (owner === "card" && requestId === pane.cardDeleteRequestId) {
                pane.cardDeleteRequestId = ""
                // The row may already be gone when this result arrives (for
                // example, MessageDeletedEvent won the race). Rebuild from the
                // live model for EVERY matching card settlement, before either
                // success or failure copy, so the snapshot never lies.
                if (pane.source && pane.source.model) {
                    userCard.recentRows =
                        pane.source.model.recentMessages(userCard.senderId, 6)
                }
                if (userCard.visible) {
                    if (removed) {
                        userCard.showSuccess()
                    } else {
                        userCard.showFailure(reason)
                    }
                }
            }
        }

        function onModerationSucceeded(verb) {
            pane.ignoreNextLegacyModerationFailure = false
            if (pane.ignoreNextLegacyModerationOutcome) {
                pane.ignoreNextLegacyModerationOutcome = false
                return
            }
            if (verb === "delete") {
                return
            }
            // Legacy-only sources remain compatible, but only when no
            // correlated request is tracked and the success names the pending
            // verb. A tracked request's outcome must come from its own result.
            if (pane.cardModerationRequestId.length > 0) {
                return
            }
            if (userCard.verbPending && userCard.pendingVerb === verb) {
                userCard.showSuccess()
            }
        }

        function onModerationFailed(reason) {
            if (pane.ignoreNextLegacyModerationFailure) {
                pane.ignoreNextLegacyModerationFailure = false
                return
            }
            if (pane.ignoreNextLegacyModerationOutcome) {
                pane.ignoreNextLegacyModerationOutcome = false
                return
            }
            if (pane.cardModerationRequestId.length > 0) {
                return
            }
            if (userCard.verbPending && userCard.pendingVerb !== "delete") {
                userCard.showFailure(reason)
            }
        }
    }

    function tryAgain() {
        // A failing tab always owns a valid slug — the invalid-slug path
        // never created a tab — so retry re-enters the connecting
        // placeholder within this tab.
        failureReason = ""
        manualIdInFlight = false
        idFieldError = false
        source.openSlug(slug) // supersedes any in-flight attempt
    }

    // Settings navigation closes pane-owned transients without touching the
    // model, viewport, anchor, reply or composer state.
    function closeTransients() {
        userCard.close()
        messageMenu.close()
    }

    // --- the user card (04-04) ---------------------------------------------
    // Every field the card shows comes from the clicked row's OWN roles (or
    // the local model filter) — never shared "current target" state, so a
    // cross-target action is structurally impossible (T-04-28). The card is
    // populated per open and re-clamped into the content frame.
    function badgeMonths(badgeList) {
        let months = 0
        for (let i = 0; i < badgeList.length; ++i) {
            const badge = badgeList[i]
            const type = badge.type === undefined ? "" : String(badge.type)
            if (type.indexOf("subscriber") === -1) {
                continue
            }
            const count = badge.count === undefined ? 0 : Number(badge.count)
            if (count > months) {
                months = count
            }
        }
        return months
    }

    function openUserCard(row) {
        if (!row || row.senderId <= 0) {
            return // no real target: the card does not exist for this row
        }
        const point = row.mapToItem(frameItem, 0, 0)
        // 06-06 (§7.8): the OWNING ROW is the focus fallback, never the
        // pointer-only author label. It is a focus reference only.
        pane.openUserCardFor(row.senderId, row.author, row.badges,
                             point.x, point.y, false, row)
    }

    // 261208-user-window: the LEFT-CLICK author path. It opens a detached
    // Chatterino-style window (movable, resizable, non-attached) rather than
    // the in-pane popup card, so a viewer can keep one user's history on a
    // second monitor while scrolling chat. Right-click and the moderation
    // menu keep using openUserCardFor — those are transient surfaces.
    // 261208-user-window: `recentMessages` returns newest-first (the card's
    // order). A chat transcript reads oldest-to-newest with the newest row at
    // the bottom, so the window gets a reversed copy and follows the tail.
    function recentWindowRows(senderId) {
        if (!pane.source || !pane.source.model) {
            return []
        }
        const newestFirst = pane.source.model.recentMessages(
            senderId, pane.userWindowHistoryLimit)
        const ordered = []
        for (let i = newestFirst.length - 1; i >= 0; --i) {
            ordered.push(newestFirst[i])
        }
        return ordered
    }

    function openUserWindowFor(senderId, author, badges) {
        if (senderId <= 0) {
            return // no real target: no window exists for this row
        }
        // A newly opened window supersedes any badge preview still anchored to
        // a chat row that may be recycled underneath it.
        pane.hideBadgePreview(null)
        const key = String(senderId)
        const badgeList = (badges === undefined || badges === null) ? [] : badges
        let win = pane.userWindows[key]
        let created = false
        if (!win) {
            created = true
            win = userWindowComponent.createObject(pane)
            if (!win) {
                return
            }
            win.senderId = senderId
            win.modActionsVisible = pane.modActionsVisible
            win.defaultTimeoutMinutes =
                typeof appSettings !== "undefined" && appSettings !== null
                ? appSettings.defaultTimeoutMinutes : 10
            // A slow tick re-reads the local chat model while the window is
            // visible; no request is issued and nothing is invented.
            win.refreshRequested.connect(function() {
                win.rows = pane.recentWindowRows(win.senderId)
            })
            // 261208-user-window: moderation is the same explicit-gesture
            // contract as the card — the window emits, the pane calls the
            // source verb and settles the correlated result back onto it.
            win.deleteRequested.connect(function(messageId) {
                pane.requestWindowDelete(win, messageId)
            })
            win.banRequested.connect(function(minutes) {
                pane.requestWindowModeration(win, "ban", minutes)
            })
            win.unbanRequested.connect(function() {
                pane.requestWindowModeration(win, "unban", 0)
            })
            // QQuickWindow has no `closed` signal (only `closing`, which can
            // be rejected), so cleanup keys on visibility going false: at that
            // point the window is gone from the screen and nothing can raise
            // a half-closed surface.
            win.visibleChanged.connect(function() {
                if (win.visible) {
                    return
                }
                if (pane.userWindows[key] === win) {
                    delete pane.userWindows[key]
                    // Forget any in-flight request this window owned so a
                    // late result cannot be written onto a destroyed surface.
                    for (const requestId in pane.windowModerationRequests) {
                        if (pane.windowModerationRequests[requestId].key === key) {
                            delete pane.windowModerationRequests[requestId]
                        }
                    }
                    for (const requestId in pane.windowDeleteRequests) {
                        if (pane.windowDeleteRequests[requestId] === key) {
                            delete pane.windowDeleteRequests[requestId]
                        }
                    }
                    // The window is created dynamically, so it owns its
                    // lifetime: destroy it after the close completes.
                    Qt.callLater(function() { win.destroy() })
                }
            })
            pane.userWindows[key] = win
        }
        win.displayName = author
        win.badges = badgeList
        win.subMonths = pane.badgeMonths(badgeList)
        win.channelSlug = pane.slug
        win.modActionsVisible = pane.modActionsVisible
        if (created) {
            win.avatarUrl = ""
            // The card's one verified enrichment path: the same request and
            // the same answer that fills the card's avatar/name fills this
            // window (onUserProfileReady routes by sender id).
            if (pane.source) {
                pane.source.requestUserProfile(senderId)
            }
        }
        win.rows = pane.recentWindowRows(senderId)
        win.show()
        win.raise()
        win.requestActivate()
    }

    function openUserWindow(row) {
        if (!row || row.senderId <= 0) {
            return
        }
        pane.openUserWindowFor(row.senderId, row.author, row.badges)
    }

    // 261208-user-window: the two source calls a detached window may issue.
    // Both target the window's OWN sender id and record a key consumed by the
    // synchronous start signal, so the correlated result settles only this
    // window (never the card, never another user's window).
    function requestWindowModeration(win, verb, minutes) {
        if (!win || !pane.source || win.senderId <= 0) {
            return
        }
        const key = String(win.senderId)
        if (pane.userWindows[key] !== win) {
            return
        }
        pane.initiatingWindowModerationKey = key
        if (verb === "unban") {
            pane.source.unbanUser(win.senderId)
        } else {
            pane.source.banUser(win.senderId, minutes, "")
        }
        Qt.callLater(function() {
            if (pane.initiatingWindowModerationKey === key) {
                pane.initiatingWindowModerationKey = ""
            }
        })
    }

    function requestWindowDelete(win, messageId) {
        if (!win || !pane.source || win.senderId <= 0) {
            return
        }
        if (messageId === undefined || messageId === null
                || String(messageId).length === 0) {
            return
        }
        const key = String(win.senderId)
        if (pane.userWindows[key] !== win) {
            return
        }
        pane.initiatingDeleteOwner = "window"
        pane.initiatingWindowDeleteKey = key
        pane.source.deleteMessage(String(messageId))
        Qt.callLater(function() {
            if (pane.initiatingWindowDeleteKey === key) {
                pane.initiatingWindowDeleteKey = ""
            }
        })
    }

    // 04-05: the ONE card population path — the author tap and every context
    // menu shortcut reach the card through here, so there is no second way to
    // open it. expandModeration is the menu's Timeout…/Ban user… request: it
    // reveals the card's moderation surface (openForModeration) and fires
    // nothing itself.
    //
    // 06-04: x/y arrive in CONTENT-FRAME coordinates (the row mapped itself
    // into frameItem). The card is clamped 8px inside the frame, never into
    // the pane gutter. 06-06: `fallback` is the Item that receives keyboard
    // focus when the card closes — a focus reference, never a moderation
    // target. Direct callers default to the flow's current row, then the pane.
    function openUserCardFor(senderId, author, badges, x, y, expandModeration,
                             fallback) {
        if (senderId <= 0) {
            return // no real target: the card does not exist for this row
        }
        const badgeList = (badges === undefined || badges === null)
            ? [] : badges
        userCard.focusFallback = (fallback !== undefined && fallback !== null)
            ? fallback
            : (view.currentItem !== null ? view.currentItem : pane)
        userCard.senderId = senderId
        userCard.displayName = author
        userCard.avatarUrl = ""
        userCard.badges = badgeList
        userCard.subMonths = badgeMonths(badgeList)
        userCard.recentRows = (pane.source && pane.source.model)
            ? pane.source.model.recentMessages(senderId, 6) : []
        userCard.followAgeState = 0
        userCard.followAgeText = ""
        // A late result for the previous card must not settle this one.
        pane.cardDeleteRequestId = ""
        pane.initiatingCardModeration = false
        pane.cardModerationRequestId = ""
        pane.cardModerationUserId = 0
        pane.cardModerationVerb = ""
        userCard.resetStatus()
        // 04-04: both reads are issued per open, for THIS sender id only. The
        // state resets above make a late answer for a previous user harmless
        // (the Connections handlers also compare ids).
        if (pane.source) {
            pane.source.requestUserProfile(senderId)
            // 04-16: the follow route is channel+name scoped; the row author is
            // the username path segment (the id stays the correlation id).
            pane.source.requestFollowAge(senderId, author)
        }
        const inset = Theme.spacing.sm
        const minX = frameItem.x + inset
        const maxX = frameItem.x + frameItem.width - userCard.width - inset
        const minY = frameItem.y + inset
        const maxY = frameItem.y + frameItem.height - userCard.height - inset
        userCard.x = Math.max(minX, Math.min(frameItem.x + x, maxX))
        userCard.y = Math.max(minY, Math.min(frameItem.y + y, maxY))
        if (expandModeration === true) {
            userCard.openForModeration()
        } else {
            userCard.modSectionExpanded = false
            userCard.open()
        }
    }

    // --- the message context menu (04-05, MODR-03) -------------------------
    // The ONE clipboard mechanism on the pane: a hidden TextEdit proxy. Every
    // copy action writes through here, so no other QML file invents a second
    // path (T-04-32: copy is an explicit user gesture).
    function copyToClipboard(text) {
        // 261207-89x: QTextDocument separates blocks with U+2028/U+2029;
        // a copied multi-line rich-text selection must land as real
        // newlines in the clipboard, never as invisible separators.
        const raw = (text === undefined || text === null) ? "" : String(text)
        clipboardProxy.text = raw.replace(/[\u2028\u2029]/g, "\n")
        clipboardProxy.selectAll()
        clipboardProxy.copy()
    }

    // Opens the menu for ONE row's data at a content-frame-clamped point. The
    // menu keeps no row index and no shared target: it is handed everything it
    // needs once, so a trim between open and click cannot retarget an action
    // (T-04-30).
    //
    // 06-06: `fallback` is the invoking row Item, stored ONLY so a card opened
    // from the menu can return keyboard focus after the menu closes. A direct
    // caller (tests, shortcuts) defaults to the flow's current row, then the
    // pane. It never becomes an action target.
    function openMenu(messageId, author, displayText, senderId, rowX, rowY,
                      fallback) {
        pane.focusFallback = (fallback !== undefined && fallback !== null)
            ? fallback
            : (view.currentItem !== null ? view.currentItem : pane)
        const inset = Theme.spacing.sm
        messageMenu.messageId = messageId
        messageMenu.author = author
        messageMenu.displayText = displayText
        messageMenu.senderId = senderId
        messageMenu.x = Math.max(frameItem.x + inset,
                                 Math.min(frameItem.x + rowX,
                                          frameItem.x + frameItem.width
                                              - messageMenu.width - inset))
        messageMenu.y = Math.max(frameItem.y + inset,
                                 Math.min(frameItem.y + rowY,
                                          frameItem.y + frameItem.height
                                              - messageMenu.height - inset))
        messageMenu.open()
    }

    // The hidden clipboard proxy. Kept out of the layout entirely (visible:
    // false contributes no geometry) and never shown, so the flow view's
    // seating math is untouched.
    TextEdit {
        id: clipboardProxy
        objectName: "clipboardProxy"
        visible: false
    }

    // 261208-emote-hover: exactly ONE pane-owned preview card serves every chat
    // emote. Rows emit hover start/end with their own item as the anchor; the
    // end handler ignores an anchor that is no longer the current one, so a
    // recycled delegate can never hide the next emote's card.
    property Item emoteTooltipAnchor: null
    property string emoteTooltipName: ""
    property string emoteTooltipKey: ""
    readonly property alias emoteTooltip: emoteTooltipItem

    // 261208-badge-preview: the pane's ONE enlarged badge preview (the badge
    // twin of the emote preview). A row reports its badge anchor, the shared
    // BadgeLabels text and the badge artwork; the end handler ignores a stale
    // anchor. Badges are display-only, so nothing here is clickable.
    property Item badgePreviewAnchor: null
    property string badgePreviewText: ""
    property string badgePreviewImageUrl: ""
    readonly property alias badgePreview: badgePreviewItem

    function showEmoteTooltip(anchor, name, emoteKey) {
        if (anchor === null || anchor === undefined) {
            return
        }
        const label = (name === undefined || name === null) ? "" : String(name)
        if (label.length === 0) {
            pane.hideEmoteTooltip(null)
            return
        }
        pane.emoteTooltipAnchor = anchor
        pane.emoteTooltipName = label
        pane.emoteTooltipKey = (emoteKey === undefined || emoteKey === null)
                                ? "" : String(emoteKey)
    }

    function hideEmoteTooltip(anchor) {
        if (anchor !== null && anchor !== undefined
                && anchor !== pane.emoteTooltipAnchor) {
            return
        }
        pane.emoteTooltipAnchor = null
        pane.emoteTooltipName = ""
        pane.emoteTooltipKey = ""
    }

    function showBadgePreview(anchor, text, imageUrl) {
        if (anchor === null || anchor === undefined) {
            return
        }
        const label = (text === undefined || text === null) ? "" : String(text)
        if (label.length === 0) {
            pane.hideBadgePreview(null)
            return
        }
        pane.badgePreviewAnchor = anchor
        pane.badgePreviewText = label
        pane.badgePreviewImageUrl =
            (imageUrl === undefined || imageUrl === null) ? "" : String(imageUrl)
    }

    function hideBadgePreview(anchor) {
        if (anchor !== null && anchor !== undefined
                && anchor !== pane.badgePreviewAnchor) {
            return
        }
        pane.badgePreviewAnchor = null
        pane.badgePreviewText = ""
        pane.badgePreviewImageUrl = ""
    }

    EmoteHoverPreview {
        id: emoteTooltipItem
        objectName: "emoteTooltip"
        anchorItem: pane.emoteTooltipAnchor
        isHovered: pane.emoteTooltipAnchor !== null
        name: pane.emoteTooltipName
        emoteKey: pane.emoteTooltipKey
        clampItem: pane
    }

    // The badge twin of the emote preview: the same placement, timing and
    // lifetime, showing the badge artwork enlarged.
    BadgeHoverPreview {
        id: badgePreviewItem
        objectName: "badgePreview"
        anchorItem: pane.badgePreviewAnchor
        isHovered: pane.badgePreviewAnchor !== null
        text: pane.badgePreviewText
        imageUrl: pane.badgePreviewImageUrl
        clampItem: pane
    }

    // Hiding the pane (a tab switch) retires both previews unconditionally.
    onVisibleChanged: if (!visible) {
        pane.hideEmoteTooltip(null)
        pane.hideBadgePreview(null)
    }

    // Owner amendment (2026-12-01): clicking anywhere in the pane drops focus
    // to the pane itself (no focus ring, no focus tab stop), which clears the
    // composer and any focused control. The two guards are functional, not
    // cosmetic: the failure panel's chatroom-ID field and the user card's
    // fields must keep focus while the viewer is typing into them.
    TapHandler {
        id: clearFocusTap
        acceptedButtons: Qt.LeftButton
        onSingleTapped: {
            if (pane.overlay === "failure") {
                return
            }
            if (userCard.visible || messageMenu.visible) {
                return
            }
            // 261207-89x: a click that landed on a selectable chat run must
            // keep the run focused; the pane-wide clear would otherwise steal
            // focus back on the same tap and break mouse selection.
            const focused = pane.windowActiveFocusItem
            if (focused !== null && focused.selectableRun === true) {
                return
            }
            pane.forceActiveFocus()
        }
    }

    // 261207-89x: Ctrl+C copies the focused selectable chat run through the
    // pane's ONE clipboard proxy. A read-only TextEdit has no TextEditable
    // interaction flag, so it does not accept the ShortcutOverride for Copy
    // and this pane-level Shortcut receives the key.
    // `activeFocusItem` lives on the Window, not on Item, so read it through
    // the attached Window property and re-evaluate as focus moves.
    readonly property Item windowActiveFocusItem: {
        const win = pane.Window.window
        return win === null ? null : win.activeFocusItem
    }
    readonly property Item selectableFocusItem: {
        const item = pane.windowActiveFocusItem
        return item !== null && item.selectableRun === true ? item : null
    }
    readonly property bool canCopySelection:
        pane.selectableFocusItem !== null
        && pane.selectableFocusItem.selectedText.length > 0

    Shortcut {
        // `sequence` would warn: StandardKey.Copy can carry more than one
        // native binding, so bind them all through `sequences`.
        sequences: [StandardKey.Copy]
        enabled: pane.canCopySelection
        onActivated: {
            if (pane.selectableFocusItem !== null) {
                pane.copyToClipboard(pane.selectableFocusItem.selectedText)
            }
        }
    }

    // 04-05: read-only introspection for the QuickTest suite — the proxy's text
    // is the honest record of what a copy action wrote.
    readonly property alias clipboardText: clipboardProxy.text

    // --- the inset content frame (06-04) -----------------------------------
    // A pure geometry frame: 16px gutters on each side, full pane height.
    // It is a sibling/positioning reference, not a parent, so the flow keeps
    // pane-relative x=16 and the scrollbar's right edge lands at x=344 on a
    // 360px pane — 8px clear of the native right resize zone (x=352).
    Item {
        id: frameItem
        objectName: "contentFrame"
        x: Theme.spacing.md
        y: 0
        width: pane.contentWidth
        height: pane.height
    }

    // --- 05-01: the live status strip (STAT-01/STAT-02, D5-02..D5-04) ------
    // Sits above the pinned banner. Unknown status reserves NO height and shows
    // nothing (no dot, no placeholder band); offline-at-open shows nothing. A
    // live->offline transition shows ONE muted "Offline" line for exactly
    // 2000ms, then the strip collapses (D5-03); the height is never animated.
    // Dot, compact count and title are separate Text runs so the title can
    // elide independently; all copy is PlainText, and the exact count + full
    // title live only in the tooltip (QML never formats a number — D5-08).
    readonly property bool statusLive: pane.source !== null
        && pane.source.statusKnown && pane.source.isLive
    // The 2000ms offline dwell: ON only after a source that WAS live goes
    // offline, until the one-shot timer expires. Offline-at-open never arms it.
    property bool statusDwellActive: false
    property bool statusWasLive: false
    readonly property bool statusVisible: pane.source !== null
        && pane.source.statusKnown
        && (pane.source.isLive || pane.statusDwellActive)
    readonly property int statusStripHeight: Theme.tab.height - Theme.spacing.xs

    // Recompute the dwell on every status event (and on source change). Live
    // cancels the dwell and remembers; a live->offline edge arms the one-shot;
    // unknown/offline-at-open stays collapsed.
    function refreshStatusDwell() {
        if (pane.source === null) {
            statusOfflineHold.stop()
            pane.statusDwellActive = false
            pane.statusWasLive = false
            return
        }
        if (pane.source.statusKnown && pane.source.isLive) {
            statusOfflineHold.stop()
            pane.statusDwellActive = false
            pane.statusWasLive = true
        } else if (pane.statusWasLive && pane.source.statusKnown) {
            pane.statusDwellActive = true
            statusOfflineHold.restart()
            pane.statusWasLive = false
        } else {
            statusOfflineHold.stop()
            pane.statusDwellActive = false
            pane.statusWasLive = false
        }
    }

    onSourceChanged: refreshStatusDwell()

    Timer {
        id: statusOfflineHold
        objectName: "statusOfflineHold"
        interval: 2000
        repeat: false
        onTriggered: pane.statusDwellActive = false
    }

    Item {
        id: statusStripItem
        objectName: "statusStrip"
        anchors.top: frameItem.top
        anchors.left: frameItem.left
        anchors.right: frameItem.right
        height: pane.statusVisible ? pane.statusStripHeight : 0
        visible: height > 0
        Accessible.role: Accessible.StaticText
        Accessible.name: {
            if (pane.source === null || !pane.source.statusKnown) {
                return ""
            }
            if (!pane.source.isLive) {
                return "Offline"
            }
            if (pane.source.viewerCount >= 0) {
                return "Live, " + pane.source.viewersCompact
                    + " viewers at open, " + pane.source.streamTitle
            }
            return "Live, " + pane.source.streamTitle
        }

        HoverHandler {
            id: statusHover
        }

        RowLayout {
            anchors.fill: parent
            spacing: Theme.spacing.sm

            Rectangle {
                objectName: "statusDot"
                Layout.alignment: Qt.AlignVCenter
                width: Theme.stateDot.size
                height: Theme.stateDot.size
                radius: Theme.stateDot.size / 2
                color: Theme.accent
                visible: pane.statusLive
            }

            Text {
                objectName: "statusCount"
                Layout.alignment: Qt.AlignVCenter
                visible: pane.statusLive && pane.source !== null
                    && pane.source.viewerCount >= 0 && text.length > 0
                text: pane.source !== null && pane.source.isLive
                    ? pane.source.viewersCompact : ""
                color: Theme.text.secondary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                textFormat: Text.PlainText
            }

            Text {
                objectName: "statusTitle"
                Layout.alignment: Qt.AlignVCenter
                Layout.fillWidth: true
                visible: pane.statusLive
                text: pane.statusLive && pane.source !== null
                    ? pane.source.streamTitle : ""
                color: Theme.text.primary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                textFormat: Text.PlainText
                elide: Text.ElideRight
                wrapMode: Text.NoWrap
                maximumLineCount: 1
            }

            Text {
                objectName: "statusOffline"
                Layout.alignment: Qt.AlignVCenter
                Layout.fillWidth: true
                visible: !pane.statusLive
                text: pane.statusLive ? "" : "Offline"
                color: Theme.text.secondary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                textFormat: Text.PlainText
                elide: Text.ElideRight
                wrapMode: Text.NoWrap
                maximumLineCount: 1
            }
        }

        AppToolTip {
            id: statusTooltipItem
            objectName: "statusTooltip"
            anchorItem: statusStripItem
            isHovered: statusHover.hovered && pane.statusLive
            text: pane.source === null || !pane.source.isLive
                ? ""
                : (pane.source.viewerCount >= 0
                   ? pane.source.viewersExactText + " viewers at open — "
                     + pane.source.streamTitle
                   : pane.source.streamTitle)
        }
    }

    // --- the pinned banner (02-03 Task 2, Pattern 4) -----------------------
    // State strip, never a row and never a ListView header (a header
    // scrolls away and lands in the row indices). Height 0 with no pin —
    // the list anchors to its bottom edge, so the banner's presence and
    // absence are pure geometry, no placeholder band either way.
    PinnedBanner {
        id: pinnedBannerItem
        objectName: "pinnedBanner"
        anchors.top: statusStripItem.bottom
        anchors.left: frameItem.left
        anchors.right: frameItem.right
        source: pane.source
    }

    // --- the live message flow --------------------------------------------
    ListView {
        id: view
        objectName: "messageList"
        anchors.top: pinnedBannerItem.bottom
        anchors.bottom: frameItem.bottom
        anchors.left: frameItem.left
        anchors.right: frameItem.right
        visible: pane.overlay === "live"

        model: pane.source ? pane.source.model : null
        reuseItems: true
        clip: true
        // Owner amendment (2026-12-01): no rubber-band overshoot. The bounce
        // past the ends read as "scroll goes back down by itself". Bounds are
        // hard — a wheel tick moves exactly one notch and stays put.
        boundsBehavior: Flickable.StopAtBounds

        // Owner amendment (2026-12-02): desktop scroll semantics. A
        // left-button press no longer pans the text (that read as a phone
        // app and fought text selection) and there is no flick or momentum.
        // The list moves only through the fixed-step wheel below or by
        // dragging the shared scrollbar. Qt gates the built-in wheel on
        // interactive, so the wheel is explicit here.
        interactive: false
        // One wheel notch moves this many pixels synchronously — roughly two
        // message rows at the default type scale, larger than Qt's animated
        // three-line default. No easing and no glide: a notch is one move.
        readonly property real wheelStep: Theme.chat.wheelStep

        // The bottom of the scrollable range, in contentY coordinates.
        // contentY is NOT zero-based for a ListView: with variable delegate
        // heights (or inserts/removals outside the viewport) Qt gives the
        // content an arbitrary `originY`, and contentY at the top equals it
        // (Qt docs: Flickable.originY). Bottom math that ignores the origin
        // lands a whole origin's worth away from the real end — blank space
        // over the newest rows, or the last row left under the clip after a
        // resize reflow. This is the one bottom definition every goal,
        // clamp, and follow check must use — never `contentHeight - height`.
        readonly property real bottomY: Math.max(originY,
                                                 originY + contentHeight - height)

        // 06-04: the shared overlay skin replaces the inline scrollbar. The
        // attached slot places it inside the flow's right edge (x = width - 8)
        // with zero reserved layout space, so its right edge equals
        // contentFrame.right.
        ScrollBar.vertical: OverlayScrollBar {
            id: chatScrollBarItem
            objectName: "chatScrollBar"
            // Owner amendment (2026-12-02): the bar is now a primary input
            // path. Pressing it is user intent, so any converging seat must
            // yield instead of dragging the viewport back to the bottom.
            onPressedChanged: {
                if (pressed) {
                    view.cancelSeat()
                    // The bar writes contentY directly, so drop the pinned
                    // bottom lock before that write: otherwise the lock
                    // would snap the bar's drag straight back to the bottom.
                    view.pinned = false
                } else {
                    // A press that never moved (or a drag that ended on the
                    // bottom) re-evaluates follow honestly. An explicit
                    // navigation also un-mutes the standing glue: the viewer
                    // is choosing the viewport, so follow may resume here.
                    view.standingGlueMuted = false
                    view.standingGluePasses = 0
                    view.updatePin()
                }
            }
        }

        // 06-04 (UI-SPEC §9): the list is the keyboard stop; Up/Down move
        // the current row and only that row is a tab stop. Rows handle the
        // same navigation through their own Keys handlers once focused.
        Accessible.role: Accessible.List
        Accessible.name: "Chat messages"
        activeFocusOnTab: true

        function moveCurrentRow(delta) {
            if (count <= 0) {
                return
            }
            if (currentIndex < 0) {
                currentIndex = delta > 0 ? 0 : count - 1
            } else {
                currentIndex = Math.max(0, Math.min(count - 1, currentIndex + delta))
            }
            cancelSeat()
            // Keyboard row navigation is navigation: drop follow before the
            // position request so a seatIfPinned callback still queued from
            // a flush cannot re-seat while the move lands. updatePin()
            // re-arms follow if the destination is the true bottom.
            pinned = false
            positionViewAtIndex(currentIndex, ListView.Contain)
            updatePin()
        }

        Keys.onUpPressed: view.moveCurrentRow(-1)
        Keys.onDownPressed: view.moveCurrentRow(1)

        // --- stay-at-bottom pinning (D-05, reworked 02-05 Task 3) ---------
        // pinned is the single source of truth; the ONLY positioning is
        // the per-flush seat in the model Connections below — exactly
        // once per flush, never per row, never from onCountChanged or
        // onContentHeightChanged (T-02-22). The 2px tolerance is exactness,
        // not slack: the seat's own convergence loop (holdSeat) drives the
        // viewport to the TRUE bottom, so any real upward wheel tick must
        // stop following immediately instead of coasting inside a 32px dead
        // zone (owner amendment 2026-12-01).
        property bool pinned: true

        // A seat is owned by the flush or jump that armed it. Any explicit
        // navigation — wheel, scrollbar press, keyboard row move — cancels
        // that ownership so the deferred convergence cannot drag the
        // viewport back to the bottom.
        function cancelSeat() {
            seatPending = false
            seatConfirmAfterTrim = false
            seatStablePasses = 0
            seatPassCount = 0
            seatConfirmationTimer.stop()
        }

        function updatePin() {
            const wasPinned = pinned
            // A muted glue means the last convergence could not reach its
            // bottom (see applyStandingGlue). Follow stays off until the
            // viewer asks for it again (pill click, wheel, reconnect): a
            // layout that keeps moving under the viewport must not be able
            // to silently re-arm the chase through this re-pin transition.
            if (standingGlueMuted) {
                pinned = false
                return
            }
            // "At the bottom" is a narrow WINDOW, not a one-sided threshold:
            // the viewport bottom must sit on the content bottom within the
            // 2px tolerance, and contentY must not be past it. A contentY
            // BEYOND the content bottom is not follow — it is invalid
            // geometry left by a programmatic position against a stale
            // layout cache (the classic "scroll to a row, stay glued to the
            // bottom" bug). The wheel clamps its own assignment and the list
            // no longer drags, so no real input can produce it.
            const bottom = bottomY
            if (contentY >= bottom - 2 && contentY <= bottom + 2) {
                pinned = true
            } else if (!seatPending && pane.trimAnchor === null) {
                // A standing seat owns the viewport while it converges: the
                // pending polish pass temporarily parks contentY away from the
                // bottom, and clearing follow on that transient is exactly how
                // the view used to be stranded short of the true bottom. Only
                // a viewport nobody is converging may stop following.
                pinned = false
            }
            // Scrolling back onto the bottom re-pins and clears the pill
            // identically to a click (UI-SPEC: one rule, honest like D-14) —
            // only on the transition, so flush seats never touch an accrued
            // count.
            if (pinned && !wasPinned) {
                pane.newMessageCount = 0
            }
        }

        // --- bounded standing-glue convergence (memory regression fix) ------
        // The standing pin may only nudge the viewport a couple of times per
        // layout event, deferred so it yields to the event loop. A volatile
        // height estimate can put `bottomY` outside the layout the view can
        // actually reach; the budget then MUTES the glue and drops follow
        // (the pill offers the way back) instead of orbiting that estimate
        // forever. Ordinary nudges land on the first pass and cost nothing.
        property bool standingGlueArmed: false
        property int standingGluePasses: 0
        property bool standingGlueMuted: false

        function armStandingGlue() {
            if (standingGlueMuted || standingGlueArmed) {
                return
            }
            standingGlueArmed = true
            Qt.callLater(view.applyStandingGlue)
        }

        function applyStandingGlue() {
            standingGlueArmed = false
            if (!pinned || seatPending) {
                return
            }
            if (Math.abs(contentY - bottomY) <= 0.01) {
                standingGluePasses = 0
                return
            }
            if (standingGluePasses >= 6) {
                standingGluePasses = 0
                standingGlueMuted = true
                pinned = false
                return
            }
            standingGluePasses += 1
            contentY = bottomY
        }

        onContentYChanged: {
            // A converging seat owns the viewport: its re-assertions and
            // index-based repairs are the position, not a user departure.
            if (seatPending) {
                return
            }
            // Owner report (2026-12-02, second pass): while following,
            // `pinned` is a LOCK on the exact bottom. A resize/refill or a
            // polish pass routinely nudges contentY without changing
            // contentHeight; treating that transient as "the viewer left"
            // turned follow off and left the newest row clipped at the
            // bottom edge. Explicit navigation (wheel, scrollbar press,
            // keyboard row move) clears pinned BEFORE it moves, so this
            // never fights the user.
            if (pinned) {
                if (Math.abs(contentY - bottomY) > 0.01) {
                    // NEVER write contentY synchronously from here. A
                    // variable-height list gives un-instantiated rows an
                    // estimate; a single estimate wobble makes `bottomY`
                    // unreachable, and a direct write then re-triggers this
                    // handler from the relayout it caused — a write →
                    // relayout → write limit cycle that recycles the whole
                    // delegate window forever (measured: ~470 px contentY
                    // flip, 100+ contentHeight changes/s, GB-scale heap).
                    // Converge through the bounded, coalesced glue below.
                    armStandingGlue()
                    return
                }
            }
            updatePin()
        }

        // D-05 refinement glue: the flush's single seat (below) lands on
        // estimate-based contentHeight; as the new rows' delegates
        // instantiate the total refines, and a seated view stays glued
        // to the TRUE bottom. While a seat owns the position the glue
        // runs on seatPending, NOT pinned — the pending polish cycle
        // overwrites the seat's assignment once per pass and
        // transiently flips pinned; the seat's promise would die with
        // it, stranding the view mid-list. seatPending arms in
        // seatAtBottom(), survives the polish-revert loop via
        // holdSeat(), and dies the moment the seat HOLDS, the wheel moves
        // the viewport, or a gesture path re-enables movementStarted.
        // Unpinned, unseated viewports are untouched (the trim restore owns
        // those).
        property bool seatPending: false
        // Capped trims and cross-list pill jumps can settle their net height
        // only after the seat's first deferred pass. Those seats require
        // timer-spaced bottom confirmations; ordinary insert seats retain the
        // immediate completion behavior.
        property bool seatConfirmAfterTrim: false
        property int seatStablePasses: 0
        // A seat's convergence is bounded: the first corrections land in the
        // same turn, then scheduling drops to a timer so a pathological
        // estimate can never starve the event loop (and its timers).
        property int seatPassCount: 0
        // The contentHeight the confirmation path last saw. A stable pass is
        // counted only while the height is unchanged, so a late polish pass
        // cannot end a confirmed seat on an estimate that is still moving.
        property real seatStableHeight: 0
        // Wall-clock guard for a confirmed seat: continuous estimate drift
        // must not keep the seat pending forever. Once the deadline passes,
        // the seat completes on the exact bottom it just re-asserted and
        // the pinned glue carries any later refinement.
        property double seatStartedMs: 0

        onMovementStarted: {
            seatPending = false
            seatConfirmAfterTrim = false
            seatStablePasses = 0
            seatConfirmationTimer.stop()
            // Retained guard: with drag/flick disabled (interactive: false)
            // this no longer fires for user input — the wheel handler owns
            // that intent — but any future movement path still leaves the
            // bottom cleanly.
            if (contentY + height < contentHeight - 2) {
                pinned = false
            }
        }

        // Trim-seat bottom confirmations must span real event-loop turns. A
        // chain of Qt.callLater callbacks can drain before ListView's polish
        // pass, declaring victory just before that pass moves contentY.
        Timer {
            id: seatConfirmationTimer
            interval: 16
            repeat: false
            onTriggered: view.holdSeat()
        }

        // D-05 refinement glue: each refined contentHeight while following
        // lands the viewport on the new TRUE bottom in the same turn. Kept as
        // a direct assignment, never seatAtBottom(): a deferred seat armed by
        // a layout refinement runs after the position request that caused the
        // refinement and drags the viewport back to the bottom — the exact
        // "scrolled up and it went back down" bounce. A seat in flight glues
        // too (even when the polish transiently cleared pinned): that is the
        // seat's promise, and holdSeat ends it.
        onContentHeightChanged: {
            // Deliberately nothing synchronous: a seat in flight owns
            // convergence (it re-asserts, repairs by index and finishes on a
            // deadline), and an insert/resize already arms one. A height
            // change with no seat (a late refinement) still needs the glue,
            // but only through the bounded, deferred path — writing contentY
            // from here turned every estimate refinement into another layout
            // pass, which refined the estimate again.
            if (pinned && !seatPending && contentHeight > height) {
                armStandingGlue()
            }
        }

        // Owner report (2026-12-02): resizing the window while pinned left
        // the viewport off the bottom. A viewport-height change moves the
        // bottom WITHOUT changing contentHeight, and a width change reflows
        // the wrapped rows. A one-shot assignment is not enough: the
        // ListView nudges contentY during refill, updatePin() reads that as
        // a departure and drops follow, and the later passes then stop
        // gluing. A resize is a momentary layout disturbance, so converge
        // through the same confirmed seat the pill uses — it suppresses the
        // transient pin clear and re-asserts the exact bottom until the
        // reflow is quiet. The wheel, scrollbar, and keyboard cancel the
        // seat, so a reader who navigates during a resize keeps their place.
        function seatForResize() {
            if ((!pinned && !seatPending) || contentHeight <= 0) {
                return
            }
            seatConfirmAfterTrim = true
            seatAtBottom()
        }
        onHeightChanged: seatForResize()
        onWidthChanged: seatForResize()

        // The flush-close seat, scheduled (deduped) once per flush and
        // taken before the next paint: rowsInserted schedules it, a
        // trim-carrying flush's rowsRemoved re-schedules the same
        // callback (callLater coalesces to ONE execution), so the seat
        // always lands on the flush's final geometry — never mid-flush,
        // never twice. Follow is decided at SCHEDULE time (flush start)
        // and re-checked at RUN time. The re-check is not a geometry
        // recompute — by the time the seat runs, trim compensation and
        // refinement have already moved the geometry — it exists for one
        // thing only: a wheel-up is user intent, and a seat armed a
        // moment earlier must never drag the viewport back down. Within
        // an uninterrupted flush both checks agree and the seat lands
        // exactly once (T-02-22). The seat assigns contentHeight
        // directly — never positionViewAtEnd, which targets the
        // layout's CACHED last-item position: stale whenever the last
        // rows sit outside the delegate window, seating short and
        // stranding the view mid-list. The pending polish can
        // overwrite the assignment on its next pass; holdSeat()
        // re-asserts until the seat stands — convergent, because the
        // polish drains and the estimate settles.
        function seatIfPinned() {
            if (pinned) {
                seatAtBottom()
            }
        }

        function seatAtBottom() {
            seatConfirmationTimer.stop()
            seatPending = true
            seatStablePasses = 0
            seatStableHeight = contentHeight
            seatStartedMs = Date.now()
            seatPassCount = 0
            // A real seat is an explicit request to follow again: it clears
            // the standing-glue mute and its pass budget.
            standingGlueMuted = false
            standingGluePasses = 0
            // The tiny-estimate regime (early init, content not yet
            // laid out) has no bottom to seat to: bottomY resolves to the
            // content origin (the top) then, which is a safe no-op instead
            // of an assignment above the origin where no delegate exists.
            contentY = bottomY
            Qt.callLater(view.holdSeat)
        }

        // The seat's convergence loop: each re-assert lands AFTER the
        // polish pass that reverted its predecessor. A confirmed seat (a
        // cross-list pill jump, or a capped trim) needs two timer-spaced
        // bottom confirmations whose contentHeight is unchanged; an ordinary
        // insert seat completes on the first standing bottom. Owner
        // amendment (2026-12-01): the loop ends on the pin re-evaluation
        // below, so a seat that FINISHED on a refined estimate still leaves
        // `pinned` true — the old path could complete with pinned false and
        // strand follow. Owner amendment (2026-12-02): the loop also
        // re-asserts the EXACT bottom, not a 2px window, and a confirmed seat
        // restarts its pass count whenever the height moves — the last
        // polish pass could otherwise land the viewport a few pixels short.
        // It also ends when a user gesture killed the ownership
        // (movementStarted or the wheel), leaving the viewport to the user.
        // Never forceLayout: forcing layout mid-refinement computes item
        // positions against a transient estimate and corrupts the item tree
        // that indexAt/itemAtIndex consult.
        function rescheduleSeat() {
            // Two same-turn passes keep the ordinary insert seat
            // frame-synchronous; after that a 16 ms timer owns the retries.
            // Without the throttle a self-perpetuating callLater chain can
            // starve the event loop (and every timer on it) indefinitely.
            seatPassCount += 1
            if (seatPassCount <= 2) {
                Qt.callLater(view.holdSeat)
            } else {
                seatConfirmationTimer.restart()
            }
        }

        function holdSeat() {
            if (!seatPending) {
                return
            }
            // Hard deadline for the WHOLE seat, independent of which branch
            // is looping. A pinned bottom computed from an estimate can be
            // unreachable (the view clamps at its real content end); the
            // seat must give up rather than re-assert forever.
            if (Date.now() - seatStartedMs > 1000) {
                seatPending = false
                seatConfirmAfterTrim = false
                seatStablePasses = 0
                seatConfirmationTimer.stop()
                updatePin()
                return
            }
            // A STALE cached last-row position is the other half of the
            // estimate problem: ListView can report a total (contentHeight
            // and originY) that no longer matches where it cached the last
            // row — e.g. after a reflow or a capped trim — so an arithmetic
            // bottom points BELOW the newest row and the viewport rests on
            // blank space. Repositioning by INDEX makes ListView remeasure
            // that row and resync the total. Only when the row is missing or
            // measurably out of step; a healthy list pays nothing, and the
            // seat deadline bounds a pathological layout.
            if (count > 0) {
                const last = itemAtIndex(count - 1)
                const fresh = last !== null
                    && Math.abs(last.y + last.height
                                - (originY + contentHeight)) <= 1
                if (!fresh && Date.now() - seatStartedMs < 1000) {
                    positionViewAtIndex(count - 1, ListView.End)
                    seatStablePasses = 0
                    seatStableHeight = contentHeight
                    rescheduleSeat()
                    return
                }
            }
            const bottom = bottomY
            if (Math.abs(bottom - contentY) > 0.01) {
                seatStablePasses = 0
                seatStableHeight = contentHeight
                const before = contentY
                contentY = bottom
                // The view clamps contentY at its REAL content end. If the
                // write did not move the viewport at all, this bottom is an
                // estimate beyond the reachable range: we are already at the
                // true end, so the seat is finished. Re-asserting here is
                // what let a single estimate overshoot spin forever.
                if (Math.abs(contentY - before) < 0.01) {
                    seatPending = false
                    seatConfirmAfterTrim = false
                    seatStablePasses = 0
                    seatConfirmationTimer.stop()
                    updatePin()
                    return
                }
                rescheduleSeat()
                return
            }
            if (seatConfirmAfterTrim) {
                if (Math.abs(contentHeight - seatStableHeight) > 0.5) {
                    seatStableHeight = contentHeight
                    seatStablePasses = 0
                } else {
                    seatStablePasses += 1
                }
                if (seatStablePasses < 2
                        && Date.now() - seatStartedMs < 250) {
                    seatConfirmationTimer.restart()
                    return
                }
            }
            seatPending = false
            seatConfirmAfterTrim = false
            seatStablePasses = 0
            // Re-evaluate against the settled geometry: the seat landed on
            // the bottom, so follow must read true even when the polish
            // had transiently cleared it during convergence.
            updatePin()
        }

        // Owner amendment (2026-12-01): a click on the flow's blank area (below
        // the last row, or between rows) drops focus to the pane too.
        TapHandler {
            acceptedButtons: Qt.LeftButton
            onSingleTapped: pane.forceActiveFocus()
        }

        // Owner amendment (2026-12-02): the wheel is now the primary input
        // path (the list no longer drags or flicks). It moves a fixed pixel
        // step synchronously — no easing, no glide — and clamps hard on the
        // exact bottom. A wheel gesture is still immediate user intent: it
        // cancels any seat a flush armed a moment earlier, so a deferred
        // seat can never drag the viewport back down after the viewer
        // scrolled away. `blocking: true` consumes the event; the Flickable
        // cannot scroll itself because `interactive` is false.
        WheelHandler {
            id: chatWheel
            blocking: true
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onWheel: (event) => {
                const pixelDelta = event.pixelDelta.y
                const dy = pixelDelta !== 0
                    ? pixelDelta
                    : (event.angleDelta.y / 120) * view.wheelStep
                if (dy === 0) {
                    return
                }
                view.cancelSeat()
                // An explicit wheel is the viewer choosing the viewport:
                // clear any standing-glue mute so landing on the bottom can
                // resume follow again.
                view.standingGlueMuted = false
                view.standingGluePasses = 0
                const bottom = view.bottomY
                const target = Math.max(view.originY,
                                        Math.min(bottom, view.contentY - dy))
                if (Math.abs(target - view.contentY) <= 0.01) {
                    return
                }
                // Drop the bottom lock before the explicit move (updatePin
                // re-arms follow if this notch lands on the exact bottom).
                view.pinned = false
                view.contentY = target
            }
        }

        delegate: Item {
            id: rowRoot

            required property string author
            required property color identityColor
            required property string displayText
            required property string timeText
            required property int rowKind
            required property string systemText
            required property int eventKind
            required property string replyAuthor
            required property string replySnippet
            // 261208-reply-emotes: the parent's text/emote runs. Every feeding
            // model supplies it (empty for a plain-text snippet).
            required property var replySegments
            required property color replyColor
            // 04-03 (SEND-04): the wire id — the reply addressability test.
            // Every model that feeds ChatView already supplies MessageIdRole
            // (ChatMessageModel and the test double), an empty id for rows
            // that did not come from the wire.
            required property string messageId
            // Phase 3 (REND-01): the frozen Phase 2 roles, passed through to
            // the delegate in lockstep with MessageDelegate's properties.
            // Qt 6 injects model roles ONLY into `required` properties. A
            // plain defaulted property silently stays [] (raw displayText),
            // and `model.role` is unavailable when required roles are in
            // scope. Every model that feeds ChatView supplies these roles.
            required property var badges
            required property var segments
            // 04-04: the moderation/identity target. Qt injects roles only
            // into `required` properties; both feeding models supply it
            // (ChatMessageModel and the test double), 0/absent for rows with
            // no wire sender id.
            required property int senderId
            // 04-05 (SEND-02 amendment): true while an optimistic send row
            // awaits its echo. Both feeding models supply the role (false for
            // every non-pending row); Qt injects roles only into `required`
            // properties, so this must be required.
            required property bool pending
            // 05-19 (MENT-01): the stored mention boolean. Qt 6 injects model
            // roles ONLY into `required` properties, so this must be required
            // or the value silently stays false. Both feeding models supply
            // it (ChatMessageModel::MentionRole; the synthetic double reports
            // false), and the delegate reads only this bit.
            required property bool mention

            // 06-04: with required properties in scope, Qt injects the row's
            // index ONLY into a declared `required property int index` on
            // this root — nested children cannot see the implicit one. The
            // index is mirrored once, here, for the focus binding.
            required property int index
            readonly property int rowIndex: index

            width: view.width
            implicitHeight: rowRoot.rowKind === 0 ? messageRow.implicitHeight
                                                  : (rowRoot.rowKind === 3
                                                         ? eventRow.implicitHeight
                                                         : systemRow.implicitHeight)

            // Owner amendment (2026-12-01): a click on a chat row drops focus
            // to the pane (clearing the composer). The row's own deeper
            // gestures — author card, reply plate, right-click menu — keep
            // precedence: their handlers are children and take the grab first.
            TapHandler {
                acceptedButtons: Qt.LeftButton
                onSingleTapped: (eventPoint) => {
                    // 261207-89x: a tap inside selectable text belongs to the
                    // TextEdit (it already took focus on press); only taps on
                    // the timestamp, author, badges or blank row area drop
                    // focus to the pane. Only MESSAGE rows have selectable
                    // TextEdits — event/system rows are plain Text — so the
                    // hidden MessageDelegate must never claim their taps.
                    if (rowRoot.rowKind === 0) {
                        const local = messageRow.mapFromItem(rowRoot,
                                                             eventPoint.position)
                        if (messageRow.containsSelectableText(local.x, local.y)) {
                            return
                        }
                    }
                    pane.forceActiveFocus()
                }
            }

            MessageDelegate {
                id: messageRow
                anchors.left: parent.left
                anchors.right: parent.right
                visible: rowRoot.rowKind === 0
                author: rowRoot.author
                identityColor: rowRoot.identityColor
                displayText: rowRoot.displayText
                timeText: rowRoot.timeText
                replyAuthor: rowRoot.replyAuthor
                replySnippet: rowRoot.replySnippet
                replySegments: rowRoot.replySegments
                replyColor: rowRoot.replyColor
                badges: rowRoot.badges
                segments: rowRoot.segments
                messageId: rowRoot.messageId
                senderId: rowRoot.senderId
                pending: rowRoot.pending
                mention: rowRoot.mention
                // 06-04: only the list's current row is a tab stop. The
                // delegate defines `rowFocusable` first; this binding is the
                // one place it is driven from.
                rowFocusable: view.currentIndex === rowRoot.rowIndex
                onAuthorActivated: function(fromKeyboard) {
                    // Defense in depth: a pending send row is never
                    // addressable, even if a caller misses the delegate gate.
                    if (rowRoot.pending) {
                        return
                    }
                    // 261208-user-window: the pointer author tap opens the
                    // detached window; the accessible U shortcut keeps the
                    // established in-pane profile card.
                    if (fromKeyboard) {
                        pane.openUserCard(rowRoot)
                    } else {
                        pane.openUserWindow(rowRoot)
                    }
                }
                // 04-05 (MODR-03): the row maps its own pointer point into the
                // pane and hands over its own values — the menu never holds an
                // index, so a trim cannot retarget it. 06-04: the row maps
                // into the CONTENT FRAME (the menu is clamped inside it).
                onContextMenuRequested: (x, y) => {
                    // 04-05 (SEND-02 amendment): a pending row has no wire id
                    // yet — nothing on it is addressable. The delegate also
                    // disables the handler; this is the belt-and-suspenders.
                    if (rowRoot.pending) {
                        return
                    }
                    const point = rowRoot.mapToItem(frameItem, Qt.point(x, y))
                    // 06-06: the invoking row is remembered solely for focus
                    // restoration if a card opens from this menu.
                    pane.focusFallback = rowRoot
                    pane.openMenu(rowRoot.messageId, rowRoot.author,
                                  rowRoot.displayText, rowRoot.senderId,
                                  point.x, point.y, rowRoot)
                }
                // 261210-wrap: a press in the blank first-line indent strip
                // (the body now spans the full row width) is a row click, not
                // a text click — it clears focus to the pane.
                onRowBackgroundTapped: pane.forceActiveFocus()
                // The re-emit carries the row's OWN id and verbatim text;
                // elision is the composer strip's job, not the row's.
                onReplyRequested: {
                    if (rowRoot.pending) {
                        return
                    }
                    pane.replyRequested(rowRoot.messageId, rowRoot.author,
                                        rowRoot.displayText)
                }
                onNavigateUp: view.moveCurrentRow(-1)
                onNavigateDown: view.moveCurrentRow(1)
                // 261208-emote-hover: emote hover is resolved at pane level;
                // the row only reports its anchor, name and opaque key.
                onEmoteHoverStarted: (anchor, name, emoteKey) =>
                    pane.showEmoteTooltip(anchor, name, emoteKey)
                onEmoteHoverEnded: (anchor) => pane.hideEmoteTooltip(anchor)
                // 261208-badge-preview: the enlarged badge card is pane-level
                // too; badges stay display-only (no click target).
                onBadgeHoverStarted: (anchor, text, imageUrl) =>
                    pane.showBadgePreview(anchor, text, imageUrl)
                onBadgeHoverEnded: (anchor) => pane.hideBadgePreview(anchor)
            }

            // Kick event rows (02-02): rowKind 3 — subscriptions, gifted
            // subs, hosts/raids render as tinted full-width rows.
            EventRow {
                id: eventRow
                anchors.left: parent.left
                anchors.right: parent.right
                visible: rowRoot.rowKind === 3
                actor: rowRoot.author
                identityColor: rowRoot.identityColor
                displayText: rowRoot.displayText
                timeText: rowRoot.timeText
                eventKind: rowRoot.eventKind
            }

            SystemRow {
                id: systemRow
                anchors.left: parent.left
                anchors.right: parent.right
                visible: rowRoot.rowKind !== 0 && rowRoot.rowKind !== 3
                systemText: rowRoot.systemText
                muted: rowRoot.rowKind === 2
                hint: rowRoot.rowKind === 2
            }
        }
    }

    // --- scroll anchoring (02-05, RESEARCH Pattern 7) ----------------------
    // Qt does not reposition the remaining items after a front removal
    // (the documented positionViewAtIndex caveat), so a capped trim must
    // be compensated: capture the visible anchor's id and its offset
    // inside the viewport BEFORE the removal, then re-seat the same
    // anchor at the same offset after it — coarse positionViewAtIndex,
    // then an explicit residual-offset correction. Never contentY
    // arithmetic over the removed rows' estimated height (the D2-19
    // reconciliation: mechanism revised to anchor-plus-offset; the
    // visible-pixel requirement is unchanged).
    function captureScrollAnchor(firstStableId) {
        const row = view.indexAt(0, view.contentY + 1)
        if (row < 0) {
            return null
        }
        const item = view.itemAtIndex(row)
        // The offset can be negative: the anchor's top may already sit
        // above the viewport cut when the view rests mid-item.
        // firstStableId (rowsTrimmed's second argument) rides along as
        // the fallback anchor for when this row itself is evicted.
        return { id: view.model.idAt(row),
                 offset: item ? item.y - view.contentY : 0,
                 firstStableId: firstStableId === undefined ? "" : firstStableId }
    }

    function restoreScrollAnchor(anchor) {
        if (!anchor || !view.model) {
            return
        }
        let row = view.model.indexOfId(anchor.id)
        if (row >= 0) {
            view.positionViewAtIndex(row, ListView.Beginning)
            view.contentY -= anchor.offset
            return
        }
        // The captured row was itself evicted: seat the trim signal's
        // firstStableId — the oldest survivor — at the viewport top. The
        // recorded offset belongs to a row that no longer exists; the
        // top of the surviving content is the honest seat.
        if (anchor.firstStableId !== undefined && anchor.firstStableId !== "") {
            row = view.model.indexOfId(anchor.firstStableId)
            if (row >= 0) {
                view.positionViewAtIndex(row, ListView.Beginning)
            }
        }
    }

    // The removal half of a trim, taken once per flush after the whole
    // synchronous mutation (callLater coalesces and executes before the
    // next paint — the restore always lands on post-removal geometry,
    // and no frame ever renders the uncorrected shift).
    function applyTrimRestore() {
        if (trimAnchor !== null) {
            restoreScrollAnchor(trimAnchor)
            trimAnchor = null
        }
    }

    // --- the flush contract, wired (02-05 Task 3) --------------------------
    // One Connections on the owning tab's model drives every viewport
    // decision from the flush's own signals: the pinned seat, the pill
    // accrual, and the trim capture/restore pair. flushPending emits
    // exactly one rowsInserted per flush, so the seat runs exactly once
    // per flush — never per row, never from onCountChanged (T-02-22).
    // Unpinned inserts need no code: rows land below the viewport and Qt
    // leaves contentY alone.
    Connections {
        target: view.model

        function onRowsInserted(parentIndex, first, last) {
            if (view.pinned) {
                // Re-check follow at RUN time. A wheel-up between this flush
                // and the deferred seat is user intent, and a seat scheduled a
                // moment earlier must never drag the viewport back down.
                // seatIfPinned is a named reference, so callLater still
                // coalesces multiple schedules into one execution.
                Qt.callLater(view.seatIfPinned)
            }
        }

        function onContentRowsInserted(liveContentRows) {
            // The same counter signal that feeds the tab badge accrues
            // the pill (T-02-23), regardless of window focus — scroll
            // state is orthogonal to the badge's focus rule by design.
            if (!view.pinned) {
                pane.newMessageCount += liveContentRows
            }
        }

        function onRowsTrimmed(removed, firstStableId) {
            // The pre-removal window: capture against geometry that
            // still exists. firstStableId travels inside the anchor as
            // the eviction fallback. Latch the follow decision before
            // synchronous removal can transiently move contentY.
            pane.followSeatAfterTrim = view.pinned
            if (!view.pinned) {
                pane.trimAnchor = captureScrollAnchor(firstStableId)
            }
        }

        function onRowsRemoved(parentIndex, first, last) {
            // trimAnchor is non-null ONLY between rowsTrimmed and this
            // signal inside one flush — a hint-row removal takes the
            // null path and never disturbs an unpinned viewport.
            if (pane.trimAnchor !== null) {
                Qt.callLater(pane.applyTrimRestore)
            } else if (pane.followSeatAfterTrim || view.pinned) {
                // A non-trim removal while pinned (the transient hint
                // row), or a capped trim that began pinned: re-seat at
                // the bottom once, deduped with any seat the same flush
                // already scheduled. The latched decision survives a
                // transient unpin during synchronous removal.
                if (pane.followSeatAfterTrim) {
                    view.seatConfirmAfterTrim = true
                }
                Qt.callLater(view.seatAtBottom)
            }
            pane.followSeatAfterTrim = false
        }

        function onModelReset() {
            // A cleared model (reconnect reset) starts fresh: pinned at
            // the bottom, pill empty — no stale anchor or count survives
            // into the new connection.
            pane.newMessageCount = 0
            pane.trimAnchor = null
            pane.followSeatAfterTrim = false
            view.seatConfirmAfterTrim = false
            view.pinned = true
            Qt.callLater(view.seatAtBottom)
        }
    }

    // --- the anchor pill (02-05 Task 3, REND-05) ---------------------------
    // Sibling overlay, never a list child: bottom-center of the content
    // frame, 8px above its bottom edge. Follow state decides whether the
    // action exists; unread count only supplies supplemental copy. The
    // click jumps to the bottom, clears, and re-pins. The scroll-back rule
    // in updatePin clears identically.
    AnchorPill {
        id: anchorPillItem
        objectName: "anchorPill"
        count: pane.newMessageCount
        visible: pane.overlay === "live" && !view.pinned
        anchors.horizontalCenter: frameItem.horizontalCenter
        anchors.bottom: frameItem.bottom
        anchors.bottomMargin: Theme.spacing.sm

        onClicked: {
            // Jump, clear, re-pin — the pill's single action. Setting
            // pinned first keeps updatePin's transition guard silent
            // (the explicit clear here is the whole reset), and the
            // confirmed seat arms the refinement glue so the jump LANDS
            // on the true bottom, not the estimate it was computed
            // against. The confirmation is what stops a late polish pass
            // from leaving the viewport a few pixels short.
            view.pinned = true
            view.seatConfirmAfterTrim = true
            view.seatAtBottom()
            pane.newMessageCount = 0
        }
    }

    // 261208-user-window: the lazy template the pane instantiates per sender.
    // Declared beside the card it complements; the window is top-level and
    // carries its own OS chrome.
    Component {
        id: userWindowComponent
        UserWindow {}
    }

    // --- the user card (04-04) ---------------------------------------------
    // A SIBLING of the list inside the pane (the anchor-pill precedent), never
    // a ListView child: it is positioned over the clicked row and owns no row
    // index. Populated per open by openUserCard.
    UserCard {
        id: userCard
        // 06-06 (§7.8): bound 8px inside the pane on both edges; the card
        // scrolls internally when its content exceeds this.
        maxHeight: Math.max(0, pane.contentFrame.height - Theme.spacing.md)
        // The tri-state gate (04-04): only a POSITIVELY known non-moderator
        // hides the moderation affordances. Unknown keeps them visible and
        // leaves the server's 403 as the authority (fail-open by design). The
        // menu binds the SAME pane property, so the two surfaces can never
        // disagree about the role (04-05).
        modActionsVisible: pane.modActionsVisible
        // 05-07 (D5-19): the Moderation default timeout seeds each newly opened
        // card, with the Phase 6 default as the out-of-shell fallback.
        defaultTimeoutMinutes: typeof appSettings !== "undefined" && appSettings !== null
                               ? appSettings.defaultTimeoutMinutes : 10
        // Every action forwards to the source verb with the card's OWN sender
        // id — a cross-target action is structurally impossible (T-04-28).
        onDeleteRequested: function(messageId) {
            if (pane.source) {
                pane.initiatingDeleteOwner = "card"
                pane.source.deleteMessage(messageId)
            }
        }
        onBanRequested: function(minutes) {
            if (pane.source) {
                pane.initiatingCardModeration = true
                pane.source.banUser(userCard.senderId, minutes, "")
                Qt.callLater(function() { pane.initiatingCardModeration = false })
            }
        }
        onUnbanRequested: {
            if (pane.source) {
                pane.initiatingCardModeration = true
                pane.source.unbanUser(userCard.senderId)
                Qt.callLater(function() { pane.initiatingCardModeration = false })
            }
        }
    }

    // --- the message context menu (04-05, MODR-03) -------------------------
    // A SIBLING of the list inside the pane (the anchor-pill precedent), never
    // a ListView child: it is handed ONE row's data when it opens and holds no
    // row index, so a trim between open and click cannot retarget an action
    // (T-04-30). Opening issues nothing at all (T-04-31).
    MessageContextMenu {
        id: messageMenu
        // Pane facts, not row facts: bound once, never passed.
        slug: pane.slug
        modActionsVisible: pane.modActionsVisible

        // Every effect runs through a path this pane already had.
        onCopyTextRequested: pane.copyToClipboard(messageMenu.displayText)
        // Copy message id: only ever the row's own wire id (the row is enabled
        // only when that id exists, so this guard is a second belt).
        onCopyIdRequested: {
            if (messageMenu.messageId.length > 0) {
                pane.copyToClipboard(messageMenu.messageId)
            }
        }
        // Copy channel link: the pane's one public channel-page URL.
        onCopyChannelLinkRequested: pane.copyToClipboard(pane.channelLinkUrl)
        // Open profile: the same card path as the author click, for the menu's
        // captured sender id. No badges are on hand (the menu holds no row), so
        // the card opens with the identity it can fetch and the row list.
        onOpenProfileRequested: {
            if (messageMenu.senderId > 0) {
                pane.openUserCardFor(messageMenu.senderId, messageMenu.author,
                                     [], messageMenu.x - frameItem.x,
                                     messageMenu.y - frameItem.y, false,
                                     pane.focusFallback)
            }
        }
        onReplyRequested: pane.replyRequested(messageMenu.messageId,
                                             messageMenu.author,
                                             messageMenu.displayText)
        // Delete targets ONLY the opened row's captured id, and only when the
        // row was addressable (the row is disabled otherwise).
        onDeleteRequested: {
            if (pane.source && messageMenu.messageId.length > 0
                    && pane.contextMenuDeleteRequestId.length === 0) {
                pane.initiatingDeleteOwner = "context-menu"
                pane.source.deleteMessage(messageMenu.messageId)
            }
        }
        // Timeout…/Ban… open the card's moderation surface; they issue no
        // moderation call of their own (T-04-31).
        onTimeoutRequested: {
            if (messageMenu.senderId > 0) {
                pane.openUserCardFor(messageMenu.senderId, messageMenu.author,
                                     [], messageMenu.x - frameItem.x,
                                     messageMenu.y - frameItem.y, true,
                                     pane.focusFallback)
            }
        }
        onBanRequested: {
            if (messageMenu.senderId > 0) {
                pane.openUserCardFor(messageMenu.senderId, messageMenu.author,
                                     [], messageMenu.x - frameItem.x,
                                     messageMenu.y - frameItem.y, true,
                                     pane.focusFallback)
            }
        }
    }

    // --- the context-menu delete outcome (04-07, G-04-12) ----------------
    // A pane-owned notice, not a row and not card state: it remains visible
    // when the menu/card close. Pending has no timeout; final outcomes clear
    // after a bounded dwell. No animation is introduced.
    Timer {
        id: deleteNoticeTimer
        interval: 3000
        repeat: false
        onTriggered: {
            if (pane.deleteNoticeKind !== "pending") {
                pane.clearDeleteNotice()
            }
        }
    }

    Rectangle {
        id: deleteNoticeSurface
        objectName: "deleteNoticeSurface"
        z: 100
        width: Math.max(0, Math.min(Theme.notice.maxWidth,
                                    frameItem.width - 2 * Theme.spacing.md))
        height: deleteNoticeItem.implicitHeight + 2 * Theme.spacing.sm
        anchors.horizontalCenter: frameItem.horizontalCenter
        anchors.bottom: frameItem.bottom
        anchors.bottomMargin: Theme.spacing.sm
        visible: pane.overlay === "live" && pane.deleteNoticeText.length > 0
        radius: Theme.radius.panel
        color: Theme.bg.elevated
        border.width: Theme.geometry.hairline
        border.color: Theme.border.strong

        Text {
            id: deleteNoticeItem
            objectName: "deleteNotice"
            x: Theme.spacing.md
            y: Theme.spacing.sm
            width: parent.width - 2 * Theme.spacing.md
            visible: parent.visible
            text: pane.deleteNoticeText
            color: pane.deleteNoticeKind === "failure" ? Theme.destructive
                 : (pane.deleteNoticeKind === "success" ? Theme.accent
                                                        : Theme.text.muted)
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
            Accessible.name: "Message deletion outcome"
        }
    }

    // --- the per-tab connecting placeholder (D-15) -------------------------
    component ConnectingState: ColumnLayout {
        objectName: "connectingState"
        spacing: Theme.spacing.sm

        // 06-04 (UI-SPEC §7.5/§9.1): a 24px accent spinner with the accessible
        // name "Connecting"; the copy beside it is not duplicated into it.
        BusyIndicator {
            objectName: "connectingSpinner"
            Layout.alignment: Qt.AlignHCenter
            implicitWidth: Theme.spacing.lg
            implicitHeight: Theme.spacing.lg
            palette.accent: Theme.accent
            running: pane.overlay === "connecting"
            Accessible.role: Accessible.ProgressBar
            Accessible.name: "Connecting"
        }

        Text {
            Layout.alignment: Qt.AlignHCenter
            Layout.maximumWidth: Math.max(0, pane.contentWidth - 2 * Theme.spacing.lg)
            horizontalAlignment: Text.AlignHCenter
            text: "Connecting to " + pane.slug + "…"
            color: Theme.text.secondary
            textFormat: Text.PlainText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
            font.weight: Theme.font.bodyWeight
        }
    }

    // --- the per-tab failure panel (Phase 1 copy verbatim) -----------------
    // 06-04: max 312px wide, 16px padding, 2px radius on `bg.elevated`, and
    // the content scrolls inside the panel through the shared overlay skin.
    // The panel height is min(content + 32, frame height - 32), so at the
    // 360×520 minimum nothing clips and the inner viewport is height - 32.
    component FailurePanel: Rectangle {
        id: failurePanelRoot
        objectName: "failurePanel"
        anchors.centerIn: parent
        width: Math.min(Theme.failurePanel.maxWidth, pane.contentWidth)
        height: Math.min(failureColumn.implicitHeight + 2 * Theme.spacing.md,
                         Math.max(0, pane.contentHeight - 2 * Theme.spacing.md))
        radius: Theme.radius.panel
        color: Theme.bg.elevated
        border.width: Theme.geometry.hairline
        border.color: Theme.border.subtle

        ScrollView {
            id: failureScroll
            objectName: "failureScrollView"
            anchors.fill: parent
            anchors.margins: Theme.spacing.md
            clip: true
            contentWidth: availableWidth

            ScrollBar.vertical: OverlayScrollBar {
                id: failureScrollBar
                objectName: "failureScrollBar"
            }

            ColumnLayout {
                id: failureColumn
                width: failureScroll.availableWidth
                spacing: Theme.spacing.sm

                Text {
                    Layout.fillWidth: true
                    text: pane.failureReason === "notfound"
                          ? "No channel named " + pane.slug
                          : "Couldn't open " + pane.slug
                    color: Theme.text.primary
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.headingSize
                    font.weight: Theme.font.headingWeight
                }

                Text {
                    Layout.fillWidth: true
                    text: pane.failureReason === "notfound"
                          ? "Check the spelling and try again."
                          : pane.failureReason === "blocked"
                          ? "Kick's name lookup isn't answering Whisper right now. You can still connect with the channel's chatroom ID."
                          : "Whisper couldn't reach Kick's chat servers. Try again in a moment."
                    color: Theme.text.secondary
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    font.family: Theme.font.family
                    font.pixelSize: Theme.font.bodySize
                    font.weight: Theme.font.bodyWeight
                    lineHeight: Theme.font.bodyProportionalLineHeight
                    lineHeightMode: Text.ProportionalHeight
                }

                // --- chatroom-ID section: blocked variant only ---------
                ColumnLayout {
                    visible: pane.failureReason === "blocked"
                    Layout.fillWidth: true
                    spacing: Theme.spacing.xs

                    Text {
                        text: "Chatroom ID"
                        color: Theme.text.secondary
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    TextField {
                        id: chatroomIdField
                        objectName: "chatroomIdField"
                        Layout.fillWidth: true
                        implicitHeight: Theme.field.height
                        placeholderText: "e.g. 324861"
                        color: Theme.text.primary
                        placeholderTextColor: Theme.text.muted
                        font.family: Theme.font.monoFamily
                        font.pixelSize: Theme.font.monoSize
                        selectByMouse: true
                        validator: IntValidator {
                            bottom: 1
                        }
                        background: Rectangle {
                            radius: Theme.radius.control
                            color: Theme.bg.field
                            border.width: (chatroomIdField.activeFocus
                                           || pane.idFieldError)
                                          ? Theme.geometry.focusRing
                                          : Theme.geometry.hairline
                            border.color: pane.idFieldError ? Theme.destructive
                                        : chatroomIdField.activeFocus ? Theme.accent
                                                                      : Theme.border.control
                        }
                        onTextChanged: pane.idFieldError = false
                    }

                    Text {
                        visible: pane.idFieldError
                        Layout.fillWidth: true
                        text: "That chatroom ID didn't connect — check the number and try again."
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.labelSize
                        font.weight: Theme.font.labelWeight
                    }

                    // D-11 hint — the copy is owned by the source's layer
                    // (the source builds it inside kick/, so no endpoint
                    // string lives in QML; the standing isolation rule). The
                    // mock returns none — the row hides in mock runs.
                    Text {
                        Layout.fillWidth: true
                        visible: text !== ""
                        text: pane.source ? pane.source.manualIdDevtoolsHint(pane.slug)
                                         : ""
                        color: Theme.text.secondary
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                        font.family: Theme.font.monoFamily
                        font.pixelSize: Theme.font.labelSize
                    }

                    Button {
                        id: openByIdButton
                        objectName: "openByIdButton"
                        Layout.fillWidth: true
                        Layout.topMargin: Theme.spacing.xs
                        implicitHeight: Theme.field.height
                        // WR-05: IntValidator accepts "0" as Intermediate,
                        // so the enable condition must reject it itself —
                        // parseInt gives NaN for empty/garbage (>= 1 is
                        // false) and 0 for "0" (also false).
                        enabled: parseInt(chatroomIdField.text) >= 1
                                 && !pane.manualIdInFlight && !pane.idFieldError
                        text: "Open Channel"
                        onClicked: {
                            pane.manualIdInFlight = true
                            pane.idFieldError = false
                            pane.source.openChatroomId(parseInt(chatroomIdField.text))
                        }
                        background: Rectangle {
                            radius: Theme.radius.control
                            color: openByIdButton.enabled ? Theme.accent
                                                          : Theme.bg.elevatedHover
                        }
                        contentItem: Text {
                            text: openByIdButton.text
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            color: openByIdButton.enabled ? Theme.accentForeground
                                                          : Theme.text.muted
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.bodySize
                            font.weight: Theme.font.headingWeight
                        }
                    }

                    Button {
                        id: tryAgainBlockedButton
                        objectName: "tryAgainBlockedButton"
                        Layout.fillWidth: true
                        implicitHeight: Theme.field.height
                        text: "Try again"
                        onClicked: pane.tryAgain()
                        background: Rectangle {
                            radius: Theme.radius.control
                            color: tryAgainBlocked.hovered ? Theme.bg.elevatedHover
                                                           : Theme.transparent
                            border.width: Theme.geometry.hairline
                            border.color: Theme.border.control
                        }
                        contentItem: Text {
                            text: tryAgainBlockedButton.text
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                            color: Theme.text.primary
                            font.family: Theme.font.family
                            font.pixelSize: Theme.font.bodySize
                            font.weight: Theme.font.bodyWeight
                        }
                        HoverHandler {
                            id: tryAgainBlocked
                        }
                    }
                }

                Button {
                    id: tryAgainPlainButton
                    objectName: "tryAgainPlainButton"
                    visible: pane.failureReason !== "blocked"
                    Layout.alignment: Qt.AlignRight
                    implicitHeight: Theme.field.height
                    text: "Try again"
                    onClicked: pane.tryAgain()
                    background: Rectangle {
                        radius: Theme.radius.control
                        color: tryAgainPlain.hovered ? Theme.bg.elevatedHover
                                                     : Theme.transparent
                        border.width: Theme.geometry.hairline
                        border.color: Theme.border.control
                    }
                    contentItem: Text {
                        text: tryAgainPlainButton.text
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        color: Theme.text.primary
                        font.family: Theme.font.family
                        font.pixelSize: Theme.font.bodySize
                        font.weight: Theme.font.bodyWeight
                    }
                    HoverHandler {
                        id: tryAgainPlain
                    }
                }
            }
        }
    }

    ConnectingState {
        id: connectingStateItem
        anchors.centerIn: frameItem
        visible: pane.overlay === "connecting"
    }

    FailurePanel {
        id: failurePanelItem
        visible: pane.overlay === "failure"
    }
}
