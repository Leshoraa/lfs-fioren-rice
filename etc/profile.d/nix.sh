export NIX_CONF_DIR=/etc/nix
export NIX_SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
export SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt

if [ -r "$HOME/.nix-profile/etc/profile.d/nix.sh" ]; then
    . "$HOME/.nix-profile/etc/profile.d/nix.sh"
elif [ -d "$HOME/.nix-profile/bin" ]; then
    case ":$PATH:" in
        *":$HOME/.nix-profile/bin:"*) ;;
        *) export PATH="$HOME/.nix-profile/bin:$PATH" ;;
    esac
fi

if [ -d "$HOME/.nix-profile/share" ]; then
    case ":${XDG_DATA_DIRS:-/usr/local/share:/usr/share}:" in
        *":$HOME/.nix-profile/share:"*) ;;
        *) export XDG_DATA_DIRS="$HOME/.nix-profile/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}" ;;
    esac
fi

if [ -d "$HOME/.nix-profile/share/terminfo" ]; then
    case ":${TERMINFO_DIRS:-/usr/share/terminfo}:" in
        *":$HOME/.nix-profile/share/terminfo:"*) ;;
        *) export TERMINFO_DIRS="$HOME/.nix-profile/share/terminfo:${TERMINFO_DIRS:-/usr/share/terminfo}" ;;
    esac
fi
