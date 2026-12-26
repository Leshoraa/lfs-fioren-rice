# Auto-start Progressive on tty1 after interactive non-root login.
# Named zz-* so nix.sh and wayland-apps.sh are sourced first.
case "$-" in
    *i*)
        if [ "$(id -u)" -ne 0 ] &&
           [ -z "${WAYLAND_DISPLAY:-}" ] &&
           [ -z "${DISPLAY:-}" ] &&
           [ -z "${FIOREN_NO_AUTOSTART:-}" ] &&
           [ "$(tty 2>/dev/null)" = "/dev/tty1" ] &&
           command -v start-progressive >/dev/null 2>&1; then
            start-progressive && exit 0
        fi
        ;;
esac
