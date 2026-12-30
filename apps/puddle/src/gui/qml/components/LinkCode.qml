import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import Puddle.Files
import "../components"

// A "QR code" button for a link someone is to be given: the code to point a camera at, and saving it as a picture.
// It isn't there when there is no code to draw (a build without libqrencode, or a link too long for one).
Button {
    id: root

    property string link: ""
    property string note: "" // who may see the code, when it lets them in

    text: qsTr("QR code")
    visible: link !== "" && QrCode.fits(link)
    onClicked: { saved.text = ""; popup.open() }

    Dialog {
        id: popup
        objectName: "linkCodeDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        modal: true
        title: qsTr("QR code")
        width: Math.min(400, Overlay.overlay ? Overlay.overlay.width - 24 : 400)
        footer: DialogButtonBox {
            Button { text: qsTr("Close"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
            Button { objectName: "saveLinkCode"; text: qsTr("Save picture…"); DialogButtonBox.buttonRole: DialogButtonBox.ActionRole; onClicked: saveDialog.open() }
        }
        ColumnLayout {
            width: popup.availableWidth
            spacing: 8
            Image {
                objectName: "linkCodeImage"
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: Math.min(320, popup.availableWidth)
                Layout.preferredHeight: Layout.preferredWidth
                sourceSize: Qt.size(640, 640)
                fillMode: Image.PreserveAspectFit
                source: popup.visible ? "image://qr/" + encodeURIComponent(root.link) : ""
            }
            Label { visible: root.note !== ""; Layout.fillWidth: true; wrapMode: Text.Wrap; text: root.note }
            Label { id: saved; visible: text !== ""; Layout.fillWidth: true; wrapMode: Text.Wrap; opacity: 0.65; textFormat: Text.PlainText }
        }
    }

    FileDialog {
        id: saveDialog
        fileMode: FileDialog.SaveFile
        defaultSuffix: "png"
        nameFilters: [qsTr("Pictures (*.png)")]
        currentFolder: StandardPaths.writableLocation(StandardPaths.PicturesLocation)
        onAccepted: saved.text = QrCode.save(root.link, selectedFile) ? qsTr("Picture saved.") : qsTr("The picture could not be saved there.")
    }
}
