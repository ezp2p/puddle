import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../theme"

// The first start after encryption came in: the Puddle encrypts what it kept before (storage/migrate.h), after a backup of it.
// Shown while it does; a start with nothing to encrypt shows nothing.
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
            text: qsTr("Encrypting your Puddle")
            font.pixelSize: 26
            font.bold: true
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Your Puddle now keeps everything on this computer encrypted. This once, it encrypts what it kept before. "
                       + "If it is stopped, it carries on next time, and nothing is lost.")
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: starting.stage === "backup" ? qsTr("Making a backup of everything first…")
                  : starting.stage === "chats" ? qsTr("Moving your chats…")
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
