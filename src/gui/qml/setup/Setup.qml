import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs
import "../components"
import "../theme"

// First run, for a Puddle that runs here: make the identity and show its recovery phrase once. The Puddle does not start until
// the owner says the phrase is written down. Or (`recovering`) rebuild one from its phrase and a copy of its chain.
Pane {
    id: setup
    padding: 0

    required property var backend
    property bool recovering: false
    property bool joining: false // adding this device to a Puddle the owner already has
    property url chainFile: ""
    property string recoverError: ""

    function back() {
        recovering = false
        joining = false
        backend.cancelJoin()
        recoverError = ""
        chainFile = ""
        backend.unchoose()
    }

    function restore() {
        if (!restoreAddress.save())
            return
        recoverError = backend.restoreIdentity(recoverPhrase.text, chainFile)
        if (recoverError === "") {
            recoverPhrase.text = ""
            recovering = false
        }
    }

    // Held only while it is on screen, and cleared the moment setup is finished.
    property string phrase: ""
    readonly property var groups: phrase === "" ? [] : phrase.split("-")
    readonly property bool wide: width >= 560
    readonly property string mono: Qt.platform.os === "osx" ? "Menlo"
                                   : Qt.platform.os === "windows" ? "Consolas" : "monospace"

    function make() {
        if (!makeAddress.save())
            return
        const made = backend.createIdentity()
        if (made !== "")
            phrase = made
    }

    function finish() {
        phrase = ""
        written.checked = false
        backend.finishSetup()
    }

    ScrollArea {
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.implicitHeight + 48

        ColumnLayout {
            id: column
            width: Math.min(parent.width - 48, 560)
            x: (parent.width - width) / 2
            y: 24
            spacing: 16

            // ---- recovering: the phrase and a copy of the chain ----
            ColumnLayout {
                visible: setup.recovering && setup.phrase === ""
                Layout.fillWidth: true
                spacing: 16

                Label {
                    text: qsTr("Recover your Puddle")
                    font.pixelSize: 26
                    font.bold: true
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("You need your recovery phrase and one of these:")
                }
                Label {
                    Layout.fillWidth: true
                    Layout.leftMargin: 12
                    wrapMode: Text.Wrap
                    text: qsTr("• A backup (a .puddle file, from Settings, \"Back up…\"). Everything comes back: friends, chats, "
                               + "files, phones and profiles. Use the phrase you had when it was made.")
                }
                Label {
                    Layout.fillWidth: true
                    Layout.leftMargin: 12
                    wrapMode: Text.Wrap
                    text: qsTr("• Or a copy of your identity's chain, identity/chain.jsonl from your old Puddle's data folder (it "
                               + "isn't secret). Only your identity comes back, so friends still know you; chats don't. Use your "
                               + "latest phrase.")
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.banner
                    text: qsTr("Only do this if your old Puddle is gone. If it still runs, go back and choose \"Connect to my "
                               + "Puddle\": two Puddles with one identity get in each other's way.")
                }
                TextField {
                    id: recoverPhrase
                    objectName: "recoverPhrase"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Recovery phrase")
                    echoMode: TextInput.Password
                    font.family: setup.mono
                    inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText | Qt.ImhSensitiveData
                    Accessible.name: qsTr("Recovery phrase")
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    Button {
                        text: qsTr("Choose the file…")
                        onClicked: chainPicker.open()
                    }
                    Label {
                        Layout.fillWidth: true
                        elide: Text.ElideMiddle
                        opacity: 0.7
                        text: setup.chainFile.toString() === "" ? qsTr("No file chosen")
                                                                : decodeURIComponent(setup.chainFile.toString().replace(/^.*\//, ""))
                    }
                }
                AddressFields {
                    id: restoreAddress
                    backend: setup.backend
                    Layout.fillWidth: true
                }
                Label {
                    visible: setup.recoverError !== ""
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.alert
                    text: setup.recoverError
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    opacity: 0.7
                    text: qsTr("If the old computer might be in someone else's hands, change your keys once your Puddle is back, "
                               + "so whatever is left on it stops working.")
                }
                RowLayout {
                    spacing: 12
                    Button {
                        text: qsTr("Back")
                        onClicked: setup.back()
                    }
                    Button {
                        objectName: "recoverButton"
                        text: qsTr("Recover")
                        highlighted: true
                        enabled: recoverPhrase.text.trim() !== "" && setup.chainFile.toString() !== "" && restoreAddress.ready
                        onClicked: setup.restore()
                    }
                }
                FileDialog {
                    id: chainPicker
                    title: qsTr("Your backup, or your identity's chain")
                    fileMode: FileDialog.OpenFile
                    nameFilters: [qsTr("Backup or chain (*.puddle *.jsonl)"), qsTr("All files (*)")]
                    onAccepted: setup.chainFile = selectedFile
                }
            }

            // ---- another of the owner's devices: ask it, compare the digits, wait to be allowed ----
            ColumnLayout {
                visible: setup.joining
                Layout.fillWidth: true
                spacing: 16

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("Add this to my Puddle")
                    font.pixelSize: 26
                    font.bold: true
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("On a device that already runs your Puddle, behind a Levee, open Settings and choose \"Add a "
                               + "device\". Paste the link it shows here.")
                }
                TextField {
                    id: joinLink
                    objectName: "joinLink"
                    Layout.fillWidth: true
                    enabled: !setup.backend.joining
                    placeholderText: "puddle-pair://…"
                    font.family: setup.mono
                    inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText | Qt.ImhUrlCharactersOnly
                    Accessible.name: qsTr("Pairing link")
                }
                Label { text: qsTr("Chats to keep on this device"); font.bold: true }
                ColumnLayout {
                    enabled: !setup.backend.joining
                    spacing: 0
                    RadioButton { id: keepAll; objectName: "keepAll"; text: qsTr("Everything"); checked: true }
                    RadioButton { id: keepWeek; objectName: "keepWeek"; text: qsTr("The last 7 days") }
                }
                Label {
                    visible: setup.backend.joinCheck !== ""
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("On your other device, check it shows these digits, then choose \"Add as mine\":")
                }
                Label {
                    visible: setup.backend.joinCheck !== ""
                    objectName: "joinCheck"
                    text: setup.backend.joinCheck.slice(0, 3) + " " + setup.backend.joinCheck.slice(3)
                    font.family: setup.mono
                    font.pixelSize: 30
                    font.bold: true
                }
                Label {
                    visible: setup.backend.joinError !== ""
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.alert
                    text: setup.backend.joinError
                }
                RowLayout {
                    spacing: 12
                    Button {
                        text: qsTr("Back")
                        onClicked: setup.back()
                    }
                    Button {
                        objectName: "joinButton"
                        text: setup.backend.joining ? qsTr("Waiting…") : qsTr("Ask to be added")
                        highlighted: true
                        enabled: !setup.backend.joining && joinLink.text.trim() !== ""
                        onClicked: setup.backend.joinPuddle(joinLink.text, keepWeek.checked ? 7 : 0)
                    }
                }
            }

            // ---- step 1: before anything exists ----
            ColumnLayout {
                visible: setup.phrase === "" && !setup.recovering && !setup.joining
                Layout.fillWidth: true
                spacing: 16

                Label {
                    text: "Welcome to Puddle"
                    font.pixelSize: 26
                    font.bold: true
                }
                Label {
                    visible: setup.backend.setupRedo
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.banner
                    text: "Setup wasn't finished last time, so it will start again. The identity from that attempt was never used."
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: "Puddle is going to make you an identity. It comes with a recovery phrase: eight groups of "
                          + "characters, shown once, on the next screen. It is the only way to get your identity back if "
                          + "this computer is lost, so have something to write it on, or a password manager, ready."
                }
                Label {
                    visible: setup.backend.needsLevee
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.banner
                    text: qsTr("This device can't be reached by itself, so it needs a Levee. Join one from Settings once "
                               + "setup is done.")
                }
                AddressFields {
                    id: makeAddress
                    backend: setup.backend
                    Layout.fillWidth: true
                }
                Label {
                    visible: setup.backend.error !== ""
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.alert
                    text: setup.backend.error
                }
                RowLayout {
                    spacing: 12
                    Button {
                        text: qsTr("Back")
                        onClicked: setup.back()
                    }
                    Button {
                        text: "Make my identity"
                        enabled: makeAddress.ready
                        highlighted: true
                        onClicked: setup.make()
                    }
                }
            }

            // ---- step 2: the phrase ----
            ColumnLayout {
                visible: setup.phrase !== ""
                Layout.fillWidth: true
                spacing: 16

                Label {
                    text: "Your recovery phrase"
                    font.pixelSize: 26
                    font.bold: true
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: "Write this down now. It is not saved anywhere on this computer and will not be shown again."
                }

                GridLayout {
                    Layout.fillWidth: true
                    columns: setup.wide ? 4 : 2
                    rowSpacing: 10
                    columnSpacing: 10

                    Repeater {
                        model: setup.groups
                        delegate: Rectangle {
                            id: card
                            required property int index
                            required property string modelData
                            Layout.fillWidth: true
                            implicitHeight: 62
                            radius: Theme.radiusLarge
                            color: "transparent"
                            border.width: 1
                            border.color: setup.palette.mid

                            Column {
                                anchors.centerIn: parent
                                spacing: 2
                                Label {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    text: card.index + 1
                                    font.pixelSize: 11
                                    opacity: 0.55
                                }
                                Label {
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    text: card.modelData
                                    font.family: setup.mono
                                    font.pixelSize: 22
                                    font.bold: true
                                }
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    Button {
                        text: "Copy"
                        onClicked: setup.backend.copyText(setup.phrase)
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        opacity: 0.7
                        text: "To keep it in a password manager, paste it there, then clear your clipboard."
                    }
                }

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.banner
                    text: "Anyone who has this phrase can take over your identity. If you lose it and lose this "
                          + "computer, your identity is gone for good. When you change your keys later you will get a "
                          + "new phrase, and this one will stop working."
                }

                CheckBox {
                    id: written
                    text: "I have written my recovery phrase down"
                }
                Button {
                    text: "Continue"
                    enabled: written.checked
                    highlighted: true
                    onClicked: setup.finish()
                }
            }
        }
    }
}
