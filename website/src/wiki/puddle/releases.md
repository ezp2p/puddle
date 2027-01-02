---
title: "Builds and releases"
nav_order: 20
---

*Moved here from `ezp2p/puddle/docs/releases.md` on 2026-11-25.*

`.github/workflows/build.yml` builds Puddle, Levee and Pond for every platform from the same commit, runs the tests, and
publishes what can be downloaded. Nothing updates
itself yet: a newer build is downloaded again by hand.

## When

| What happens                      | What is published                                                                    |
|-----------------------------------|--------------------------------------------------------------------------------------|
| a pull request                    | nothing: built and tested only (the downloads are kept on the run for a few days)     |
| a push to `dev` (a PR merged)      | the **dev build**: the `dev-build` prerelease, replaced with this commit's downloads |
| a tag like `0.3.0`                | the release `0.3.0` (a tag with a `-`, such as `0.3.0-rc.1`, is a prerelease)         |
| a push to `beta`                  | TestFlight and Google Play's internal testing ([phone apps](/wiki/puddle/app-stores/)) |
| a push to `master`                | the release named in `VERSION` if there is none yet, and the stores when it changed  |

The dev build is always at the same link, `https://github.com/ezp2p/puddle/releases/tag/dev-build`, which is the one to
give friends trying the newest. Its title and file names carry the commit (`Puddle-dev-51950ed-windows-x64.zip`). Its tag
is `dev-build`, not `dev`, so it never shares a name with the branch.

A release can still be tagged by hand (`git tag 0.3.0 && git push origin 0.3.0`) from another commit.

## What

| File                                     | What it is                                                                            |
|------------------------------------------|---------------------------------------------------------------------------------------|
| `Puddle-<v>-windows-x64.zip`, `-arm64`    | the desktop app: unzip, run `Puddle.exe` (`puddled.exe` beside it runs without a window) |
| `Puddle-<v>-macos-arm64.zip`, `-intel`    | the desktop app, `Puddle.app`; a release is signed and notarized, a dev build ad hoc      |
| `Puddle-<v>-linux-x86_64.AppImage`, `-aarch64` | the desktop app as one file: `chmod +x`, run; `puddled` is inside too                   |
| `puddle-<v>-debian13-….deb`, `-fedora44-`, `-fedora45-….rpm`, `-archlinux-x86_64.pkg.tar.zst` | the desktop app and `puddled` as distribution packages |
| `puddled-<v>-linux-amd64.tar.gz`, `arm64` | the Puddle without a window, for a server: OpenSSL built in, a systemd `--user` unit     |
| `leveed-<v>-linux-<arch>.tar.gz`, `pondd-…` | Levee and Pond for Debian 13 servers, amd64 and arm64: the programs of their images |
| `leveed-<v>-macos-….tar.gz`, `pondd-…`    | Levee and Pond for macOS (arm64, Intel), using Homebrew's libraries (`INSTALL.txt`)       |
| `leveed-<v>-windows-….zip`, `pondd-…`     | Levee and Pond for Windows (x64, arm64), their DLLs beside them; their tests don't run there |
| `Puddle-<v>-android-arm64.apk`            | the Android app, to install directly; published only when signed with the [APK key](/wiki/puddle/app-stores/) |
| `Puddle-<v>-ios-….ipa`                    | the iPhone and iPad app, to sign with your own Apple account                              |
| `SHA256SUMS`                             | the checksums of all of the above                                                     |

The container images of `puddled`, Levee and Pond (amd64 and arm64) are published with them: `:dev` on a push to `dev`,
the version and `:latest` on a release tag ([Docker](/wiki/puddle/docker/)).

How each is made:

- **Linux desktop**: Ubuntu 22.04 (so it runs on any glibc from 2.35), Qt from Qt's own builds, libdatachannel built from
  source (Ubuntu has no package), then `scripts/package-appimage.sh` (linuxdeploy and its Qt plugin).
- **Linux packages**: each in a container of its distribution (`scripts/package-linux.sh`), with that distribution's
  libraries. Debian has no libdatachannel, so the `.deb` carries its own in `/usr/lib/puddle`. A dev build is versioned
  `0.0.1~dev.<commits>.g<commit>` (Arch: without the `~`), so each upgrades the last and the release upgrades them all.
- **macOS**: Homebrew's Qt and libraries, libdatachannel built from source (Homebrew has none), `macdeployqt`, then
  `scripts/sign-macos.sh` for a release (ad hoc otherwise).
- **Windows**: MSYS2's UCRT64 (x64) and CLANGARM64 (arm64), with Qt and the libraries as packages; libdatachannel built from source, as MSYS2 has
  none), then `scripts/package-windows.sh` (`windeployqt`, and every other DLL the programs need). Not tested on CI yet:
  the tests use POSIX headers (`PUDDLE_BUILD_TESTS=OFF`).
- **Linux server**: as before, `puddled` alone with OpenSSL linked in.

Every desktop build stops if CMake did not find libdatachannel, rather than publishing an app without calls.

## Linux package repositories

The website serves the distribution packages as apt, dnf and pacman repositories, so that a system's own updates keep
Puddle current. There are two channels: `main` (the newest release; empty until there is one) and `dev` (the dev build).
Add one of them. The `pages` workflow makes them from this repository's releases.

**Debian 13** (amd64, arm64):

```sh
channel=dev   # or main
sudo curl -fsSLo /etc/apt/keyrings/ezp2p.asc https://www.ezp2p.org/packages/ezp2p.asc
echo "deb [signed-by=/etc/apt/keyrings/ezp2p.asc] https://www.ezp2p.org/packages/$channel/debian trixie main" |
  sudo tee /etc/apt/sources.list.d/ezp2p.list
sudo apt update && sudo apt install puddle
```

**Fedora 44 and 45** (x86_64, aarch64):

```sh
channel=dev   # or main
sudo tee /etc/yum.repos.d/ezp2p.repo <<END
[ezp2p-$channel]
name=ezp2p $channel
baseurl=https://www.ezp2p.org/packages/$channel/fedora/\$releasever/\$basearch
gpgkey=https://www.ezp2p.org/packages/ezp2p.asc
gpgcheck=1
repo_gpgcheck=1
END
sudo dnf install puddle
```

**Arch Linux** (x86_64):

```sh
curl -fsSLo ezp2p.asc https://www.ezp2p.org/packages/ezp2p.asc
sudo pacman-key --add ezp2p.asc
sudo pacman-key --lsign-key "$(gpg --show-keys --with-colons ezp2p.asc | awk -F: '$1 == "fpr" { print $10; exit }')"
```

Then add one of these to the end of `/etc/pacman.conf`, and `sudo pacman -Sy puddle`:

```ini
# main
[ezp2p]
Server = https://www.ezp2p.org/packages/main/arch/$arch
```

```ini
# dev
[ezp2p-dev]
Server = https://www.ezp2p.org/packages/dev/arch/$arch
```

## Not yet

- Calls on Android and iOS.
- Signing for Windows, so that it doesn't warn on first run.
- Updating itself.
