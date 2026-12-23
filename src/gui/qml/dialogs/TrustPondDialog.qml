import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// A Pond that couldn't prove itself (pond#59): the owner asks its operator for a check code, some way other than this Pond, and
// pastes it here. Only a Pond that has the key the code names is trusted.
Dialog {
    id: dlg

    required property var ponds
    property string pondId: ""
    property string pondName: ""
    property string problem: ""
    property bool checking: false

    function show() { pondId = ponds.current; pondName = ponds.currentName; codeField.text = ""; problem = ""; checking = false; open(); codeField.forceActiveFocus() }
    function check() { if (codeField.text.trim() !== "" && !checking) { problem = ""; checking = true; ponds.trust(pondId, codeField.text) } }

    objectName: "trustPondDialog"
    title: qsTr("Is this really %1?").arg(pondName)
    anchors.centerIn: Overlay.overlay
    modal: true
    width: Math.min(460, Overlay.overlay ? Overlay.overlay.width - 24 : 460)
    footer: null

    Connections {
        target: dlg.ponds
        enabled: dlg.visible
        function onTrustResult(problem) { dlg.checking = false; dlg.problem = problem; if (problem === "") dlg.close() }
    }

    ColumnLayout {
        width: dlg.availableWidth
        spacing: 12
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Something else may be answering at %1's address. It could be someone pretending to be this Pond, or a change its operator made.").arg(dlg.pondName)
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("Ask the operator for the Pond's check code. Use another app or meet them, so you know it's really them. The code is long, so copy and paste it.")
        }
        TextField {
            id: codeField
            objectName: "trustCode"
            Layout.fillWidth: true
            placeholderText: qsTr("Check code")
            onAccepted: dlg.check()
            FieldMenu {}
        }
        Label {
            objectName: "trustProblem"
            visible: dlg.problem !== ""
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: Theme.danger
            text: dlg.problem
        }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button { text: qsTr("Cancel"); onClicked: dlg.close() }
            PrimaryButton { objectName: "trustCheck"; text: qsTr("Check and trust"); enabled: codeField.text.trim() !== "" && !dlg.checking; onClicked: dlg.check() }
        }
    }
}
