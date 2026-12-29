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

# Ensure Nix-built ncurses tools can see host terminfo (e.g. underterm-256color)
for _ti in /usr/share/terminfo "$HOME/.nix-profile/share/terminfo"; do
    if [ -d "$_ti" ]; then
        case ":${TERMINFO_DIRS:-}:" in
            *":$_ti:"*) ;;
            *) export TERMINFO_DIRS="$_ti${TERMINFO_DIRS:+:$TERMINFO_DIRS}" ;;
        esac
    fi
done
unset _ti
