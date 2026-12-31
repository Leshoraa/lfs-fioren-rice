#!/usr/bin/env bash
# Tarik snapshot live /etc/progressive/config.py dari LFS SSD ke repo ini
# Pakai: doas ./snapshot-from-ssd.sh /dev/sda3
set -euo pipefail

DEV="${1:-/dev/sda3}"
REPO="$(cd "$(dirname "$0")" && pwd)"
TARGET="/mnt/lfs-snap"
DID_MOUNT=0

cleanup() {
    set +e
    if [ "$DID_MOUNT" -eq 1 ] && mountpoint -q "$TARGET"; then
        umount "$TARGET"
    fi
    rmdir "$TARGET" 2>/dev/null || true
}
trap cleanup EXIT

if [ "$(id -u)" -ne 0 ]; then
    echo "Jalankan sebagai root: doas $0 $DEV" >&2
    exit 1
fi
if [ ! -b "$DEV" ]; then
    echo "Device tidak ditemukan: $DEV" >&2
    exit 1
fi
if mountpoint -q "$TARGET"; then
    echo "ERROR: $TARGET sudah ter-mount; lepas dulu sebelum menjalankan snapshot." >&2
    exit 1
fi

# Resolve calling non-root user UID/GID under both doas and sudo.
CALLER_USER="${DOAS_USER:-${SUDO_USER:-}}"
if [ -n "$CALLER_USER" ] && id "$CALLER_USER" >/dev/null 2>&1; then
    OWNER_UID="$(id -u "$CALLER_USER")"
    OWNER_GID="$(id -g "$CALLER_USER")"
else
    OWNER_UID="${SUDO_UID:-1000}"
    OWNER_GID="${SUDO_GID:-1000}"
fi

mkdir -p "$TARGET"
mount -o ro "$DEV" "$TARGET"
DID_MOUNT=1

if [ -f "$TARGET/etc/progressive/config.py" ]; then
    cp -a "$TARGET/etc/progressive/config.py" "$REPO/progressive/config.py"
    chown "$OWNER_UID:$OWNER_GID" "$REPO/progressive/config.py"
    echo "OK: saved progressive/config.py"
fi

if [ -f "$TARGET/etc/fioren-bar/config.conf" ]; then
    mkdir -p "$REPO/etc/fioren-bar"
    cp -a "$TARGET/etc/fioren-bar/config.conf" "$REPO/etc/fioren-bar/config.conf"
    chown "$OWNER_UID:$OWNER_GID" "$REPO/etc/fioren-bar/config.conf"
    echo "OK: saved etc/fioren-bar/config.conf"
fi

if [ -f "$TARGET/etc/fstab" ]; then
    echo "=== Info UUID partisi sumber ==="
    awk '!/^[[:space:]]*#/ && NF { print; if (++n >= 5) exit }' "$TARGET/etc/fstab"
fi
echo "=== SELESAI ==="
