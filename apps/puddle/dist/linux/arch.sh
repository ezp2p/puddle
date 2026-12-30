# Arch package (sourced by scripts/package-linux.sh: $src, $work, $out, $VERSION).
pacman -Syu --noconfirm --needed base-devel sudo
# makepkg refuses to run as root
useradd -m build
echo 'build ALL=(ALL) NOPASSWD: ALL' > /etc/sudoers.d/build
mkdir "$work/pkg"
cp "$src/dist/linux/PKGBUILD" "$work/pkg/"
chmod 755 "$work"
chown -R build "$work/pkg"
# pacman's versions have no "~": 0.0.1dev.5 already sorts before 0.0.1
(cd "$work/pkg" && sudo -u build env PUDDLE_SRC="$src" PUDDLE_VERSION="${VERSION/\~/}" PKGEXT=.pkg.tar.zst \
  makepkg --syncdeps --noconfirm)
cp "$work"/pkg/puddle-[0-9]*.pkg.tar.zst "$out/puddle-$VERSION-archlinux-x86_64.pkg.tar.zst"
