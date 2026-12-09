import QtQuick
import QtQuick.Controls
import "Theme"

// The shell's identity affordance. Three truthful states, each driven ONLY by
// the bound auth object's properties — never by Component.onCompleted — so a
// state flip repaints immediately:
//   * signed out, not pending  -> "Sign in" (click calls beginLogin)
//   * auth.loginInFlight       -> "Waiting for browser…" (click calls cancelLogin)
//   * auth.signedIn            -> the account name (click opens a Sign out menu)
//
// Plan 06-09: the control is 64–128px wide and exactly 32px tall in every
// state. The error is a 24px overlay below the button, so a long failure can
// never widen the tab cluster or change the root's layout height.
Item {
    id: control
    objectName: "authButton"

    // The controller in the app (root-context property `authController`) or a
    // QtObject fake in the QML suite. Null-safe on every binding below.
    property var auth: null

    readonly property bool pending: auth ? auth.loginInFlight : false
    readonly property bool active: auth ? auth.signedIn : false
    readonly property string accountName: auth ? (auth.displayName || "") : ""
    readonly property string errorCopy: auth ? (auth.authError || "") : ""

    // Approved §7.11/§6.5 clamp: 64px minimum, 128px maximum, 32px high.
    readonly property int minimumAuthWidth: 64
    readonly property int maximumAuthWidth: 128

    readonly property string labelCopy: pending ? "Waiting for browser…"
                                       : active ? accountName
                                       : "Sign in"
    readonly property string tooltipCopy: pending ? "Cancel sign-in"
                                        : active ? ("Signed in as " + accountName)
                                        : "Sign in with Kick"

    // Exposed for the QML suite: the rendered label, the error overlay's state
    // and text, the popup's open state and the Sign out row it can activate.
    readonly property alias labelText: label.text
    readonly property alias errorText: errorLabel.text
    readonly property alias errorShown: errorPopup.visible
    readonly property alias popupOpenState: menuPopup.visible
    readonly property alias signOutControl: signOutRow

    // Test-only seams (Popups are not Items, so a children walk cannot reach
    // them). The suite asserts geometry, style and tooltip owner bindings.
    readonly property alias authControl: button
    readonly property alias authHoverHandler: authHover
    readonly property QtObject authTooltip: authTooltipPopup
    readonly property QtObject authMenu: menuPopup
    readonly property QtObject authErrorOverlay: errorPopup
    readonly property QtObject authErrorOverlayRule: errorRule

    // Behavior-neutral shell navigation seam: opening Settings closes this
    // transient without signing out or changing any auth state.
    function closeMenu() {
        menuPopup.close()
    }

    TextMetrics {
        id: labelMetrics
        font.family: Theme.font.family
        font.pixelSize: Theme.font.labelSize
        font.weight: Theme.font.labelWeight
        text: control.labelCopy
    }

    TextMetrics {
        id: errorMetrics
        font.family: Theme.font.family
        font.pixelSize: Theme.font.labelSize
        font.weight: Theme.font.labelWeight
        text: control.errorCopy
    }

    // The root never grows for the error — the overlay is a Popup.
    implicitWidth: Math.max(control.minimumAuthWidth,
                            Math.min(control.maximumAuthWidth,
                                     labelMetrics.advanceWidth
                                     + 2 * Theme.spacing.sm))
    implicitHeight: Theme.tab.height

    ToolButton {
        id: button
        objectName: "authControl"
        anchors.fill: parent

        Accessible.name: control.pending ? "Cancel sign-in"
                           : control.active ? (control.accountName + " account")
                           : "Sign in"
        // The full failure copy stays reachable even when the 24px overlay
        // elides it visually.
        Accessible.description: control.errorCopy

        HoverHandler {
            id: authHover
            objectName: "authHover"
        }

        contentItem: Text {
            id: label
            width: button.width - 2 * Theme.spacing.sm
            text: control.labelCopy
            elide: Text.ElideRight
            color: button.hovered || button.activeFocus ? Theme.text.primary
                                                        : Theme.text.secondary
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }

        background: Rectangle {
            radius: Theme.radius.control
            color: button.hovered ? Theme.bg.elevatedHover : Theme.transparent
            border.width: button.activeFocus ? Theme.geometry.focusRing : 0
            border.color: Theme.accent
        }

        onClicked: {
            if (!control.auth) {
                return
            }
            if (control.pending) {
                control.auth.cancelLogin()
            } else if (control.active) {
                menuPopup.open()
            } else {
                control.auth.beginLogin()
            }
        }
    }

    // The one Phase 6 tooltip owner (§7.17). Explicit handler input only —
    // the owner never reads `anchorItem.hovered`.
    AppToolTip {
        id: authTooltipPopup
        objectName: "authTooltip"
        anchorItem: button
        isHovered: authHover.hovered
        text: control.tooltipCopy
    }

    // The auth error is an OVERLAY, never part of layout: 24px high, right-
    // aligned under the button, at most 280px wide. `bg.raised`, a 1px strong
    // edge and a 2px destructive left rule carry the failure signal while the
    // copy stays 12px secondary.
    Popup {
        id: errorPopup
        objectName: "authErrorOverlay"
        parent: control
        x: control.width - width
        y: control.height
        width: Math.min(Theme.popover.width,
                        errorMetrics.advanceWidth
                        + 2 * Theme.spacing.sm + Theme.geometry.focusRing)
        height: Theme.control.height
        padding: 0
        focus: false
        modal: false
        dim: false
        closePolicy: Popup.NoAutoClose
        visible: control.errorCopy.length > 0

        background: Rectangle {
            color: Theme.bg.raised
            border.width: Theme.geometry.hairline
            border.color: Theme.border.strong

            Rectangle {
                id: errorRule
                objectName: "authErrorRule"
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: Theme.geometry.focusRing
                color: Theme.destructive
            }
        }

        contentItem: Text {
            id: errorLabel
            objectName: "authErrorText"
            text: control.errorCopy
            leftPadding: Theme.spacing.sm + Theme.geometry.focusRing
            rightPadding: Theme.spacing.sm
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            color: Theme.text.secondary
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
        }
    }

    // Signed-in menu: exactly 160×32 with 4px padding and one 24px row.
    Popup {
        id: menuPopup
        objectName: "authMenu"
        parent: control
        width: Theme.menu.authWidth
        height: Theme.spacing.xl
        padding: Theme.spacing.xs
        x: control.width - width
        y: control.height
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        // The menu holds one action; opening it moves focus onto that row so
        // Return triggers it and Escape dismisses it.
        focus: true
        onOpened: signOutRow.forceActiveFocus()
        onClosed: control.forceActiveFocus()

        background: Rectangle {
            radius: Theme.radius.square
            color: Theme.menu.fill
            border.width: Theme.geometry.hairline
            border.color: Theme.border.strong
        }

        contentItem: ToolButton {
            id: signOutRow
            objectName: "signOutRow"
            implicitHeight: Theme.control.height
            text: "Sign out"
            activeFocusOnTab: true

            background: Rectangle {
                radius: Theme.radius.square
                color: signOutRow.hovered ? Theme.menu.hoverFill : Theme.transparent
                border.width: signOutRow.activeFocus ? Theme.geometry.focusRing : 0
                border.color: Theme.accent
            }

            contentItem: Text {
                text: signOutRow.text
                color: Theme.text.primary
                font.family: Theme.font.family
                font.pixelSize: Theme.menu.fontSize
                font.weight: Theme.font.labelWeight
                horizontalAlignment: Text.AlignLeft
                verticalAlignment: Text.AlignVCenter
            }

            onClicked: {
                if (control.auth) {
                    control.auth.signOut()
                }
                menuPopup.close()
            }
        }
    }
}
