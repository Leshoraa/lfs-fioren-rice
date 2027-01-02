#!/usr/bin/env bash
# Merge long-uptime-fragment.config onto your current kernel .config, compile,
# and optionally back up + install to /boot and /lib/modules.
#
# Usage:
#   ./rebuild-long-uptime-kernel.sh --build-only [kernel-src-dir]
#   doas ./rebuild-long-uptime-kernel.sh --install [kernel-src-dir]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
FRAG="$SCRIPT_DIR/long-uptime-fragment.config"
MODE="${1:-}"
KDIR="${2:-/usr/src/linux}"

usage() {
    cat <<EOF
Usage:
  Step 1 (normal user): $0 --build-only [kernel-src-dir]
  Step 2 (root / doas): doas $0 --install [kernel-src-dir]

Default kernel-src-dir: $KDIR
EOF
}

detect_base_config() {
    local kver
    kver="$(uname -r)"
    local short_ver="${kver%%-*}"
    for cand in "/boot/config-$kver" "/boot/config-$short_ver" "$KDIR/.config"; do
        if [ -r "$cand" ]; then
            printf '%s\n' "$cand"
            return 0
        fi
    done
    return 1
}

case "$MODE" in
    --build-only)
        if [ "$(id -u)" -eq 0 ]; then
            echo "Run --build-only as your normal user (not root)." >&2
            exit 1
        fi
        [ -d "$KDIR" ] || { echo "ERROR: kernel source dir not found: $KDIR" >&2; exit 1; }
        [ -r "$FRAG" ] || { echo "ERROR: fragment not found: $FRAG" >&2; exit 1; }
        BASE_CFG="$(detect_base_config)" || { echo "ERROR: no readable base .config found in /boot or $KDIR" >&2; exit 1; }

        cd "$KDIR"
        echo "=== [1/3] Merging $FRAG onto $BASE_CFG ==="
        if [ "$BASE_CFG" != "$KDIR/.config" ]; then
            cp "$BASE_CFG" .config
        fi
        ./scripts/kconfig/merge_config.sh -m .config "$FRAG"
        make olddefconfig

        echo "=== [2/3] Verifying long-uptime & laptop hardware Kconfig options ==="
        for opt in CONFIG_PSI CONFIG_LRU_GEN CONFIG_LRU_GEN_ENABLED CONFIG_MAGIC_SYSRQ \
                   CONFIG_NVME_HWMON CONFIG_WATCHDOG CONFIG_BLK_WBT CONFIG_SCHED_AUTOGROUP \
                   CONFIG_TRANSPARENT_HUGEPAGE CONFIG_ZRAM_WRITEBACK CONFIG_MEMORY_FAILURE \
                   CONFIG_VIDEO_DEV CONFIG_USB_VIDEO_CLASS CONFIG_SND_USB_AUDIO \
                   CONFIG_SND_SOC CONFIG_SND_SOC_DMIC CONFIG_SND_SOC_AMD_RENOIR \
                   CONFIG_SND_SOC_AMD_RENOIR_MACH; do
            if ! grep -qE "^${opt}=[ym]$" .config; then
                echo "WARN: ${opt} is not enabled in .config (check dependencies)" >&2
            else
                echo "  OK: $(grep -E "^${opt}=" .config)"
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
        KREL="$(make -s kernelrelease)"
        SHORT_VER="${KREL%%-*}"
        echo "=== [1/2] Backing up existing /boot kernel ($KREL) ==="
        for f in "vmlinuz-$KREL" "config-$SHORT_VER" "config-$KREL" "System.map-$SHORT_VER" "System.map-$KREL"; do
            [ -f "/boot/$f" ] && cp -a "/boot/$f" "/boot/${f}.pre-hardening.bak"
        done

        echo "=== [2/2] Installing modules, bzImage, System.map, and .config ($KREL) ==="
        make modules_install
        install -m 644 arch/x86/boot/bzImage "/boot/vmlinuz-$KREL"
        install -m 644 System.map "/boot/System.map-$SHORT_VER"
        install -m 644 .config "/boot/config-$SHORT_VER"
        sync
        echo "INSTALL_DONE: Reboot to activate the hardened $KREL kernel."
        ;;
    *)
        usage >&2
        exit 1
        ;;
esac
