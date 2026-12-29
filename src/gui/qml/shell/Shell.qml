import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"
import "../chat"
import "../dialogs"
import "../settings"

// The main window: a canvas with the open conversation (or the settings) straight on it, and two cards floating on it. At the left, one card holds
// the rail (home, then the Ponds) and the list of conversations, or of the open Pond's channels; at the right, the panel about the open
// conversation (members, or the person's profile) or the Pond's members. A little circle at the top of the conversation folds each card away. When narrow, the conversation has the whole window and
// the left card slides in over it, as a drawer, when the circle is pressed.
Pane {
    id: shell
    padding: 0
    background: Rectangle { color: Theme.canvas }
    // the owner's text and accent colours reach every control in the window (menus and dialogs are windows of their own, and keep the system's)
    palette.windowText: Theme.text
    palette.text: Theme.text
    palette.buttonText: Theme.text
    palette.highlight: Theme.accent

    required property var backend
    readonly property var chats: backend.chats

    // the video pane's (VideoPane.qml): shared by the page it is in and the window it pops out to
    QtObject {
        id: videoView
        objectName: "videoView"
        property bool full: false      // covers the messages
        property bool popped: false    // in a window of its own
        property string pinned: ""     // the tile shown large
        property real share: 0.5       // how much of the page it takes, above the messages
    }
    // the call's chat is open, so its video is in that chat's pane
    readonly property bool videoInPage: page === "chat" && chats.calls.state === "active" &&
                                        chats.current === (chats.calls.group !== "" ? chats.calls.group : chats.calls.user)
    // whose a tile is, wherever the pane is: a Pond voice channel's member, or a call's friend or member
    function videoName(key) {
        if (chats.ponds.voiceState === "active" && chats.calls.state === "")
            return chats.ponds.voicePool !== "" ? chats.nameOf(key) : chats.ponds.nameOf(key)
        if (key === "")
            return chats.calls.name
        if (key.startsWith("slot:"))
            return chats.nameOf(chats.calls.slotUser(parseInt(key.substring(5))))
        return chats.nameOf(key)
    }
    // the pane, popped out
    Window {
        id: videoWindow
        objectName: "videoWindow"
        title: qsTr("Puddle: video")
        width: 960
        height: 600
        color: "black"
        visible: videoView.popped && shell.backend.video.running
        onClosing: videoView.popped = false
        // put back (or the call over): the main window has the keyboard again
        onVisibleChanged: if (!visible && shell.Window.window) shell.Window.window.requestActivate()
        VideoPane {
            anchors.fill: parent
            inWindow: true
            video: shell.backend.video
            view: videoView
            backend: shell.backend
            chats: shell.chats
            people: shell.backend.phone ? [] : shell.chats.calls.state !== "" ? shell.chats.calls.people
                                                                                : shell.chats.ponds.voicePeople.filter(id => id !== shell.backend.myId)
            nameOf: key => shell.videoName(key)
            readonly property bool inCall: shell.chats.calls.state !== ""
            avatarOf: key => inCall ? shell.chats.avatarOf(key) : shell.ponds.avatarOf(key)
            selfPlace: inCall ? (shell.chats.calls.group !== "" ? "group:" + shell.chats.calls.group : "dm:" + shell.chats.calls.user)
                              : "pond:" + shell.ponds.voicePond
        }
    }
    readonly property var ponds: chats.ponds
    readonly property var pools: chats.pools
    readonly property bool wide: width >= Theme.wideBreakpoint
    // "home" (nothing open), "chat", "pond" (a Pond's channel), "pool" (a Pool's) or "log" (the settings, for now)
    property string page: "home"
    // the side panel (members, or the person's profile): beside the conversation when the window is wide enough, a drawer over it when not
    property bool showContext: true
    property bool showSidebar: true   // the left card, when the window is wide enough to have it beside the conversation
    readonly property bool contextInline: width >= Theme.contextBreakpoint
    readonly property bool contextVisible: contextWanted && (contextInline ? showContext : contextDrawer.opened)
    function toggleContext() {
        if (contextInline) showContext = !showContext
        else if (contextDrawer.opened) contextDrawer.close()
        else contextDrawer.open()
    }
    // the side panel: a friend's profile or a group's members, or a Pond's members; none beside a conversation through a Pond (its banner says what there is to say)
    readonly property bool contextWanted: (page === "chat" && chats.current !== "" && !chats.currentIsPondDm) || (page === "pond" && ponds.current !== "") || (page === "pool" && pools.current !== "")
    // the conversations: beside the page when wide, a drawer over it when narrow
    readonly property bool sidebarOpen: wide ? showSidebar : sidebarDrawer.opened
    function toggleSidebar() {
        if (wide) showSidebar = !showSidebar
        else if (sidebarDrawer.opened) sidebarDrawer.close()
        else sidebarDrawer.open()
    }
    // Alt+Up / Alt+Down walk through the conversations, whichever of the two holds the list
    function step(delta) { const l = wide ? sidebarInline : sidebarInDrawer; if (l.item) l.item.step(delta) }
    // ---- someone's card and menu (a click, or a right-click, on their name or picture), wherever they are shown ----
    function cardFor(id) {
        if (page === "pond") {
            const c = ponds.card(id)
            c.friend = chats.person(id).state === "active"
            return c
        }
        return chats.card(id)
    }
    function showCard(item, id) { profileCard.showFor(item, cardFor(id)) }
    function personMenuAt(item, x, y, id) { personMenu.anchor = item; personMenu.popup(item, x, y, cardFor(id)) }
    function openPond(id) { sidebarDrawer.close(); chats.close(); ponds.open(id); page = "pond" }
    function openPool(id) { sidebarDrawer.close(); chats.close(); pools.open(id); page = "pool" }
    function joinPond(link) { sidebarDrawer.close(); joinPondDialog.show(link) }

    // theme.yaml: the owner's colours and sizes
    Binding { target: Theme; property: "overrides"; value: shell.backend.themeValues }

    // (the page changes first, so closing the chat is not mistaken for the chat going away)
    function goHome() { sidebarDrawer.close(); page = "home"; chats.close() }
    // the conversation most recently open, which the Home button goes back to ({} until one was opened, or once it is gone)
    property var lastChat: ({})
    // the call's conversation, or the Pond voice channel you are in (a click on the voice panel's name)
    function goToCall() { chats.calls.group !== "" ? openChat(chats.calls.group, "group") : openChat(chats.calls.user, "dm") }
    function goToVoice() {
        if (ponds.voicePool !== "") {
            const room = ponds.voiceChannel
            if (page !== "pool" || pools.current !== ponds.voicePool)
                openPool(ponds.voicePool)
            pools.openChannel(room)
            return
        }
        const pond = ponds.voicePond, channel = ponds.voiceChannel
        if (page !== "pond" || ponds.current !== pond)
            openPond(pond)
        ponds.openChannel(channel)
    }
    function goToVoiceOrCall() { ponds.voiceState !== "" ? goToVoice() : goToCall() }
    function openChat(id, kind) { sidebarDrawer.close(); chats.open(id, kind || "dm"); page = "chat"; lastChat = { id: id, kind: kind || "dm" } }
    // the Home button: back into the last conversation; from inside one it stays put (the empty page is for when there is nothing to go back to)
    function homeButton() {
        if (page === "chat") sidebarDrawer.close()
        else if (lastChat.id) openChat(lastChat.id, lastChat.kind)
        else goHome()
    }
    function openLog() { sidebarDrawer.close(); page = "log"; chats.close() }
    // A phone's back button (drawers close themselves on it): from a conversation or the settings, back to the list of
    // conversations. False when there is nowhere further back, and the app may go to the background.
    function back() {
        if (wide || sidebarDrawer.opened || contextDrawer.opened)
            return false
        sidebarDrawer.open()
        return true
    }
    // on a phone the list of conversations is where it starts
    Component.onCompleted: if ((backend.phone || Qt.platform.os === "android") && !wide) sidebarDrawer.open()
    function newConversation() { sidebarDrawer.close(); newConv.show(0) }
    function addFriend() { sidebarDrawer.close(); newConv.show(1) }

    // Messages in the open chat count as read only while someone can see the window.
    Binding {
        target: shell.chats
        property: "attentive"
        value: shell.Window.window ? (shell.Window.window.visible && shell.Window.window.active) : false
    }

    Connections {
        target: shell.chats
        // the open conversation went away (the group was left): nothing to show but the empty page
        function onCurrentChanged() { if (shell.page === "chat" && shell.chats.current === "") { shell.lastChat = ({}); shell.goHome() } }
        function onFailed(what) { toast.show(what) }
        function onGroupCreated(id) { shell.openChat(id, "group") }
        function onGroupRemoved(name) { toast.show(qsTr("You were removed from “%1”.").arg(name)) }
        function onPondDmOpened(id) { shell.openChat(id, "pond_dm") }
    }
    Connections {
        target: shell.pools
        function onFailed(what) { toast.show(what) }
        function onJoined(id) { shell.openPool(id) }
        function onInviteMade(link) { poolDialogs.showInvite(link) }
        function onNeedAddress() { poolDialogs.askAddress() }
        function onCurrentChanged() { if (shell.page === "pool" && shell.pools.current === "") shell.goHome() }
    }
    Connections {
        target: shell.ponds
        function onFailed(what) { toast.show(what) }
        function onAdminDone(what) { if (!pondSettings.opened) toast.show(what) }
        function onSettingsWanted(section) { pondSettings.show(section) }
        function onCheckout(url) { Qt.openUrlExternally(url); toast.show(qsTr("Pay in your browser: the Pond sees the payment a moment after.")) }
        function onAdminFailed(why) { if (!pondSettings.opened) toast.show(why) }
        function onJoined(id) { shell.openPond(id) }
        // the open Pond went away (we left it): nothing to show but the empty page
        function onCurrentChanged() { if (shell.page === "pond" && shell.ponds.current === "") shell.goHome() }
    }

    // The window cannot reach its own Puddle: say so, rather than showing stale lists as if they were current.
    Rectangle {
        id: offline
        visible: !shell.chats.connected
        z: 5
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: offlineLabel.implicitHeight + 12
        color: Theme.banner
        Label { id: offlineLabel; anchors.centerIn: parent; width: parent.width - 24; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.Wrap; color: "white"; text: qsTr("Can't reach your Puddle. Trying again…") }
        Accessible.role: Accessible.AlertMessage
        Accessible.name: offlineLabel.text
    }

    RowLayout {
        anchors.fill: parent
        anchors.margins: Theme.gap
        anchors.topMargin: (offline.visible ? offline.height : 0) + Theme.gap
        spacing: 0

        // the left card, when the window is wide enough to have it beside the page
        Item {
            id: leftSlot
            // (an invisible item gets no width from the layout, so it is shown while it opens)
            visible: shell.wide && (shell.showSidebar || slideWidth > 0)
            clip: true
            // the width is animated here, not on the layout's attached property
            property real slideWidth: shell.wide && shell.showSidebar ? Theme.railWidth + Theme.sidebarWidth + Theme.gap : 0
            Behavior on slideWidth { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
            Layout.fillHeight: true
            Layout.preferredWidth: slideWidth
            Layout.minimumWidth: 0
            Loader {
                id: sidebarInline
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                width: Theme.railWidth + Theme.sidebarWidth
                active: shell.wide
                sourceComponent: sidebarPanel
            }
        }

        // the page, straight on the canvas
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumWidth: 0

            HomePage {
                objectName: "homePage"
                anchors.fill: parent
                visible: shell.page === "home"
                chats: shell.chats
                narrow: !shell.wide
                sidebarShown: shell.sidebarOpen
                onNewConversation: shell.newConversation()
                onAddFriend: shell.addFriend()
                onToggleSidebar: shell.toggleSidebar()
            }
            LogPage {
                anchors.fill: parent
                visible: shell.page === "log"
                backend: shell.backend
                chats: shell.chats
                narrow: !shell.wide
                sidebarShown: shell.sidebarOpen
                onToggleSidebar: shell.toggleSidebar()
            }
            // one of the Pond's pages, where its channel would be (the Pond's docs/design.md, "Pages")
            PageView {
                anchors.fill: parent
                visible: shell.page === "pond" && shell.chats.ponds.page !== ""
                chats: shell.chats
                sidebarShown: shell.sidebarOpen
                contextShown: shell.contextVisible
                onToggleSidebar: shell.toggleSidebar()
                onToggleContext: shell.toggleContext()
            }
            PondPage {
                video: shell.backend.video
                backend: shell.backend
                view: videoView
                objectName: "pondPage"
                people: shell
                anchors.fill: parent
                visible: shell.page === "pond" && shell.chats.ponds.page === ""
                chats: shell.chats
                narrow: !shell.wide
                sidebarShown: shell.sidebarOpen
                contextShown: shell.contextVisible
                onToggleSidebar: shell.toggleSidebar()
                onToggleContext: shell.toggleContext()
            }
            PoolPage {
                video: shell.backend.video
                backend: shell.backend
                view: videoView
                anchors.fill: parent
                visible: shell.page === "pool"
                chats: shell.chats
                sidebarShown: shell.sidebarOpen
                contextShown: shell.contextVisible
                onToggleSidebar: shell.toggleSidebar()
                onToggleContext: shell.toggleContext()
            }
            ChatPage {
                people: shell
                video: shell.backend.video
                backend: shell.backend
                view: videoView
                objectName: "chatPage"
                anchors.fill: parent
                visible: shell.page === "chat"
                chats: shell.chats
                narrow: !shell.wide
                sidebarShown: shell.sidebarOpen
                contextShown: shell.contextVisible
                onToggleSidebar: shell.toggleSidebar()
                onToggleContext: shell.toggleContext()
                onJoinInvite: link => shell.joinPond(link)
            }
            // a friend ringing while the left-hand list (and its voice panel) is out of sight
            CallBar {
                chats: shell.chats
                sidebarShown: shell.sidebarOpen
                z: 10
                anchors.top: parent.top
                anchors.topMargin: Theme.headerHeight + 8
                anchors.horizontalCenter: parent.horizontalCenter
            }
        }

        // the right card, beside the conversation
        Item {
            id: rightSlot
            readonly property bool wanted: shell.contextWanted && shell.contextInline && shell.showContext
            visible: wanted || slideWidth > 0   // (an invisible item gets no width from the layout, so it has to be shown to open)
            clip: true
            Layout.fillHeight: true
            property real slideWidth: wanted ? Theme.contextWidth + Theme.gap : 0
            Behavior on slideWidth { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }
            Layout.preferredWidth: slideWidth
            Card {
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: parent.right
                width: Theme.contextWidth
                Loader {
                    anchors.fill: parent
                    active: rightSlot.visible
                    sourceComponent: contextPanel
                }
            }
        }
    }

    // the rail and the conversations, on a card
    Component {
        id: sidebarPanel
        Card {
            function step(delta) { if (shell.page === "pond") pondSidebar.step(delta); else if (shell.page === "pool") poolSidebar.step(delta); else sidebar.step(delta) }

            Rectangle { x: Theme.railWidth; width: 1; height: parent.height; color: Theme.hairline }

            Column {
                objectName: "rail"
                width: Theme.railWidth
                y: 14
                spacing: 8
                Rectangle {
                    id: home
                    objectName: "homeButton"
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 44
                    height: 44
                    readonly property bool active: shell.page !== "chat" && shell.page !== "pond" && shell.page !== "pool" // the empty page, or the settings
                    radius: active ? 16 : 22
                    color: active || homeHover.hovered ? Theme.accent : Theme.tint(Theme.text, Theme.selected)
                    Behavior on radius { NumberAnimation { duration: 120 } }
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Home")
                    Accessible.onPressAction: shell.homeButton()
                    Image {
                        anchors.centerIn: parent
                        width: 26; height: 26
                        source: "../../assets/puddle.png"
                        sourceSize: Qt.size(52, 52)
                        smooth: true
                    }
                    HoverHandler { id: homeHover }
                    TapHandler { onTapped: shell.homeButton() }
                    ToolTip.visible: homeHover.hovered
                    ToolTip.text: qsTr("Home")
                    // the unread mark, like Discord's red badge
                    Rectangle {
                        visible: shell.chats.unreadTotal + shell.chats.incomingRequests + shell.chats.incomingGroupInvites > 0
                        anchors.right: parent.right; anchors.bottom: parent.bottom
                        anchors.rightMargin: -4; anchors.bottomMargin: -4
                        width: Math.max(18, badge.implicitWidth + 8); height: 18; radius: 9
                        color: Theme.badge
                        border.width: 3; border.color: Theme.card
                        Label {
                            id: badge
                            anchors.centerIn: parent
                            text: shell.chats.unreadTotal + shell.chats.incomingRequests + shell.chats.incomingGroupInvites
                            color: "white"; font.pixelSize: 10; font.bold: true
                        }
                    }
                }
                Rectangle { width: 28; height: 2; radius: 1; color: Theme.hairline; anchors.horizontalCenter: parent.horizontalCenter }

                // the Ponds we are in, by their initial, then a "+" to join another
                Repeater {
                    model: shell.ponds.list
                    delegate: Rectangle {
                        id: pondIcon
                        required property var model
                        readonly property bool open: shell.page === "pond" && shell.ponds.current === model.id
                        objectName: "pond_" + model.name
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 44
                        height: 44
                        radius: open || pondHover.hovered ? 16 : 22
                        Behavior on radius { NumberAnimation { duration: 120 } }
                        color: open || pondHover.hovered ? Theme.accent : Theme.tint(Theme.text, Theme.selected)
                        opacity: model.status === "removed" ? 0.5 : 1
                        Accessible.role: Accessible.Button
                        Accessible.name: model.name
                        Accessible.onPressAction: shell.openPond(model.id)
                        // its icon, where it has one and it is here; its initials until then
                        Avatar {
                            id: pondPicture
                            objectName: "pondIcon_" + pondIcon.model.name
                            anchors.fill: parent
                            chats: shell.chats
                            name: pondIcon.model.name
                            hash: pondIcon.model.icon || ""
                            radius: pondIcon.radius
                            visible: hash !== "" && ready
                        }
                        Label {
                            visible: !pondPicture.visible
                            anchors.centerIn: parent
                            // the first letter of up to the first three words, as Discord shows a server with no picture
                            text: String(pondIcon.model.name).split(/\s+/).filter(w => w.length).slice(0, 3).map(w => w.charAt(0)).join("")
                            font.bold: true
                            font.pixelSize: 15
                            color: pondIcon.open || pondHover.hovered ? "white" : Theme.text
                        }
                        // where it is selected, a bar at the rail's edge
                        Rectangle {
                            visible: pondIcon.open
                            x: -10
                            anchors.verticalCenter: parent.verticalCenter
                            width: 4; height: 32; radius: 2
                            color: Theme.text
                        }
                        // it cannot be reached, or no longer has us
                        Rectangle {
                            visible: pondIcon.model.status === "unreachable" || pondIcon.model.status === "removed" || pondIcon.model.status === "not_proven" || pondIcon.model.status === "locked"
                            anchors.right: parent.right; anchors.bottom: parent.bottom
                            anchors.rightMargin: -2; anchors.bottomMargin: -2
                            width: 14; height: 14; radius: 7
                            color: pondIcon.model.status === "removed" ? Theme.danger : Theme.warning
                            border.width: 3; border.color: Theme.card
                        }
                        // messages that mention us, not yet seen (protocol 15)
                        Rectangle {
                            objectName: "pondMentions_" + pondIcon.model.name
                            visible: (pondIcon.model.mentions || 0) > 0
                            anchors.right: parent.right; anchors.bottom: parent.bottom
                            anchors.rightMargin: -4; anchors.bottomMargin: -4
                            border.width: 3; border.color: Theme.card
                            implicitWidth: Math.max(18, mentionCount.implicitWidth + 10); implicitHeight: 18; width: implicitWidth; height: implicitHeight
                            radius: 9
                            color: Theme.danger
                            Label { id: mentionCount; anchors.centerIn: parent; text: (pondIcon.model.mentions || 0) > 99 ? "99+" : (pondIcon.model.mentions || 0); color: "white"; font.pixelSize: 11; font.bold: true }
                        }
                        HoverHandler { id: pondHover }
                        TapHandler { onTapped: shell.openPond(pondIcon.model.id) }
                        ToolTip.visible: pondHover.hovered
                        ToolTip.text: pondIcon.model.status === "unreachable" ? qsTr("%1 (can't be reached)").arg(pondIcon.model.name)
                                      : pondIcon.model.status === "not_proven" ? qsTr("%1 (couldn't prove it's this Pond)").arg(pondIcon.model.name)
                                      : pondIcon.model.status === "locked" ? qsTr("%1 (locked)").arg(pondIcon.model.name)
                                      : pondIcon.model.status === "removed" ? qsTr("%1 (no longer a member)").arg(pondIcon.model.name)
                                      : pondIcon.model.name
                    }
                }
                // the Pools we are in, which look as Ponds do
                Repeater {
                    model: shell.pools.list
                    delegate: Rectangle {
                        id: poolIcon
                        required property var model
                        readonly property bool open: shell.page === "pool" && shell.pools.current === model.id
                        objectName: "pool_" + model.name
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 44
                        height: 44
                        radius: open || poolHover.hovered ? 16 : 22
                        Behavior on radius { NumberAnimation { duration: 120 } }
                        color: open || poolHover.hovered ? Theme.accent : Theme.tint(Theme.text, Theme.selected)
                        opacity: model.member ? 1 : 0.5
                        Accessible.role: Accessible.Button
                        Accessible.name: model.name
                        Accessible.onPressAction: shell.openPool(model.id)
                        Label {
                            anchors.centerIn: parent
                            text: String(poolIcon.model.name).split(/\s+/).filter(w => w.length).slice(0, 3).map(w => w.charAt(0)).join("")
                            font.bold: true
                            font.pixelSize: 15
                            color: poolIcon.open || poolHover.hovered ? "white" : Theme.text
                        }
                        Rectangle {
                            visible: poolIcon.open
                            x: -10
                            anchors.verticalCenter: parent.verticalCenter
                            width: 4; height: 32; radius: 2
                            color: Theme.text
                        }
                        HoverHandler { id: poolHover }
                        TapHandler { onTapped: shell.openPool(poolIcon.model.id) }
                        ToolTip.visible: poolHover.hovered
                        ToolTip.text: poolIcon.model.member ? poolIcon.model.name : qsTr("%1 (no longer a member)").arg(poolIcon.model.name)
                    }
                }
                Rectangle {
                    objectName: "joinPondRailButton"
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 44
                    height: 44
                    radius: joinHover.hovered ? 16 : 22
                    Behavior on radius { NumberAnimation { duration: 120 } }
                    color: joinHover.hovered ? Theme.primary : Theme.tint(Theme.text, Theme.hover)
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Join a Pond or Pool")
                    Accessible.onPressAction: shell.joinPond()
                    Icon { anchors.centerIn: parent; glyph: "plus"; size: 22; color: joinHover.hovered ? "white" : Theme.primary }
                    HoverHandler { id: joinHover }
                    TapHandler { onTapped: shell.joinPond() }
                    ToolTip.visible: joinHover.hovered
                    ToolTip.text: qsTr("Join a Pond or Pool")
                }
            }

            PondSidebar {
                id: pondSidebar
                video: shell.backend.video
                view: videoView
                onVoiceOpenRequested: shell.goToVoiceOrCall()
                visible: shell.page === "pond"
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                anchors.leftMargin: Theme.railWidth + 1
                anchors.right: parent.right
                chats: shell.chats
                backend: shell.backend
                onSettingsRequested: pondSettings.show("overview")
                onAppSettingsRequested: shell.openLog()
                onNotice: text => toast.show(text)
                onLeaveRequested: leaveConfirm.ask(qsTr("Leave %1?").arg(shell.ponds.currentName),
                                                   qsTr("You will need a new invite to join again. What your Puddle kept of it is forgotten."),
                                                   qsTr("Leave Pond"), () => shell.ponds.leave(shell.ponds.current))
            }
            PoolSidebar {
                id: poolSidebar
                backend: shell.backend
                video: shell.backend.video
                view: videoView
                onVoiceOpenRequested: shell.goToVoiceOrCall()
                visible: shell.page === "pool"
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                anchors.leftMargin: Theme.railWidth + 1
                anchors.right: parent.right
                chats: shell.chats
                onInviteRequested: shell.pools.invite()
                onNewChannelRequested: poolDialogs.newChannel()
                onSettingsRequested: section => poolSettings.show(section)
                onAppSettingsRequested: shell.openLog()
                onVoiceServerRequested: (channel, choice) => poolDialogs.voiceServer(channel, choice)
                onAboutRequested: poolDialogs.about()
                onLeaveRequested: leaveConfirm.ask(qsTr("Leave %1?").arg(shell.pools.currentName),
                                                   qsTr("You will need a new invite to join again. What your Puddle kept of it is forgotten."),
                                                   qsTr("Leave Pool"), () => shell.pools.leave())
            }
            Sidebar {
                id: sidebar
                video: shell.backend.video
                view: videoView
                onVoiceOpenRequested: shell.goToVoiceOrCall()
                visible: shell.page !== "pond" && shell.page !== "pool"
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                anchors.leftMargin: Theme.railWidth + 1
                anchors.right: parent.right
                chats: shell.chats
                backend: shell.backend
                selectedId: shell.page === "chat" ? shell.chats.current : ""
                onOpenChat: (id, kind) => shell.openChat(id, kind)
                onNewConversation: shell.newConversation()
                onOpenSettings: shell.openLog()
                onNotice: text => toast.show(text)
            }
        }
    }
    // when the window is narrow: slides in over the page
    Drawer {
        id: sidebarDrawer
        objectName: "sidebarDrawer"
        edge: Qt.LeftEdge
        width: Math.min(Theme.railWidth + Theme.sidebarWidth + 2 * Theme.gap, shell.width * 0.92)
        height: shell.height
        dragMargin: 0   // opened by its button, not by dragging in from the edge
        modal: true
        padding: 0
        background: null
        enter: Transition { NumberAnimation { property: "position"; to: 1; duration: 220; easing.type: Easing.OutCubic } }
        exit: Transition { NumberAnimation { property: "position"; to: 0; duration: 180; easing.type: Easing.InCubic } }
        Loader {
            id: sidebarInDrawer
            anchors.fill: parent
            anchors.margins: Theme.gap
            active: !shell.wide
            sourceComponent: sidebarPanel
        }
    }

    Component {
        id: contextPanel
        Loader {
            anchors.fill: parent
            sourceComponent: shell.page === "pond" ? pondMembers : shell.page === "pool" ? poolMembers : conversationContext
        }
    }
    Component {
        id: poolMembers
        PoolMembers {
            pools: shell.pools
            chats: shell.chats
            closable: !shell.contextInline
            onCloseRequested: contextDrawer.close()
        }
    }
    Component {
        id: conversationContext
        ContextBar {
            chats: shell.chats
            developer: shell.backend.developerMode
            people: shell
            closable: !shell.contextInline
            onCloseRequested: contextDrawer.close()
            onOpenChat: id => { contextDrawer.close(); shell.openChat(id, "dm") }
            onAddPeople: newConv.showAdd(shell.chats.current, shell.chats.currentName)
            onRenameGroup: groupTools.rename(shell.chats.current, shell.chats.currentName)
        }
    }
    Component {
        id: pondMembers
        PondMembers {
            ponds: shell.ponds
            chats: shell.chats
            people: shell
            closable: !shell.contextInline
            onCloseRequested: contextDrawer.close()
        }
    }
    // when there is no room beside the conversation: slides in over it from the right, on a card like the one it would sit on
    Drawer {
        id: contextDrawer
        objectName: "contextDrawer"
        edge: Qt.RightEdge
        width: Math.min(Theme.contextWidth + 2 * Theme.gap, shell.width * 0.92)
        height: shell.height
        dragMargin: 0   // opened by its button, not by dragging in from the edge
        modal: true
        padding: 0
        background: null
        enter: Transition { NumberAnimation { property: "position"; to: 1; duration: 220; easing.type: Easing.OutCubic } }
        exit: Transition { NumberAnimation { property: "position"; to: 0; duration: 180; easing.type: Easing.InCubic } }
        Card {
            anchors.fill: parent
            anchors.margins: Theme.gap
            Loader { anchors.fill: parent; active: contextDrawer.opened || contextDrawer.visible; sourceComponent: contextPanel }
        }
    }
    ConversationMenu { id: groupTools; chats: shell.chats }
    ConfirmDialog { id: leaveConfirm }
    JoinPondDialog { id: joinPondDialog; chats: shell.chats }
    PondSettings { id: pondSettings; chats: shell.chats }
    PoolDialogs { id: poolDialogs; chats: shell.chats }
    PoolSettings { id: poolSettings; chats: shell.chats }

    ProfileCard {
        id: profileCard
        chats: shell.chats
        ponds: shell.page === "pond" ? shell.ponds : null
        menu: personMenu
        onMessageRequested: id => shell.openChat(id, "dm")
        onPondMessageRequested: (pond, id) => shell.chats.openPondDm(pond, id)
    }
    PersonMenu {
        id: personMenu
        property Item anchor: null    // what was right-clicked: Profile opens the card under it
        chats: shell.chats
        ponds: shell.page === "pond" ? shell.ponds : null
        developer: shell.backend.developerMode
        onProfileRequested: info => { if (anchor) profileCard.showFor(anchor, info) }
        onMessageRequested: id => shell.openChat(id, "dm")
        onPondMessageRequested: (pond, id) => shell.chats.openPondDm(pond, id)
    }

    NewConversationDialog {
        id: newConv
        objectName: "newConversationDialog"
        chats: shell.chats
        backend: shell.backend
        onStartDm: id => shell.openChat(id, "dm")
    }

    Shortcut { sequences: [StandardKey.New]; onActivated: shell.newConversation() }
    // Alt+Up / Alt+Down walk through the conversations, as in Discord
    Shortcut { sequences: ["Alt+Up"]; onActivated: shell.step(-1) }
    Shortcut { sequences: ["Alt+Down"]; onActivated: shell.step(1) }
    // fold the cards away: Ctrl+B the conversations (as VS Code's sidebar), Ctrl+U the members or profile (as Discord's member list)
    Shortcut { sequences: ["Ctrl+B"]; onActivated: shell.toggleSidebar() }
    Shortcut { sequences: ["Ctrl+U"]; enabled: shell.contextWanted; onActivated: shell.toggleContext() }
    // a way to get somewhere from outside (a notification was clicked)
    function showPerson(id) {
        if (id.startsWith("pond:")) { // a mention in a Pond's channel: "pond:<pond>/<channel>"
            const [pond, channel] = id.slice(5).split("/")
            openPond(pond)
            ponds.openChannel(channel)
            return
        }
        id === "" ? goHome() : openChat(id)
    }

    // a short message at the bottom
    Rectangle {
        id: toast
        property string message: ""
        function show(text) { message = text; opacity = 1; hideTimer.restart() }
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 24
        width: Math.min(parent.width - 32, toastLabel.implicitWidth + 32)
        height: toastLabel.implicitHeight + 20
        radius: Theme.radiusLarge
        color: Theme.toast
        opacity: 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 200 } }
        Accessible.role: Accessible.AlertMessage
        Accessible.name: message
        Label { id: toastLabel; anchors.centerIn: parent; width: parent.width - 32; text: toast.message; color: "white"; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter }
        Timer { id: hideTimer; interval: 4000; onTriggered: toast.opacity = 0 }
    }
}
