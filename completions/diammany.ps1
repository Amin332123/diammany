# PowerShell completion for diammany (Diammany - AI for any computer).
#
# Install (just you): add this file's contents to your PowerShell profile,
# or save it somewhere and dot-source it from $PROFILE:
#     diammany completions powershell | Out-String | Invoke-Expression
#     # permanent: add that line to your profile:  notepad $PROFILE
#
# Model ids mirror shell/src/catalog.rs; keep them in sync.

Register-ArgumentCompleter -CommandName diammany, engine -Native -ScriptBlock {
    param($wordToComplete, $commandAst, $cursorPosition)

    $commands = @(
        @{ Name = 'doctor';      Tip = 'Check this computer (RAM, CPU, disk)' }
        @{ Name = 'models';      Tip = 'Model catalog + approx speed here' }
        @{ Name = 'pull';        Tip = 'Download a model' }
        @{ Name = 'list';        Tip = 'Models already on this computer' }
        @{ Name = 'chat';        Tip = 'Talk to a model in the terminal' }
        @{ Name = 'run';         Tip = 'Ask one question, get one answer' }
        @{ Name = 'serve';       Tip = 'API server + link for Python/apps' }
        @{ Name = 'bench';       Tip = 'Measure real speed vs prediction' }
        @{ Name = 'rm';          Tip = 'Delete a downloaded model' }
        @{ Name = 'config';      Tip = 'Show settings file (config init creates it)' }
        @{ Name = 'version';     Tip = 'Show version' }
        @{ Name = 'completions'; Tip = 'Print shell completion script' }
        @{ Name = 'help';        Tip = 'Show help for a command' }
    )
    $models = @('smollm2-135m', 'smollm2-135m-q8', 'smollm2-360m', 'qwen2.5-0.5b')
    $shells = @('bash', 'zsh', 'fish', 'powershell')

    # Only flags the CLI actually implements; --help exists globally
    # and for serve only (use: diammany help <command>).
    $options = @{
        'doctor' = @('--json')
        'models' = @('--json')
        'pull'   = @()
        'list'   = @()
        'chat'   = @('--threads', '--ctx', '-n', '--max-tokens', '--temp', '--temperature')
        'run'    = @('--threads', '--ctx', '-n', '--max-tokens', '--temp', '--temperature')
        'serve'  = @('--port', '--host', '--ctx', '--threads', '-m', '--model', '--demo', '--help')
        'bench'  = @('--threads', '--ctx', '-n', '--max-tokens', '--temp', '--temperature')
        'rm'     = @('--yes', '-y')
        'config' = @()
        'version' = @()
        'completions' = @()
        'help'   = @()
    }
    $modelCommands = @('pull', 'chat', 'run', 'serve', 'bench', 'rm')

    # Words already typed, without the program name itself.
    $words = @($commandAst.CommandElements | ForEach-Object { $_.ToString() })
    $typed = @()
    if ($words.Count -gt 1) { $typed = $words[1..($words.Count - 1)] }
    # If the cursor is on a fresh empty word, the last typed word is complete.
    $completingNewWord = ($wordToComplete -eq '')
    $previous = @()
    if ($completingNewWord) {
        $previous = $typed
    } elseif ($typed.Count -gt 1) {
        $previous = $typed[0..($typed.Count - 2)]
    }

    $results = @()
    $pattern = [System.Management.Automation.WildcardPattern]::Escape($wordToComplete) + '*'

    if ($previous.Count -eq 0) {
        # First argument: a command or a global flag.
        if ($wordToComplete -like '-*') {
            $results = @('--help', '--version', '-h', '-V') |
                Where-Object { $_ -like $pattern } |
                ForEach-Object {
                    [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterName', $_)
                }
        } else {
            $results = $commands |
                Where-Object { $_.Name -like $pattern } |
                ForEach-Object {
                    [System.Management.Automation.CompletionResult]::new($_.Name, $_.Name, 'ParameterValue', $_.Tip)
                }
        }
        return $results
    }

    $cmd = $previous[0]

    # An option that takes a value: offer models for --model/-m, else nothing.
    $last = $previous[$previous.Count - 1]
    if ($last -in @('-m', '--model')) {
        return $models |
            Where-Object { $_ -like $pattern } |
            ForEach-Object {
                [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', 'Model')
            }
    }
    if ($last -in @('--threads', '--ctx', '-n', '--max-tokens', '--temp', '--temperature', '--port', '--host')) {
        return @()
    }

    if ($wordToComplete -like '-*') {
        $opts = $options[$cmd]
        if ($opts) {
            return $opts |
                Where-Object { $_ -like $pattern } |
                ForEach-Object {
                    [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterName', $_)
                }
        }
        return @()
    }

    if ($cmd -eq 'config') {
        return @('init') |
            Where-Object { $_ -like $pattern } |
            ForEach-Object {
                [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', 'Create the settings file')
            }
    }
    if ($cmd -eq 'completions') {
        return $shells |
            Where-Object { $_ -like $pattern } |
            ForEach-Object {
                [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', 'Shell')
            }
    }
    if ($cmd -eq 'help') {
        return $commands |
            Where-Object { $_.Name -like $pattern } |
            ForEach-Object {
                [System.Management.Automation.CompletionResult]::new($_.Name, $_.Name, 'ParameterValue', $_.Tip)
            }
    }
    if (($modelCommands -contains $cmd) -and $previous.Count -eq 1) {
        return $models |
            Where-Object { $_ -like $pattern } |
            ForEach-Object {
                [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', 'Model')
            }
    }

    return @()
}
