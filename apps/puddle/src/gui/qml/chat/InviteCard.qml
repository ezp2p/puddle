import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"
import "../theme"

// A message that is nothing but an invite (to a Pool or a Pond), shown as that rather than as its long link (ezp2p/puddle#226).
// Join only opens the join dialog with it filled in: nothing is joined until the person says so there.
Card {
    id: card

    property string link: ""
    readonly property bool pool: link.startsWith("pool://")
    signal join()

    implicitWidth: row.implicitWidth + 24
    implicitHeight: row.implicitHeight + 20
    objectName: "inviteCard"

    RowLayout {
        id: row
        anchors.centerIn: parent
        width: Math.min(implicitWidth, card.width - 24)
        spacing: 16
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            Label { text: card.pool ? qsTr("Invite to a Pool") : qsTr("Invite to a Pond"); font.bold: true }
            Label {
                visible: !card.pool // a Pool has no place of its own to name before it is joined
                Layout.fillWidth: true
                Layout.maximumWidth: 260
                elide: Text.ElideMiddle
                font.pixelSize: 12
                opacity: 0.65
                text: card.pool ? "" : card.link.substring(7).split("?")[0]
            }
        }
        PrimaryButton {
            objectName: "inviteJoinButton"
            text: qsTr("Join")
            onClicked: card.join()
        }
    }
}
