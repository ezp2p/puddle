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

    function showInvite(link) { inviteLink.text = link; invite.open() }
    function askAddress() { address.text = ""; addressDialog.open(); address.forceActiveFocus() }
    function newChannel() { channelName.text = ""; isVoice.checked = false; serverPick.load(""); channelDialog.open(); channelName.forceActiveFocus() }
    function voiceServer(channel, choice) { serverDialog.channel = channel; changePick.load(choice); serverDialog.open() }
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
        }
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

    // which voice server a voice channel uses
    component ServerPick: ComboBox {
        textRole: "label"
        valueRole: "value"
        function load(chosen) {
            model = root.pools.voiceChoices(chosen)
            currentIndex = Math.max(0, indexOfValue(chosen))
        }
        Accessible.name: qsTr("Voice server")
    }

    Dialog {
        id: channelDialog
        objectName: "poolChannelDialog"
        title: qsTr("New channel")
        anchors.centerIn: Overlay.overlay
        modal: true
        width: Math.min(420, Overlay.overlay ? Overlay.overlay.width - 24 : 420)
        footer: DialogButtonBox {
            Button { text: qsTr("Cancel"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button { objectName: "poolChannelOk"; text: qsTr("OK"); DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
        }
        onAccepted: {
            if (channelName.text.trim() === "") return
            if (isVoice.checked) root.pools.createVoiceChannel(channelName.text, serverPick.currentValue)
            else root.pools.createChannel(channelName.text)
        }
        ColumnLayout {
            width: channelDialog.availableWidth
            spacing: 8
            TextField { id: channelName; objectName: "poolChannelName"; Layout.fillWidth: true; maximumLength: 64; placeholderText: qsTr("Name"); onAccepted: channelDialog.accept() }
            CheckBox { id: isVoice; objectName: "poolChannelVoice"; text: qsTr("Voice channel") }
            Label { visible: isVoice.checked; text: qsTr("Voice server") }
            ServerPick { id: serverPick; objectName: "poolChannelServer"; visible: isVoice.checked; Layout.fillWidth: true }
            Label {
                visible: isVoice.checked && root.pools.voiceServers.length === 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: Theme.warning
                text: qsTr("No voice server is listed yet, so nobody can talk there. Add a Lagoon that carries voice, in Settings > Lagoons.")
            }
        }
    }

    Dialog {
        id: serverDialog
        property string channel: ""
        objectName: "poolVoiceServerDialog"
        title: qsTr("Voice server")
        anchors.centerIn: Overlay.overlay
        modal: true
        width: Math.min(420, Overlay.overlay ? Overlay.overlay.width - 24 : 420)
        footer: DialogButtonBox {
            Button { text: qsTr("Cancel"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button { text: qsTr("OK"); DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole }
        }
        onAccepted: root.pools.setChannelVoice(channel, changePick.currentValue)
        ServerPick { id: changePick; objectName: "poolVoiceServerPick"; width: serverDialog.availableWidth }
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
