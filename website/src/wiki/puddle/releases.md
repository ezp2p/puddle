---
title: "Builds and releases"
nav_order: 20
---

*Moved here from `ezp2p/puddle/docs/releases.md` on 2026-11-25.*

`.github/workflows/build.yml` builds every platform, runs the tests, and publishes what can be downloaded. Nothing updates
itself yet: a newer build is downloaded again by hand.

## When

| What happens                      | What is published                                                                    |
|-----------------------------------|--------------------------------------------------------------------------------------|
| a pull request                    | nothing: built and tested only (the downloads are kept on the run for a few days)     |
| a push to `dev` (a PR merged)      | the **dev build**: the `dev-build` prerelease, replaced with this commit's downloads |
| a tag like `0.3.0`                | the release `0.3.0` (a tag with a `-`, such as `0.3.0-rc.1`, is a prerelease)         |
| a push to `main`                  | nothing: built and tested only                                                       |

The dev build is always at the same link, `https://github.com/ezp2p/puddle/releases/tag/dev-build`, which is the one to
give friends trying the newest. Its title and file names carry the commit (`Puddle-dev-51950ed-windows-x64.zip`). Its tag
is `dev-build`, not `dev`, so it never shares a name with the branch.

Releases are tagged by hand (`git tag 0.3.0 && git push origin 0.3.0`), from whichever commit is to be released.

## What

| File                                     | What it is                                                                            |
|------------------------------------------|---------------------------------------------------------------------------------------|
| `Puddle-<v>-windows-x64.zip`              | the desktop app: unzip, run `Puddle.exe` (`puddled.exe` beside it runs without a window) |
| `Puddle-<v>-macos-arm64.zip`, `-intel`    | the desktop app, `Puddle.app`; signed ad hoc only, so right-click → Open the first time   |
| `Puddle-<v>-linux-x86_64.AppImage`        | the desktop app as one file: `chmod +x`, run; `puddled` is inside too                   |
| `puddle-<v>-debian13-….deb`, `-fedora44-`, `-fedora45-….rpm`, `-archlinux-x86_64.pkg.tar.zst` | the desktop app and `puddled` as distribution packages |
| `puddled-<v>-linux-amd64.tar.gz`, `arm64` | the Puddle without a window, for a server: OpenSSL built in, a systemd `--user` unit     |
| `SHA256SUMS`                             | the checksums of all of the above                                                     |

The container image of `puddled` (amd64 and arm64) is published by `docker.yml`: `:dev` on a push to `dev`, the version
and `:latest` on a release tag ([`docs/docker.md`](/wiki/puddle/docker/)).

How each is made:

- **Linux desktop**: Ubuntu 22.04 (so it runs on any glibc from 2.35), Qt from Qt's own builds, libdatachannel built from
  source (Ubuntu has no package), then `scripts/package-appimage.sh` (linuxdeploy and its Qt plugin).
- **Linux packages**: each in a container of its distribution (`scripts/package-linux.sh`), with that distribution's
  libraries. Debian has no libdatachannel, so the `.deb` carries its own in `/usr/lib/puddle`. A dev build is versioned
  `0.0.1~dev.<commits>.g<commit>` (Arch: without the `~`), so each upgrades the last and the release upgrades them all.
- **macOS**: Homebrew's Qt and libraries, libdatachannel built from source (Homebrew has none), `macdeployqt`, re-signed ad
  hoc.
- **Windows**: MSYS2's UCRT64 (GCC, Qt and the libraries as packages; libdatachannel built from source, as MSYS2 has
  none), then `scripts/package-windows.sh` (`windeployqt`, and every other DLL the programs need). Not tested on CI yet:
  the tests use POSIX headers (`PUDDLE_BUILD_TESTS=OFF`).
- **Linux server**: as before, `puddled` alone with OpenSSL linked in.

Every desktop build stops if CMake did not find libdatachannel, rather than publishing an app without calls.

## Repositories

[`ezp2p/packages`](https://github.com/ezp2p/packages#readme) serves the distribution packages as apt, dnf and pacman
repositories, so that a system's own updates keep Puddle current. It has two channels: `main` (the newest release) and
`dev` (the dev build).

## Not yet

- Android (an APK to install directly: roadmap 7.4) and iOS (an unsigned IPA, signed by whoever installs it).
- Signing and notarizing for Windows and macOS, so neither warns on first run.
- Updating itself.
