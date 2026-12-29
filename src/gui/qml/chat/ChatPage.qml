import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import Puddle.Files
import "../components"
import "../theme"

// A direct message, laid out like Discord: no bubbles, each message a line of text under the name and time of who wrote it,
// following messages from the same person tucked under the first. Hover for reply, edit and delete.
Pane {
    id: page

    required property var chats
    property var video: null      // CallVideo: the call's cameras and screens
    property var backend: null
    property var view: null       // the shell's video pane state
    property bool narrow: false
    property bool sidebarShown: true    // the conversations card is open
    property var people: null     // the Shell: someone's card and menu (showCard, personMenuAt)
    signal toggleSidebar()
    property bool contextShown: false   // the side panel is open
    signal toggleContext()
    signal joinInvite(string link)

    // the invite a message is, if it is nothing else; "" for any other message
    function inviteIn(body) {
        const t = (body || "").trim()
        return /^(pool:\/\/\S+[?&]pool=|pond:\/\/\S+[?&]invite=)\S+$/.test(t) ? t : ""
    }

    padding: 0
    background: null   // the conversation sits straight on the window's canvas

    readonly property var messages: chats.messages
    readonly property bool canSend: chats.currentState === "active"
    readonly property var pondDm: chats.currentPondDm   // through a Pond (docs/pond-dms.md); {} for any other
    property string replyId: ""
    property string replyName: ""
    property string replyText: ""
    property string editingId: ""
    property var drafts: ({})
    property string draftOwner: ""

    readonly property string timeFormat: Qt.locale().timeFormat(Locale.ShortFormat).replace(/[:.]ss/, "")
    function clock(d) { return Qt.formatTime(d, timeFormat) }
    function dayLabel(ts) {
        const d = new Date(ts), now = new Date()
        const midnight = x => new Date(x.getFullYear(), x.getMonth(), x.getDate()).getTime()
        const days = Math.round((midnight(now) - midnight(d)) / 86400000)
        const time = clock(d)
        if (days === 0) return qsTr("Today at %1").arg(time)
        if (days === 1) return qsTr("Yesterday at %1").arg(time)
        return Qt.formatDate(d, Locale.ShortFormat) + " " + time
    }
    function dividerLabel(ts) {
        return new Date(ts).toLocaleDateString(Qt.locale(), Locale.LongFormat)
    }
    // In a group the delivery reported is the worst of what became of it for each member, so "not delivered yet" means someone is away: say that,
    // not that "the group" cannot be reached. A first try gets a few seconds before it is called waiting.
    property real nowMs: Date.now()
    Timer { interval: 2000; running: page.visible && page.chats.currentIsGroup; repeat: true; onTriggered: page.nowMs = Date.now() }
    function waitingOnGroup(m) {
        if (!page.chats.currentIsGroup) return false
        return m.deliveryState === "retrying" || (m.deliveryState === "queued" && page.nowMs - m.ts > 6000)
    }
    function startReply(m) {
        replyId = m.id; replyName = m.senderName; replyText = m.body ? page.chats.plainText(m.body).slice(0, 100) : ""
        input.forceActiveFocus()
    }
    function clearReply() { replyId = ""; replyName = ""; replyText = "" }
    function send() {
        const t = input.text.trim()
        if (!canSend) return
        if (composer.count > 0) {          // files, with the words as their caption
            if (!composer.send(t, replyId)) return
            composer.caption = t
        } else {
            if (t === "") return
            chats.send(t, replyId)
        }
        input.text = ""
        clearReply()
        list.stickToEnd = true
    }

    // the files waiting to go with the next message: chosen with the paperclip, dropped on the page, or pasted
    Composer {
        id: composer
        property string caption: ""        // the words that went with them, given back if they could not be sent
        chats: page.chats
        onRefused: why => page.chats.failed(why)
        onFailed: why => {
            page.chats.failed(why)
            if (input.text === "") input.text = caption
        }
        onSent: caption = ""
    }
    // ---- the files of messages: saved where the owner says, opened with the system's app, photos and videos shown here ----
    FileActions {
        id: fileActions
        chats: page.chats
        onFailed: why => page.chats.failed(why)
    }
    function saveFile(f) { fileActions.save(f) }
    function openFile(f) { fileActions.open(f) }

    FileDialog {
        id: picker
        title: qsTr("Choose files to send")
        fileMode: FileDialog.OpenFiles
        onAccepted: composer.add(selectedFiles)
    }
    // Up in an empty box edits your last message, like Discord.
    function editLast() {
        for (let i = messages.count - 1; i >= 0; i--) {
            const m = chats.messageAt(i)
            if (m.outgoing && !m.deleted) { editingId = m.id; return }
        }
    }

    // each chat keeps its own unsent text
    Connections {
        target: page.chats
        function onCurrentChanged() {
            const d = page.drafts
            if (page.draftOwner !== "") d[page.draftOwner] = input.text
            page.draftOwner = page.chats.current
            input.text = d[page.draftOwner] || ""
            page.drafts = d
            page.clearReply()
            page.editingId = ""
            list.stickToEnd = true
            if (page.chats.current !== "") input.forceActiveFocus()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // header
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: Theme.headerHeight
            color: "transparent"
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 10
                PanelToggle { objectName: "sidebarButton"; glyph: "layout-sidebar"; label: qsTr("Conversations"); active: page.sidebarShown; onClicked: page.toggleSidebar() }
                Avatar {
                    objectName: "chatHeaderAvatar"
                    chats: page.chats; name: page.chats.currentName; hash: page.chats.currentAvatar; tint: page.chats.currentColor; size: 28
                    badge: page.chats.currentIsPondDm ? page.chats.currentPondDm.pondIcon || "" : ""
                    badgeName: page.chats.currentIsPondDm ? page.chats.currentPondDm.pondName || "" : ""
                }
                Label { text: page.chats.currentName; font.bold: true; font.pixelSize: 16; elide: Text.ElideRight; Layout.fillWidth: true }
                // ring this friend, or start a call in this group or join the one going on (docs/calls.md); one call at a time
                ToolButton {
                    id: callButton
                    objectName: "callButton"
                    // how many are in this group's call, kept fresh as calls come and go
                    property int inGroupCall: 0
                    function update() { inGroupCall = page.chats.currentIsGroup ? page.chats.calls.groupCall(page.chats.current) : 0 }
                    Component.onCompleted: update()
                    Connections {
                        target: page.chats.calls
                        function onGroupCallsChanged() { callButton.update() }
                    }
                    Connections {
                        target: page.chats
                        function onCurrentChanged() { callButton.update() }
                    }
                    visible: page.chats.current !== "" && page.canSend && !page.chats.currentIsPondDm
                    enabled: page.chats.calls.state === ""
                    icon.source: Theme.icon("phone")
                    icon.width: Theme.iconSize
                    icon.height: Theme.iconSize
                    display: inGroupCall > 0 ? AbstractButton.TextBesideIcon : AbstractButton.IconOnly
                    text: inGroupCall > 0 ? qsTr("Join (%1)").arg(inGroupCall) : ""
                    Accessible.name: !page.chats.currentIsGroup ? qsTr("Call %1").arg(page.chats.currentName)
                        : inGroupCall > 0 ? qsTr("Join the call in %1").arg(page.chats.currentName)
                        : qsTr("Start a call in %1").arg(page.chats.currentName)
                    ToolTip.text: Accessible.name
                    ToolTip.visible: hovered
                    onClicked: page.chats.currentIsGroup ? page.chats.calls.callGroup(page.chats.current) : page.chats.calls.call(page.chats.current)
                }
                PanelToggle {
                    objectName: "contextButton"
                    visible: page.chats.current !== "" && !page.chats.currentIsPondDm
                    glyph: "layout-sidebar-right"
                    label: page.chats.currentIsGroup ? qsTr("Members") : qsTr("Profile")
                    active: page.contextShown
                    onClicked: page.toggleContext()
                }
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.hairline }
        }

        // through a Pond: what is true of it, and becoming friends or blocking from here
        Rectangle {
            objectName: "pondDmBanner"
            visible: page.chats.currentIsPondDm
            Layout.fillWidth: true
            implicitHeight: bannerCol.implicitHeight + 20
            color: Theme.tint(Theme.accent, 0.08)
            ColumnLayout {
                id: bannerCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 6
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.pixelSize: 12
                    text: qsTr("Only you and %1 can read these. %2 passes them on and sees that you write to each other, not what you write. It keeps none of it.")
                          .arg(page.pondDm.memberName || "").arg(page.pondDm.pondName || "")
                }
                Label {
                    objectName: "pondDmOffer"
                    visible: !!page.pondDm.offer && !page.pondDm.friend
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.bold: true
                    text: qsTr("%1 offers to be friends.").arg(page.pondDm.memberName || "")
                }
                RowLayout {
                    spacing: 8
                    Button {
                        objectName: "pondDmAcceptOffer"
                        visible: !!page.pondDm.offer && !page.pondDm.friend
                        text: qsTr("Accept")
                        onClicked: page.chats.acceptFriendOffer()
                    }
                    Button {
                        objectName: "pondDmBefriend"
                        visible: !page.pondDm.offer && !page.pondDm.friend && !page.pondDm.closed
                        enabled: !page.pondDm.offered
                        text: page.pondDm.offered ? qsTr("Friend offer sent") : qsTr("Add friend")
                        onClicked: page.chats.befriend()
                    }
                    Button {
                        objectName: "pondDmBlock"
                        text: page.pondDm.blocked ? qsTr("Unblock messages") : qsTr("Block messages")
                        onClicked: page.pondDm.blocked ? page.chats.dmUnblock(page.pondDm.member) : page.chats.dmBlock(page.pondDm.member)
                    }
                }
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.hairline }
        }

        // the call's video, while this is the call's chat
        VideoPane {
            id: videoPane
            readonly property var calls: page.chats.calls
            readonly property bool here: calls.state === "active" && calls.here &&
                                         page.chats.current === (calls.group !== "" ? calls.group : calls.user)
            visible: here && page.video !== null && page.view !== null && !page.view.popped
            video: page.video
            view: page.view
            backend: page.backend
            chats: page.chats
            people: page.backend && page.backend.phone ? [] : calls.people   /* a phone's keys are its leg's, not ids */
            nameOf: key => key === "" ? calls.name : key.startsWith("slot:") ? page.chats.nameOf(calls.slotUser(parseInt(key.substring(5))))
                                                                              : page.chats.nameOf(key)
            avatarOf: key => key === "" ? page.chats.avatarOf(calls.user) : key.startsWith("slot:") ? page.chats.avatarOf(calls.slotUser(parseInt(key.substring(5))))
                                                                                    : page.chats.avatarOf(key)
            selfPlace: calls.group !== "" ? "group:" + calls.group : "dm:" + calls.user
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.topMargin: 8
            Layout.preferredHeight: page.view ? Math.max(160, page.height * page.view.share) : 0
            Layout.fillHeight: page.view !== null && page.view.full
        }
        // the split between the video and the messages: dragged to make either bigger
        Rectangle {
            objectName: "videoSplit"
            visible: videoPane.visible && !page.view.full
            Layout.fillWidth: true
            implicitHeight: 7
            color: splitDrag.containsMouse || splitDrag.pressed ? Theme.tint(Theme.text, Theme.hover) : "transparent"
            Rectangle { anchors.centerIn: parent; width: 40; height: 3; radius: 2; color: Theme.hairline }
            MouseArea {
                id: splitDrag
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.SplitVCursor
                property real startY: 0
                property real startShare: 0
                onPressed: mouse => { startY = mapToItem(page, 0, mouse.y).y; startShare = page.view.share }
                onPositionChanged: mouse => {
                    if (pressed)
                        page.view.share = Math.max(0.2, Math.min(0.8, startShare + (mapToItem(page, 0, mouse.y).y - startY) / page.height))
                }
            }
        }

        // the messages
        ScrollList {
            id: list
            objectName: "messageList"
            visible: !(videoPane.visible && page.view.full)
            Layout.fillWidth: true
            Layout.fillHeight: true
            model: page.messages
            property bool stickToEnd: true
            // (the list starts at originY, which is negative while the "loading earlier messages" header is there)
            readonly property bool atBottom: contentY + height >= originY + contentHeight - 4

            onCountChanged: if (stickToEnd) Qt.callLater(positionViewAtEnd)
            onContentHeightChanged: {
                if (stickToEnd) Qt.callLater(positionViewAtEnd)
                fillTimer.restart()
            }
            // too short to scroll, so scrolling cannot ask for more: fill the window. (Looked at once things have settled: while rows are being
            // measured the list's height is an estimate, and can briefly say "short" when it is not.)
            Timer {
                id: fillTimer
                interval: 300
                onTriggered: if (list.contentHeight <= list.height && page.chats.hasOlder) page.chats.loadOlder()
            }
            // scrolling away from the end stops following; reaching the end follows again
            onUserScrolled: {
                stickToEnd = atBottom
                // ask for the page before once you are within a screenful of the top (and not at the top itself: where that is moves as rows are measured)
                if (contentY - originY < height && page.chats.hasOlder) page.chats.loadOlder()
            }

            header: Item {
                width: list.width
                height: page.chats.hasOlder ? 40 : 0
                Label { anchors.centerIn: parent; visible: page.chats.hasOlder; opacity: 0.55; text: qsTr("Loading earlier messages…") }
            }
            // a line's room between the newest message and the box you type in
            footer: Item {
                width: list.width
                height: lineHeight.height
                FontMetrics { id: lineHeight }
            }

            delegate: Item {
                id: msg
                readonly property string invite: model.deleted === true ? "" : page.inviteIn(model.body)
                required property var model
                readonly property bool mine: model.outgoing === true
                readonly property bool grouped: model.grouped === true
                readonly property bool notice: model.kind === "notice"
                readonly property bool editing: page.editingId === model.id
                width: ListView.view.width
                implicitHeight: col.implicitHeight

                HoverHandler { id: hover }
                // on their name or picture, the menu about them; anywhere else, the message's
                ContextTrigger {
                    active: !msg.notice
                    onRequested: (x, y) => {
                        for (const it of [msgAvatar, msgName]) {
                            const p = msg.mapToItem(it, x, y)
                            if (it.visible && it.contains(p) && page.people)
                                return page.people.personMenuAt(it, p.x, p.y, msg.model.sender)
                        }
                        ctx.popup(msg, x, y)
                    }
                }

                Menu {
                    id: ctx
                    // with some words selected it copies those, otherwise the whole message
                    MenuItem {
                        objectName: "msgCopy"
                        text: bodyText.selectedText !== "" ? qsTr("Copy") : qsTr("Copy text")
                        enabled: bodyText.selectedText !== "" || !!msg.model.body
                        onTriggered: bodyText.selectedText !== "" ? bodyText.copy() : page.chats.copy(msg.model.body)
                    }
                    MenuItem { objectName: "msgReply"; text: qsTr("Reply"); enabled: !msg.model.deleted; onTriggered: page.startReply(msg.model) }
                    MenuItem { objectName: "msgEdit"; text: qsTr("Edit"); visible: msg.mine && !msg.model.deleted; height: visible ? implicitHeight : 0; onTriggered: page.editingId = msg.model.id }
                    MenuSeparator { visible: msg.mine && !msg.model.deleted; height: visible ? implicitHeight : 0 }
                    MenuItem { objectName: "msgDelete"; text: qsTr("Delete…"); palette.text: Theme.danger; visible: msg.mine && !msg.model.deleted; height: visible ? implicitHeight : 0; onTriggered: confirm.ask(msg.model.id) }
                }

                // under the day's line, when there is one: it marks the message, not the day
                Rectangle {
                    y: dayLine.visible ? dayLine.y + dayLine.height + 4 : 0
                    width: parent.width
                    height: parent.height - y
                    color: hover.hovered || msg.editing ? Theme.tint(palette.text, 0.05) : "transparent"
                }

                ColumnLayout {
                    id: col
                    width: parent.width
                    spacing: 0

                    // a new day
                    RowLayout {
                        id: dayLine
                        visible: msg.model.dayStart === true
                        Layout.fillWidth: true
                        Layout.margins: 16
                        Layout.bottomMargin: 4
                        spacing: 10
                        Rectangle { Layout.fillWidth: true; height: 1; color: palette.mid; opacity: 0.6 }
                        Label { text: page.dividerLabel(msg.model.ts); font.pixelSize: 11; font.bold: true; opacity: 0.6 }
                        Rectangle { Layout.fillWidth: true; height: 1; color: palette.mid; opacity: 0.6 }
                    }

                    // what it replies to
                    RowLayout {
                        visible: !msg.notice && msg.model.reply_to !== undefined
                        Layout.leftMargin: 72
                        Layout.rightMargin: 16
                        Layout.topMargin: 6
                        spacing: 6
                        Icon { glyph: "corner-up-left"; size: 14; opacity: 0.5 }
                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            font.pixelSize: 12
                            opacity: 0.7
                            text: msg.model.replyMissing === true ? qsTr("An earlier message")
                                  : "<b>" + (msg.model.replyName || "") + "</b>  " + (msg.model.replyText === "" ? "<i>" + qsTr("Message deleted") + "</i>" : page.chats.plainText(String(msg.model.replyText)).replace(/&/g, "&amp;").replace(/</g, "&lt;"))
                            textFormat: Text.StyledText
                        }
                    }

                    // something that happened to the group, between the messages
                    Label {
                        objectName: "groupNotice"
                        visible: msg.notice
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.topMargin: 6
                        Layout.bottomMargin: 6
                        horizontalAlignment: Text.AlignHCenter
                        wrapMode: Text.Wrap
                        font.pixelSize: 12
                        opacity: 0.6
                        text: msg.model.noticeText || ""
                    }

                    RowLayout {
                        visible: !msg.notice
                        Layout.fillWidth: true
                        Layout.leftMargin: 16
                        Layout.rightMargin: 16
                        Layout.topMargin: msg.grouped ? 1 : 10
                        Layout.bottomMargin: 1
                        spacing: 12

                        // the picture sits with the first line; later lines show the time on hover
                        Item {
                            Layout.preferredWidth: 40
                            Layout.preferredHeight: msg.grouped ? 1 : 40
                            Layout.alignment: Qt.AlignTop
                            Avatar {
                                id: msgAvatar
                                objectName: "messageAvatar"
                                visible: !msg.grouped
                                chats: page.chats; name: msg.model.senderName || ""; hash: msg.model.avatar || ""; tint: msg.model.tint || ""; size: 40
                                HoverHandler { cursorShape: Qt.PointingHandCursor }
                                TapHandler { onTapped: if (page.people) page.people.showCard(msgName, msg.model.sender) }
                            }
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
                                Label {
                                    id: msgName
                                    objectName: "messageSenderName"
                                    text: msg.model.senderName || ""; font.bold: true
                                    color: msg.model.tint ? msg.model.tint : palette.text /* their chosen colour, ours too */
                                    font.underline: senderHover.hovered
                                    HoverHandler { id: senderHover; cursorShape: Qt.PointingHandCursor }
                                    TapHandler { onTapped: if (page.people) page.people.showCard(msgName, msg.model.sender) }
                                }
                                Label { text: page.dayLabel(msg.model.ts); font.pixelSize: 11; opacity: 0.55 }
                            }
                            MessageText {
                                id: bodyText
                                objectName: "messageText"
                                visible: !msg.editing && msg.invite === "" && (msg.model.deleted === true || (msg.model.body || "") !== "" || !msg.model.files)
                                Layout.fillWidth: true
                                opacity: msg.model.deleted ? 0.5 : 1
                                font.italic: msg.model.deleted === true
                                fallback: msg.model.deleted ? qsTr("Message deleted") : msg.model.body || ""
                                format: msg.model.deleted ? null : revealed => page.chats.formatted(msg.model.body || "", Theme.codeBack, Theme.quoteBar, Theme.spoiler, revealed)
                                Accessible.name: msg.model.senderName + ": " + (rich !== "" ? page.chats.plainText(msg.model.body || "") : fallback)
                            }
                            InviteCard {
                                visible: !msg.editing && msg.invite !== ""
                                Layout.fillWidth: true
                                Layout.maximumWidth: 380
                                link: msg.invite
                                onJoin: page.joinInvite(msg.invite)
                            }
                            MessageFiles {
                                visible: msg.model.deleted !== true && !!msg.model.files && msg.model.files.length > 0
                                Layout.fillWidth: true
                                Layout.topMargin: 4
                                chats: page.chats
                                files: msg.model.files || []
                                messageId: msg.model.id
                                onViewMedia: (list, i) => fileActions.view(list, i)
                                onSaveFile: f => page.saveFile(f)
                                onOpenFile: f => page.openFile(f)
                            }
                            // what became of it, when it has not been delivered yet
                            RowLayout {
                                objectName: "deliveryNote"
                                visible: msg.mine && !!msg.model.deliveryState && !msg.model.deleted
                                Layout.fillWidth: true
                                spacing: 8
                                Label {
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    font.pixelSize: 11
                                    // a reason on a message still waiting means something answered that wasn't them (docs/streams.md)
                                    readonly property bool troubled: msg.model.deliveryState === "retrying" && !!msg.model.deliveryReason
                                    readonly property bool lost: msg.model.deliveryState === "undelivered"
                                    color: msg.model.deliveryState === "failed" || lost ? Theme.danger : troubled ? Theme.warning : palette.text
                                    opacity: msg.model.deliveryState === "failed" || lost || troubled ? 1 : 0.6
                                    text: page.waitingOnGroup(msg.model) ? qsTr("Waiting for group members to come online. It will be delivered when they do.")
                                          : msg.model.deliveryState === "queued" ? qsTr("Sending…")
                                          : msg.model.deliveryState === "retrying" ? qsTr("Not delivered to %1 yet: %2. Trying again at %3.").arg(page.chats.currentName).arg(msg.model.deliveryReason || qsTr("they can't be reached right now")).arg(page.clock(new Date(msg.model.deliveryNext)))
                                          : msg.model.deliveryState === "failed" ? qsTr("Not delivered: %1").arg(msg.model.deliveryReason || qsTr("unknown reason"))
                                          // their Levee kept it for them, then gave up before they came back (docs/levee.md, "Given up")
                                          : lost && msg.model.deliveryBack ? qsTr("Not delivered: it expired at their Levee before they came back. Send it again, or delete it?")
                                          : lost ? qsTr("Not delivered: it expired at their Levee before they came back. You can send it again once they are back.")
                                          : ""
                                }
                                Button {
                                    objectName: "resendButton"
                                    visible: msg.model.deliveryState === "undelivered" && msg.model.deliveryBack === true
                                    text: qsTr("Resend")
                                    onClicked: page.chats.resend(msg.model.id)
                                }
                                Button {
                                    objectName: "forgetButton"
                                    visible: msg.model.deliveryState === "undelivered" && (msg.model.deliveryBack === true || !page.chats.currentIsGroup)
                                    text: qsTr("Delete")
                                    onClicked: page.chats.forget(msg.model.id)
                                }
                                Button {
                                    objectName: "retryButton"
                                    visible: msg.model.deliveryState === "failed" || msg.model.deliveryState === "retrying"
                                    text: msg.model.deliveryState === "failed" ? qsTr("Retry") : qsTr("Try now")
                                    onClicked: page.chats.retry()
                                }
                            }
                            Label {
                                visible: msg.model.edited === true && !msg.model.deleted && !msg.editing
                                text: qsTr("(edited)")
                                font.pixelSize: 10
                                opacity: 0.5
                            }
                            // editing in place
                            ColumnLayout {
                                visible: msg.editing
                                Layout.fillWidth: true
                                TextArea {
                                    id: editor
                    objectName: "editor"
                                    Layout.fillWidth: true
                                    wrapMode: TextArea.Wrap
                                    selectByMouse: true
                                    onTextChanged: if (length > 4000) remove(4000, length)
                                    text: msg.editing ? (msg.model.body || "") : ""
                                    onVisibleChanged: if (visible) { forceActiveFocus(); cursorPosition = length }
                                    FieldMenu {}
                                    Keys.onShortcutOverride: event => markdownKeys.override(event)
                                    Keys.onPressed: event => {
                                        if (markdownKeys.press(editor, event)) return
                                        if (event.key === Qt.Key_Escape) { page.editingId = ""; event.accepted = true }
                                        else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && !(event.modifiers & Qt.ShiftModifier) && !inputMethodComposing) {
                                            if (text.trim() !== "" && text.trim() !== msg.model.body) page.chats.edit(msg.model.id, text)
                                            page.editingId = ""
                                            event.accepted = true
                                        }
                                    }
                                }
                                Label { font.pixelSize: 11; opacity: 0.6; text: qsTr("Enter to save, Esc to cancel") }
                            }
                        }
                    }
                }

                // hover tools
                Row {
                    visible: hover.hovered && !msg.notice && !msg.editing && !msg.model.deleted
                    anchors.right: parent.right
                    anchors.rightMargin: 16
                    y: msg.model.dayStart === true ? 34 : 0
                    spacing: 0
                    Rectangle {
                        width: tools.implicitWidth + 4; height: 30; radius: Theme.radius
                        color: Theme.card; border.color: Theme.hairline
                        Row {
                            id: tools
                            anchors.centerIn: parent
                            ToolButton { objectName: "replyButton"; icon.source: Theme.icon("arrow-back-up"); icon.width: Theme.iconSize; icon.height: Theme.iconSize; display: AbstractButton.IconOnly; Accessible.name: qsTr("Reply"); ToolTip.text: qsTr("Reply"); ToolTip.visible: hovered; onClicked: page.startReply(msg.model) }
                            ToolButton { objectName: "editButton"; visible: msg.mine; icon.source: Theme.icon("pencil"); icon.width: Theme.iconSize; icon.height: Theme.iconSize; display: AbstractButton.IconOnly; Accessible.name: qsTr("Edit"); ToolTip.text: qsTr("Edit"); ToolTip.visible: hovered; onClicked: page.editingId = msg.model.id }
                            ToolButton { objectName: "deleteButton"; visible: msg.mine; icon.source: Theme.icon("trash"); icon.width: Theme.iconSize; icon.height: Theme.iconSize; display: AbstractButton.IconOnly; Accessible.name: qsTr("Delete"); ToolTip.text: qsTr("Delete"); ToolTip.visible: hovered; onClicked: confirm.ask(msg.model.id) }
                        }
                    }
                }
            }

            Label {
                anchors.centerIn: parent
                width: parent.width - 48
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                opacity: 0.55
                visible: list.count === 0
                text: qsTr("This is the start of your conversation with %1.").arg(page.chats.currentName)
            }
        }

        // jump back down after scrolling up
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: 0
            Button {
                visible: !list.atBottom && list.count > 0
                anchors.right: parent.right
                anchors.rightMargin: 24
                y: -44
                text: qsTr("Latest")
                icon.source: Theme.icon("arrow-down")
                icon.width: 16
                icon.height: 16
                onClicked: { list.stickToEnd = true; list.positionViewAtEnd() }
            }
        }

        // replying to
        Rectangle {
            visible: page.replyId !== ""
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            implicitHeight: 30
            color: Theme.tint(palette.text, 0.08)
            radius: Theme.radius
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                Label { Layout.fillWidth: true; elide: Text.ElideRight; font.pixelSize: 12; textFormat: Text.StyledText; text: qsTr("Replying to <b>%1</b>  %2").arg(page.replyName).arg(page.replyText.replace(/&/g, "&amp;").replace(/</g, "&lt;")) }
                ToolButton { icon.source: Theme.icon("x"); icon.width: Theme.iconSize; icon.height: Theme.iconSize; display: AbstractButton.IconOnly; Accessible.name: qsTr("Cancel reply"); onClicked: page.clearReply() }
            }
        }

        // the files that go with the next message
        AttachmentTray {
            composer: composer
            Layout.fillWidth: true
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            Layout.topMargin: 8
        }

        // the box: one line is a pill; it grows with the text. The send button sits in its bottom right corner, the same distance from the top, the
        // bottom and the right edge as the text is from the top and bottom.
        Rectangle {
            id: box
            readonly property int pad: 6          // from the edge to the button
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
                id: scroller
                anchors.fill: parent
                anchors.margins: 1
                clip: true
                TextArea {
                    id: input
                    objectName: "composer"
                    enabled: page.canSend
                    placeholderText: page.canSend ? qsTr("Message %1").arg(page.chats.currentName)
                                     : page.pondDm.closed === "left" ? qsTr("You or they are no longer in %1. You can read the history.").arg(page.pondDm.pondName)
                                     : page.pondDm.closed === "not_accepted" ? qsTr("They don't take direct messages in %1.").arg(page.pondDm.pondName)
                                     : page.pondDm.closed === "dms_off" ? qsTr("%1 doesn't pass on direct messages.").arg(page.pondDm.pondName)
                                     : page.chats.currentState === "closed" ? qsTr("This stream is closed. You can read the history.")
                                     : qsTr("You can write once %1 has accepted.").arg(page.chats.currentName)
                    wrapMode: TextArea.Wrap
                    selectByMouse: true
                    color: Theme.text
                    // the same above and below a single line as beside the button; the text keeps clear of the buttons either side
                    leftPadding: box.pad + box.buttonSize + 8
                    rightPadding: box.pad * 2 + 2 * box.buttonSize + 10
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
                        } else if (event.key === Qt.Key_Up && text === "") {
                            page.editLast()
                            event.accepted = true
                        } else if (event.key === Qt.Key_Escape && page.replyId !== "") {
                            page.clearReply()
                            event.accepted = true
                        } else if (event.matches(StandardKey.Paste) && composer.canPaste()) { // a picture or files: they go with the message
                            composer.paste()
                            event.accepted = true
                        }
                    }
                }
            }

            ToolButton {
                id: emojiButton
                objectName: "emojiButton"
                anchors.right: sendButton.left
                anchors.bottom: parent.bottom
                anchors.margins: box.pad
                anchors.rightMargin: 0
                width: box.buttonSize
                height: box.buttonSize
                enabled: page.canSend
                text: "🙂"
                font.pixelSize: 18
                Accessible.name: qsTr("Emoji")
                ToolTip.text: qsTr("Emoji"); ToolTip.visible: hovered
                onClicked: {
                    const p = emojiButton.mapToItem(page, emojiButton.width, 0)
                    emojiPicker.x = Math.max(8, p.x - emojiPicker.width)
                    emojiPicker.y = p.y - emojiPicker.height - 8
                    emojiPicker.open()
                }
            }

            ToolButton {
                id: attachButton
                objectName: "attachButton"
                anchors.left: parent.left
                anchors.bottom: parent.bottom
                anchors.margins: box.pad
                width: box.buttonSize
                height: box.buttonSize
                enabled: page.canSend && !composer.sending
                icon.source: Theme.icon("paperclip"); icon.width: 18; icon.height: 18
                display: AbstractButton.IconOnly
                Accessible.name: qsTr("Add files")
                ToolTip.text: qsTr("Add files"); ToolTip.visible: hovered
                onClicked: picker.open()
            }

            Rectangle {
                id: sendButton
                objectName: "sendButton"
                readonly property bool ready: page.canSend && !composer.sending && (input.text.trim() !== "" || composer.ready)
                // a long message brings a scroll bar to the right edge (as in Discord): the button makes room for it
                readonly property bool scrolls: input.implicitHeight > scroller.height
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: box.pad
                anchors.rightMargin: box.pad + (scrolls ? 10 : 0)
                Behavior on anchors.rightMargin { NumberAnimation { duration: 100 } }
                width: box.buttonSize
                height: box.buttonSize
                radius: width / 2
                color: !ready ? Theme.tint(Theme.text, Theme.hover) : sendTap.pressed ? Theme.primaryPressed : Theme.primary
                Behavior on color { ColorAnimation { duration: 90 } }
                activeFocusOnTab: ready
                Accessible.role: Accessible.Button
                Accessible.name: qsTr("Send")
                Accessible.onPressAction: page.send()
                Keys.onSpacePressed: page.send()
                Keys.onReturnPressed: page.send()
                Icon { anchors.centerIn: parent; glyph: "arrow-up"; size: 18; color: sendButton.ready ? "white" : Theme.tint(Theme.text, 0.4) }
                Rectangle { anchors.fill: parent; anchors.margins: -3; radius: width / 2; color: "transparent"; border.width: 2; border.color: Theme.accent; visible: sendButton.activeFocus }
                HoverHandler { cursorShape: sendButton.ready ? Qt.PointingHandCursor : Qt.ArrowCursor }
                TapHandler {
                    id: sendTap
                    enabled: sendButton.ready
                    onTapped: { page.send(); input.forceActiveFocus() }
                }
            }
        }
    }

    MarkdownKeys { id: markdownKeys }
    EmojiPicker {
        id: emojiPicker
        objectName: "composerEmojiPicker"
        onPicked: emoji => { input.insert(input.cursorPosition, emoji); input.forceActiveFocus() }
    }

    // files dropped anywhere on the conversation go with the next message
    DropArea {
        id: dropArea
        objectName: "dropArea"
        anchors.fill: parent
        enabled: page.canSend && !composer.sending
        onEntered: drag => { if (!drag.hasUrls) drag.accepted = false }
        onDropped: drop => {
            composer.add(drop.urls)
            drop.accept(Qt.CopyAction)
            input.forceActiveFocus()
        }
        Rectangle {
            anchors.fill: parent
            anchors.margins: 8
            visible: dropArea.containsDrag
            radius: Theme.radiusLarge
            color: Theme.tint(Theme.accent, 0.12)
            border.width: 2
            border.color: Theme.accent
            Label { anchors.centerIn: parent; text: qsTr("Drop to add to your message"); font.pixelSize: 16; font.bold: true }
        }
    }

    Dialog {
        id: confirm
        property string target: ""
        function ask(id) { target = id; open() }
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Delete message")
        standardButtons: Dialog.Cancel | Dialog.Ok
        Label { text: qsTr("Delete this message for both of you?") }
        onAccepted: page.chats.remove(target)
    }
}
