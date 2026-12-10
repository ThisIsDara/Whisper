import QtQuick
import QtQuick.Controls
import "Theme"

// Owner amendment (2026-12-02): Settings is its own top-level window, not a
// page swapped into the main shell. The chat stays visible and usable behind
// it. This window owns only presentation: the page writes through the same
// `appSettings` facade as before, and Main keeps the shared raw-frame
// transaction.
Window {
    id: settingsWindow
    objectName: "settingsWindow"

    flags: Qt.Window | Qt.FramelessWindowHint
    // A completely standalone surface: declared inside Main so the page can
    // share Main's transaction seam, but deliberately not a transient child —
    // it keeps its own taskbar presence and is not tied to the shell's
    // minimize/restore state. Main still closes it when the shell exits.
    transientParent: null
    title: "Whisper — Settings"
    // Raised surface: the window body sits one step lighter than the shell's
    // canvas, so the two do not read as one continuous surface when the
    // window floats over the chat (owner amendment 2026-12-02).
    color: Theme.bg.elevated

    width: Theme.settingsWindow.width
    height: Theme.settingsWindow.height
    minimumWidth: Theme.settingsWindow.minimumWidth
    minimumHeight: Theme.settingsWindow.minimumHeight

    // The page is exposed so Main can keep using the same seams it used when
    // Settings lived in the page stack (raw-frame transaction, test reach).
    property alias settingsPage: page
    // First open centers over the main window; later opens keep the position
    // the owner dragged the window to.
    property bool placed: false

    signal rawFramesCommitRequested(bool checked)
    signal closed()

    function openOver(anchorWindow) {
        if (!placed && anchorWindow !== null) {
            x = Math.round(anchorWindow.x
                           + (anchorWindow.width - width) / 2)
            y = Math.round(anchorWindow.y
                           + (anchorWindow.height - height) / 2)
            placed = true
        }
        visible = true
        requestActivate()
    }

    onClosing: settingsWindow.closed()

    // Escape is the keyboard equivalent of the close button. The return-to-chat
    // action is gone from the page itself.
    Shortcut {
        sequence: "Escape"
        enabled: settingsWindow.visible
        onActivated: settingsWindow.close()
    }

    Rectangle {
        id: chromeBar
        objectName: "settingsChrome"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: Theme.geometry.chromeHeight
        color: Theme.bg.raised
        radius: Theme.radius.chrome

        // A 2px accent rule under the Settings title bar separates this chrome
        // from the shell's own chrome at a glance.
        Rectangle {
            objectName: "settingsChromeAccent"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: Theme.geometry.focusRing
            color: Theme.accent
        }

        Text {
            id: brandLabel
            objectName: "settingsWindowTitle"
            x: Theme.spacing.md
            anchors.verticalCenter: parent.verticalCenter
            text: "Whisper — Settings"
            color: Theme.text.primary
            textFormat: Text.PlainText
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
        }

        ToolButton {
            id: closeButton
            objectName: "settingsCloseButton"
            anchors.right: parent.right
            anchors.rightMargin: Theme.spacing.md
            anchors.verticalCenter: parent.verticalCenter
            implicitWidth: Theme.windowControl.size
            implicitHeight: Theme.windowControl.size
            activeFocusOnTab: true
            focusPolicy: Qt.StrongFocus
            Accessible.role: Accessible.Button
            Accessible.name: "Close settings"
            Accessible.description: "Closes the Settings window"

            contentItem: Text {
                text: "✕"
                color: closeButton.hovered || closeButton.pressed
                       ? Theme.text.primary : Theme.text.secondary
                font.family: Theme.font.family
                font.pixelSize: Theme.font.bodySize
                font.weight: Theme.font.labelWeight
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }

            background: Rectangle {
                radius: Theme.radius.control
                color: closeButton.pressed ? Theme.bg.selected
                       : closeButton.hovered ? Theme.bg.elevatedHover
                                             : Theme.transparent
                border.width: closeButton.activeFocus
                              ? Theme.geometry.focusRing : 0
                border.color: Theme.accent
            }

            onClicked: settingsWindow.close()
        }

        MouseArea {
            id: settingsDragRegion
            objectName: "settingsWindowDragRegion"
            x: 0
            y: 0
            width: Math.max(0, closeButton.x - Theme.spacing.md)
            height: parent.height
            acceptedButtons: Qt.LeftButton
            hoverEnabled: true
            preventStealing: true
            focusPolicy: Qt.NoFocus
            cursorShape: Qt.ArrowCursor

            property real pressX: 0
            property real pressY: 0
            property bool dragging: false

            onPressed: function(mouse) {
                pressX = mouse.x
                pressY = mouse.y
                dragging = false
            }

            onPositionChanged: function(mouse) {
                if (dragging || !(mouse.buttons & Qt.LeftButton)) {
                    return
                }
                if (Math.hypot(mouse.x - pressX, mouse.y - pressY)
                        >= Theme.spacing.xs) {
                    dragging = true
                    settingsWindow.startSystemMove()
                }
            }

            onReleased: dragging = false
            onCanceled: dragging = false
        }
    }

    SettingsPage {
        id: page
        objectName: "settingsPage"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: chromeBar.bottom
        anchors.bottom: parent.bottom

        onRawFramesCommitRequested: function(checked) {
            settingsWindow.rawFramesCommitRequested(checked)
        }
    }

    WindowResizeZones {
        anchors.fill: parent
        windowed: settingsWindow.visibility === Window.Windowed
        onResizeRequested: function(edges) {
            settingsWindow.startSystemResize(edges)
        }
    }

    // Owner amendment (2026-12-02): a hairline edge around the whole window so
    // the floating Settings surface reads as its own panel rather than part of
    // the chat behind it. Plain Item: never intercepts pointer input.
    Rectangle {
        objectName: "settingsOutline"
        anchors.fill: parent
        color: Theme.transparent
        border.width: Theme.geometry.hairline
        border.color: Theme.accent
        z: Theme.geometry.focusRing + Theme.geometry.focusRing
    }
}
