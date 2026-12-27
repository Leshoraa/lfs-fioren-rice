# System-wide Starship prompt (zero dotfiles under /home).
export STARSHIP_CONFIG=/etc/starship.toml

case "$-" in
    *i*)
        if [ -z "${_FIOREN_STARSHIP_INIT:-}" ] &&
           [ "${TERM:-}" != "linux" ] &&
           command -v starship >/dev/null 2>&1; then
            _FIOREN_STARSHIP_INIT=1
            if [ -n "${ZSH_VERSION:-}" ]; then
                export ZLE_RPROMPT_INDENT=0
                _STARSHIP_BIN="$(command -v starship)"
                eval "$(starship init zsh)"
                eval '
                    _STARSHIP_DEFAULT_PROMPT="$PROMPT"
                    _STARSHIP_DEFAULT_RPROMPT="$RPROMPT"
                    _starship_transient_finish() {
                        PROMPT="$("$_STARSHIP_BIN" prompt --profile=transient --terminal-width="$COLUMNS" --keymap="${KEYMAP:-}" --status="${STARSHIP_CMD_STATUS:-}" --pipestatus="${STARSHIP_PIPE_STATUS[*]:-}" --cmd-duration="${STARSHIP_DURATION:-}" --jobs="$STARSHIP_JOBS_COUNT")"
                        RPROMPT=""
                        zle .reset-prompt
                    }
                    _starship_transient_precmd() {
                        PROMPT="$_STARSHIP_DEFAULT_PROMPT"
                        RPROMPT="$_STARSHIP_DEFAULT_RPROMPT"
                    }
                    autoload -Uz add-zsh-hook add-zle-hook-widget
                    add-zsh-hook precmd _starship_transient_precmd
                    add-zle-hook-widget zle-line-finish _starship_transient_finish
                '
            elif [ -n "${BASH_VERSION:-}" ]; then
                eval "$(starship init bash)"
            fi
        fi
        ;;
esac
