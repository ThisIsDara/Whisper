import QtQuick
import QtQuick.Controls
import "Theme"

// Plan 01's proven chrome, extracted without behavioral changes. The component
// owns presentation and emits intents only; Main performs native window effects.
Rectangle {
    id: chrome
    objectName: "windowChrome"

    property bool settingsActive: false

    // Plan 03: the canonical controls and their explicit hover sources are
    // exposed so Main can own the AppToolTips under the root contentItem.
    // No owner reads `anchorItem.hovered` or an implicit ToolButton.hovered.
    readonly property Item exitButton: exitControl
    readonly property Item minimizeButton: minimizeControl
    property alias settingsButton: settingsControl
    readonly property HoverHandler exitHover: exitControl.hoverSource
    readonly property HoverHandler minimizeHover: minimizeControl.hoverSource
    readonly property HoverHandler settingsHover: settingsControl.hoverSource

    signal exitRequested()
    signal minimizeRequested()
    signal settingsRequested()
    signal dragStarted()
    signal maximizeToggleRequested()

    height: Theme.geometry.chromeHeight
    color: Theme.bg.chrome
    radius: Theme.radius.chrome

    component ChromeButton: ToolButton {
        id: control
        property string glyph
        property string helpText
        property string helpDescription
        property string hoverObjectName
        property bool selected: false
        readonly property HoverHandler hoverSource: hoverSourceHandler

        implicitWidth: Theme.windowControl.size
        implicitHeight: Theme.windowControl.size
        activeFocusOnTab: true
        focusPolicy: Qt.StrongFocus

        Accessible.role: Accessible.Button
        Accessible.name: helpText
        Accessible.description: helpDescription

        contentItem: Text {
            text: control.glyph
            color: control.selected ? Theme.accent
                   : control.hovered || control.pressed ? Theme.text.primary
                                                        : Theme.text.secondary
            font.family: Theme.font.family
            font.pixelSize: Theme.font.bodySize
            font.weight: Theme.font.labelWeight
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }

        background: Rectangle {
            radius: Theme.radius.control
            color: control.selected || control.pressed ? Theme.bg.selected
                   : control.hovered ? Theme.bg.elevatedHover
                                     : Theme.transparent
            border.width: control.activeFocus ? Theme.geometry.focusRing : 0
            border.color: control.activeFocus ? Theme.accent : Theme.transparent
        }

        Rectangle {
            anchors.bottom: parent.bottom
            anchors.horizontalCenter: parent.horizontalCenter
            width: Theme.windowControl.size - 2 * Theme.spacing.xs
            height: Theme.geometry.focusRing
            radius: Theme.radius.square
            color: Theme.accent
            visible: control.selected
        }

        HoverHandler {
            id: hoverSourceHandler
            objectName: control.hoverObjectName
        }
    }

    // Window controls live at the top-right (owner amendment 2026-12-02). The
    // order reads left-to-right as settings, minimize, close, so close keeps
    // the Windows-conventional far corner.
    Row {
        id: controlsRow
        anchors.right: parent.right
        anchors.rightMargin: Theme.spacing.md
        y: (Theme.geometry.chromeHeight - Theme.windowControl.size) / 2
        spacing: Theme.spacing.xs
        z: 1

        ChromeButton {
            id: settingsControl
            objectName: "settingsButton"
            glyph: "⚙"
            helpText: "Settings"
            helpDescription: settingsControl.pressed ? "Settings pressed"
                             : settingsActive ? "Settings window open"
                                              : "Opens Settings in its own window"
            hoverObjectName: "settingsHover"
            selected: chrome.settingsActive
            onClicked: chrome.settingsRequested()
        }

        ChromeButton {
            id: minimizeControl
            objectName: "minimizeButton"
            glyph: "−"
            helpText: "Minimize"
            helpDescription: "Minimize window"
            hoverObjectName: "minimizeHover"
            onClicked: chrome.minimizeRequested()
        }

        ChromeButton {
            id: exitControl
            objectName: "exitButton"
            glyph: "✕"
            helpText: "Exit Whisper"
            helpDescription: "Exit Whisper"
            hoverObjectName: "exitHover"
            onClicked: chrome.exitRequested()
        }
    }

    // Sibling, never parent, of the three controls. It spans the left side up
    // to the controls; the divider and brand label are non-interactive drag
    // content.
    MouseArea {
        id: dragRegion
        objectName: "windowDragRegion"
        x: 0
        y: 0
        width: Math.max(0, controlsRow.x - Theme.spacing.md)
        height: chrome.height
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.ArrowCursor

        property real pressX: 0
        property real pressY: 0
        property bool dragCommitted: false
        property bool doubleClickPending: false

        function resetGesture() {
            pressX = 0
            pressY = 0
            dragCommitted = false
            doubleClickPending = false
        }

        Text {
            x: Theme.spacing.md
            anchors.verticalCenter: parent.verticalCenter
            text: "Whisper"
            color: Theme.text.secondary
            textFormat: Text.PlainText
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
        }

        Rectangle {
            x: parent.width - Theme.geometry.hairline
            anchors.verticalCenter: parent.verticalCenter
            width: Theme.geometry.hairline
            height: Theme.windowControl.size - 2 * Theme.spacing.xs
            color: Theme.border.subtle
        }

        onPressed: function(mouse) {
            if (mouse.button !== Qt.LeftButton) {
                return
            }
            pressX = mouse.x
            pressY = mouse.y
            dragCommitted = false
            doubleClickPending = false
        }

        onPositionChanged: function(mouse) {
            // Qt 6's QQuickMouseEvent has no `pressed` (it is `undefined`,
            // which made this test's whole branch unreachable — the title bar
            // could not be dragged at all). The held-button mask is the
            // supported signal.
            if (!(mouse.buttons & Qt.LeftButton) || dragCommitted) {
                return
            }
            if (Math.hypot(mouse.x - pressX, mouse.y - pressY)
                    >= Theme.spacing.xs) {
                dragCommitted = true
                doubleClickPending = false
                chrome.dragStarted()
            }
        }

        onDoubleClicked: function(mouse) {
            if (mouse.button !== Qt.LeftButton) {
                return
            }
            doubleClickPending = true
            // Rejecting the composed event keeps the second press/release
            // visible so maximize can be deferred until release.
            mouse.accepted = false
        }

        onReleased: function(mouse) {
            const moved = Math.hypot(mouse.x - pressX, mouse.y - pressY)
                          >= Theme.spacing.xs
            if (mouse.button === Qt.LeftButton && doubleClickPending
                    && !dragCommitted && !moved) {
                chrome.maximizeToggleRequested()
            }
            resetGesture()
        }

        onCanceled: resetGesture()
    }
}
