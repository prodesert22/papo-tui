#!/bin/sh
# Runs on a native ARM64 runner; x86_64 validation uses the official container.
set -eu
package="$(realpath "$1")"
root="$(pwd)/build/arch-root"
mkdir -p "$root"
# os.archlinuxarm.org served a certificate for other names (November 2026); the mirror did not.
curl --fail --location --retry 3 https://fl.us.mirror.archlinuxarm.org/os/ArchLinuxARM-aarch64-latest.tar.gz -o build/arch-root.tar.gz
sudo bsdtar -xpf build/arch-root.tar.gz -C "$root"
# The image links resolv.conf to systemd-resolved, which does not run in the chroot; a copy
# through that link would land outside the chroot.
sudo rm -f "$root/etc/resolv.conf"
sudo cp /etc/resolv.conf "$root/etc/resolv.conf"
sudo cp "$package" "$root/tmp/papo.pkg.tar.zst"
sudo mount --bind /dev "$root/dev"
sudo mount -t proc proc "$root/proc"
# pacman-key leaves gpg-agent running in the chroot with /dev open: stop it, and detach the
# mounts lazily so a process still closing cannot fail the check after it passed.
trap 'sudo chroot "$root" gpgconf --homedir /etc/pacman.d/gnupg --kill all || true
sudo umount --lazy "$root/proc"; sudo umount --lazy "$root/dev"' EXIT HUP INT TERM
# pacman cannot find the mount points of a chroot to check the free space.
sudo sed -i 's/^CheckSpace/#CheckSpace/' "$root/etc/pacman.conf"
sudo chroot "$root" pacman-key --init
sudo chroot "$root" pacman-key --populate archlinuxarm
sudo chroot "$root" pacman -Syu --noconfirm
sudo chroot "$root" pacman -U --noconfirm /tmp/papo.pkg.tar.zst
sudo chroot "$root" /usr/bin/papo-tui --version
sudo chroot "$root" /usr/bin/papo-tui --help >/dev/null
sudo chroot "$root" pacman -R --noconfirm papo-tui
