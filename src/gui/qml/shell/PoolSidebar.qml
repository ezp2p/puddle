import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// The left-hand list while a Pool is open, laid out as a Pond's (PondSidebar.qml): its name, which drops down the Pool's menu,
// then its channels, and at the foot whether this Puddle shares it.
Rectangle {
    id: bar

    objectName: "poolSidebar"
    color: "transparent"
    required property var chats
    readonly property var pools: chats.pools
    signal inviteRequested()
    signal newChannelRequested()
    signal renameRequested()
    signal aboutRequested()
    signal leaveRequested()

    // Alt+Up and Alt+Down walk through the channels
    function step(delta) {
        const n = list.count
        if (n === 0) return
        let i = list.currentIndex < 0 ? (delta > 0 ? 0 : n - 1) : Math.max(0, Math.min(n - 1, list.currentIndex + delta))
        list.currentIndex = i
        bar.pools.openChannel(bar.pools.channels.get(i).id)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            id: header
            objectName: "poolHeader"
            Layout.fillWidth: true
            implicitHeight: Theme.headerHeight
            color: nameHover.hovered || dropdown.opened ? Theme.tint(Theme.text, Theme.hover) : "transparent"
            HoverHandler { id: nameHover; cursorShape: Qt.PointingHandCursor }
            TapHandler { onTapped: dropdown.opened ? dropdown.close() : dropdown.open() }
            Accessible.role: Accessible.ButtonMenu
            Accessible.name: qsTr("%1 menu").arg(bar.pools.currentName)
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 12
                Label { textFormat: Text.PlainText; objectName: "poolTitle"; text: bar.pools.currentName; font.bold: true; font.pixelSize: 15; Layout.fillWidth: true; elide: Text.ElideRight }
                Icon { glyph: dropdown.opened ? "x" : "chevron-down"; size: 16; opacity: 0.7 }
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.hairline }

            Popup {
                id: dropdown
                objectName: "poolDropdown"
                x: 8
                y: parent.height + 4
                width: parent.width - 16
                padding: 6
                closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
                background: Rectangle { radius: Theme.radiusLarge; color: Theme.card; border.width: 1; border.color: Theme.hairline }
                contentItem: Column {
                    spacing: 2
                    PondMenuRow {
                        objectName: "poolInvite"
                        visible: bar.pools.isAuth
                        label: qsTr("Invite people")
                        glyph: "users"
                        onActivated: { dropdown.close(); bar.inviteRequested() }
                    }
                    PondMenuRow {
                        objectName: "poolNewChannel"
                        visible: bar.pools.isAuth
                        label: qsTr("New channel")
                        glyph: "plus"
                        onActivated: { dropdown.close(); bar.newChannelRequested() }
                    }
                    PondMenuRow {
                        objectName: "poolRename"
                        visible: bar.pools.isAuth
                        label: qsTr("Rename Pool")
                        glyph: "pencil"
                        onActivated: { dropdown.close(); bar.renameRequested() }
                    }
                    PondMenuRow {
                        objectName: "poolKeepFiles"
                        label: bar.pools.keepFiles ? qsTr("Stop keeping every file") : qsTr("Keep every file")
                        glyph: "download"
                        onActivated: { dropdown.close(); bar.pools.setKeepFiles(!bar.pools.keepFiles) }
                    }
                    PondMenuRow {
                        objectName: "poolCopyMyId"
                        label: qsTr("Copy my id")
                        glyph: "link"
                        onActivated: { dropdown.close(); bar.chats.copy(bar.pools.myId) }
                    }
                    PondMenuRow {
                        objectName: "aboutPool"
                        label: qsTr("About this Pool")
                        glyph: "file-text"
                        onActivated: { dropdown.close(); bar.aboutRequested() }
                    }
                    Rectangle { width: parent.width; height: 9; color: "transparent"; Rectangle { anchors.centerIn: parent; width: parent.width - 12; height: 1; color: Theme.hairline } }
                    PondMenuRow {
                        objectName: "leavePool"
                        label: qsTr("Leave Pool")
                        glyph: "x"
                        danger: true
                        onActivated: { dropdown.close(); bar.leaveRequested() }
                    }
                }
            }
        }

        ScrollList {
            id: list
            objectName: "poolChannels"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.topMargin: 10
            model: bar.pools.channels
            currentIndex: -1
            spacing: 2
            delegate: Item {
                id: row
                required property var model
                required property int index
                readonly property bool selected: bar.pools.channel === model.id
                onSelectedChanged: if (selected) list.currentIndex = index
                Component.onCompleted: if (selected) list.currentIndex = index
                width: ListView.view.width
                height: 34
                Rectangle {
                    objectName: "poolChannel_" + row.model.name
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    radius: Theme.radius
                    color: row.selected ? Theme.tint(Theme.text, Theme.selected) : hover.hovered ? Theme.tint(Theme.text, Theme.hover) : "transparent"
                    HoverHandler { id: hover; cursorShape: Qt.PointingHandCursor }
                    TapHandler { onTapped: bar.pools.openChannel(row.model.id) }
                    Accessible.role: Accessible.Button
                    Accessible.name: row.model.name
                    Accessible.onPressAction: bar.pools.openChannel(row.model.id)
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 6
                        Icon { glyph: "hash"; size: 18; opacity: row.selected ? 1 : 0.6 }
                        Label { textFormat: Text.PlainText; text: row.model.name; Layout.fillWidth: true; elide: Text.ElideRight; opacity: row.selected ? 1 : 0.8; font.bold: row.selected }
                    }
                }
            }
        }

        // whether this Puddle is one the others get the Pool from
        Rectangle { Layout.fillWidth: true; height: 1; color: Theme.hairline }
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 12
            spacing: 8
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 0
                Label { text: qsTr("Share this Pool"); font.bold: true; Layout.fillWidth: true; wrapMode: Text.Wrap }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.pixelSize: 11
                    opacity: 0.65
                    text: bar.pools.seeding ? qsTr("Others can fetch it from your Puddle, and see its address.")
                                            : qsTr("Off: your Puddle only fetches from others.")
                }
            }
            Switch {
                objectName: "poolSeedSwitch"
                checked: bar.pools.seeding
                enabled: bar.pools.isMember
                onClicked: {
                    bar.pools.setSeeding(checked)
                    checked = Qt.binding(() => bar.pools.seeding) // it says what is so, not what was asked
                }
                Accessible.name: qsTr("Share this Pool")
            }
        }
    }
}
