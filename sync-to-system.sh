#!/usr/bin/env bash
# Audited, idempotent live-system deployment script for lfs-fioren-rice.
# Safely deploys freshly built native binaries, hardened configs, OpenRC
# supervise-daemon services, and tmpfs size bounds to `/` WITHOUT killing
# the running Wayland compositor (`progressive`).
#
# Usage:
#   doas ./sync-to-system.sh
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: run as root via: doas $0" >&2
    exit 1
fi

REPO="$(cd "$(dirname "$0")" && pwd)"
PG_SRC_DIR="$(cd "$REPO/.." && pwd)/progressive"
TARGET_USER="${DOAS_USER:-${SUDO_USER:-}}"
[ "$TARGET_USER" = "root" ] && TARGET_USER=""
if [ -z "$TARGET_USER" ]; then
    TARGET_USER="$(awk -F: '$3 >= 1000 && $3 < 65534 && $7 !~ /(nologin|false)$/ { print $1; exit }' /etc/passwd 2>/dev/null || true)"
fi

echo "=== [1/6] Ensuring all native C components are freshly built ==="
for d in fioren-keeper fioren-battop fioren-hwctl fioren-wifictl fioren-lock fioren-bar fioren-portal fioren-rec fioren-view; do
    if [ "$d" = "fioren-battop" ] && [ ! -x "$REPO/$d/battop" ]; then
        make -C "$REPO/$d" -j"$(nproc)"
    elif [ "$d" = "fioren-hwctl" ] && { [ ! -x "$REPO/$d/fioren-hwctl" ] || [ ! -x "$REPO/$d/fioren-suspend" ] || [ ! -x "$REPO/$d/fioren-xdg-open" ]; }; then
        make -C "$REPO/$d" -j"$(nproc)"
    elif [ "$d" = "fioren-wifictl" ] && { [ ! -x "$REPO/$d/fioren-wifictl" ] || [ ! -x "$REPO/$d/wifi-tui" ]; }; then
        make -C "$REPO/$d" -j"$(nproc)"
    elif [ "$d" != "fioren-hwctl" ] && [ "$d" != "fioren-wifictl" ] && [ "$d" != "fioren-battop" ] && [ ! -x "$REPO/$d/$d" ]; then
        make -C "$REPO/$d" -j"$(nproc)"
    fi
done

echo "=== [2/6] Atomically installing native binaries & /usr/src mirrors ==="
install_atomic() {
    local mode="$1" src="$2" dst="$3"
    local tmp="${dst}.new.$$"
    install -m "$mode" "$src" "$tmp"
    strip --strip-unneeded "$tmp" 2>/dev/null || true
    mv -f "$tmp" "$dst"
}

# Desktop & system binaries (atomic mv is safe even while binaries are running)
if [ -x "$PG_SRC_DIR/progressive" ]; then
    install_atomic 755 "$PG_SRC_DIR/progressive" /usr/bin/progressive
    [ -x "$PG_SRC_DIR/progressivectl" ] && install_atomic 755 "$PG_SRC_DIR/progressivectl" /usr/bin/progressivectl
fi
install_atomic 755 "$REPO/fioren-bar/fioren-bar"           /usr/bin/fioren-bar
install_atomic 755 "$REPO/fioren-portal/fioren-portal"     /usr/bin/fioren-portal
install_atomic 755 "$REPO/fioren-rec/fioren-rec"           /usr/bin/fioren-rec
install_atomic 755 "$REPO/fioren-view/fioren-view"         /usr/bin/fioren-view
install_atomic 755 "$REPO/fioren-keeper/fioren-keeper"     /usr/local/bin/fioren-keeper
install_atomic 755 "$REPO/fioren-battop/battop"            /usr/local/bin/battop
install_atomic 755 "$REPO/fioren-hwctl/fioren-hwctl"       /usr/local/bin/fioren-hwctl
install_atomic 755 "$REPO/fioren-hwctl/fioren-brightness"  /usr/local/bin/brightness
install_atomic 755 "$REPO/fioren-hwctl/fioren-volume"      /usr/local/bin/volume
install_atomic 755 "$REPO/fioren-hwctl/fioren-numpad"      /usr/local/sbin/fioren-numpad
install_atomic 755 "$REPO/fioren-hwctl/fioren-suspend"     /usr/local/sbin/fioren-suspend
install_atomic 755 "$REPO/fioren-hwctl/fioren-xdg-open"    /usr/local/bin/xdg-open
install_atomic 755 "$REPO/fioren-wifictl/fioren-wifictl"   /usr/local/sbin/fioren-wifictl
install_atomic 755 "$REPO/fioren-wifictl/wifi-tui"         /usr/local/sbin/wifi-tui
install_atomic 755 "$REPO/fioren-lock/fioren-lock"         /usr/local/bin/fioren-lock

# setuid-root auth helper
install -d -m 755 /usr/local/libexec
install_atomic 755 "$REPO/fioren-lock/fioren-lock-auth"    /usr/local/libexec/fioren-lock-auth
chown root:root /usr/local/libexec/fioren-lock-auth
chmod 4755 /usr/local/libexec/fioren-lock-auth

# Scripts
install -m 755 "$REPO/bin/start-progressive" /usr/local/bin/start-progressive
install -m 755 "$REPO/bin/fioren-gamemode"   /usr/local/bin/fioren-gamemode

# Mirror sources into /usr/src
install -d -m 755 /usr/src/{fioren-bar,fioren-view,fioren-rec,fioren-hwctl,fioren-wifictl,fioren-lock,fioren-portal,fioren-keeper,fioren-battop,fioren-falkon-autohide}
cp -a "$REPO/fioren-bar"/{fioren-bar.c,config.h,launcher.h,notify.h,control.h,power.h,wifi.h,palette.h,wallpaper.h,clipboard.h,stb_image.h,fioren_http.h,Makefile,proto.h,wlr-layer-shell-unstable-v1.xml,ext-data-control-v1.xml} /usr/src/fioren-bar/
cp -a "$REPO/fioren-view"/{fioren-view.c,view_render.h,Makefile} /usr/src/fioren-view/
cp -a "$REPO/fioren-rec"/{fioren-rec.c,Makefile,wlr-screencopy-unstable-v1.xml} /usr/src/fioren-rec/
cp -a "$REPO/fioren-hwctl"/{fioren-hwctl.c,fioren-numpad.c,fioren-volume.c,fioren-brightness.c,fioren-suspend.c,fioren-xdg-open.c,Makefile} /usr/src/fioren-hwctl/
cp -a "$REPO/fioren-wifictl"/{fioren-wifictl.c,wifi-tui.c,Makefile} /usr/src/fioren-wifictl/
cp -a "$REPO/fioren-lock"/{fioren-lock.c,fioren-lock-auth.c,Makefile,wlr-output-power-management-unstable-v1.xml} /usr/src/fioren-lock/
cp -a "$REPO/fioren-portal"/{fioren-portal.c,Makefile,org.freedesktop.portal.Desktop.service} /usr/src/fioren-portal/
cp -a "$REPO/fioren-keeper"/{fioren-keeper.c,Makefile} /usr/src/fioren-keeper/
cp -a "$REPO/fioren-battop"/{battop.c,Makefile} /usr/src/fioren-battop/
cp -a "$REPO/falkon-autohide"/{fioren-falkon-autohide.cpp,Makefile} /usr/src/fioren-falkon-autohide/
chown -R root:root /usr/src/fioren-*

echo "=== [3/6] Installing hardened /etc configs & OpenRC supervise-daemon services ==="
install -m 644 "$REPO/etc/fioren-keeper.conf"   /etc/fioren-keeper.conf
install -m 644 "$REPO/etc/default/earlyoom"     /etc/default/earlyoom
install -m 755 "$REPO/etc/init.d/fioren-keeper" /etc/init.d/fioren-keeper
install -m 755 "$REPO/etc/init.d/earlyoom"      /etc/init.d/earlyoom
install -m 755 "$REPO/etc/init.d/fioren-numpad" /etc/init.d/fioren-numpad
install -m 755 "$REPO/etc/local.d/fioren-sysfs.start" /etc/local.d/fioren-sysfs.start
install -m 755 "$REPO/etc/local.d/fastfetch-issue.start" /etc/local.d/fastfetch-issue.start
rm -f /etc/local.d/vivobook-sysfs.start /etc/local.d/vivobook-sysfs.start.bak*
install -m 644 "$REPO/etc/udev/rules.d/50-cpu-epp.rules" /etc/udev/rules.d/50-cpu-epp.rules
rm -f /etc/udev/rules.d/50-amd-epp.rules
install -m 644 "$REPO/etc/modprobe.d/snd-hda-powersave.conf" /etc/modprobe.d/snd-hda-powersave.conf
install -d -m 755 /etc/wireplumber/wireplumber.conf.d
install -m 644 "$REPO/etc/wireplumber/wireplumber.conf.d/51-amd-dmic-boost.conf" /etc/wireplumber/wireplumber.conf.d/51-amd-dmic-boost.conf
if [ -n "$TARGET_USER" ]; then
    TARGET_HOME="$(getent passwd "$TARGET_USER" 2>/dev/null | cut -d: -f6 || true)"
    if [ -n "$TARGET_HOME" ] && [ -d "$TARGET_HOME/.config/wireplumber/wireplumber.conf.d" ]; then
        install -m 644 -o "$TARGET_USER" -g "$TARGET_USER" "$REPO/etc/wireplumber/wireplumber.conf.d/51-amd-dmic-boost.conf" \
            "$TARGET_HOME/.config/wireplumber/wireplumber.conf.d/51-amd-dmic-boost.conf"
    fi
fi
[ -w /sys/module/snd_hda_intel/parameters/power_save ] && printf '1\n' > /sys/module/snd_hda_intel/parameters/power_save 2>/dev/null || true
[ -w /sys/module/snd_hda_intel/parameters/power_save_controller ] && printf 'Y\n' > /sys/module/snd_hda_intel/parameters/power_save_controller 2>/dev/null || true
install -m 644 "$REPO/progressive/config.py"    /etc/progressive/config.py
install -m 644 "$REPO/etc/fioren-bar/config.conf" /etc/fioren-bar/config.conf

# Enable OpenRC parallel boot & prune verified no-op boot services (reversible anytime via rc-update)
if [ -f /etc/rc.conf ]; then
    if grep -qE '^#?rc_parallel=' /etc/rc.conf; then
        sed -i 's/^#\?rc_parallel=.*/rc_parallel="YES"/' /etc/rc.conf
    else
        printf '\nrc_parallel="YES"\n' >> /etc/rc.conf
    fi
fi
if [ -d /etc/runlevels/boot ]; then
    for noop in save-keymaps save-termencoding; do
        rm -f "/etc/runlevels/boot/$noop"
    done
    if [ -L /etc/runlevels/boot/network ] && ! grep -qE '^[[:space:]]*[^#[:space:]]' /etc/conf.d/network 2>/dev/null; then
        rm -f /etc/runlevels/boot/network
    fi
    if [ -L /etc/runlevels/boot/staticroute ] && ! grep -qE '^[[:space:]]*[^#[:space:]]' /etc/conf.d/staticroute 2>/dev/null; then
        rm -f /etc/runlevels/boot/staticroute
    fi
    if [ -L /etc/runlevels/boot/binfmt ] && ! ls /etc/binfmt.d/*.conf /usr/lib/binfmt.d/*.conf >/dev/null 2>&1; then
        rm -f /etc/runlevels/boot/binfmt
    fi
    if [ -L /etc/runlevels/boot/swap ] && [ -L /etc/runlevels/boot/zram ] &&
       ! grep -qE '^[[:space:]]*[^#[:space:]][^[:space:]]+[[:space:]]+[^[:space:]]+[[:space:]]+swap([[:space:]]|$)' /etc/fstab 2>/dev/null; then
        rm -f /etc/runlevels/boot/swap
    fi
fi
if [ -f /etc/init.d/udev-trigger ] && grep -q -- '--action=change --type=devices' /etc/init.d/udev-trigger; then
    cp -a /etc/init.d/udev-trigger /etc/init.d/udev-trigger.bak-fioren 2>/dev/null || true
    sed -i '/--action=change --type=devices/d; s/udevadm settle --timeout=5/udevadm settle --timeout=3/' /etc/init.d/udev-trigger
fi

echo "=== [4/6] Bounding /run (512M) and /dev/shm (2G) tmpfs in /etc/fstab ==="
if [ -f /etc/fstab ]; then
    cp -a /etc/fstab /etc/fstab.bak-fioren-sync 2>/dev/null || true
    python3 - <<'PYEOF'
with open("/etc/fstab", "r", encoding="utf-8") as f:
    lines = f.readlines()
out = []
changed = False
for ln in lines:
    s = ln.strip()
    if s and not s.startswith("#"):
        parts = s.split()
        if len(parts) >= 4 and parts[2] == "tmpfs":
            mp, opts = parts[1], parts[3]
            if mp == "/run" and "size=" not in opts:
                new_opts = opts + ",size=512M"
                ln = ln.replace(opts, new_opts, 1)
                changed = True
            elif mp == "/dev/shm" and "size=" not in opts:
                new_opts = opts + ",size=2G"
                ln = ln.replace(opts, new_opts, 1)
                changed = True
    out.append(ln)
if changed:
    with open("/etc/fstab.tmp", "w", encoding="utf-8") as f:
        f.writelines(out)
    import os
    os.replace("/etc/fstab.tmp", "/etc/fstab")
    print("Updated /etc/fstab with tmpfs bounds (/run=512M, /dev/shm=2G)")
else:
    print("/etc/fstab tmpfs bounds already set")
PYEOF
    mount -o remount,size=512M /run 2>/dev/null || true
    mount -o remount,size=2G /dev/shm 2>/dev/null || true
fi

echo "=== [5/6] Restarting OpenRC supervised daemons (leaving progressive untouched!) ==="
for svc in earlyoom fioren-numpad fioren-keeper; do
    if [ "$svc" = "fioren-numpad" ] && [ ! -e "/etc/runlevels/default/$svc" ]; then
        continue
    fi
    if [ -x "/etc/init.d/$svc" ]; then
        rc-service "$svc" stop 2>/dev/null || true
        rc-service "$svc" zap 2>/dev/null || true
        rc-service "$svc" start
    fi
done

# One-shot NTP clock sync via new pure-C fioren-keeper
/usr/local/bin/fioren-keeper ntp || true

echo "=== [6/6] Post-deploy verification ==="
for b in /usr/bin/progressive /usr/bin/fioren-bar /usr/bin/fioren-portal /usr/bin/fioren-rec /usr/bin/fioren-view \
         /usr/local/bin/fioren-keeper /usr/local/bin/battop /usr/local/bin/fioren-hwctl /usr/local/bin/brightness /usr/local/bin/volume /usr/local/bin/xdg-open \
         /usr/local/bin/fioren-lock /usr/local/libexec/fioren-lock-auth /usr/local/sbin/fioren-numpad /usr/local/sbin/fioren-suspend /usr/local/sbin/fioren-wifictl /usr/local/sbin/wifi-tui; do
    if ldd "$b" 2>&1 | grep -q "not found"; then
        echo "ERROR: broken shared library in $b" >&2
        exit 1
    fi
done
echo "ALL_LIVE_LDD_OK"
rc-service fioren-keeper status
rc-service earlyoom status
[ -e /etc/runlevels/default/fioren-numpad ] && rc-service fioren-numpad status || true
/usr/local/bin/fioren-keeper status
/usr/local/bin/fioren-keeper check || true
echo ""
echo "DONE: Live system synced! (Note: new /usr/bin/progressive activates on next compositor restart; fioren-bar can be restarted safely anytime via 'pkill -x fioren-bar && fioren-bar &'.)"
