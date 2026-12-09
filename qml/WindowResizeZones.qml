import QtQuick
import "Theme"

// Plan 01's native resize hit-test layer, extracted without behavioral changes.
// Windows owns the actual resize; these zones only report the requested edges.
Item {
    id: resizeZones
    objectName: "windowResizeZones"

    property bool windowed: true
    signal resizeRequested(int edges)

    MouseArea {
        objectName: "resizeTop"
        x: 0
        y: 0
        width: parent.width
        height: Theme.resize.topEdge
        enabled: resizeZones.windowed
        visible: resizeZones.windowed
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.SizeVerCursor
        z: 50
        onPressed: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                resizeZones.resizeRequested(Qt.TopEdge)
            }
        }
    }

    MouseArea {
        objectName: "resizeBottom"
        x: 0
        y: parent.height - Theme.resize.edge
        width: parent.width
        height: Theme.resize.edge
        enabled: resizeZones.windowed
        visible: resizeZones.windowed
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.SizeVerCursor
        z: 50
        onPressed: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                resizeZones.resizeRequested(Qt.BottomEdge)
            }
        }
    }

    MouseArea {
        objectName: "resizeLeft"
        x: 0
        y: 0
        width: Theme.resize.edge
        height: parent.height
        enabled: resizeZones.windowed
        visible: resizeZones.windowed
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.SizeHorCursor
        z: 50
        onPressed: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                resizeZones.resizeRequested(Qt.LeftEdge)
            }
        }
    }

    MouseArea {
        objectName: "resizeRight"
        x: parent.width - Theme.resize.edge
        y: 0
        width: Theme.resize.edge
        height: parent.height
        enabled: resizeZones.windowed
        visible: resizeZones.windowed
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.SizeHorCursor
        z: 50
        onPressed: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                resizeZones.resizeRequested(Qt.RightEdge)
            }
        }
    }

    MouseArea {
        objectName: "resizeTopLeft"
        x: 0
        y: 0
        width: Theme.resize.edge
        height: Theme.resize.edge
        enabled: resizeZones.windowed
        visible: resizeZones.windowed
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.SizeFDiagCursor
        z: 60
        onPressed: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                resizeZones.resizeRequested(Qt.TopEdge | Qt.LeftEdge)
            }
        }
    }

    MouseArea {
        objectName: "resizeTopRight"
        x: parent.width - Theme.resize.edge
        y: 0
        width: Theme.resize.edge
        height: Theme.resize.edge
        enabled: resizeZones.windowed
        visible: resizeZones.windowed
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.SizeBDiagCursor
        z: 60
        onPressed: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                resizeZones.resizeRequested(Qt.TopEdge | Qt.RightEdge)
            }
        }
    }

    MouseArea {
        objectName: "resizeBottomLeft"
        x: 0
        y: parent.height - Theme.resize.edge
        width: Theme.resize.edge
        height: Theme.resize.edge
        enabled: resizeZones.windowed
        visible: resizeZones.windowed
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.SizeBDiagCursor
        z: 60
        onPressed: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                resizeZones.resizeRequested(Qt.BottomEdge | Qt.LeftEdge)
            }
        }
    }

    MouseArea {
        objectName: "resizeBottomRight"
        x: parent.width - Theme.resize.edge
        y: parent.height - Theme.resize.edge
        width: Theme.resize.edge
        height: Theme.resize.edge
        enabled: resizeZones.windowed
        visible: resizeZones.windowed
        acceptedButtons: Qt.LeftButton
        hoverEnabled: true
        preventStealing: true
        focusPolicy: Qt.NoFocus
        cursorShape: Qt.SizeFDiagCursor
        z: 60
        onPressed: function(mouse) {
            if (mouse.button === Qt.LeftButton) {
                resizeZones.resizeRequested(Qt.BottomEdge | Qt.RightEdge)
            }
        }
    }
}
