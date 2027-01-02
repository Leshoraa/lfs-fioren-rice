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
    PKGS="$PKGS nixpkgs#mesa nixpkgs#kdePackages.falkon nixpkgs#vscodium nixpkgs#antigravity-ide nixpkgs#lxqt.pcmanfm-qt nixpkgs#qt6Packages.qt6ct nixpkgs#papirus-icon-theme nixpkgs#kdePackages.kdialog"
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

# Fioren flat borderless Falkon theme (tracks qt6ct wallpaper palette live) + default Google profile.
mkdir -p "$HOME/.config/falkon/themes/fioren/images" "$HOME/.config/falkon/profiles/default/adblock"
chmod 700 "$HOME/.config/falkon/profiles/default" 2>/dev/null || true
if [ -d "$TPL/falkon/themes/fioren" ]; then
    cp -f "$TPL/falkon/themes/fioren/metadata.desktop" "$HOME/.config/falkon/themes/fioren/metadata.desktop"
    cp -f "$TPL/falkon/themes/fioren/main.css" "$HOME/.config/falkon/themes/fioren/main.css"
    cp -f "$TPL/falkon/themes/fioren/images/"*.svg "$HOME/.config/falkon/themes/fioren/images/"
fi
if [ -f "$TPL/falkon/profiles/default/settings.ini" ] && [ ! -e "$HOME/.config/falkon/profiles/default/settings.ini" ]; then
    sed "s|@HOME@|$HOME|g" "$TPL/falkon/profiles/default/settings.ini" > "$HOME/.config/falkon/profiles/default/settings.ini"
    chmod 600 "$HOME/.config/falkon/profiles/default/settings.ini" 2>/dev/null || true
fi
# Ensure YouTube timedtext/session endpoints stay unblocked (stops qoe retry storm & missing CC).
_fk_custom="$HOME/.config/falkon/profiles/default/adblock/customlist.txt"
if [ ! -f "$_fk_custom" ]; then
    printf 'Title: Custom Rules\nUrl: \n[Adblock Plus 1.1.1]\n' > "$_fk_custom"
fi
for _rule in '@@||youtube.com/api/timedtext^' '@@||youtube.com/api/stats/qoe^' '@@||youtube.com/ptracking^'; do
    grep -Fqx "$_rule" "$_fk_custom" 2>/dev/null || printf '%s\n' "$_rule" >> "$_fk_custom"
done
unset _fk_custom _rule
# Bootstrap extra EasyList-family AdBlock subscriptions (non-fatal if offline).
if command -v curl >/dev/null 2>&1; then
    _fk_ab="$HOME/.config/falkon/profiles/default/adblock"
    for _spec in \
        "easyprivacy.txt|EasyPrivacy|https://easylist-downloads.adblockplus.org/easyprivacy.txt" \
        "fanboy-annoyance.txt|Fanboy's Annoyance List|https://easylist-downloads.adblockplus.org/fanboy-annoyance.txt" \
        "pgl-yoyo.txt|Peter Lowe's Ad and Tracking Servers|https://pgl.yoyo.org/adservers/serverlist.php?hostformat=adblockplus&showintro=1&mimetype=plaintext" \
        "abpindo.txt|ABPindo|https://raw.githubusercontent.com/ABPindo/indonesianadblockrules/master/subscriptions/abpindo.txt"; do
        _fn="${_spec%%|*}"; _rest="${_spec#*|}"; _title="${_rest%%|*}"; _url="${_rest#*|}"
        [ -s "$_fk_ab/$_fn" ] && continue
        _tmp="$(mktemp "$_fk_ab/.tmp.XXXXXX" 2>/dev/null || true)"
        [ -n "$_tmp" ] || continue
        if curl -fsSL --max-time 25 --proto '=https' "$_url" -o "$_tmp" && head -n 10 "$_tmp" | grep -qiE '^\[Adblock'; then
            { printf 'Title: %s\nUrl: %s\n' "$_title" "$_url"; cat "$_tmp"; } > "$_fk_ab/$_fn"
            chmod 644 "$_fk_ab/$_fn"
        fi
        rm -f "$_tmp"
    done
    unset _fk_ab _spec _fn _rest _title _url _tmp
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
fi
[ -d "\$NIX_P/lib/gbm" ] && export GBM_BACKENDS_PATH="\$NIX_P/lib/gbm"
[ -d "\$NIX_P/share/glvnd/egl_vendor.d" ] && export __EGL_VENDOR_LIBRARY_DIRS="\$NIX_P/share/glvnd/egl_vendor.d"
_gpu_va="" _gpu_vk=""
for _v in /sys/class/drm/card*/device/vendor; do
    [ -r "\$_v" ] || continue
    case "\$(cat "\$_v" 2>/dev/null)" in
        0x1002|0x1002*) _gpu_va="radeonsi"; _gpu_vk="radeon_icd.x86_64.json"; break ;;
        0x8086|0x8086*) _gpu_va="iHD"; _gpu_vk="intel_icd.x86_64.json"; break ;;
    esac
done
[ -n "\$_gpu_va" ] && export LIBVA_DRIVER_NAME="\${LIBVA_DRIVER_NAME:-\$_gpu_va}"
if [ -z "\${VK_ICD_FILENAMES:-}" ] && [ -n "\$_gpu_vk" ] && [ -r "\$NIX_P/share/vulkan/icd.d/\$_gpu_vk" ]; then
    export VK_ICD_FILENAMES="\$NIX_P/share/vulkan/icd.d/\$_gpu_vk"
fi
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
# Build optional Fioren auto-hide header helper for Falkon (pure Qt6, 0% idle CPU).
AUTOHIDE_SRC=""
for cand in /usr/src/fioren-falkon-autohide "$(cd "$(dirname "$0")" && pwd)/falkon-autohide"; do
    if [ -f "$cand/Makefile" ] && [ -f "$cand/fioren-falkon-autohide.cpp" ]; then
        AUTOHIDE_SRC="$cand"
        break
    fi
done
if [ -n "$AUTOHIDE_SRC" ] && [ -x "$HOME/.nix-profile/bin/falkon" ] && command -v g++ >/dev/null 2>&1 && command -v make >/dev/null 2>&1; then
    make -C "$AUTOHIDE_SRC" install >/dev/null 2>&1 || echo "WARN: fioren-falkon-autohide build skipped"
fi

if [ -x "$HOME/.nix-profile/bin/falkon" ]; then
    cat > "$HOME/.local/bin/falkon" <<'EOF'
#!/bin/sh
export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-wayland}"
export QT_QPA_PLATFORMTHEME="${QT_QPA_PLATFORMTHEME:-qt6ct}"
export QT_AUTO_SCREEN_SCALE_FACTOR="${QT_AUTO_SCREEN_SCALE_FACTOR:-0}"
export QT_SCALE_FACTOR="${QT_SCALE_FACTOR:-1.2}"
NIX_P="$HOME/.nix-profile"
if [ -x "$NIX_P/bin/qt6ct" ]; then
    QT6CT_BIN="$(readlink -f "$NIX_P/bin/qt6ct" 2>/dev/null || printf '%s' "$NIX_P/bin/qt6ct")"
    QT6CT_PLUG="$(dirname "$(dirname "$QT6CT_BIN")")/lib/qt-6/plugins"
    if [ -d "$QT6CT_PLUG" ]; then
        export QT_PLUGIN_PATH="$QT6CT_PLUG${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
    fi
fi
if [ -d "$NIX_P/lib/dri" ]; then
    export LIBGL_DRIVERS_PATH="$NIX_P/lib/dri"
    export LIBVA_DRIVERS_PATH="$NIX_P/lib/dri"
fi
[ -d "$NIX_P/lib/gbm" ] && export GBM_BACKENDS_PATH="$NIX_P/lib/gbm"
[ -d "$NIX_P/share/glvnd/egl_vendor.d" ] && export __EGL_VENDOR_LIBRARY_DIRS="$NIX_P/share/glvnd/egl_vendor.d"
_gpu_va="" _gpu_vk=""
for _v in /sys/class/drm/card*/device/vendor; do
    [ -r "$_v" ] || continue
    case "$(cat "$_v" 2>/dev/null)" in
        0x1002|0x1002*) _gpu_va="radeonsi"; _gpu_vk="radeon_icd.x86_64.json"; break ;;
        0x8086|0x8086*) _gpu_va="iHD"; _gpu_vk="intel_icd.x86_64.json"; break ;;
    esac
done
[ -n "$_gpu_va" ] && export LIBVA_DRIVER_NAME="${LIBVA_DRIVER_NAME:-$_gpu_va}"
if [ -z "${VK_ICD_FILENAMES:-}" ] && [ -n "$_gpu_vk" ] && [ -r "$NIX_P/share/vulkan/icd.d/$_gpu_vk" ]; then
    export VK_ICD_FILENAMES="$NIX_P/share/vulkan/icd.d/$_gpu_vk"
fi
if [ -d "$NIX_P/share" ]; then
    case ":${XDG_DATA_DIRS:-/usr/local/share:/usr/share}:" in
        *":$NIX_P/share:"*) ;;
        *) export XDG_DATA_DIRS="$NIX_P/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}" ;;
    esac
fi
if [ -z "${QTWEBENGINE_CHROMIUM_FLAGS:-}" ]; then
    export QTWEBENGINE_CHROMIUM_FLAGS="--lang=en-US --disable-blink-features=AutomationControlled --renderer-process-limit=3 --js-flags=--max-old-space-size=512 --disable-background-networking --disable-component-update --disable-default-apps --disable-sync --enable-gpu-rasterization --enable-zero-copy --ignore-gpu-blocklist --enable-features=AcceleratedVideoDecodeLinuxGL,AcceleratedVideoDecodeLinuxZeroCopyGL,VaapiIgnoreDriverChecks"
fi
# Avoid Chromium reporting en-POSIX (triggers Google anti-bot CAPTCHAs) when system LANG=C.UTF-8.
case "${LANG:-}" in
    ""|C|C.*|POSIX)
        export LANG="en_US.UTF-8"
        export LC_MESSAGES="en_US.UTF-8"
        ;;
esac
AUTOHIDE_SO="$HOME/.local/lib/fioren/fioren-falkon-autohide.so"
if [ -r "$AUTOHIDE_SO" ]; then
    LD_PRELOAD="$AUTOHIDE_SO${LD_PRELOAD:+:$LD_PRELOAD}" exec "$NIX_P/bin/falkon" "$@"
fi
exec "$NIX_P/bin/falkon" "$@"
EOF
    chmod 755 "$HOME/.local/bin/falkon"
    if [ -f "$HOME/.nix-profile/share/applications/org.kde.falkon.desktop" ]; then
        sed "s|^Exec=falkon|Exec=$HOME/.local/bin/falkon|g" \
            "$HOME/.nix-profile/share/applications/org.kde.falkon.desktop" \
            > "$HOME/.local/share/applications/org.kde.falkon.desktop"
    fi
fi
# Register default browser & OAuth URL scheme handlers so both App->Browser and
# Browser->App OAuth callbacks work reliably even without update-desktop-database.
mkdir -p "$HOME/.config"
if command -v gio >/dev/null 2>&1; then
    if [ -f "$HOME/.local/share/applications/org.kde.falkon.desktop" ]; then
        for mime in x-scheme-handler/http x-scheme-handler/https text/html application/xhtml+xml; do
            gio mime "$mime" org.kde.falkon.desktop >/dev/null 2>&1 || true
        done
    fi
    if [ -f "$HOME/.local/share/applications/antigravity-hub.desktop" ]; then
        gio mime x-scheme-handler/antigravity antigravity-hub.desktop >/dev/null 2>&1 || true
    fi
    if [ -f "$HOME/.local/share/applications/codium-url-handler.desktop" ]; then
        gio mime x-scheme-handler/vscodium codium-url-handler.desktop >/dev/null 2>&1 || true
    fi
fi

# Build lightweight Papirus-Fioren icon overlay (155 base SVGs + relative aliases).
# fioren-bar recolors .tpl -> places/ to the active wallpaper primary color in ~2 ms.
build_papirus_fioren() {
    PAP_SRC=""
    for cand in "$HOME/.nix-profile/share/icons/Papirus" /usr/local/share/icons/Papirus /usr/share/icons/Papirus; do
        if [ -d "$cand/48x48/places" ]; then
            PAP_SRC="$(readlink -f "$cand" 2>/dev/null || printf '%s' "$cand")"
            break
        fi
    done
    [ -n "$PAP_SRC" ] || return 0

    OUT="$HOME/.local/share/icons/Papirus-Fioren"
    rm -rf "$OUT"
    mkdir -p "$OUT/.tpl"
    cat > "$OUT/index.theme" <<'THEME_EOF'
[Icon Theme]
Name=Papirus-Fioren
Comment=Fioren wallpaper-accented folder overlay over Papirus-Dark
Inherits=Papirus-Dark,breeze-dark,hicolor
Example=folder
FollowsColorScheme=true
Directories=16x16/places,22x22/places,48x48/places,22x22/apps,22x22/categories,48x48/apps,48x48/categories

[16x16/places]
Context=Places
Size=16
Type=Fixed

[22x22/places]
Context=Places
Size=22
Type=Fixed

[48x48/places]
Context=Places
Size=48
MinSize=23
MaxSize=256
Type=Scalable

[22x22/apps]
Context=Applications
Size=22
Type=Fixed

[22x22/categories]
Context=Categories
Size=22
Type=Fixed

[48x48/apps]
Context=Applications
Size=48
MinSize=23
MaxSize=256
Type=Scalable

[48x48/categories]
Context=Categories
Size=48
MinSize=23
MaxSize=256
Type=Scalable
THEME_EOF

    for sz in 16x16 22x22 48x48; do
        src_dir="$PAP_SRC/$sz/places"
        tpl_dir="$OUT/.tpl/$sz"
        dst_dir="$OUT/$sz/places"
        [ -d "$src_dir" ] || continue
        mkdir -p "$tpl_dir" "$dst_dir"
        for f in "$src_dir"/folder-grey*.svg "$src_dir"/user-grey*.svg; do
            [ -f "$f" ] && [ ! -L "$f" ] || continue
            name="${f##*/}"
            cp -f "$f" "$tpl_dir/$name"
            chmod 644 "$tpl_dir/$name"
            cp -f "$f" "$dst_dir/$name"
            chmod 644 "$dst_dir/$name"
        done
        if [ -e "$dst_dir/folder-grey.svg" ]; then
            ln -sfn folder-grey.svg "$dst_dir/folder.svg"
            for alias in inode-directory.svg gtk-directory.svg stock_folder.svg; do
                ln -sfn folder.svg "$dst_dir/$alias"
            done
        fi
        for link in "$src_dir"/*.svg; do
            [ -L "$link" ] || continue
            name="${link##*/}"
            case "$name" in
                folder-blue*|user-blue*) continue ;;
            esac
            tgt="$(readlink "$link" 2>/dev/null || true)"
            case "$tgt" in
                *-blue*)
                    gtgt="$(printf '%s' "$tgt" | sed 's/-blue/-grey/g')"
                    if [ -e "$dst_dir/$gtgt" ]; then
                        ln -sfn "$gtgt" "$dst_dir/$name"
                    fi
                    ;;
            esac
        done
        for link in "$src_dir"/*.svg; do
            [ -L "$link" ] || continue
            name="${link##*/}"
            [ -e "$dst_dir/$name" ] && continue
            tgt="$(readlink "$link" 2>/dev/null || true)"
            case "$tgt" in
                folder.svg|folder-open.svg|user-home.svg|user-home-open.svg|user-desktop.svg|folder-download.svg|folder-documents.svg|folder-pictures.svg|folder-music.svg|folder-video.svg|folder-network.svg|folder-publicshare.svg|folder-templates.svg|folder-locked.svg)
                    if [ -e "$dst_dir/$tgt" ]; then
                        ln -sfn "$tgt" "$dst_dir/$name"
                    fi
                    ;;
            esac
        done
        if [ -e "$dst_dir/folder-grey-network.svg" ]; then
            ln -sfn folder-grey-network.svg "$dst_dir/network-workgroup.svg"
        fi
        if [ "$sz" != "16x16" ] && [ -e "$dst_dir/folder-grey-applications.svg" ]; then
            for cat in apps categories; do
                mkdir -p "$OUT/$sz/$cat"
                ln -sfn ../places/folder-grey-applications.svg "$OUT/$sz/$cat/system-software-install.svg"
            done
        fi
    done
}
build_papirus_fioren

# Wrap Qt6 apps (pcmanfm-qt, qt6ct, kdialog) so they run native Wayland at Fioren 1.2x scale with qt6ct + Papirus-Fioren.
for qapp in pcmanfm-qt qt6ct kdialog; do
    if [ -x "$HOME/.nix-profile/bin/$qapp" ]; then
        cat > "$HOME/.local/bin/$qapp" <<EOF
#!/bin/sh
export QT_QPA_PLATFORM="\${QT_QPA_PLATFORM:-wayland}"
export QT_QPA_PLATFORMTHEME="\${QT_QPA_PLATFORMTHEME:-qt6ct}"
export QT_AUTO_SCREEN_SCALE_FACTOR="\${QT_AUTO_SCREEN_SCALE_FACTOR:-0}"
export QT_SCALE_FACTOR="\${QT_SCALE_FACTOR:-1.2}"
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

# Install lightweight ffmpeg-backed video thumbnailer for PCManFM-Qt / libfm-qt.
mkdir -p "$HOME/.local/bin" "$HOME/.local/share/thumbnailers"
cat > "$HOME/.local/bin/fioren-videothumb" <<'EOF'
#!/bin/sh
# Generate a PNG video thumbnail for FreeDesktop thumbnailers (libfm-qt / PCManFM-Qt).
# Usage: fioren-videothumb <input> <output> [max_size]
set -eu

[ "$#" -ge 2 ] || exit 1
IN="$1"
OUT="$2"
SZ="${3:-256}"
case "$SZ" in
    ''|*[!0-9]*) SZ=256 ;;
esac
[ "$SZ" -ge 32 ] || SZ=32
[ "$SZ" -le 512 ] || SZ=512

FFMPEG="$(command -v ffmpeg 2>/dev/null || true)"
if [ -z "$FFMPEG" ] && [ -x "${HOME:-}/.nix-profile/bin/ffmpeg" ]; then
    FFMPEG="$HOME/.nix-profile/bin/ffmpeg"
fi
[ -n "$FFMPEG" ] || exit 1

if "$FFMPEG" -nostdin -v error -y -threads 1 -noaccurate_seek -ss 1 \
        -i "$IN" -map 0:v:0 -an -sn -dn -frames:v 1 \
        -vf "scale='min($SZ,iw)':-2" -c:v png -f image2 "$OUT" 2>/dev/null \
        && [ -s "$OUT" ]; then
    exit 0
fi
exec "$FFMPEG" -nostdin -v error -y -threads 1 \
    -i "$IN" -map 0:v:0 -an -sn -dn -frames:v 1 \
    -vf "scale='min($SZ,iw)':-2" -c:v png -f image2 "$OUT"
EOF
chmod 755 "$HOME/.local/bin/fioren-videothumb"
cat > "$HOME/.local/share/thumbnailers/fioren-video.thumbnailer" <<EOF
[Thumbnailer Entry]
TryExec=$HOME/.local/bin/fioren-videothumb
Exec=$HOME/.local/bin/fioren-videothumb %i %o %s
MimeType=video/mp4;video/x-matroska;video/webm;video/quicktime;video/x-msvideo;video/x-ms-wmv;video/x-flv;video/mpeg;video/mp2t;video/3gpp;video/ogg;video/x-ogm+ogg;video/x-m4v;
EOF

mkdir -p "$HOME/.config/glib-2.0/settings"
if [ ! -e "$HOME/.config/glib-2.0/settings/keyfile" ]; then
    cat > "$HOME/.config/glib-2.0/settings/keyfile" <<'EOF'
[org/gnome/desktop/interface]
color-scheme='prefer-dark'
gtk-theme='Adwaita-dark'
EOF
fi

echo "Done."
