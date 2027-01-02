# Built by dist/linux/rpm.sh straight from the source tree (%%{src}), at version %%{ver}.
Name:           puddle
Version:        %{ver}
Release:        1%{?dist}
Summary:        Chat that runs on your own computer
License:        MPL-2.0 AND MIT
URL:            https://www.ezp2p.org

BuildRequires:  gcc-c++ cmake ninja-build pkgconf-pkg-config
BuildRequires:  openssl-devel libyaml-devel opus-devel openh264-devel libdatachannel-devel webrtc-audio-processing-devel
BuildRequires:  libsecret-devel qrencode-devel
BuildRequires:  qt6-qtbase-devel qt6-qtdeclarative-devel qt6-qtmultimedia-devel qt6-qtsvg-devel
# QML modules and the SVG icons are loaded at run time, so RPM can't find them in the programs
Requires:       qt6-qtdeclarative qt6-qtmultimedia qt6-qtsvg

%description
The Puddle desktop app, and puddled, the same Puddle without a window.

%build
cmake -S %{src} -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DPUDDLE_BUILD_TESTS=OFF \
  | tee configure.log
grep -q 'calls: with libdatachannel' configure.log
cmake --build build --parallel %{_smp_build_ncpus}

%install
DESTDIR=%{buildroot} cmake --install build

%files
/usr/bin/Puddle
/usr/bin/puddled
/usr/share/applications/puddle.desktop
/usr/share/icons/hicolor/128x128/apps/puddle.png
/usr/lib/systemd/user/puddled.service
/usr/share/puddle/puddled.service
/usr/share/licenses/puddle/
