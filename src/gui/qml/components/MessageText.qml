import QtQuick
import QtQuick.Controls
import "../theme"

// What a message says, with its markdown shown (app/markdown.h). The owner of it gives `format`, which turns the message into
// rich text (or "" when there is nothing to format), and `plain`/`plainFormat` for that case. A spoiler is shown once clicked;
// a link's real address shows while the pointer is over it.
TextEdit {
    id: body

    property var format: null           // function(revealed) -> rich text or ""
    property string plain: ""
    property int plainFormat: TextEdit.PlainText
    property var revealed: []           // the spoilers clicked open
    readonly property string rich: format ? format(revealed) : ""

    readOnly: true
    selectByMouse: true
    persistentSelection: true // the selection stays while the menu is open
    wrapMode: TextEdit.Wrap
    color: palette.text
    font.pixelSize: 14
    textFormat: rich !== "" ? TextEdit.RichText : plainFormat
    text: rich !== "" ? rich : plain
    Accessible.role: Accessible.StaticText

    onLinkActivated: link => {
        if (link.startsWith("spoiler:"))
            body.revealed = body.revealed.concat([Number(link.substring(8))])
        else if (/^(https?|mailto):/i.test(link))
            Qt.openUrlExternally(link)
    }
    HoverHandler { cursorShape: body.hoveredLink !== "" ? Qt.PointingHandCursor : Qt.IBeamCursor }
    ToolTip.visible: hoveredLink !== "" && !hoveredLink.startsWith("spoiler:")
    ToolTip.text: hoveredLink
}
