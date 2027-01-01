# Fish completion for diammany (Diammany — AI for any computer).
#
# Install (system):  /usr/share/fish/vendor_completions.d/diammany.fish
# Install (just you): ~/.config/fish/completions/diammany.fish
# Or generate it:     diammany completions fish > ~/.config/fish/completions/diammany.fish
#
# Model ids mirror shell/src/catalog.rs; keep them in sync.
# Commands mirror shell/src/main.rs dispatch; scripts/check-completions.sh
# verifies all completion files + the man page against it.

set -l diammany_commands doctor models pull list chat run serve bench rm config version completions help
set -l diammany_models smollm2-135m smollm2-135m-q8 smollm2-360m qwen2.5-0.5b

# The "engine" alias is the same program: register everything for both.
for prog in diammany engine
    # No file completion by default; commands and model ids are what matters.
    complete -c $prog -f

    # Global flags (before any command).
    complete -c $prog -n '__fish_use_subcommand' -s h -l help -d 'Show help'
    complete -c $prog -n '__fish_use_subcommand' -s V -l version -d 'Show version'

    # Commands.
    complete -c $prog -n '__fish_use_subcommand' -a doctor -d 'Check this computer (RAM, CPU, disk)'
    complete -c $prog -n '__fish_use_subcommand' -a models -d 'Model catalog + approx speed here'
    complete -c $prog -n '__fish_use_subcommand' -a pull -d 'Download a model'
    complete -c $prog -n '__fish_use_subcommand' -a list -d 'Models already on this computer'
    complete -c $prog -n '__fish_use_subcommand' -a chat -d 'Talk to a model in the terminal'
    complete -c $prog -n '__fish_use_subcommand' -a run -d 'Ask one question, get one answer'
    complete -c $prog -n '__fish_use_subcommand' -a serve -d 'API server + link for Python/apps'
    complete -c $prog -n '__fish_use_subcommand' -a bench -d 'Measure real speed vs prediction'
    complete -c $prog -n '__fish_use_subcommand' -a rm -d 'Delete a downloaded model'
    complete -c $prog -n '__fish_use_subcommand' -a config -d 'Show settings file (config init creates it)'
    complete -c $prog -n '__fish_use_subcommand' -a version -d 'Show version'
    complete -c $prog -n '__fish_use_subcommand' -a completions -d 'Print shell completion script'
    complete -c $prog -n '__fish_use_subcommand' -a help -d 'Show help for a command'

    # Model argument, only until a model is already on the line (so it
    # does not repeat during `run` question words).
    for cmd in pull chat run serve bench rm
        complete -c $prog -n "__fish_seen_subcommand_from $cmd; and not __fish_seen_subcommand_from $diammany_models" -a "$diammany_models" -d 'Model'
    end

    # config init / completions <shell> / help <command>.
    complete -c $prog -n '__fish_seen_subcommand_from config' -a init -d 'Create the settings file'
    complete -c $prog -n '__fish_seen_subcommand_from completions' -a 'bash zsh fish powershell' -d 'Shell'
    complete -c $prog -n '__fish_seen_subcommand_from help' -a "$diammany_commands" -d 'Command'

    # Per-command options (only flags the CLI actually implements;
    # --help exists globally and for serve only).
    complete -c $prog -n '__fish_seen_subcommand_from doctor models' -l json -d 'Print machine-readable JSON'
    complete -c $prog -n '__fish_seen_subcommand_from rm' -s y -l yes -d 'Delete without asking'

    for cmd in chat run bench
        complete -c $prog -n "__fish_seen_subcommand_from $cmd" -l threads -r -d 'CPU threads to use'
        complete -c $prog -n "__fish_seen_subcommand_from $cmd" -l ctx -r -d 'Context size in tokens'
        complete -c $prog -n "__fish_seen_subcommand_from $cmd" -s n -l max-tokens -r -d 'Max tokens to write'
        complete -c $prog -n "__fish_seen_subcommand_from $cmd" -l temp -l temperature -r -d 'Sampling temperature'
    end

    complete -c $prog -n '__fish_seen_subcommand_from serve' -l port -r -d 'Port to listen on'
    complete -c $prog -n '__fish_seen_subcommand_from serve' -l host -r -a '127.0.0.1 0.0.0.0' -d 'Address to bind'
    complete -c $prog -n '__fish_seen_subcommand_from serve' -l ctx -r -d 'Context size in tokens'
    complete -c $prog -n '__fish_seen_subcommand_from serve' -l threads -r -d 'CPU threads to use'
    complete -c $prog -n '__fish_seen_subcommand_from serve' -s m -l model -r -a "$diammany_models" -d 'Model id or .gguf file'
    complete -c $prog -n '__fish_seen_subcommand_from serve' -l demo -d 'Serve the tiny built-in demo model'
    complete -c $prog -n '__fish_seen_subcommand_from serve' -s h -l help -d 'Show serve help'
end
