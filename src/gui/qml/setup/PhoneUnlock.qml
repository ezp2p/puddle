import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../theme"

// On a phone: its Puddle is locked (app/phone.h). Unlocked from here, if the owner lets this phone.
Rectangle {
    id: page
    required property var link
    color: palette.window

    MouseArea { anchors.fill: parent } // nothing behind it is for touching
    ColumnLayout {
        anchors.centerIn: parent
        width: Math.min(parent.width - 48, 460)
        spacing: 16
        Label {
            text: qsTr("Your Puddle is locked")
            font.pixelSize: 26
            font.bold: true
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: page.link.canUnlock
                  ? qsTr("It restarted, and everything it keeps is encrypted. This phone can unlock it.")
                  : qsTr("It restarted, and everything it keeps is encrypted. This phone isn't allowed to unlock it: type its "
                         + "passphrase where it runs.")
        }
        Label {
            visible: page.link.unlockError !== ""
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: Theme.warning
            text: page.link.unlockError
        }
        Button {
            objectName: "phoneUnlock"
            visible: page.link.canUnlock
            text: qsTr("Unlock")
            highlighted: true
            onClicked: page.link.unlock()
        }
    }
}
