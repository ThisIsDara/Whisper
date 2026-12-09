import QtQuick
import QtQuick.Controls
import "Theme"

// The one overlay scrollbar skin used by every Phase 6 scrollable surface.
// Stock ScrollBar owns wheel, drag, touch/flick and keyboard semantics; this
// component only supplies the shared geometry, colors and accessibility hook.
ScrollBar {
    id: root
    objectName: "overlayScrollBar"

    Accessible.role: Accessible.Slider
    Accessible.name: "Scroll"

    policy: ScrollBar.AsNeeded
    // Qt 6.12 leaves AsNeeded visibility to the Controls style. This custom
    // skin has no style-level visibility binding, so enforce the shared
    // contract here: a fitting viewport never shows a handle.
    visible: size < 1.0
    minimumSize: Theme.scrollbar.minHandleRatio
    padding: 0
    implicitWidth: orientation === Qt.Vertical
                   ? Theme.scrollbar.thickness : 0
    implicitHeight: orientation === Qt.Horizontal
                    ? Theme.scrollbar.thickness : 0

    readonly property alias handle: scrollHandle
    readonly property bool interacting: hovered || pressed

    // Transparent overlay: no track rectangle and no reserved layout band.
    background: null
    Rectangle {
        id: scrollHandle
        objectName: "overlayScrollBarHandle"
        radius: Theme.radius.square
        color: root.pressed ? Theme.scrollbar.handlePressed
               : root.hovered ? Theme.scrollbar.handleHover
                              : Theme.scrollbar.handle
        border.width: root.activeFocus ? Theme.geometry.focusRing : 0
        border.color: Theme.accent
    }
}
