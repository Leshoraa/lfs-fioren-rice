export XDG_CURRENT_DESKTOP="${XDG_CURRENT_DESKTOP:-progressive}"
export XDG_SESSION_DESKTOP="${XDG_SESSION_DESKTOP:-progressive}"
export BROWSER="${BROWSER:-firefox}"
export NIXOS_OZONE_WL=1
export ELECTRON_OZONE_PLATFORM_HINT=auto
export MOZ_ENABLE_WAYLAND=1
export GDK_BACKEND=wayland
export GTK_THEME=Adwaita:dark
export GSETTINGS_BACKEND=keyfile
export QT_QPA_PLATFORM=wayland
export QT_QPA_PLATFORMTHEME=qt6ct
export SDL_VIDEODRIVER=wayland
if [ -z "${UNDERTERM_CONFIG:-}" ]; then
    if [ -n "${HOME:-}" ] && [ -r "$HOME/.config/underterm/config" ]; then
        export UNDERTERM_CONFIG="$HOME/.config/underterm/config"
    else
        export UNDERTERM_CONFIG=/etc/underterm/config
    fi
fi
if [ -z "${UNDERTERM_COLORS:-}" ]; then
    if [ -n "${XDG_RUNTIME_DIR:-}" ]; then
        export UNDERTERM_COLORS="$XDG_RUNTIME_DIR/fioren-theme/colors"
    else
        export UNDERTERM_COLORS=/tmp/fioren-theme/colors
    fi
fi
