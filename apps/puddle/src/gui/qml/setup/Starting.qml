import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../theme"

// The first start after an update that changes how the data folder is kept (storage/migrate.h): encrypting what it kept before
// encryption came in, bringing state/ into the account log. A backup first. Shown while it does; a start with nothing to do
// shows nothing.
Pane {
    id: starting
    padding: 0

    required property var backend
    readonly property string stage: backend.startStage

    ColumnLayout {
        width: Math.min(parent.width - 48, 480)
        anchors.centerIn: parent
        spacing: 16

        Label {
            text: starting.stage === "account" || starting.stage === "names" ? qsTr("Updating your Puddle") : qsTr("Encrypting your Puddle")
            font.pixelSize: 26
            font.bold: true
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: starting.stage === "names"
                  ? qsTr("Your Puddle no longer shows which groups, files and Ponds it has in the names of what it keeps. This once, "
                         + "it renames them. If it is stopped, it carries on next time, and nothing is lost.")
                  : starting.stage === "account"
                  ? qsTr("Your Puddle now keeps your friends, blocks, invites and settings as a log of changes, ready for your other "
                         + "devices. This once, it moves them over. If it is stopped, it carries on next time, and nothing is lost.")
                  : qsTr("Your Puddle now keeps everything on this computer encrypted. This once, it encrypts what it kept before. "
                         + "If it is stopped, it carries on next time, and nothing is lost.")
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: starting.stage === "backup" ? qsTr("Making a backup of everything first…")
                  : starting.stage === "chats" ? qsTr("Moving your chats…")
                  : starting.stage === "account" ? qsTr("Moving your friends and settings…")
                  : starting.stage === "names" ? qsTr("Renaming files and folders…")
                  : qsTr("Encrypting chats, files and pictures…")
        }
        ProgressBar {
            Layout.fillWidth: true
            indeterminate: starting.backend.startProgress < 0 || starting.stage === "backup"
            value: Math.max(0, starting.backend.startProgress)
            Accessible.name: qsTr("How far it is")
        }
    }
}
