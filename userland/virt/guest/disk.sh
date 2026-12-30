#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
base=$(mktemp -d)
trap 'rm -rf "$base"' EXIT
r=$base/root
mkdir -p "$r"/{bin,dev,proc,sys,tmp,run,root,sbin,etc,usr/bin,usr/sbin}
cp /bin/busybox "$r/bin/"
for cmd in $(busybox --list); do
    case "$cmd" in
        busybox|sh|wget) continue ;;
    esac
    ln -s busybox "$r/bin/$cmd"
done
# Bookworm's static BusyBox wget faults on -T before making a connection.
for f in /usr/bin/sysbench /usr/bin/fio /usr/bin/wget /bin/dash; do
    cp -L --parents "$f" "$r"
    ldd "$f" | awk '{for(i=1;i<=NF;i++)if($i ~ /^\//)print $i}' | while read -r lib;do cp -L --parents "$lib" "$r";done
done
# BusyBox ash resolves its built-in wget before searching PATH.
ln -s dash "$r/bin/sh"
cp -L --parents /etc/ssl/certs/ca-certificates.crt "$r"
ln -s /run/resolv.conf "$r/etc/resolv.conf"
cat > "$r/etc/udhcpc.sh" <<'END'
#!/bin/busybox sh
[ "$1" = bound ] || exit 0
ip addr add "$ip/$mask" dev "$interface"
ip route add default via "$router"
for server in $dns; do echo "nameserver $server"; done > /run/resolv.conf
END
chmod 755 "$r/etc/udhcpc.sh"
echo 'root:x:0:0:root:/root:/bin/sh' > "$r/etc/passwd"
echo 'root:x:0:' > "$r/etc/group"
echo '127.0.0.1 localhost' > "$r/etc/hosts"
cp /src/init "$r/init"
chmod 755 "$r/init"
dd if=/dev/urandom of="$r/bench.bin" bs=1M count=64 status=none
du -sh "$r"; truncate -s 256M "$base/root.img"
mkfs.ext4 -q -F -b 4096 -O ^has_journal -L ERHAI -d "$r" "$base/root.img"
e2fsck -fn "$base/root.img"
cat "$base/root.img" >/out/root.img
