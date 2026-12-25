import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../theme"

// Asked before a Puddle is made or restored here: the public address friends connect to, unless a Levee will be used.
// Shows nothing once an address is set, and only a note on a device that can't be reached by itself.
ColumnLayout {
    id: fields
    spacing: 8

    required property var backend
    property string error: ""
    readonly property bool ready: !backend.needsAddress || useLevee.checked || address.text.trim() !== ""

    // False, with the reason shown, if what was typed can't be saved.
    function save() {
        error = ""
        if (backend.needsAddress && !useLevee.checked)
            error = backend.setPublicAddress(address.text)
        return error === ""
    }

    Label {
        visible: fields.backend.needsLevee
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        color: Theme.banner
        text: qsTr("This device can't be reached by itself, so it needs a Levee. Join one from Settings once setup is done.")
    }
    Label {
        visible: fields.backend.needsAddress
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        text: qsTr("Friends connect to your public address. Give your IP address or host name as it is reached from outside, "
                   + "with \":port\" if you forward a different one.")
    }
    TextField {
        id: address
        objectName: "publicAddress"
        visible: fields.backend.needsAddress
        Layout.fillWidth: true
        enabled: !useLevee.checked
        placeholderText: qsTr("Public address, e.g. 203.0.113.7")
        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
        Accessible.name: qsTr("Public address")
    }
    CheckBox {
        id: useLevee
        objectName: "useLevee"
        visible: fields.backend.needsAddress
        text: qsTr("I'll use a Levee instead")
    }
    Label {
        visible: fields.error !== "" && !useLevee.checked
        Layout.fillWidth: true
        wrapMode: Text.Wrap
        color: Theme.alert
        text: fields.error
    }
}
