import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// The owner's Levees that seed Pools, carry voice, keep backups or relay (the wiki's protocol/lagoon). Add one by its
// link, choose what it does for you, and see how it is doing.
ColumnLayout {
    id: root
    objectName: "leveeNodes"

    property var chats
    property var confirm

    spacing: 8

    function size(bytes) {
        return bytes >= 1e9 ? qsTr("%1 GB").arg((bytes / 1e9).toFixed(1)) : qsTr("%1 MB").arg((bytes / 1e6).toFixed(1))
    }

    onVisibleChanged: if (visible) chats.refreshNodes()
    Component.onCompleted: if (visible) chats.refreshNodes()
    Timer { interval: 15000; repeat: true; running: root.visible && root.chats.leveeNodes.length > 0; onTriggered: root.chats.refreshNodes() }
    Connections {
        target: root.chats
        function onNodeAdded() { link.text = "" }
    }

    Label { text: qsTr("Your Levees"); font.bold: true }
    Label {
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        opacity: 0.65
        font.pixelSize: 12
        text: qsTr("A Levee is a small server you run. It can relay for you, seed your Pools so they stay available while computers "
                   + "are off, carry their voice channels and keep your backups. It can't read what it holds or hears. On the server, "
                   + "run \"leveectl link\" and paste the link it gives.")
    }

    Repeater {
        model: root.chats.leveeNodes
        SettingsGroup {
            id: node
            required property var modelData
            Layout.fillWidth: true

            RowLayout {
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: node.modelData.address; elide: Text.ElideMiddle }
                Label {
                    font.pixelSize: 12
                    opacity: 0.65
                    color: node.modelData.checked && !node.modelData.reachable ? Theme.warning : palette.text
                    text: !node.modelData.checked ? qsTr("Asking…")
                          : !node.modelData.reachable ? qsTr("Can't be reached")
                          : qsTr("%1 used, %2 free").arg(root.size(node.modelData.used)).arg(root.size(node.modelData.free))
                }
            }
            Label {
                objectName: "nodeRoles"
                visible: node.modelData.reachable
                font.pixelSize: 12
                opacity: 0.65
                text: {
                    const m = node.modelData, does = []
                    if (m.offersRelay) does.push(qsTr("relays"))
                    if (m.seeds) does.push(qsTr("seeds"))
                    if (m.voice) does.push(m.location !== "" ? qsTr("carries voice (%1)").arg(m.location) : qsTr("carries voice"))
                    if (m.offersStore) does.push(qsTr("keeps backups"))
                    return qsTr("Offers: %1").arg(does.join(", "))
                }
            }
            RowLayout {
                visible: node.modelData.offersRelay || node.modelData.relaying
                Layout.fillWidth: true
                Label { Layout.fillWidth: true; text: qsTr("Relay through it"); elide: Text.ElideRight }
                Switch {
                    objectName: "leveeRelaySwitch"
                    checked: node.modelData.relaying
                    enabled: !root.chats.nodeBusy
                    onToggled: root.chats.relayThroughNode(node.modelData.id, checked)
                }
            }
            RowLayout {
                visible: node.modelData.offersStore || node.modelData.store
                Layout.fillWidth: true
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0
                    Label { Layout.fillWidth: true; text: qsTr("Keep backups on it"); elide: Text.ElideRight }
                    Label {
                        visible: node.modelData.store && node.modelData.lastBackup > 0
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: 11
                        opacity: 0.6
                        color: node.modelData.backupFailed ? Theme.warning : palette.text
                        text: (node.modelData.backupFailed ? qsTr("The backup failed %1") : qsTr("Backed up %1"))
                                  .arg(new Date(node.modelData.lastBackup).toLocaleString(Qt.locale(), Locale.ShortFormat))
                    }
                }
                Button {
                    objectName: "leveeBackupButton"
                    visible: node.modelData.store
                    text: qsTr("Back up now")
                    enabled: !root.chats.nodeBusy
                    onClicked: root.chats.backupToNode(node.modelData.id)
                }
                Switch {
                    objectName: "leveeStoreSwitch"
                    checked: node.modelData.store
                    enabled: !root.chats.nodeBusy
                    onToggled: root.chats.storeOnNode(node.modelData.id, checked)
                }
            }
            RowLayout {
                visible: node.modelData.store && node.modelData.offersCopy
                Layout.fillWidth: true
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 0
                    Label { Layout.fillWidth: true; text: qsTr("Keep a copy of your chats on it"); elide: Text.ElideRight }
                    Label {
                        visible: node.modelData.copy && node.modelData.lastCopy > 0
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        font.pixelSize: 11
                        opacity: 0.6
                        color: node.modelData.copyFailed ? Theme.warning : palette.text
                        text: (node.modelData.copyFailed ? qsTr("Copying failed %1") : qsTr("Up to date as of %1"))
                                  .arg(new Date(node.modelData.lastCopy).toLocaleString(Qt.locale(), Locale.ShortFormat))
                    }
                }
                ComboBox {
                    id: howMuch
                    objectName: "leveeCopyDays"
                    visible: node.modelData.copy
                    textRole: "text"
                    valueRole: "days"
                    // one set elsewhere to a number not listed here is shown as it is
                    model: {
                        const all = [{ days: 0, text: qsTr("All of it") }, { days: 7, text: qsTr("Last 7 days") },
                                     { days: 30, text: qsTr("Last 30 days") }, { days: 365, text: qsTr("Last year") }]
                        const d = node.modelData.copyDays
                        if (!all.some(o => o.days === d)) all.push({ days: d, text: qsTr("Last %1 days").arg(d) })
                        return all
                    }
                    currentIndex: model.findIndex(o => o.days === node.modelData.copyDays)
                    enabled: !root.chats.nodeBusy
                    onActivated: root.chats.copyDaysOnNode(node.modelData.id, currentValue)
                }
                Switch {
                    objectName: "leveeCopySwitch"
                    checked: node.modelData.copy
                    enabled: !root.chats.nodeBusy
                    onToggled: root.chats.copyOnNode(node.modelData.id, checked)
                }
            }
            Repeater {
                model: node.modelData.seeds || node.modelData.voice ? node.modelData.pools : []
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
                        objectName: "nodePoolSwitch"
                        checked: pool.modelData.assigned
                        enabled: (pool.modelData.may || pool.modelData.assigned) && !root.chats.nodeBusy
                        onToggled: checked ? root.chats.assignNode(node.modelData.id, pool.modelData.id)
                                           : root.chats.unassignNode(node.modelData.id, pool.modelData.id)
                    }
                }
            }
            Label {
                visible: node.modelData.pools.length === 0 && (node.modelData.seeds || node.modelData.voice)
                font.pixelSize: 12
                opacity: 0.6
                text: qsTr("You are in no Pools yet.")
            }
            Button {
                objectName: "removeNodeButton"
                text: qsTr("Remove…")
                enabled: !root.chats.nodeBusy
                onClicked: {
                    const gone = node.modelData.checked && !node.modelData.reachable
                    root.confirm.ask(qsTr("Remove this Levee?"),
                                     gone ? qsTr("It can't be reached, so it keeps what it holds until it is told otherwise on the "
                                                 + "server (leveectl release).")
                                          : qsTr("It deletes the Pools and backups it holds for you, and can be added again."),
                                     qsTr("Remove"), () => root.chats.removeNode(node.modelData.id, gone))
                }
            }
        }
    }

    Label {
        visible: root.chats.foundedPools.length > 0
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        font.pixelSize: 12
        text: qsTr("Pools you founded: let any member add their own Levee. Otherwise only founders can.")
    }
    Repeater {
        model: root.chats.foundedPools
        RowLayout {
            id: founded
            required property var modelData
            Layout.fillWidth: true
            Label { Layout.fillWidth: true; text: founded.modelData.name || qsTr("A Pool"); elide: Text.ElideRight }
            Switch {
                objectName: "membersNodesSwitch"
                checked: founded.modelData.members
                enabled: !root.chats.nodeBusy
                onToggled: root.chats.allowPoolNodes(founded.modelData.id, checked)
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        TextField {
            id: link
            objectName: "nodeLinkField"
            Layout.fillWidth: true
            placeholderText: qsTr("The link your Levee printed")
            selectByMouse: true
            font.pixelSize: 12
            enabled: !root.chats.nodeBusy
            onAccepted: if (text.trim() !== "") root.chats.addNode(text)
            FieldMenu {}
        }
        Button {
            objectName: "addNodeButton"
            text: root.chats.nodeBusy ? qsTr("Working…") : qsTr("Add")
            enabled: !root.chats.nodeBusy && link.text.trim() !== ""
            onClicked: root.chats.addNode(link.text)
        }
    }
    Label {
        objectName: "nodeError"
        visible: root.chats.nodeError !== ""
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        font.pixelSize: 12
        color: Theme.warning
        text: root.chats.nodeError
    }
}
