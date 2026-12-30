#!/bin/bash
# Run from the repository root as an ordinary x86-64 Linux user.
set -euo pipefail
mkdir -p build
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
root=$work/root
mkdir "$root"
url=https://dl-cdn.alpinelinux.org/alpine/v3.23/releases/x86_64
sha=56e2810205c17a5dff78cdd7b2c2af4ccdef16f18d765d5bb0f527438b136676
curl -fsSL --retry 3 "$url/alpine-minirootfs-3.23.8-x86_64.tar.gz" -o "$work/base.tar.gz"
echo "$sha  $work/base.tar.gz" | sha256sum -c -
tar -xzf "$work/base.tar.gz" -C "$root"

# Use the verified rootfs's own musl and apk. Keep signature checks enabled.
"$root/lib/ld-musl-x86_64.so.1" --library-path "$root/lib:$root/usr/lib" \
    "$root/sbin/apk" --root "$root" --no-scripts --no-cache add linux-virt fastfetch
install -m755 guest/init "$root/init"
cp "$root/boot/vmlinuz-virt" "$work/vmlinuz"
cd "$root"
find . \( -path ./boot -o -path ./lib/modules -o -path ./usr/lib/modules \) -prune -o -print0 |
    LC_ALL=C sort -z | cpio --null -o -H newc --owner=0:0 --quiet | gzip -1n > "$work/initramfs.gz"
cd - >/dev/null
mv "$work/vmlinuz" "$work/initramfs.gz" build/
