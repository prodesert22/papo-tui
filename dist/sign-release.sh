#!/bin/bash
# Signs a release drafted by the Release workflow, on the maintainer's machine.
#
#   dist/sign-release.sh TAG TERMUX_DEB [WORKDIR]
#
# Downloads the draft's files, adds the Termux package built from the tag, signs every package
# with the release key and checks the result: each signature, that signing changed nothing but
# signatures, that the x86_64 packages install, and that the files are the release's set. It
# publishes nothing; the commands it prints upload the signed files and publish the draft.
#
# Needs gh, gpg with the key's passphrase cached by gpg-agent, Docker and Python 3.
set -euo pipefail
shopt -s nullglob
[ $# -ge 2 ] || { echo "usage: $0 TAG TERMUX_DEB [WORKDIR]" >&2; exit 2; }
TAG=$1
TERMUX=$(realpath "$2")
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(realpath -m "${3:-$ROOT/build/sign-$TAG}")
KEY=AA09D90E15477426DAFDF09830F85714E3323D6B
V=$(python3 "$ROOT/dist/release.py" "$TAG")
D=$WORK/downloads A=$WORK/assets S=$WORK/sign C=$WORK/check
SOCK=$(gpgconf --list-dirs agent-socket)
ME="$(id -u):$(id -g)"

echo "== $TAG ($V) in $WORK"
gpg --batch --pinentry-mode error -u "$KEY" --detach-sign --output /dev/null "$0" \
    || { echo "gpg cannot sign with $KEY: cache its passphrase first" >&2; exit 1; }
rm -rf "$A" "$C" "$WORK/flatpak"
mkdir -p "$D" "$A" "$S" "$C" "$WORK/flatpak"
gpg --armor --export "$KEY" > "$S/papo-tui-signing-key.asc"

# A download already in WORKDIR is used again, so an interrupted run need not repeat it.
if [ -z "$(ls -A "$D")" ]; then
    echo "== download the draft"
    gh release download "$TAG" --dir "$D"
else
    echo "== using the files already in $D"
fi
rm -f "$D/SHA256SUMS"
cp "$D"/* "$A/"
cp "$TERMUX" "$A/papo-tui-$V-termux-aarch64.deb"
chmod 644 "$A"/*

echo "== DEB: debsigs origin signature"
docker run --rm --volume "$SOCK:/root/.gnupg/S.gpg-agent" --volume "$A:/assets" \
    --volume "$S:/sign:ro" debian:13 sh -ec '
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -q >/dev/null; apt-get install -y -q gnupg debsigs >/dev/null
    chmod 700 /root/.gnupg; gpg --batch --import /sign/papo-tui-signing-key.asc 2>/dev/null
    for f in /assets/*.deb; do
        debsigs --sign=origin -k '"$KEY"' "$f"
        ar t "$f" | grep -qx _gpgorigin
        echo "signed $(basename "$f")"
    done
    chown '"$ME"' /assets/*.deb'

echo "== RPM: rpmsign"
docker run --rm --volume "$SOCK:/root/.gnupg/S.gpg-agent" --volume "$A:/assets" \
    --volume "$S:/sign:ro" fedora:44 sh -ec '
    dnf install -y -q rpm-sign gnupg2 >/dev/null 2>&1
    chmod 700 /root/.gnupg; gpg --batch --import /sign/papo-tui-signing-key.asc 2>/dev/null
    rpm --import /sign/papo-tui-signing-key.asc
    for f in /assets/*.rpm; do
        rpmsign --addsign --define "_gpg_name '"$KEY"'" "$f" >/dev/null
        rpm -K "$f" | grep -q "digests signatures OK"
        echo "signed $(basename "$f")"
    done
    chown '"$ME"' /assets/*.rpm'

echo "== Flatpak: sign each bundle's commit and bundle it again"
# flatpak 1.14 refuses a bundle that carries a key without signatures, so none is embedded.
for arch in x86_64 aarch64; do
    mkdir -p "$WORK/flatpak/$arch"
    docker run --rm --privileged --volume "$SOCK:/root/.gnupg/S.gpg-agent" \
        --volume "$WORK/flatpak/$arch:/repo" --volume "$A:/assets" --volume "$S:/sign:ro" \
        ubuntu:24.04 sh -ec '
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -q >/dev/null; apt-get install -y -q flatpak ostree gnupg >/dev/null 2>&1
        chmod 700 /root/.gnupg; gpg --batch --import /sign/papo-tui-signing-key.asc 2>/dev/null
        bundle=/assets/papo-tui-'"$V"'-flatpak-'"$arch"'.flatpak
        ostree --repo=/repo init --mode=archive-z2
        flatpak build-import-bundle /repo "$bundle" 2>/dev/null
        flatpak build-sign /repo io.github.prodesert22.PapoTUI stable --arch='"$arch"' \
            --gpg-sign='"$KEY"'
        flatpak build-bundle --arch='"$arch"' \
            --runtime-repo=https://flathub.org/repo/flathub.flatpakrepo /repo "$bundle" \
            io.github.prodesert22.PapoTUI stable
        echo "signed $(basename "$bundle")"
        chown '"$ME"' /assets/*.flatpak; chown -R '"$ME"' /repo'
done

echo "== generic DEB names: copies of the signed Ubuntu packages"
cp "$A/papo-tui-$V-ubuntu-x86_64.deb" "$A/papo-tui_${V}_amd64.deb"
cp "$A/papo-tui-$V-ubuntu-aarch64.deb" "$A/papo-tui_${V}_arm64.deb"

echo "== Arch: detached .sig; every file: armored .asc; SHA256SUMS"
for f in "$A"/*.pkg.tar.zst; do
    gpg --batch --pinentry-mode error -u "$KEY" --detach-sign --output "$f.sig" "$f"
done
for f in "$A"/*; do
    case "$f" in *.sig | *.asc) continue ;; esac
    gpg --batch --pinentry-mode error -u "$KEY" --armor --detach-sign --output "$f.asc" "$f"
done
cp "$S/papo-tui-signing-key.asc" "$A/"
python3 "$ROOT/dist/checksums.py" "$A"
gpg --batch --pinentry-mode error -u "$KEY" --armor --detach-sign \
    --output "$A/SHA256SUMS.asc" "$A/SHA256SUMS"

echo "== check the release's file set"
python3 - "$ROOT/dist" "$A" "$V" <<'PYTHON'
import sys
from pathlib import Path

sys.path.insert(0, sys.argv[1])
import release

folder, version = Path(sys.argv[2]), sys.argv[3]
packages = release.assets(version) | {
    f"papo-tui-{version}-termux-aarch64.deb",
    f"papo-tui_{version}_amd64.deb",
    f"papo-tui_{version}_arm64.deb",
}
expected = packages | {name + ".asc" for name in packages}
expected |= {f"papo-tui-{version}-arch-{arch}.pkg.tar.zst.sig" for arch in ("x86_64", "aarch64")}
expected |= {"papo-tui-signing-key.asc", "SHA256SUMS", "SHA256SUMS.asc"}
actual = {path.name for path in folder.iterdir()}
if actual != expected:
    sys.exit(f"missing={sorted(expected - actual)} extra={sorted(actual - expected)}")
print(f"{len(actual)} files, the release's set")
PYTHON

echo "== check the signatures"
(
    cd "$A"
    gpg --verify SHA256SUMS.asc SHA256SUMS 2>&1 | grep -q "Good signature"
    sha256sum --check --quiet SHA256SUMS
    for f in *.asc; do
        [ "$f" = papo-tui-signing-key.asc ] && continue
        gpg --verify "$f" "${f%.asc}" 2>&1 | grep -q "Good signature" || { echo "bad: $f"; exit 1; }
    done
    for f in *.sig; do
        gpg --verify "$f" "${f%.sig}" 2>&1 | grep -q "Good signature" || { echo "bad: $f"; exit 1; }
    done
)

echo "== signing changed only signatures"
docker run --rm --volume "$D:/d:ro" --volume "$A:/a:ro" --volume "$TERMUX:/termux.deb:ro" \
    debian:13 sh -ec '
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -q >/dev/null; apt-get install -y -q binutils >/dev/null
    for signed in /a/*.deb; do
        name=$(basename "$signed")
        case "$name" in
            *termux*) original=/termux.deb ;;
            papo-tui_'"$V"'_amd64.deb) original=/d/papo-tui-'"$V"'-ubuntu-x86_64.deb ;;
            papo-tui_'"$V"'_arm64.deb) original=/d/papo-tui-'"$V"'-ubuntu-aarch64.deb ;;
            *) original=/d/$name ;;
        esac
        signed_members=$(ar t "$signed"); original_members=$(ar t "$original")
        [ -n "$original_members" ]
        [ "$signed_members" = "$original_members
_gpgorigin" ]
        for member in $original_members; do
            a=$(ar p "$signed" "$member" | sha256sum); b=$(ar p "$original" "$member" | sha256sum)
            [ "$a" = "$b" ]
        done
        echo "same contents: $name"
    done'
docker run --rm --volume "$D:/d:ro" --volume "$A:/a:ro" --volume "$S:/sign:ro" fedora:44 sh -ec '
    rpm --import /sign/papo-tui-signing-key.asc
    for signed in /a/*.rpm; do
        original=/d/$(basename "$signed")
        rpm -K "$signed" | grep -q "digests signatures OK"
        a=$(rpm2cpio "$signed" | sha256sum); b=$(rpm2cpio "$original" | sha256sum)
        [ "$a" = "$b" ]
        echo "same contents: $(basename "$signed")"
    done'
for arch in x86_64 aarch64; do
    mkdir -p "$C/flatpak-$arch"
    docker run --rm --privileged --volume "$D:/d:ro" --volume "$A:/a:ro" --volume "$S:/sign:ro" \
        --volume "$C/flatpak-$arch:/w" ubuntu:24.04 sh -ec '
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -q >/dev/null; apt-get install -y -q flatpak ostree gnupg >/dev/null 2>&1
        ref=app/io.github.prodesert22.PapoTUI/'"$arch"'/stable
        name=papo-tui-'"$V"'-flatpak-'"$arch"'.flatpak
        for which in original signed; do ostree --repo=/w/$which init --mode=archive-z2; done
        flatpak build-import-bundle /w/original /d/$name 2>/dev/null
        flatpak build-import-bundle /w/signed /a/$name 2>/dev/null
        a=$(ostree --repo=/w/original rev-parse "$ref"); b=$(ostree --repo=/w/signed rev-parse "$ref")
        [ -n "$a" ]; [ "$a" = "$b" ]
        # ostree reads the *.gpg keyrings of --gpg-homedir.
        mkdir -p /root/keys; gpg --dearmor < /sign/papo-tui-signing-key.asc > /root/keys/papo.gpg
        ostree --repo=/w/signed show --gpg-homedir=/root/keys "$ref" | grep -q "Good signature"
        echo "same commit, signed: $name"
        chown -R '"$ME"' /w'
done

echo "== the signed x86_64 packages install"
for pair in "ubuntu:24.04 papo-tui-$V-ubuntu-x86_64.deb" "ubuntu:24.04 papo-tui_${V}_amd64.deb" \
    "debian:13 papo-tui-$V-debian-x86_64.deb"; do
    read -r image package <<< "$pair"
    docker run --rm --volume "$A:/a:ro" "$image" sh -ec '
        export DEBIAN_FRONTEND=noninteractive; apt-get update -q >/dev/null
        apt-get install -y -q /a/'"$package"' >/dev/null 2>&1
        printf "%s on %s: " '"$package"' '"$image"'; papo-tui --version'
done
docker run --rm --volume "$A:/a:ro" fedora:44 sh -ec '
    dnf install -y -q /a/papo-tui-'"$V"'-fedora-x86_64.rpm >/dev/null 2>&1
    printf "papo-tui-'"$V"'-fedora-x86_64.rpm on fedora:44: "; papo-tui --version'

case "$V" in *-*) latest=(--prerelease --latest=false) ;; *) latest=(--latest) ;; esac
cat <<EOF

Every check passed. To replace the draft's files with the signed ones and publish it:

  gh release upload $TAG $A/* --clobber
  gh release edit $TAG --draft=false ${latest[*]}
EOF
