#!/bin/bash
# Boots a throwaway guest (no disk, no network, no root needed here), loads the guard in it and runs
# testbed/escape-guest.sh. Needs /dev/kvm, a static busybox and a 6.12 kernel built with BPF_LSM and BTF,
# plus the crc32c_generic, ext4 and brd modules of that kernel. Anything missing makes this fail.
set -euo pipefail
cd "$(dirname "$0")/.."
kernel=${JEV_KERNEL:-/boot/vmlinuz-$(uname -r)}
btf=${JEV_BTF:-/sys/kernel/btf/vmlinux}
modules=${JEV_MODULES:-/lib/modules/$(uname -r)/kernel}
mkdir -p runs
make BTF="$btf"
root=$(mktemp -d); trap 'rm -rf "$root" "$root.cpio"' EXIT
chmod 755 "$root"
mkdir -p "$root"/{bin,usr,proc,sys,dev,run,tmp}
ln -s ../bin "$root/usr/bin"
cp "$(command -v busybox)" "$root/bin/busybox"
for a in $(busybox --list); do [[ $a == busybox ]] || ln -s busybox "$root/bin/$a"; done
cp src/warden "$root/bin/"
for m in crc32c_generic crc16 mbcache jbd2 ext4 brd; do find "$modules" -name "$m.ko.xz" | grep . | xargs busybox xzcat > "$root/$m.ko"; done
cp ml/out/ebpf_jev_model.bin "$root/model.bin"
install -m755 testbed/escape-guest.sh "$root/init"
gcc -O2 -Wall -static -pthread testbed/escape_probe.c -o "$root/bin/probe"
gcc -O2 -Wall -static testbed/test_af_unspec.c -o "$root/bin/test_af_unspec"
for l in $(ldd src/warden | grep -o '/[^ ]*'); do mkdir -p "$root$(dirname "$l")"; cp -L "$l" "$root$l"; done
(cd "$root" && find . | cpio -o -H newc --quiet) > "$root.cpio"
log=${JEV_SERIAL_LOG:-runs/serial-escape.log}
timeout 120 qemu-system-x86_64 -enable-kvm -machine q35 -cpu host -m 1024 -smp 2 -no-reboot -nographic -monitor none -nic none \
 -kernel "$kernel" -initrd "$root.cpio" \
 -append "console=ttyS0 quiet panic=-1 lsm=lockdown,capability,landlock,yama,apparmor,bpf" </dev/null | tr -d '\r' | tee "$log"
grep -aq '^JEV_ESCAPE_SUCCESS' "$log"
