import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import Puddle.Files
import "../components"
import "../theme"

// The open Pool's channel, laid out as a Pond's (PondPage.qml): its messages and files, and the box to write in.
Item {
    id: page

    objectName: "poolPage"
    required property var chats
    readonly property var pools: chats.pools
    property bool sidebarShown: true
    property bool contextShown: false
    signal toggleSidebar()
    signal toggleContext()
    property var video: null           // CallVideo
    property var view: null            // the shell's video pane state
    property var backend: null
    readonly property var ponds: chats.ponds // the voice you are in is kept there
    readonly property bool voiceChannel: {
        for (let i = 0; i < pools.channels.count; i++)
            if (pools.channels.get(i).id === pools.channel)
                return pools.channels.get(i).kind === "voice"
        return false
    }
    readonly property bool inVoiceHere: ponds.voicePool !== "" && ponds.voicePool === pools.current && ponds.voiceChannel === pools.channel
                                        && ponds.voiceState !== "" && ponds.voiceState !== "ended"

    readonly property bool canSend: pools.channel !== "" && pools.isMember

    function send() {
        const t = input.text.trim()
        if (composer.items.count > 0) {
            composer.caption = t
            composer.send(t, "")
        } else {
            if (t === "") return
            pools.send(t)
        }
        input.text = ""
        list.stickToEnd = true
    }
    function clock(d) { return d.toLocaleTimeString(Qt.locale(), Locale.ShortFormat) }

    Composer {
        id: composer
        property string caption: ""
        chats: page.chats
        target: page.pools.channel !== "" ? page.pools.sendPath() : ""
        onRefused: why => page.chats.failed(why)
        onFailed: why => {
            page.chats.failed(why)
            if (input.text === "") input.text = caption
        }
        onSent: { caption = ""; page.pools.refresh() }
    }
    FileActions {
        id: fileActions
        chats: page.chats
        onFailed: why => page.chats.failed(why)
    }
    FileDialog {
        id: picker
        title: qsTr("Choose files to send")
        fileMode: FileDialog.OpenFiles
        onAccepted: composer.add(selectedFiles)
    }
    DropArea {
        anchors.fill: parent
        enabled: page.canSend
        onDropped: drop => composer.add(drop.urls)
    }
    Connections {
        target: page.pools
        function onChannelChanged() { list.stickToEnd = true; composer.clear() }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: Theme.headerHeight
            color: "transparent"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 8
                PanelToggle { glyph: "layout-sidebar"; label: qsTr("Channels"); active: page.sidebarShown; onClicked: page.toggleSidebar() }
                Icon { glyph: page.voiceChannel ? "volume" : "hash"; size: 20; opacity: 0.6; visible: page.pools.channel !== "" }
                Label { textFormat: Text.PlainText; objectName: "poolChannelTitle"; text: page.pools.channelName; font.bold: true; font.pixelSize: 16; Layout.fillWidth: true; elide: Text.ElideRight }
                Button {
                    objectName: "poolJoinVoice"
                    visible: page.voiceChannel && !page.inVoiceHere && page.pools.isMember
                    text: qsTr("Join voice")
                    onClicked: page.pools.joinVoice(page.pools.channel)
                }
                PanelToggle { glyph: "layout-sidebar-right"; label: qsTr("Members"); active: page.contextShown; onClicked: page.toggleContext() }
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.hairline }
        }

        VideoPane {
            id: videoPane
            // in this channel's voice, and someone's camera or screen is on
            readonly property bool here: page.inVoiceHere && page.ponds.voiceState === "active"
            visible: here && page.video !== null && page.view !== null && !page.view.popped
            video: page.video
            view: page.view
            backend: page.backend
            chats: page.chats
            people: page.ponds.voicePeople.filter(id => id !== page.pools.myId)
            nameOf: key => page.pools.nameOf(key)
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.topMargin: 8
            Layout.preferredHeight: page.view ? Math.max(160, page.height * page.view.share) : 0
            Layout.fillHeight: page.view !== null && page.view.full
        }

        ScrollList {
            id: list
            objectName: "poolMessageList"
            visible: !(videoPane.visible && page.view.full)
            Layout.fillWidth: true
            Layout.fillHeight: true
            model: page.pools.messages
            property bool stickToEnd: true
            readonly property bool atBottom: contentY + height >= originY + contentHeight - 4
            onCountChanged: if (stickToEnd) Qt.callLater(positionViewAtEnd)
            onContentHeightChanged: if (stickToEnd) Qt.callLater(positionViewAtEnd)
            onUserScrolled: {
                stickToEnd = atBottom
                if (contentY - originY < height) page.pools.loadOlder()
            }
            header: Item {
                width: list.width
                height: welcome.implicitHeight + 32
                ColumnLayout {
                    id: welcome
                    visible: !page.pools.hasOlder && page.pools.channel !== ""
                    anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                    anchors.margins: 16
                    spacing: 4
                    Label { textFormat: Text.PlainText; text: qsTr("Welcome to #%1").arg(page.pools.channelName); font.bold: true; font.pixelSize: 22 }
                    Label { textFormat: Text.PlainText; text: qsTr("This is the start of the #%1 channel.").arg(page.pools.channelName); opacity: 0.6 }
                }
                Button {
                    anchors.centerIn: parent
                    visible: page.pools.hasOlder
                    text: qsTr("Load earlier messages")
                    onClicked: page.pools.loadOlder()
                }
            }
            footer: Item { width: list.width; height: 12 }

            delegate: Item {
                id: msg
                required property var model
                readonly property bool grouped: model.grouped === true
                readonly property bool mayDelete: page.pools.isMember && (model.mine === true || page.pools.isAuth)
                width: ListView.view.width
                implicitHeight: col.implicitHeight

                HoverHandler { id: hover }
                ContextTrigger { onRequested: (x, y) => ctx.popup(msg, x, y) }
                Menu {
                    id: ctx
                    MenuItem {
                        text: bodyText.selectedText !== "" ? qsTr("Copy") : qsTr("Copy text")
                        onTriggered: bodyText.selectedText !== "" ? bodyText.copy() : page.chats.copy(msg.model.text)
                    }
                    MenuItem {
                        objectName: "poolMsgDelete"
                        text: qsTr("Delete"); palette.text: Theme.danger
                        visible: msg.mayDelete; height: visible ? implicitHeight : 0
                        onTriggered: page.pools.deleteMessage(msg.model.id)
                    }
                }
                Rectangle { anchors.fill: parent; color: hover.hovered ? Theme.tint(palette.text, 0.05) : "transparent" }

                ColumnLayout {
                    id: col
                    width: parent.width
                    spacing: 0
                    RowLayout {
                        visible: msg.model.dayStart === true
                        Layout.fillWidth: true
                        Layout.margins: 16
                        Layout.bottomMargin: 4
                        spacing: 10
                        Rectangle { Layout.fillWidth: true; height: 1; color: palette.mid; opacity: 0.6 }
                        Label { text: new Date(msg.model.ts).toLocaleDateString(Qt.locale(), Locale.LongFormat); font.pixelSize: 11; font.bold: true; opacity: 0.6 }
                        Rectangle { Layout.fillWidth: true; height: 1; color: palette.mid; opacity: 0.6 }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.topMargin: msg.grouped ? 1 : 10
                        Layout.bottomMargin: 1
                        spacing: 12
                        Item {
                            Layout.preferredWidth: 40
                            Layout.preferredHeight: msg.grouped ? 1 : 40
                            Layout.alignment: Qt.AlignTop
                            Avatar { visible: !msg.grouped; chats: page.chats; name: msg.model.name || ""; hash: ""; size: 40 }
                            Label {
                                visible: msg.grouped && hover.hovered
                                anchors.horizontalCenter: parent.horizontalCenter
                                font.pixelSize: 10
                                opacity: 0.6
                                text: page.clock(new Date(msg.model.ts))
                            }
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            RowLayout {
                                visible: !msg.grouped
                                spacing: 8
                                Label { textFormat: Text.PlainText; objectName: "poolMessageName"; text: msg.model.name || ""; font.bold: true }
                                Label { text: new Date(msg.model.ts).toLocaleString(Qt.locale(), Locale.ShortFormat); font.pixelSize: 11; opacity: 0.55 }
                            }
                            MessageText {
                                id: bodyText
                                objectName: "poolMessageText"
                                visible: msg.model.locked === true || (msg.model.text || "") !== ""
                                Layout.fillWidth: true
                                opacity: msg.model.locked ? 0.5 : 1
                                font.italic: msg.model.locked === true
                                fallback: msg.model.locked ? qsTr("Sent before you were given the key to it") : msg.model.text || ""
                                format: msg.model.locked ? null : revealed => page.chats.formatted(msg.model.text || "", Theme.codeBack, Theme.quoteBar, Theme.spoiler, revealed)
                            }
                            MessageFiles {
                                visible: !!msg.model.files && msg.model.files.length > 0
                                Layout.fillWidth: true
                                Layout.maximumWidth: msg.width - 84
                                Layout.topMargin: 4
                                chats: page.chats
                                fetcher: page.pools
                                files: msg.model.files || []
                                messageId: msg.model.id
                                onViewMedia: (l, i) => fileActions.view(l, i)
                                onSaveFile: f => fileActions.save(f)
                                onOpenFile: f => fileActions.open(f)
                            }
                        }
                    }
                }
            }
        }

        AttachmentTray {
            composer: composer
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            Layout.topMargin: 8
        }
        Rectangle {
            id: box
            readonly property int pad: 6
            readonly property int buttonSize: 32
            Layout.fillWidth: true
            Layout.margins: 16
            Layout.topMargin: 8
            implicitHeight: Math.min(Math.max(input.implicitHeight, buttonSize + 2 * pad), 160)
            radius: Theme.buttonRadius
            color: Theme.card
            border.width: 1
            border.color: input.activeFocus ? Theme.accent : Theme.hairline
            opacity: page.canSend ? 1 : 0.6

            ScrollView {
                anchors.fill: parent
                anchors.margins: 1
                clip: true
                TextArea {
                    id: input
                    objectName: "poolComposer"
                    enabled: page.canSend
                    placeholderText: !page.pools.isMember ? qsTr("You are no longer a member here.") : qsTr("Message #%1").arg(page.pools.channelName)
                    wrapMode: TextArea.Wrap
                    selectByMouse: true
                    color: Theme.text
                    leftPadding: box.pad + box.buttonSize + 8
                    rightPadding: box.pad * 2 + box.buttonSize + 8
                    topPadding: Math.max(6, Math.round((box.buttonSize + 2 * box.pad - fontMetrics.height) / 2))
                    bottomPadding: topPadding
                    onTextChanged: if (length > 4000) remove(4000, length)
                    background: null
                    FontMetrics { id: fontMetrics; font: input.font }
                    FieldMenu {}
                    Accessible.name: qsTr("Message")
                    Keys.onShortcutOverride: event => markdownKeys.override(event)
                    Keys.onPressed: event => {
                        if (markdownKeys.press(input, event)) return
                        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && !(event.modifiers & Qt.ShiftModifier) && !inputMethodComposing) {
                            page.send()
                            event.accepted = true
                        } else if (event.matches(StandardKey.Paste) && composer.canPaste()) {
                            composer.paste()
                            event.accepted = true
                        }
                    }
                }
            }
            MarkdownKeys { id: markdownKeys }
            ToolButton {
                objectName: "poolAttachButton"
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                anchors.margins: box.pad
                width: box.buttonSize
                height: box.buttonSize
                enabled: page.canSend && !composer.sending
                icon.source: Theme.icon("paperclip"); icon.width: 18; icon.height: 18
                display: AbstractButton.IconOnly
                Accessible.name: qsTr("Add files")
                onClicked: picker.open()
            }
            ToolButton {
                objectName: "poolSendButton"
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: box.pad
                width: box.buttonSize
                height: box.buttonSize
                enabled: page.canSend && !composer.sending
                icon.source: Theme.icon("arrow-up"); icon.width: 18; icon.height: 18
                display: AbstractButton.IconOnly
                Accessible.name: qsTr("Send")
                onClicked: page.send()
            }
        }
    }
}
