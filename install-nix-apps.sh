#!/bin/sh
# Install Nix runtime tools, desktop apps, and user app defaults as the target non-root user.
set -eu

if [ "$(id -u)" -eq 0 ]; then
    echo "Run as your normal user (single-user Nix must not run as root)." >&2
    exit 1
fi

export PATH="$HOME/.local/bin:$HOME/.nix-profile/bin:/usr/local/bin:/usr/bin:/bin"
export SSL_CERT_FILE="${SSL_CERT_FILE:-/etc/ssl/certs/ca-certificates.crt}"
export NIX_SSL_CERT_FILE="${NIX_SSL_CERT_FILE:-$SSL_CERT_FILE}"

CORE_ONLY=0
for arg in "$@"; do
    case "$arg" in
        --core-only) CORE_ONLY=1 ;;
        -h|--help)
            echo "Usage: $0 [--core-only]"
            exit 0
            ;;
        *) echo "Unknown flag: $arg" >&2; exit 1 ;;
    esac
done

command -v nix >/dev/null 2>&1 || { echo "ERROR: nix not found in PATH" >&2; exit 1; }

PKGS="nixpkgs#pipewire nixpkgs#wireplumber nixpkgs#grim nixpkgs#slurp nixpkgs#wl-clipboard nixpkgs#ffmpeg-headless nixpkgs#wf-recorder nixpkgs#gpu-screen-recorder nixpkgs#nvme-cli nixpkgs#git nixpkgs#gh nixpkgs#btop nixpkgs#zsh nixpkgs#zsh-autosuggestions nixpkgs#zsh-syntax-highlighting nixpkgs#fzf nixpkgs#zoxide"
if [ "$CORE_ONLY" -eq 0 ]; then
    PKGS="$PKGS nixpkgs#mesa nixpkgs#firefox nixpkgs#vscodium nixpkgs#antigravity-ide nixpkgs#lxqt.pcmanfm-qt nixpkgs#qt6Packages.qt6ct nixpkgs#papirus-icon-theme nixpkgs#kdePackages.kdialog"
fi

echo "Installing Nix packages: $PKGS"
# shellcheck disable=SC2086
nix profile add $PKGS

TPL="/etc/fioren-templates"
REPO_TPL="$(cd "$(dirname "$0")" && pwd)/etc/fioren-templates"
[ -d "$TPL" ] || TPL="$REPO_TPL"

mkdir -p "$HOME/.config/btop" "$HOME/.config/VSCodium/User" "$HOME/.config/Antigravity IDE/User" "$HOME/.local/bin"

if [ -f "$TPL/btop.conf" ] && [ ! -e "$HOME/.config/btop/btop.conf" ]; then
    cp "$TPL/btop.conf" "$HOME/.config/btop/btop.conf"
fi
if [ -f "$TPL/fastfetch/config.jsonc" ] && [ ! -e "$HOME/.config/fastfetch/config.jsonc" ]; then
    mkdir -p "$HOME/.config/fastfetch"
    cp "$TPL/fastfetch/config.jsonc" "$HOME/.config/fastfetch/config.jsonc"
fi
if [ -f "$TPL/zshrc" ] && [ ! -e "$HOME/.zshrc" ]; then
    cp "$TPL/zshrc" "$HOME/.zshrc"
fi
mkdir -p "$HOME/.config/underterm"
if [ ! -e "$HOME/.config/underterm/config" ] && [ -f /etc/underterm/config ]; then
    cp /etc/underterm/config "$HOME/.config/underterm/config"
    [ -x "$HOME/.nix-profile/bin/zsh" ] && printf 'shell = %s\n' "$HOME/.nix-profile/bin/zsh" >> "$HOME/.config/underterm/config"
fi
if [ -f "$TPL/vscodium-settings.json" ] && [ ! -e "$HOME/.config/VSCodium/User/settings.json" ]; then
    cp "$TPL/vscodium-settings.json" "$HOME/.config/VSCodium/User/settings.json"
fi
if [ ! -e "$HOME/.config/Antigravity IDE/User/settings.json" ]; then
    printf '{\n    "window.zoomLevel": 1\n}\n' > "$HOME/.config/Antigravity IDE/User/settings.json"
fi

# Default customizable Qt6 theme (qt6ct) and PCManFM-Qt settings.
mkdir -p "$HOME/.config/qt6ct/colors" "$HOME/.config/qt6ct/qss" "$HOME/.config/pcmanfm-qt/default"
if [ -f "$TPL/qt6ct/qt6ct.conf" ] && [ ! -e "$HOME/.config/qt6ct/qt6ct.conf" ]; then
    sed "s|@HOME@|$HOME|g" "$TPL/qt6ct/qt6ct.conf" > "$HOME/.config/qt6ct/qt6ct.conf"
fi
if [ -f "$TPL/qt6ct/colors/fioren.conf" ] && [ ! -e "$HOME/.config/qt6ct/colors/fioren.conf" ]; then
    cp "$TPL/qt6ct/colors/fioren.conf" "$HOME/.config/qt6ct/colors/fioren.conf"
fi
if [ -f "$TPL/qt6ct/qss/fioren-custom.qss" ] && [ ! -e "$HOME/.config/qt6ct/qss/fioren-custom.qss" ]; then
    cp "$TPL/qt6ct/qss/fioren-custom.qss" "$HOME/.config/qt6ct/qss/fioren-custom.qss"
fi
if [ -f "$TPL/pcmanfm-qt/default/settings.conf" ] && [ ! -e "$HOME/.config/pcmanfm-qt/default/settings.conf" ]; then
    cp "$TPL/pcmanfm-qt/default/settings.conf" "$HOME/.config/pcmanfm-qt/default/settings.conf"
fi

mkdir -p "$HOME/.local/share/applications"
for app in codium antigravity-ide; do
    if [ -x "$HOME/.nix-profile/bin/$app" ]; then
        cat > "$HOME/.local/bin/$app" <<EOF
#!/bin/sh
unset ELECTRON_RUN_AS_NODE ELECTRON_NO_ATTACH_CONSOLE VSCODE_IPC_HOOK_CLI
export NIXOS_OZONE_WL=1
export ELECTRON_OZONE_PLATFORM_HINT=auto
NIX_P="\$HOME/.nix-profile"
if [ -d "\$NIX_P/lib/dri" ]; then
    export LIBGL_DRIVERS_PATH="\$NIX_P/lib/dri"
    export LIBVA_DRIVERS_PATH="\$NIX_P/lib/dri"
    export LIBVA_DRIVER_NAME="\${LIBVA_DRIVER_NAME:-radeonsi}"
fi
[ -d "\$NIX_P/lib/gbm" ] && export GBM_BACKENDS_PATH="\$NIX_P/lib/gbm"
[ -d "\$NIX_P/share/glvnd/egl_vendor.d" ] && export __EGL_VENDOR_LIBRARY_DIRS="\$NIX_P/share/glvnd/egl_vendor.d"
[ -r "\$NIX_P/share/vulkan/icd.d/radeon_icd.x86_64.json" ] && export VK_ICD_FILENAMES="\$NIX_P/share/vulkan/icd.d/radeon_icd.x86_64.json"
SANDBOX_FLAG=""
[ -e /proc/self/ns/user ] || SANDBOX_FLAG="--no-sandbox"
exec "\$NIX_P/bin/$app" --ozone-platform-hint=auto --enable-gpu-rasterization --enable-webgl \$SANDBOX_FLAG "\$@"
EOF
        chmod 755 "$HOME/.local/bin/$app"
        if [ -f "$HOME/.nix-profile/share/applications/$app.desktop" ]; then
            sed "s|^Exec=$app|Exec=$HOME/.local/bin/$app|g" \
                "$HOME/.nix-profile/share/applications/$app.desktop" \
                > "$HOME/.local/share/applications/$app.desktop"
        fi
        if [ "$app" = "codium" ] && [ -f "$HOME/.nix-profile/share/applications/codium-url-handler.desktop" ]; then
            sed "s|^Exec=codium|Exec=$HOME/.local/bin/codium|g" \
                "$HOME/.nix-profile/share/applications/codium-url-handler.desktop" \
                > "$HOME/.local/share/applications/codium-url-handler.desktop"
        fi
    fi
done
if [ -x "$HOME/.nix-profile/bin/firefox" ]; then
    cat > "$HOME/.local/bin/firefox" <<'EOF'
#!/bin/sh
export MOZ_ENABLE_WAYLAND=1
NIX_P="$HOME/.nix-profile"
if [ -d "$NIX_P/lib/dri" ]; then
    export LIBGL_DRIVERS_PATH="$NIX_P/lib/dri"
    export LIBVA_DRIVERS_PATH="$NIX_P/lib/dri"
    export LIBVA_DRIVER_NAME="${LIBVA_DRIVER_NAME:-radeonsi}"
fi
[ -d "$NIX_P/lib/gbm" ] && export GBM_BACKENDS_PATH="$NIX_P/lib/gbm"
[ -d "$NIX_P/share/glvnd/egl_vendor.d" ] && export __EGL_VENDOR_LIBRARY_DIRS="$NIX_P/share/glvnd/egl_vendor.d"
[ -r "$NIX_P/share/vulkan/icd.d/radeon_icd.x86_64.json" ] && export VK_ICD_FILENAMES="$NIX_P/share/vulkan/icd.d/radeon_icd.x86_64.json"
exec "$NIX_P/bin/firefox" "$@"
EOF
    chmod 755 "$HOME/.local/bin/firefox"
    if [ -f "$HOME/.nix-profile/share/applications/firefox.desktop" ]; then
        sed "s|^Exec=firefox|Exec=$HOME/.local/bin/firefox|g" \
            "$HOME/.nix-profile/share/applications/firefox.desktop" \
            > "$HOME/.local/share/applications/firefox.desktop"
    fi
    # Remove raw Firefox userapp override if it bypasses the Wayland wrapper.
    for ua in "$HOME/.local/share/applications"/userapp-Firefox-*.desktop; do
        [ -f "$ua" ] || continue
        if grep -q "\.nix-profile/bin/firefox" "$ua" 2>/dev/null; then
            rm -f "$ua"
        fi
    done
fi

# Register default browser & OAuth URL scheme handlers so both App->Browser and
# Browser->App OAuth callbacks work reliably even without update-desktop-database.
mkdir -p "$HOME/.config"
if command -v gio >/dev/null 2>&1; then
    if [ -f "$HOME/.local/share/applications/firefox.desktop" ]; then
        for mime in x-scheme-handler/http x-scheme-handler/https text/html application/xhtml+xml; do
            gio mime "$mime" firefox.desktop >/dev/null 2>&1 || true
        done
    fi
    if [ -f "$HOME/.local/share/applications/antigravity-hub.desktop" ]; then
        gio mime x-scheme-handler/antigravity antigravity-hub.desktop >/dev/null 2>&1 || true
    fi
    if [ -f "$HOME/.local/share/applications/codium-url-handler.desktop" ]; then
        gio mime x-scheme-handler/vscodium codium-url-handler.desktop >/dev/null 2>&1 || true
    fi
fi

# Wrap Qt6 apps (pcmanfm-qt, qt6ct, kdialog) so they run native Wayland and load qt6ct plugins + Papirus icons.
for qapp in pcmanfm-qt qt6ct kdialog; do
    if [ -x "$HOME/.nix-profile/bin/$qapp" ]; then
        cat > "$HOME/.local/bin/$qapp" <<EOF
#!/bin/sh
export QT_QPA_PLATFORM="\${QT_QPA_PLATFORM:-wayland}"
export QT_QPA_PLATFORMTHEME="\${QT_QPA_PLATFORMTHEME:-qt6ct}"
NIX_P="\$HOME/.nix-profile"
if [ -x "\$NIX_P/bin/qt6ct" ]; then
    QT6CT_BIN="\$(readlink -f "\$NIX_P/bin/qt6ct" 2>/dev/null || printf '%s' "\$NIX_P/bin/qt6ct")"
    QT6CT_PLUG="\$(dirname "\$(dirname "\$QT6CT_BIN")")/lib/qt-6/plugins"
    if [ -d "\$QT6CT_PLUG" ]; then
        export QT_PLUGIN_PATH="\$QT6CT_PLUG\${QT_PLUGIN_PATH:+:\$QT_PLUGIN_PATH}"
    fi
fi
if [ -d "\$NIX_P/share" ]; then
    case ":\${XDG_DATA_DIRS:-/usr/local/share:/usr/share}:" in
        *":\$NIX_P/share:"*) ;;
        *) export XDG_DATA_DIRS="\$NIX_P/share:\${XDG_DATA_DIRS:-/usr/local/share:/usr/share}" ;;
    esac
fi
exec "\$NIX_P/bin/$qapp" "\$@"
EOF
        chmod 755 "$HOME/.local/bin/$qapp"
        if [ "$qapp" != "kdialog" ] && [ -f "$HOME/.nix-profile/share/applications/$qapp.desktop" ]; then
            sed "s|^Exec=$qapp|Exec=$HOME/.local/bin/$qapp|g" \
                "$HOME/.nix-profile/share/applications/$qapp.desktop" \
                > "$HOME/.local/share/applications/$qapp.desktop"
        fi
    fi
done
if command -v gio >/dev/null 2>&1 && [ -f "$HOME/.local/share/applications/pcmanfm-qt.desktop" ]; then
    gio mime inode/directory pcmanfm-qt.desktop >/dev/null 2>&1 || true
fi

mkdir -p "$HOME/.config/glib-2.0/settings"
if [ ! -e "$HOME/.config/glib-2.0/settings/keyfile" ]; then
    cat > "$HOME/.config/glib-2.0/settings/keyfile" <<'EOF'
[org/gnome/desktop/interface]
color-scheme='prefer-dark'
gtk-theme='Adwaita-dark'
EOF
fi

echo "Done."
