import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// The small things a Pool asks for: the invite to pass on, the address to share from, a channel's or the Pool's name, and
// what a Pool is.
Item {
    id: root

    required property var chats
    readonly property var pools: chats.pools

    function showInvite(link) { inviteLink.text = link; newPassphrase.text = ""; code.text = ""; invite.open() }
    function askAddress() { address.text = ""; addressDialog.open(); address.forceActiveFocus() }
    function newChannel() { named.ask(qsTr("New channel"), "", name => root.pools.createChannel(name)) }
    function rename() { named.ask(qsTr("Rename Pool"), pools.currentName, name => root.pools.rename(name)) }
    function about() { aboutDialog.open() }

    Dialog {
        id: invite
        objectName: "poolInviteDialog"
        title: qsTr("Invite people")
        anchors.centerIn: Overlay.overlay
        modal: true
        width: Math.min(460, Overlay.overlay ? Overlay.overlay.width - 24 : 460)
        footer: DialogButtonBox {
            Button { text: qsTr("Close"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button { objectName: "copyInvite"; text: qsTr("Copy"); DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
        }
        onAccepted: root.chats.copy(inviteLink.text)
        ColumnLayout {
            width: invite.availableWidth
            spacing: 8
            Label { Layout.fillWidth: true; wrapMode: Text.Wrap; text: qsTr("Good for a week. Anyone holding it can join and read the Pool, so send it only to those you mean to.") }
            TextField { id: inviteLink; objectName: "poolInviteLink"; Layout.fillWidth: true; readOnly: true; selectByMouse: true }

            // or without the long link: the address and something short to type (spec/15)
            Label {
                Layout.fillWidth: true
                Layout.topMargin: 8
                wrapMode: Text.Wrap
                text: qsTr("Or give them the address %1 with a passphrase of yours, or a code that works once.").arg(inviteLink.text.replace(/^pool:\/\//, "").split("?")[0])
            }
            RowLayout {
                Layout.fillWidth: true
                TextField {
                    id: newPassphrase
                    objectName: "poolPassphrase"
                    Layout.fillWidth: true
                    placeholderText: root.pools.hasPassphrase ? qsTr("A passphrase is set") : qsTr("A passphrase")
                    onAccepted: if (text.trim() !== "") setPassphrase.clicked()
                }
                Button {
                    id: setPassphrase
                    objectName: "setPoolPassphrase"
                    text: qsTr("Set")
                    enabled: newPassphrase.text.trim() !== ""
                    onClicked: { root.pools.setPassphrase(newPassphrase.text); newPassphrase.text = "" }
                }
                Button {
                    objectName: "removePoolPassphrase"
                    visible: root.pools.hasPassphrase
                    text: qsTr("Remove")
                    onClicked: { root.pools.setPassphrase(""); code.text = "" }
                }
            }
            Label { Layout.fillWidth: true; wrapMode: Text.Wrap; opacity: 0.75; text: qsTr("Anyone who knows the passphrase and the address can join, so avoid one that is easy to guess.") }
            RowLayout {
                Layout.fillWidth: true
                Button { objectName: "makePoolCode"; text: qsTr("Make a one-time code"); onClicked: root.pools.makeCode() }
                TextField { id: code; objectName: "poolCode"; Layout.fillWidth: true; visible: text !== ""; readOnly: true; selectByMouse: true }
            }
        }
    }

    Connections {
        target: root.pools
        function onCodeMade(made) { code.text = made }
    }

    Dialog {
        id: addressDialog
        objectName: "poolAddressDialog"
        title: qsTr("Where can others reach you?")
        anchors.centerIn: Overlay.overlay
        modal: true
        width: Math.min(420, Overlay.overlay ? Overlay.overlay.width - 24 : 420)
        footer: DialogButtonBox {
            Button { text: qsTr("Cancel"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button { text: qsTr("Share"); DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
        }
        onAccepted: if (address.text.trim() !== "") root.pools.setSeeding(true, address.text)
        ColumnLayout {
            width: addressDialog.availableWidth
            spacing: 8
            Label { Layout.fillWidth: true; wrapMode: Text.Wrap; text: qsTr("Your Puddle doesn't know its public address. Give it as host:port; the port must be open to the others.") }
            TextField { id: address; objectName: "poolAddress"; Layout.fillWidth: true; placeholderText: "203.0.113.5:8443"; onAccepted: addressDialog.accept() }
        }
    }

    Dialog {
        id: named
        property var action: null
        function ask(heading, value, what) { title = heading; field.text = value; action = what; open(); field.forceActiveFocus() }
        anchors.centerIn: Overlay.overlay
        modal: true
        width: Math.min(380, Overlay.overlay ? Overlay.overlay.width - 24 : 380)
        footer: DialogButtonBox {
            Button { text: qsTr("Cancel"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button { text: qsTr("OK"); DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
        }
        onAccepted: if (action && field.text.trim() !== "") action(field.text)
        TextField { id: field; objectName: "poolNameField"; width: named.availableWidth; maximumLength: 64; onAccepted: named.accept() }
    }

    Dialog {
        id: aboutDialog
        objectName: "poolAboutDialog"
        title: root.pools.currentName
        anchors.centerIn: Overlay.overlay
        modal: true
        width: Math.min(400, Overlay.overlay ? Overlay.overlay.width - 24 : 400)
        footer: DialogButtonBox { Button { text: qsTr("Close"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole } }
        Label {
            width: aboutDialog.availableWidth
            wrapMode: Text.Wrap
            text: qsTr("This is a Pool: it has no server. Its members' Puddles keep it between them, and those who share it pass it to the others. Messages and files are encrypted; who is in it, and who wrote when, is not.")
        }
    }
}
