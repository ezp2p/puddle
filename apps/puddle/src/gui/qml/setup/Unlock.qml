import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// Everything this Puddle keeps is encrypted (core/keyring.h). Shown before it starts when nothing unlocked it by itself: "ask" for
// the passphrase, or "choose" one (no system keychain here to keep the key in). The recovery phrase unlocks it too.
Pane {
    id: unlock
    padding: 0

    required property var backend
    readonly property bool choosing: backend.unlockState === "choose"
    property string problem: ""

    function go() {
        problem = choosing ? backend.choosePassphrase(pass.text, again.text) : backend.unlock(pass.text)
        if (problem === "") {
            pass.text = ""
            again.text = ""
        }
    }

    ScrollArea {
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.implicitHeight + 48

        ColumnLayout {
            id: column
            width: Math.min(parent.width - 48, 480)
            x: (parent.width - width) / 2
            y: 24
            spacing: 16

            Label {
                text: unlock.choosing ? qsTr("Choose a passphrase") : qsTr("Unlock your Puddle")
                font.pixelSize: 26
                font.bold: true
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: unlock.choosing
                      ? qsTr("Everything your Puddle keeps on this computer is encrypted. There is no system keychain here to keep "
                             + "its key in, so choose a passphrase to unlock it with each time it starts. If you forget it, your "
                             + "recovery phrase unlocks it too.")
                      : qsTr("Everything your Puddle keeps on this computer is encrypted. Type its passphrase to unlock it, or "
                             + "your recovery phrase if you forgot the passphrase or this computer's keychain lost its key.")
            }
            TextField {
                id: pass
                objectName: "unlockPassphrase"
                Layout.fillWidth: true
                placeholderText: unlock.choosing ? qsTr("Passphrase (at least 8 characters)") : qsTr("Passphrase or recovery phrase")
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                Accessible.name: qsTr("Passphrase")
                focus: unlock.visible
                onAccepted: unlock.choosing ? again.forceActiveFocus() : unlock.go()
            }
            TextField {
                id: again
                objectName: "unlockAgain"
                visible: unlock.choosing
                Layout.fillWidth: true
                placeholderText: qsTr("The same again")
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                Accessible.name: qsTr("The same passphrase again")
                onAccepted: unlock.go()
            }
            Label {
                visible: unlock.problem !== ""
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: Theme.alert
                text: unlock.problem
            }
            PrimaryButton {
                objectName: "unlockButton"
                text: unlock.choosing ? qsTr("Encrypt and start") : qsTr("Unlock")
                enabled: pass.text !== "" && (!unlock.choosing || again.text !== "")
                onClicked: unlock.go()
            }
        }
    }
}
