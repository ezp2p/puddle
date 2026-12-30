import QtQuick

// The keys that help write markdown in a message box (issue #173). Call press(box, event) first from the box's Keys.onPressed; it
// says whether it took the key.
//   Ctrl+B bold, Ctrl+I italic, Ctrl+E code, Ctrl+Shift+X strikethrough, Ctrl+K a link: around the selection, or the word at
//   the cursor. Enter inside a ``` block adds a line rather than sending.
QtObject {
    // from the box's Keys.onShortcutOverride: in a box, Ctrl+B is bold, not the window's "fold the conversations away"
    function override(event) {
        if ((event.modifiers & Qt.ControlModifier) && !(event.modifiers & Qt.ShiftModifier)
                && [Qt.Key_B, Qt.Key_I, Qt.Key_E, Qt.Key_K].indexOf(event.key) >= 0)
            event.accepted = true
    }
    function press(box, event) {
        if (event.modifiers & Qt.ControlModifier) {
            const shift = (event.modifiers & Qt.ShiftModifier) !== 0
            const mark = shift ? (event.key === Qt.Key_X ? "~~" : "")
                               : event.key === Qt.Key_B ? "**" : event.key === Qt.Key_I ? "*" : event.key === Qt.Key_E ? "`"
                               : event.key === Qt.Key_K ? "[" : ""
            if (mark === "")
                return false
            wrap(box, mark, mark === "[" ? "](url)" : mark)
            event.accepted = true
            return true
        }
        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && !(event.modifiers & Qt.ShiftModifier)
                && (box.text.slice(0, box.cursorPosition).match(/^ {0,3}```/gm) || []).length % 2 === 1) {
            box.insert(box.cursorPosition, "\n")
            event.accepted = true
            return true
        }
        return false
    }
    function wrap(box, before, after) {
        let start = box.selectionStart, end = box.selectionEnd
        if (start === end) { // the word at the cursor, if it is on one
            const t = box.text
            while (start > 0 && !/\s/.test(t[start - 1])) start--
            while (end < t.length && !/\s/.test(t[end])) end++
        }
        box.insert(end, after)
        box.insert(start, before)
        if (start === end)
            box.cursorPosition = start + before.length       // between the marks, ready to type
        else if (after === "](url)")
            box.select(end + 3, end + 6)                     // the address, ready to paste over
        else
            box.select(start + before.length, end + before.length)
    }
}
