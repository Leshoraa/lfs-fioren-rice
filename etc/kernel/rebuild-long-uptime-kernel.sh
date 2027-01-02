#!/usr/bin/env bash
# Merge long-uptime-fragment.config onto /boot/config-7.3.11, compile Linux 7.3.11,
# and optionally back up + install to /boot and /lib/modules.
#
# Usage:
#   ./rebuild-long-uptime-kernel.sh --build-only [kernel-src-dir]
#   doas ./rebuild-long-uptime-kernel.sh --install [kernel-src-dir]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
FRAG="$SCRIPT_DIR/long-uptime-fragment.config"
MODE="${1:-}"
KDIR="${2:-/home/${DOAS_USER:-${SUDO_USER:-$USER}}/fioren-lfs/kernel-7.3.11/linux-7.3.11}"

usage() {
    cat <<EOF
Usage:
  Step 1 (normal user): $0 --build-only [kernel-src-dir]
  Step 2 (root / doas): doas $0 --install [kernel-src-dir]

Default kernel-src-dir: $KDIR
EOF
}

case "$MODE" in
    --build-only)
        if [ "$(id -u)" -eq 0 ]; then
            echo "Run --build-only as your normal user (not root)." >&2
            exit 1
        fi
        [ -d "$KDIR" ] || { echo "ERROR: kernel source dir not found: $KDIR" >&2; exit 1; }
        [ -r /boot/config-7.3.11 ] || { echo "ERROR: /boot/config-7.3.11 not readable" >&2; exit 1; }
        [ -r "$FRAG" ] || { echo "ERROR: fragment not found: $FRAG" >&2; exit 1; }

        cd "$KDIR"
        echo "=== [1/3] Merging $FRAG onto /boot/config-7.3.11 ==="
        cp /boot/config-7.3.11 .config
        ./scripts/kconfig/merge_config.sh -m .config "$FRAG"
        make olddefconfig

        echo "=== [2/3] Verifying long-uptime Kconfig options ==="
        for opt in CONFIG_PSI CONFIG_LRU_GEN CONFIG_LRU_GEN_ENABLED CONFIG_MAGIC_SYSRQ \
                   CONFIG_NVME_HWMON CONFIG_SP5100_TCO CONFIG_BLK_WBT CONFIG_SCHED_AUTOGROUP \
                   CONFIG_TRANSPARENT_HUGEPAGE CONFIG_ZRAM_WRITEBACK CONFIG_MEMORY_FAILURE; do
            if ! grep -q "^${opt}=y$" .config; then
                echo "WARN: ${opt} is not =y in .config (check dependencies)" >&2
            else
                echo "  OK: ${opt}=y"
            fi
        done

        echo "=== [3/3] Compiling kernel + modules (-j$(nproc)) ==="
        make -j"$(nproc)"
        echo "BUILD_DONE: arch/x86/boot/bzImage ready. Install via: doas $0 --install $KDIR"
        ;;
    --install)
        if [ "$(id -u)" -ne 0 ]; then
            echo "ERROR: --install requires root (run via doas)" >&2
            exit 1
        fi
        [ -f "$KDIR/arch/x86/boot/bzImage" ] || { echo "ERROR: bzImage not built in $KDIR; run --build-only first" >&2; exit 1; }

        cd "$KDIR"
        echo "=== [1/2] Backing up existing /boot kernel 7.3.11 ==="
        for f in vmlinuz-7.3.11-lfs-13.0-openrc config-7.3.11 System.map-7.3.11; do
            [ -f "/boot/$f" ] && cp -a "/boot/$f" "/boot/${f}.pre-hardening.bak"
        done

        echo "=== [2/2] Installing modules, bzImage, System.map, and .config ==="
        make modules_install
        install -m 644 arch/x86/boot/bzImage /boot/vmlinuz-7.3.11-lfs-13.0-openrc
        install -m 644 System.map /boot/System.map-7.3.11
        install -m 644 .config /boot/config-7.3.11
        install -m 644 .config "$SCRIPT_DIR/config-7.3.11-lfs-13.0-openrc"
        if [ -n "${DOAS_USER:-}" ]; then
            chown "$DOAS_USER:$DOAS_USER" "$SCRIPT_DIR/config-7.3.11-lfs-13.0-openrc" 2>/dev/null || true
        fi
        sync
        echo "INSTALL_DONE: Reboot to activate the hardened 7.3.11-lfs-13.0-openrc kernel."
        ;;
    *)
        usage >&2
        exit 1
        ;;
esac
