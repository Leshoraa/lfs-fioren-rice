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

PKGS="nixpkgs#pipewire nixpkgs#wireplumber nixpkgs#grim nixpkgs#slurp nixpkgs#wl-clipboard nixpkgs#git nixpkgs#gh nixpkgs#btop"
if [ "$CORE_ONLY" -eq 0 ]; then
    PKGS="$PKGS nixpkgs#firefox nixpkgs#vscodium nixpkgs#antigravity-ide"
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
if [ -f "$TPL/vscodium-settings.json" ] && [ ! -e "$HOME/.config/VSCodium/User/settings.json" ]; then
    cp "$TPL/vscodium-settings.json" "$HOME/.config/VSCodium/User/settings.json"
fi
if [ ! -e "$HOME/.config/Antigravity IDE/User/settings.json" ]; then
    printf '{\n    "window.zoomLevel": 1\n}\n' > "$HOME/.config/Antigravity IDE/User/settings.json"
fi

for app in codium antigravity-ide; do
    if [ -x "$HOME/.nix-profile/bin/$app" ] && [ ! -e "$HOME/.local/bin/$app" ]; then
        cat > "$HOME/.local/bin/$app" <<EOF
#!/bin/sh
unset ELECTRON_RUN_AS_NODE ELECTRON_NO_ATTACH_CONSOLE VSCODE_IPC_HOOK_CLI
export NIXOS_OZONE_WL=1
export ELECTRON_OZONE_PLATFORM_HINT=auto
SANDBOX_FLAG=""
[ -e /proc/self/ns/user ] || SANDBOX_FLAG="--no-sandbox"
exec "\$HOME/.nix-profile/bin/$app" --ozone-platform-hint=auto \$SANDBOX_FLAG "\$@"
EOF
        chmod 755 "$HOME/.local/bin/$app"
    fi
done

mkdir -p "$HOME/.config/glib-2.0/settings"
if [ ! -e "$HOME/.config/glib-2.0/settings/keyfile" ]; then
    cat > "$HOME/.config/glib-2.0/settings/keyfile" <<'EOF'
[org/gnome/desktop/interface]
color-scheme='prefer-dark'
gtk-theme='Adwaita-dark'
EOF
fi

echo "Done."
