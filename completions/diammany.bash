# Bash completion for diammany (Diammany — AI for any computer).
#
# Install (system):  /usr/share/bash-completion/completions/diammany
# Install (just you): ~/.local/share/bash-completion/completions/diammany
# Or generate it:     diammany completions bash > ~/.local/share/bash-completion/completions/diammany
#
# Model ids below mirror shell/src/catalog.rs. Keep them in sync when the
# catalog grows. (Downloaded-model completion would need a live query;
# static catalog ids are the honest, offline-safe choice.)

_diammany() {
    local cur prev words cword
    _init_completion -n : 2>/dev/null || {
        cur="${COMP_WORDS[COMP_CWORD]}"
        prev="${COMP_WORDS[COMP_CWORD-1]}"
        words=("${COMP_WORDS[@]}")
        cword=$COMP_CWORD
    }

    local commands="doctor models pull list chat run serve bench rm config version completions help"
    local models="smollm2-135m smollm2-135m-q8 smollm2-360m qwen2.5-0.5b"
    local shells="bash zsh fish powershell"

    # First argument: a command (or a global flag).
    if [[ $cword -eq 1 ]]; then
        if [[ $cur == -* ]]; then
            COMPREPLY=( $(compgen -W "--help --version -h -V" -- "$cur") )
        else
            COMPREPLY=( $(compgen -W "$commands" -- "$cur") )
        fi
        return 0
    fi

    local cmd="${words[1]}"

    # Options that take a value: complete nothing (free-form number/text),
    # except --model/-m which takes a model id or a .gguf file.
    case "$prev" in
        --threads|--ctx|-n|--max-tokens|--temp|--temperature|--port|--host)
            return 0
            ;;
        -m|--model)
            COMPREPLY=( $(compgen -W "$models" -- "$cur") )
            # Also allow completing a local .gguf path. Read line by
            # line so paths containing spaces survive.
            local _f
            while IFS= read -r _f; do
                COMPREPLY+=( "$_f" )
            done < <(compgen -f -X '!*.gguf' -- "$cur")
            return 0
            ;;
    esac

    case "$cmd" in
        doctor|models)
            # Only --json is implemented here; --help is not a
            # per-command flag (use: diammany help doctor).
            COMPREPLY=( $(compgen -W "--json" -- "$cur") )
            ;;
        pull)
            if [[ $cword -eq 2 && $cur != -* ]]; then
                COMPREPLY=( $(compgen -W "$models" -- "$cur") )
            fi
            ;;
        rm|remove)
            if [[ $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--yes -y" -- "$cur") )
            elif [[ $cword -eq 2 ]]; then
                COMPREPLY=( $(compgen -W "$models" -- "$cur") )
            fi
            ;;
        chat|bench)
            if [[ $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--threads --ctx -n --max-tokens --temp --temperature" -- "$cur") )
            elif [[ $cword -eq 2 ]]; then
                COMPREPLY=( $(compgen -W "$models" -- "$cur") )
            fi
            ;;
        run)
            if [[ $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--threads --ctx -n --max-tokens --temp --temperature" -- "$cur") )
            elif [[ $cword -eq 2 ]]; then
                COMPREPLY=( $(compgen -W "$models" -- "$cur") )
            fi
            # Later words are the question itself: no completion.
            ;;
        serve)
            if [[ $cur == -* ]]; then
                COMPREPLY=( $(compgen -W "--port --host --ctx --threads -m --model --demo --help" -- "$cur") )
            elif [[ $cword -eq 2 ]]; then
                COMPREPLY=( $(compgen -W "$models" -- "$cur") )
            fi
            ;;
        config)
            if [[ $cword -eq 2 ]]; then
                COMPREPLY=( $(compgen -W "init" -- "$cur") )
            fi
            ;;
        completions)
            if [[ $cword -eq 2 ]]; then
                COMPREPLY=( $(compgen -W "$shells" -- "$cur") )
            fi
            ;;
        help)
            COMPREPLY=( $(compgen -W "$commands" -- "$cur") )
            ;;
        list|ls|version)
            # No options implemented for these commands.
            COMPREPLY=()
            ;;
        *)
            COMPREPLY=( $(compgen -W "$commands" -- "$cur") )
            ;;
    esac
    return 0
}

complete -F _diammany diammany
# The "engine" alias is the same program.
complete -F _diammany engine
