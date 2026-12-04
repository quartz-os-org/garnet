#!/bin/sh
set -eu

disk=$(mktemp -d)
trap 'rm -rf -- "$disk"' EXIT
truncate -s 32M "$disk/store.ext4"
mkfs.ext4 -q "$disk/store.ext4"

for boot in 1 2; do
    timeout 60 qemu-system-x86_64 -m 256 -display none -serial stdio \
        -no-reboot -kernel "$1" -initrd "$2" \
        -drive "file=$disk/store.ext4,format=raw,if=virtio" \
        -append 'console=ttyS0 quiet panic=1' > "$disk/boot-$boot.log" 2>&1
    grep -q 'garnet smoke passed' "$disk/boot-$boot.log"
    grep -q 'boot log API authorization passed' "$disk/boot-$boot.log"
    grep -q 'reboot: Power down' "$disk/boot-$boot.log"
done
grep -q 'previous boot log API passed' "$disk/boot-2.log"

for log in current previous; do
    debugfs -R "dump /boots/$log $disk/$log" "$disk/store.ext4" 2>/dev/null
    chmod 0600 "$disk/$log"
done
test "$(head -1 "$disk/current")" != "$(head -1 "$disk/previous")"
QUARTZ_LOG_DIRECTORY=$disk "$3" --logs --previous | grep -q 'example uid=0 session=0 exit: code=1'
QUARTZ_LOG_DIRECTORY=$disk "$3" --logs | grep -q 'example uid=0 session=0 output: garnet fixture forced failure'
echo 'quartz-core log checks passed across two VM boots'
