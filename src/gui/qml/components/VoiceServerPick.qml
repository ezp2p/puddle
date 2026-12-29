import QtQuick
import QtQuick.Controls

// Which voice server a voice channel uses: any, a country, a state, or one server. `source` is the Pool's or the Pond's
// model, whose voiceChoices(chosen) says what there is to pick.
ComboBox {
    required property var source
    textRole: "label"
    valueRole: "value"
    function load(chosen) {
        model = source.voiceChoices(chosen)
        currentIndex = Math.max(0, indexOfValue(chosen))
    }
    Accessible.name: qsTr("Voice server")
}
