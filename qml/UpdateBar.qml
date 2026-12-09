import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "Theme"

// 261209-bs8: the slim update strip at the very bottom of the shell, under
// the composer. It is absent unless there is something honest to say: an
// available release, a download/verify/install in progress, or a failed
// install the user asked for. Copy is composed here; the controller only
// publishes the state and the numbers.
Rectangle {
    id: root
    objectName: "updateBar"

    // Bound by Main.qml to the one app-wide controller. A null controller is
    // the harness state before the property is bound: the strip stays hidden.
    property var controller: null

    readonly property string status: controller !== null ? controller.status
                                                         : "idle"
    readonly property bool offer: status === "available" || status === "failed"

    implicitHeight: Theme.updateBar.height
    color: Theme.updateBar.fill
    visible: controller !== null && controller.indicatorVisible

    Rectangle {
        objectName: "updateBarHairline"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: Theme.geometry.hairline
        color: Theme.border.subtle
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.spacing.md
        anchors.rightMargin: Theme.spacing.sm
        spacing: Theme.spacing.sm

        Text {
            objectName: "updateBarText"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            elide: Text.ElideRight
            text: {
                if (root.status === "available") {
                    return "Whisper " + root.controller.availableVersion
                           + " is available"
                }
                if (root.status === "downloading") {
                    if (root.controller.totalBytes > 0) {
                        return "Downloading update... "
                               + root.controller.progressPercent + "%"
                    }
                    return "Downloading update..."
                }
                if (root.status === "verifying") {
                    return "Verifying update..."
                }
                if (root.status === "installing") {
                    return "Installing update..."
                }
                if (root.status === "failed") {
                    return root.controller.errorMessage
                }
                return ""
            }
            color: root.status === "failed" ? Theme.destructive
                                            : Theme.text.secondary
            textFormat: Text.PlainText
            verticalAlignment: Text.AlignVCenter
            font.family: Theme.font.family
            font.pixelSize: Theme.font.labelSize
            font.weight: Theme.font.labelWeight
            Accessible.name: text
        }

        Button {
            id: installButton
            objectName: "updateBarInstall"
            visible: root.offer
            Layout.preferredHeight: Theme.control.height
            implicitHeight: Theme.control.height
            leftPadding: Theme.spacing.md
            rightPadding: Theme.spacing.md
            text: root.status === "failed" ? "Retry" : "Install"
            Accessible.name: text

            contentItem: Text {
                text: installButton.text
                color: Theme.accentForeground
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelStrongWeight
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: Theme.radius.control
                color: installButton.down ? Theme.accentPressed
                     : installButton.hovered ? Theme.accentHover
                                             : Theme.accent
            }

            onClicked: if (root.controller !== null) {
                root.controller.downloadAndInstall()
            }
        }

        Button {
            id: laterButton
            objectName: "updateBarDismiss"
            visible: root.offer
            Layout.preferredHeight: Theme.control.height
            implicitHeight: Theme.control.height
            leftPadding: Theme.spacing.sm
            rightPadding: Theme.spacing.sm
            text: "Later"
            Accessible.name: "Dismiss the update"
            flat: true

            contentItem: Text {
                text: laterButton.text
                color: laterButton.hovered ? Theme.text.primary
                                           : Theme.text.muted
                font.family: Theme.font.family
                font.pixelSize: Theme.font.labelSize
                font.weight: Theme.font.labelWeight
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            background: Rectangle {
                radius: Theme.radius.control
                color: laterButton.hovered ? Theme.bg.elevatedHover
                                           : Theme.transparent
            }

            onClicked: if (root.controller !== null) {
                root.controller.dismiss()
            }
        }
    }
}
