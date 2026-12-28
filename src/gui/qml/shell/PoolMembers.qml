import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// The open Pool's members, in the right-hand panel, grouped as founders, admins and members. An admin's right-click on
// someone has what an admin may do to them.
Pane {
    id: panel

    required property var pools
    property var chats: null
    property bool closable: false
    signal closeRequested()

    padding: 0
    background: null

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: Theme.headerHeight
            color: "transparent"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 8
                Label { text: qsTr("Members — %1").arg(panel.pools.members.count); font.bold: true; Layout.fillWidth: true; elide: Text.ElideRight }
                ToolButton {
                    visible: panel.closable
                    icon.source: Theme.icon("x"); icon.width: Theme.iconSize; icon.height: Theme.iconSize
                    display: AbstractButton.IconOnly
                    Accessible.name: qsTr("Close")
                    onClicked: panel.closeRequested()
                }
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.hairline }
        }
        ScrollList {
            objectName: "poolMemberList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 8
            model: panel.pools.members
            section.property: "group"
            section.criteria: ViewSection.FullString
            section.delegate: Item {
                required property string section
                width: ListView.view ? ListView.view.width : 0
                height: 30
                Label {
                    anchors.left: parent.left
                    anchors.leftMargin: 8
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 4
                    text: parent.section.toUpperCase()
                    font.pixelSize: 11
                    font.bold: true
                    opacity: 0.6
                }
            }
            delegate: Item {
                id: row
                required property var model
                objectName: "poolMember_" + model.name
                width: ListView.view.width
                height: 44
                readonly property bool actionable: panel.pools.isAuth && !model.isMe
                function act(what) { panel.pools.memberAct(model.id, what) }
                ContextTrigger { onRequested: (x, y) => menu.popup(row, x, y) }
                Menu {
                    id: menu
                    MenuItem { text: qsTr("Copy id"); onTriggered: panel.chats.copy(row.model.id) }
                    MenuItem { objectName: "poolMakeAdmin"; text: qsTr("Make admin"); visible: row.actionable && !row.model.auth && !row.model.banned; height: visible ? implicitHeight : 0; onTriggered: row.act("add_auth") }
                    MenuItem { text: qsTr("Remove as admin"); visible: row.actionable && row.model.auth === true && !row.model.founder; height: visible ? implicitHeight : 0; onTriggered: row.act("remove_auth") }
                    MenuItem { objectName: "poolMakeFounder"; text: qsTr("Make founder (for good)"); visible: panel.pools.isFounder && !row.model.isMe && !row.model.founder && !row.model.banned; height: visible ? implicitHeight : 0; onTriggered: row.act("add_founder") }
                    MenuItem { text: qsTr("Remove from Pool"); palette.text: Theme.danger; visible: row.actionable && !row.model.founder && !row.model.banned; height: visible ? implicitHeight : 0; onTriggered: row.act("remove") }
                    MenuItem { objectName: "poolBan"; text: qsTr("Ban"); palette.text: Theme.danger; visible: row.actionable && !row.model.founder && !row.model.banned; height: visible ? implicitHeight : 0; onTriggered: row.act("ban") }
                    MenuItem { text: qsTr("Unban"); visible: row.actionable && row.model.banned === true; height: visible ? implicitHeight : 0; onTriggered: row.act("unban") }
                }
                RowLayout {
                    anchors.fill: parent
                    spacing: 10
                    Avatar { Layout.leftMargin: 8; chats: panel.chats; name: row.model.name; hash: ""; size: 32 }
                    Label {
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        text: row.model.name
                        opacity: row.model.banned ? 0.5 : 1
                    }
                    Label { visible: row.model.seeding === true; text: qsTr("sharing"); font.pixelSize: 10; opacity: 0.55; Layout.rightMargin: 8 }
                }
            }
        }
    }
}
