#!/usr/bin/env bash
# The apt, dnf and pacman repositories, as a folder of static files to serve (they go to Pages under /packages).
#   scripts/packages/build-repos.sh <main packages dir> <dev packages dir> <site dir>
# Each packages dir holds the packages for that channel, named <name>-<version>-<distro>-<arch>.<ext> (an
# empty one gives an empty repository).
# Everything is signed with the secret key in $PACKAGE_SIGNING_KEY (armored, without a passphrase).
# Needs (Ubuntu) apt-utils, createrepo-c, rpm, pacman-package-manager and makepkg (repo-add), libarchive-tools, gnupg.
set -euo pipefail
shopt -s nullglob
main_in=$(realpath "$1") dev_in=$(realpath "$2")
mkdir -p "$3"
site=$(realpath "$3")
: "${PACKAGE_SIGNING_KEY:?the armored secret key}"
url=${REPO_URL:-https://www.ezp2p.org/packages}
DEBIAN="trixie=13"             # suite=release
DEBIAN_ARCHES="amd64 arm64"
FEDORA="44 45"
FEDORA_ARCHES="x86_64 aarch64"

GNUPGHOME=$(mktemp -d)
export GNUPGHOME
trap 'gpgconf --kill all 2>/dev/null || true; rm -rf "${GNUPGHOME:?}"' EXIT
gpg --batch --quiet --import <<<"$PACKAGE_SIGNING_KEY"
key=$(gpg --batch --list-secret-keys --with-colons | awk -F: '$1 == "fpr" && !seen++ { print $10 }')
sign() { gpg --batch --yes --local-user "$key" "$@"; }
gpg --batch --armor --export "$key" > "$site/ezp2p.asc"

apt_repo() {   # <packages> <dir>
  local in=$1 dir=$2 pair suite release arch f
  for pair in $DEBIAN; do
    suite=${pair%=*} release=${pair#*=}
    for arch in $DEBIAN_ARCHES; do
      mkdir -p "$dir/pool/$suite" "$dir/dists/$suite/main/binary-$arch"
      for f in "$in"/*-debian"$release"-"$arch".deb; do
        cp "$f" "$dir/pool/$suite/$(dpkg-deb -f "$f" Package)_$(dpkg-deb -f "$f" Version)_$arch.deb"
      done
      (cd "$dir" && apt-ftparchive --arch "$arch" packages "pool/$suite") > "$dir/dists/$suite/main/binary-$arch/Packages"
      gzip -9nkf "$dir/dists/$suite/main/binary-$arch/Packages"
    done
    apt-ftparchive -o APT::FTPArchive::Release::Origin=ezp2p -o APT::FTPArchive::Release::Label=ezp2p \
      -o APT::FTPArchive::Release::Suite="$suite" -o APT::FTPArchive::Release::Codename="$suite" \
      -o APT::FTPArchive::Release::Architectures="$DEBIAN_ARCHES" -o APT::FTPArchive::Release::Components=main \
      release "$dir/dists/$suite" > "$GNUPGHOME/Release"
    cp "$GNUPGHOME/Release" "$dir/dists/$suite/Release"
    sign --clearsign -o "$dir/dists/$suite/InRelease" "$dir/dists/$suite/Release"
    sign --armor --detach-sign -o "$dir/dists/$suite/Release.gpg" "$dir/dists/$suite/Release"
  done
}

dnf_repo() {   # <packages> <dir>
  local in=$1 dir=$2 release arch f out
  for release in $FEDORA; do
    for arch in $FEDORA_ARCHES; do
      mkdir -p "$dir/$release/$arch"
      for f in "$in"/*-fedora"$release"-"$arch".rpm; do
        out="$dir/$release/$arch/$(rpm -qp --qf '%{NAME}-%{VERSION}-%{RELEASE}.%{ARCH}' "$f").rpm"
        cp "$f" "$out"
        rpmsign --define "__gpg $(command -v gpg)" --define "_gpg_name $key" --addsign "$out"
      done
      createrepo_c --quiet "$dir/$release/$arch"
      sign --armor --detach-sign -o "$dir/$release/$arch/repodata/repomd.xml.asc" "$dir/$release/$arch/repodata/repomd.xml"
    done
  done
}

pacman_repo() {   # <packages> <dir> <repository name>
  local in=$1 dir=$2/x86_64 name=$3 f out pkgs=() db
  mkdir -p "$dir"
  for f in "$in"/*-archlinux-x86_64.pkg.tar.zst; do
    out="$dir/$(tar --zstd -xOf "$f" .PKGINFO | awk '$1 == "pkgname" { n = $3 } $1 == "pkgver" { v = $3 }
      $1 == "arch" { a = $3 } END { print n "-" v "-" a }').pkg.tar.zst"
    cp "$f" "$out"
    sign --detach-sign -o "$out.sig" "$out"
    pkgs+=("$out")
  done
  repo-add -q "$dir/$name.db.tar.gz" "${pkgs[@]}"
  # repo-add links name.db to the archive; a static host wants real files
  for db in db files; do
    cp --remove-destination "$dir/$name.$db.tar.gz" "$dir/$name.$db"
    sign --detach-sign -o "$dir/$name.$db.sig" "$dir/$name.$db"
  done
}

for channel in main dev; do
  in=$main_in name=ezp2p
  if [ "$channel" = dev ]; then in=$dev_in name=ezp2p-dev; fi
  apt_repo "$in" "$site/$channel/debian"
  dnf_repo "$in" "$site/$channel/fedora"
  pacman_repo "$in" "$site/$channel/arch" "$name"
done

touch "$site/.nojekyll"
cat > "$site/index.html" <<END
<!doctype html>
<meta charset="utf-8">
<title>ezp2p Linux repositories</title>
<h1>ezp2p Linux repositories</h1>
<p>Signing key: <a href="ezp2p.asc">ezp2p.asc</a>, fingerprint <code>$key</code>.</p>
<p><a href="/wiki/puddle/releases/#linux-package-repositories">How to add one</a>. Addresses start with <code>$url</code>.</p>
END
