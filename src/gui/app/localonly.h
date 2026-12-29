#pragma once

class QQmlEngine;

// Lets the window's QML load nothing from the network. Names, messages and pages are other people's text, and Qt would
// fetch a picture one of them names straight from this computer, around any Levee, telling whoever runs that address
// where this computer is (ezp2p/puddle#205). The app's own API calls don't go through here.
void loadLocalOnly(QQmlEngine &engine);
