# puddle

## Before you change anything

Read the [contributor guide](https://github.com/ezp2p/website/blob/dev/src/wiki/about/contributing.md). It holds the
project's standing decisions. The ones most often missed:

- Every release, dev builds included, upgrades from the one before. Never require recreating a Pool or a Pond.
- No limits unless one is absolutely required.
- Nothing personal in code, commits, issues or pull requests.
- No AI signatures: no `Co-Authored-By` or session lines, no "Generated with" footers.
- Branch from `dev` and open the pull request into `dev`.

Easiest self hosted chat application conceivable.

## Building

Two programs, built from one CMake project:

- `puddled` — headless service (C++, OpenSSL)
- `Puddle` — the desktop app (C++ core + Qt 6 Quick/QML). It embeds the same server
  as `puddled`, so desktop users only need this one program.

### Requirements

CMake 3.21+, a C11/C++20 compiler, OpenSSL 3.0+, libyaml, and (for the GUI) Qt 6 with Quick, Quick Controls 2, Svg (the icons are SVG files)
and Multimedia (videos in chats; on Linux it also needs a media backend, Qt's FFmpeg or GStreamer one, from your distribution).

macOS (Homebrew):

    brew install cmake openssl@3 libyaml qt

Debian/Ubuntu:

    sudo apt install build-essential cmake libssl-dev libyaml-dev qt6-base-dev qt6-declarative-dev qt6-svg-dev qml6-module-qtquick-controls qml6-module-qtquick-layouts qml6-module-qtquick-templates qml6-module-qtquick-window qml6-module-qt-labs-platform qt6-multimedia-dev qml6-module-qtmultimedia qml6-module-qtquick-dialogs qml6-module-qtquick-effects

Fedora:

    sudo dnf install gcc gcc-c++ cmake openssl-devel libyaml-devel qt6-qtbase-devel qt6-qtdeclarative-devel qt6-qtsvg-devel qt6-qtmultimedia-devel

### Build and test

    scripts/build.sh              # configure, build, test (--clean, --no-gui, --release)

Or by hand:

    cmake -S . -B build
    cmake --build build
    ctest --test-dir build

Headless host with no Qt: add `-DPUDDLE_BUILD_GUI=OFF` to the first command.
If CMake picks the wrong OpenSSL (macOS ships LibreSSL), pass
`-DOPENSSL_ROOT_DIR=/path/to/openssl@3`. If Qt isn't found, add its prefix with
`-DCMAKE_PREFIX_PATH=/path/to/qt`.

Outputs: `build/puddled` and `build/Puddle` (`build/Puddle.app` on macOS).

### Run

    ./build/puddled                  # or ./build/Puddle

On first run `~/.config/puddle/puddle.yaml` is created (Windows: `%APPDATA%\puddle\`)
with `address: 127.0.0.1` and `port: 8443`, and a self-signed `cert.pem` / `key.pem` in the same folder. Edit the config and restart to change the
listener (`address: "::"` listens on all IPv4 and IPv6 interfaces; put IPv6 addresses in quotes). Set `advertise: host:port`
to the address friends should use if it isn't the one you listen on; it is the address you give to friends.

Your profiles (display name, picture, blurb, colors, ...) are one file each in the `profiles` folder beside it,
`~/.config/puddle/profiles/<id>.yaml`. See [Profiles](https://www.ezp2p.org/wiki/puddle/design/profiles/).
Your identity is made from a **recovery phrase**: eight groups of four characters, such as
`7QK4-M2XB-9TDW-HC5R-ZP3E-A8VN-4YJF-X2K7`. It is shown once, when the identity is made, and is not stored
anywhere. **Write it down** (on paper, or in a password manager): it is the only way back to your
identity if this computer is lost, and anyone who has it can take your identity over.

- Run `puddled` from a terminal the first time and it shows the phrase, waits for you to write it
  down, then carries on. Started as a service with no terminal it refuses, so the phrase can't land in a
  log; run `puddled --init` once from a terminal first.
- The desktop app does the same on first launch with a short setup screen: it shows the phrase in
  groups, with a copy button, and only starts the Puddle once you tick "I have written my recovery
  phrase down".
- If you quit before confirming, that identity is thrown away on the next start and a fresh one is made,
  so you can never be left with an identity whose phrase you didn't write down.

**If this computer is lost**, put Puddle on another one and run
`puddled --restore --chain chain.jsonl` from a terminal. It asks for your **latest** recovery phrase (the one
from your most recent key change, or from the start if you never changed them) and needs a copy of your chain,
which is `identity/chain.jsonl` in your data folder. The chain is not secret, so it is worth keeping a copy
somewhere. Your id comes back unchanged. An older phrase is refused.

**Everything in the data folder is encrypted** (the wiki's `encryption/at-rest`). The desktop app keeps the key that
unlocks it in the system's keychain (macOS Keychain, Windows DPAPI, the Linux Secret Service), or, where there is none,
asks you to choose a passphrase and asks for it at each start. `puddled` unlocks with a container secret
(`unlock_secret_file:` in `puddle.yaml`, or `PUDDLE_UNLOCK_SECRET_FILE`), or asks for its passphrase in the terminal; with
neither it waits, locked. `puddled --unlock-methods` shows the ways in; `--passphrase`, `--add-secret` and `--forget KIND`
change them. Your recovery phrase always unlocks it too. Tests never touch the system keychain (`PUDDLE_NO_KEYCHAIN=1`).
Only `keyring.json` (what unlocks the rest), `identity/chain.jsonl` (public) and `schema.json` stay in the clear, and a chat's folder is
named by a tag, not its id (`src/storage/storage.h`). The data folder's format has a version, in `schema.json`
(`src/storage/migrate.h`); a folder without one is recognised by what is in it. A Puddle brings an older folder up to date on its
first start with a key: a backup of everything first, beside the data folder (`<data folder>-before-encryption.puddle` for the
upgrade to version 1, from before encryption), then each step, written down as it is begun, each working through a list of
what it has to do (`upgrade.todo`, encrypted). Stopped part way (killed, power cut), it carries on at the next start from where
it was; the app shows how far it is, `puddled` logs it. It won't start on a folder in a newer format than it knows. A change to
the data folder's layout adds a version and its steps there.

**The account log** (`src/core/account.h`, the wiki's `protocol/account`) holds what the owner decided and learned that isn't a
chat: friends and their streams, people's profiles, blocks, invites, the access policy, read markers, which profile each place
sees, paired devices and calls. Each change is a small signed event in `account/<day>.jsonl`, and the state is what replaying
them in order of (time, id) gives, so a device that changed things while apart just adds events. A module keeps its records
there as it kept files (`puddle_account_put` a record whole: only what changed goes in). `state/` keeps only what is this
device's (owner token, outbox, transfers, Levee, the address record, groups, Pond DMs). A folder from before (format version 1)
has its `state/` brought in at the next start (`src/core/account_import.h`); the Puddle won't start with one it couldn't bring
in. Leftover temporary files a kill left behind are moved to `trash/` in the data folder at each start (`puddled` logs it); its
owner empties it.

**Changing your keys** is optional and never happens by itself. Stop the Puddle and run `puddled --roll`
from a terminal: it asks for your *current* phrase (not echoed), gives you a **new** phrase, and only
once you confirm the new one is written down does it change anything. From then on the new phrase is the
one that counts and the old one stops working. Your user id stays the same. Quitting before you confirm
changes nothing.

Chats are stored under the data directory (`data_dir` in the config; default
`~/Library/Application Support/Puddle` on macOS, `~/.local/share/puddle` on Linux).
Only one Puddle can use a data directory at a time.

Nothing on the port is public. Even `/health` needs your owner token, which is made on first run in
`<data_dir>/state/owner-token` (mode 0600). Without it the answer is a plain `404`, the same as for
any path that doesn't exist; the Puddle's log says why.

    curl --cacert ~/.config/puddle/cert.pem \
         -H "Authorization: Bearer $(cat ~/Library/Application\ Support/Puddle/state/owner-token)" \
         https://localhost:8443/health

(On Linux the token is at `~/.local/share/puddle/state/owner-token`.)

The app opens its window on launch. Closing the window hides it to the system tray
(menu bar on macOS, where the Dock icon also goes away until the window is reopened) and the server keeps running; use the tray icon to reopen it or
choose **Quit Puddle** to stop. On desktops without a tray (e.g. stock GNOME) closing
the window quits instead, so the app can't become unreachable.

### Run as a systemd user service

    install -Dm755 build/puddled ~/.local/bin/puddled
    install -Dm644 dist/puddled.service ~/.config/systemd/user/puddled.service
    systemctl --user daemon-reload
    systemctl --user enable --now puddled
    journalctl --user -u puddled -f

To keep it running when you're logged out: `loginctl enable-linger $USER`.

The server code is POSIX-only for now; Windows builds are not yet supported.

## Releases

Pushing a tag like `0.0.0` (no `v`) builds Linux amd64/arm64 (`puddled`) and
macOS arm64/amd64 (`Puddle.app` only) and publishes them, with `SHA256SUMS`,
to the GitHub release page. A tag containing `-` (e.g. `0.1.0-rc1`) is marked a pre-release.

    git tag 0.0.0 && git push origin 0.0.0

Pushes to `main` and pull requests run the same builds without publishing.
The macOS app is not notarized; after downloading, clear the quarantine flag
with `xattr -dr com.apple.quarantine Puddle.app`.
