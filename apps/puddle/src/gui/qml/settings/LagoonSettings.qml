import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// The owner's Lagoons: seed nodes for Pools, on servers (the wiki's protocol/lagoon). Register one by its link, put it on
// Pools, and see how it is doing.
ColumnLayout {
    id: root
    objectName: "lagoonSettings"

    property var chats
    property var confirm

    spacing: 8

    function size(bytes) {
        return bytes >= 1e9 ? qsTr("%1 GB").arg((bytes / 1e9).toFixed(1)) : qsTr("%1 MB").arg((bytes / 1e6).toFixed(1))
    }

    onVisibleChanged: if (visible) chats.refreshLagoons()
    Component.onCompleted: if (visible) chats.refreshLagoons()
    Timer { interval: 15000; repeat: true; running: root.visible && root.chats.lagoons.length > 0; onTriggered: root.chats.refreshLagoons() }
    Connections {
        target: root.chats
        function onLagoonAdded() { link.text = "" }
    }

    Label { text: qsTr("Lagoons"); font.bold: true }
    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.65
        font.pixelSize: 12
        text: qsTr("A Lagoon is a small server you run for Pools. It can seed them, so they stay available while computers are off, "
                   + "and carry their voice channels. It can't read what it holds or hears. On the server, run \"lagoond --link\" and "
                   + "paste the link it gives.")
    }

    Repeater {
        model: root.chats.lagoons
        SettingsGroup {
            id: lagoon
            required property var modelData
            Layout.fillWidth: true

            RowLayout {
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: lagoon.modelData.address; elide: Text.ElideMiddle }
                Label {
                    font.pixelSize: 12
                    opacity: 0.65
                    color: lagoon.modelData.checked && !lagoon.modelData.reachable ? Theme.warning : palette.text
                    text: !lagoon.modelData.checked ? qsTr("Asking…")
                          : !lagoon.modelData.reachable ? qsTr("Can't be reached")
                          : qsTr("%1 used, %2 free").arg(root.size(lagoon.modelData.used)).arg(root.size(lagoon.modelData.free))
                }
            }
            Label {
                objectName: "lagoonRoles"
                visible: lagoon.modelData.reachable
                font.pixelSize: 12
                opacity: 0.65
                text: (lagoon.modelData.seeds && lagoon.modelData.voice ? qsTr("Seeds and carries voice")
                       : lagoon.modelData.voice ? qsTr("Carries voice only") : qsTr("Seeds"))
                      + (lagoon.modelData.voice && lagoon.modelData.location !== "" ? " · " + lagoon.modelData.location : "")
            }
            Repeater {
                model: lagoon.modelData.pools
                RowLayout {
                    id: pool
                    required property var modelData
                    Layout.fillWidth: true
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        Label { Layout.fillWidth: true; text: pool.modelData.name || qsTr("A Pool"); elide: Text.ElideRight }
                        Label {
                            visible: pool.modelData.assigned && pool.modelData.events !== undefined
                            font.pixelSize: 11
                            opacity: 0.6
                            text: qsTr("%1 events, %2 of %3 files").arg(pool.modelData.events || 0).arg(pool.modelData.filesHere || 0)
                                      .arg(pool.modelData.files || 0)
                        }
                    }
                    Switch {
                        objectName: "lagoonPoolSwitch"
                        checked: pool.modelData.assigned
                        enabled: (pool.modelData.may || pool.modelData.assigned) && !root.chats.lagoonBusy
                        onToggled: checked ? root.chats.assignLagoon(lagoon.modelData.id, pool.modelData.id)
                                           : root.chats.unassignLagoon(lagoon.modelData.id, pool.modelData.id)
                    }
                }
            }
            Label {
                visible: lagoon.modelData.pools.length === 0
                font.pixelSize: 12
                opacity: 0.6
                text: qsTr("You are in no Pools yet.")
            }
            Button {
                objectName: "removeLagoonButton"
                text: qsTr("Remove…")
                enabled: !root.chats.lagoonBusy
                onClicked: {
                    const gone = lagoon.modelData.checked && !lagoon.modelData.reachable
                    root.confirm.ask(qsTr("Remove this Lagoon?"),
                                     gone ? qsTr("It can't be reached, so it keeps what it holds until it is told otherwise on the "
                                                 + "server (lagoond --release).")
                                          : qsTr("It deletes the Pools it holds for you and can be registered again."),
                                     qsTr("Remove"), () => root.chats.removeLagoon(lagoon.modelData.id, gone))
                }
            }
        }
    }

    Label {
        visible: root.chats.foundedPools.length > 0
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        font.pixelSize: 12
        text: qsTr("Pools you founded: let any member add their own Lagoon. Otherwise only founders can.")
    }
    Repeater {
        model: root.chats.foundedPools
        RowLayout {
            id: founded
            required property var modelData
            Layout.fillWidth: true
            Label { Layout.fillWidth: true; text: founded.modelData.name || qsTr("A Pool"); elide: Text.ElideRight }
            Switch {
                objectName: "membersLagoonsSwitch"
                checked: founded.modelData.members
                enabled: !root.chats.lagoonBusy
                onToggled: root.chats.allowLagoons(founded.modelData.id, checked)
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        TextField {
            id: link
            objectName: "lagoonLinkField"
            Layout.fillWidth: true
            placeholderText: qsTr("The link your Lagoon printed")
            selectByMouse: true
            font.pixelSize: 12
            enabled: !root.chats.lagoonBusy
            onAccepted: if (text.trim() !== "") root.chats.addLagoon(text)
            FieldMenu {}
        }
        Button {
            objectName: "addLagoonButton"
            text: root.chats.lagoonBusy ? qsTr("Working…") : qsTr("Add")
            enabled: !root.chats.lagoonBusy && link.text.trim() !== ""
            onClicked: root.chats.addLagoon(link.text)
        }
    }
    Label {
        objectName: "lagoonError"
        visible: root.chats.lagoonError !== ""
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: Theme.warning
        text: root.chats.lagoonError
    }
}
