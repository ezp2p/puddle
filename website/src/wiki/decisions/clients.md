---
title: The apps
nav_order: 90
---

The desktop window and the phone client.

### What is the window built with?

**Decided:** Qt 6, with Qt Quick (QML). It talks to its own Puddle over the owner API on HTTPS, like a phone, with the
Puddle's own certificate pinned. It is Discord-style: a narrow rail (Friends on top, Ponds below), a list of
conversations, and flat messages without bubbles.

### The phone client

**Decided:** a **thin client** (see [Identity](/wiki/decisions/identity/#is-a-phone-a-full-puddle)), built from the
desktop app's Qt Quick code, **Android first**, with notifications **only while the app is open**, for now.
*(Roadmap phase 7)*

Pairing is a link (and a QR code where libqrencode is found). A phone that pairs shows a check code for the owner to
compare. It has no product name yet (ezp2p/puddle#92). Notifications while the app is closed are ezp2p/puddle#111.

### Notifications

**Decided:** a tray notification never shows the message's text.

### Developer Mode

**Decided:** user ids and codes are hidden from normal use, and **Developer Mode** in Settings shows them, with
"Copy user ID". *(Roadmap 4.6)*

### Menus

**Decided:** the right-click menus offer only what the owner API can already do. They use a styled menu of Puddle's
own, so the app builds on Qt 6.2 to 6.8. Native menus are ezp2p/puddle#90.

### Theming

**Decided:** an optional `theme.yaml` beside `puddle.yaml`, with colours and sizes, restyled live while the app runs.
Fonts, menus, dialogs and the message layout aren't themeable yet.

### How does a person hand Puddle a link?

**Decided:** pasted, or as a QR code, for every link: friends, linking your own Puddles, a Levee, a Nimbus, a Lagoon, and
joining a Pond or Pool, key included. Puddle reads a code with the camera or from a picture in photos or files.
*(2026-12-28, ezp2p/puddle#224)* Not built yet, apart from showing the pairing link as a code.

### What does a person type to add or join something?

**Decided:** just the address, `someaddress` or `someaddress:port`, with no `pond://` or other scheme. With no port it is
443, the default port for everything. *(2026-12-28, ezp2p/puddle#227)* Partly built.

### How is a Pond or a Pool joined without pasting a long invite?

**Decided:** with its address and a passphrase its owners choose, or with a one-time invite. An invite sent in a DM shows
in Puddle without the long string. *(2026-12-28, ezp2p/puddle#225, ezp2p/puddle#226)* Not built yet.
