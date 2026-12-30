# Fedora package (sourced by scripts/package-linux.sh: $src, $work, $out, $VERSION).
dnf -y install rpm-build 'dnf-command(builddep)'
dnf -y builddep --define "ver $VERSION" --define "src $src" "$src/dist/linux/puddle.spec"
rpmbuild -bb --define "ver $VERSION" --define "src $src" --define "_topdir $work/rpm" "$src/dist/linux/puddle.spec"
for f in "$work"/rpm/RPMS/*/puddle-[0-9]*.rpm; do
  cp "$f" "$out/puddle-$VERSION-fedora$VERSION_ID-$(rpm -qp --qf '%{ARCH}' "$f").rpm"
done
