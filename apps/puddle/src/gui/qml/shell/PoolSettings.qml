import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// Pool Settings, over the window and laid out as a Pond's Server Settings (PondSettings.qml): the sections on the left, the
// open one's page on the right. Overview is an admin's; Seeding is every member's. Escape or the cross closes it.
Popup {
    id: settings

    objectName: "poolSettings"
    required property var chats
    readonly property var pools: chats.pools
    property string section: "seeding"
    property string status: ""   // why the last change failed, until the next

    readonly property var sections: [
        { id: "overview", title: qsTr("Overview"), glyph: "settings", may: pools.isAuth },
        { id: "seeding", title: qsTr("Seeding"), glyph: "download", may: true }
    ].filter(s => s.may)

    function show(which) {
        section = sections.some(s => s.id === which) ? which : sections[0].id
        status = ""
        nameField.text = pools.currentName
        open()
    }
    function titleOf(id) { for (const s of sections) if (s.id === id) return s.title; return "" }

    Connections {
        target: settings.pools
        function onFailed(why) { if (settings.opened) settings.status = why }
        // the Pool we are settings for went (left, or removed), or we stopped being an admin of it
        function onCurrentChanged() { settings.close() }
        function onInfoChanged() { if (settings.opened && !settings.sections.some(s => s.id === settings.section)) settings.section = "seeding" }
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(980, parent ? parent.width - 48 : 980)
    height: Math.min(700, parent ? parent.height - 48 : 700)
    modal: true
    focus: true
    padding: 0
    closePolicy: Popup.CloseOnEscape
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 120 } }
    exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 90 } }
    background: Rectangle { radius: Theme.cardRadius; color: Theme.card; border.width: 1; border.color: Theme.hairline }

    contentItem: RowLayout {
        spacing: 0

        Rectangle {
            Layout.preferredWidth: Math.min(220, settings.width / 3)
            Layout.fillHeight: true
            color: Theme.canvas
            radius: Theme.cardRadius
            // square off the corners that meet the page
            Rectangle { anchors.right: parent.right; width: Theme.cardRadius; height: parent.height; color: parent.color }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 12
                anchors.topMargin: 24
                spacing: 2
                Label {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    Layout.leftMargin: 10
                    Layout.bottomMargin: 6
                    text: settings.pools.currentName.toUpperCase()
                    font.pixelSize: 11
                    font.bold: true
                    opacity: 0.55
                    elide: Text.ElideRight
                }
                Repeater {
                    model: settings.sections
                    delegate: Rectangle {
                        id: tab
                        required property var modelData
                        readonly property bool selected: settings.section === modelData.id
                        objectName: "poolSection_" + modelData.id
                        Layout.fillWidth: true
                        height: 34
                        radius: Theme.radius
                        color: selected ? Theme.tint(Theme.text, Theme.selected) : tabHover.hovered ? Theme.tint(Theme.text, Theme.hover) : "transparent"
                        HoverHandler { id: tabHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler { onTapped: { settings.section = tab.modelData.id; settings.status = "" } }
                        Accessible.role: Accessible.PageTab
                        Accessible.name: modelData.title
                        Accessible.onPressAction: settings.section = tab.modelData.id
                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            spacing: 8
                            Icon { glyph: tab.modelData.glyph; size: 16; opacity: tab.selected ? 1 : 0.7 }
                            Label { text: tab.modelData.title; Layout.fillWidth: true; font.bold: tab.selected; opacity: tab.selected ? 1 : 0.85 }
                        }
                    }
                }
                Item { Layout.fillHeight: true }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 32
                Layout.rightMargin: 16
                Layout.topMargin: 20
                Label { text: settings.titleOf(settings.section); font.bold: true; font.pixelSize: 20; Layout.fillWidth: true }
                ToolButton {
                    objectName: "closePoolSettings"
                    icon.source: Theme.icon("x"); icon.width: 18; icon.height: 18
                    display: AbstractButton.IconOnly
                    Accessible.name: qsTr("Close")
                    ToolTip.text: qsTr("Close (Esc)"); ToolTip.visible: hovered
                    onClicked: settings.close()
                }
            }
            Label {
                textFormat: Text.PlainText
                objectName: "poolSettingsStatus"
                Layout.fillWidth: true
                Layout.leftMargin: 32
                Layout.rightMargin: 32
                Layout.minimumHeight: 20
                wrapMode: Text.Wrap
                text: settings.status
                color: Theme.danger
            }

            ScrollArea {
                id: scroller
                objectName: "poolSettingsScroll"
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: pages.implicitHeight + 40
                StackLayout {
                    id: pages
                    x: 32
                    y: 8
                    width: scroller.width - 64
                    currentIndex: settings.section === "overview" ? 0 : 1

                    // ---- Overview ----
                    ColumnLayout {
                        spacing: 16
                        SettingsGroup {
                            title: qsTr("Pool")
                            Layout.fillWidth: true
                            Label { text: qsTr("Name"); font.bold: true; font.pixelSize: 12 }
                            TextField { id: nameField; objectName: "poolNameSetting"; Layout.fillWidth: true; maximumLength: 64 }
                            PrimaryButton {
                                objectName: "savePoolName"
                                Layout.topMargin: 6
                                text: qsTr("Save changes")
                                enabled: nameField.text.trim() !== "" && nameField.text.trim() !== settings.pools.currentName
                                onClicked: { settings.status = ""; settings.pools.rename(nameField.text) }
                            }
                        }
                    }

                    // ---- Seeding ----
                    ColumnLayout {
                        spacing: 16
                        SettingsGroup {
                            title: qsTr("Seeding")
                            Layout.fillWidth: true
                            Label {
                                Layout.fillWidth: true
                                Layout.maximumWidth: 520
                                wrapMode: Text.Wrap
                                text: qsTr("A seeder is a Puddle the others get the Pool from. While yours seeds, every member can see its address, and it stores what it serves and uploads it to them, which takes disk space and bandwidth. It only works while your Puddle is on.")
                            }
                            RowLayout {
                                Layout.topMargin: 6
                                spacing: 12
                                Label { text: qsTr("Seed this Pool"); font.bold: true; Layout.fillWidth: true; Layout.maximumWidth: 420 }
                                Switch {
                                    objectName: "poolSeedSwitch"
                                    checked: settings.pools.seeding
                                    onClicked: {
                                        settings.status = ""
                                        settings.pools.setSeeding(checked)
                                        checked = Qt.binding(() => settings.pools.seeding)
                                    }
                                    Accessible.name: qsTr("Seed this Pool")
                                }
                            }
                        }
                        SettingsGroup {
                            title: qsTr("Files")
                            Layout.fillWidth: true
                            Label {
                                Layout.fillWidth: true
                                Layout.maximumWidth: 520
                                wrapMode: Text.Wrap
                                text: qsTr("Keep a copy of every file shared in the Pool, not only those you open. Admins do unless they turn it off.")
                            }
                            RowLayout {
                                spacing: 12
                                Label { text: qsTr("Keep every file"); font.bold: true; Layout.fillWidth: true; Layout.maximumWidth: 420 }
                                Switch {
                                    objectName: "poolKeepFiles"
                                    checked: settings.pools.keepFiles
                                    onClicked: {
                                        settings.status = ""
                                        settings.pools.setKeepFiles(checked)
                                        checked = Qt.binding(() => settings.pools.keepFiles)
                                    }
                                    Accessible.name: qsTr("Keep every file")
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
