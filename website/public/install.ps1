# Diammany - AI for any computer. One-command installer for Windows.
#
#   irm https://diammany.vercel.app/install.ps1 | iex
#
# That is all. Installs to %LOCALAPPDATA%\Diammany\bin (no admin needed),
# adds it to your user PATH, verifies the download with SHA256.
# Downloaded models live in %LOCALAPPDATA%\Diammany\models and are
# NEVER deleted by install or uninstall.
# Uninstall:  set $env:DIAMMANY_UNINSTALL=1 first, then run the same
#             one command. Only the programs are removed; models stay.
#
# Release asset this installer requests (release CI and
# scripts/package.sh produce exactly this name):
#   diammany-<version>-windows-x64.zip   plus SHA256SUMS next to it.
# The owner mirrors the release assets to
# https://diammany.vercel.app/releases/v<version>/ (TODO: move to get.diammany.com when domain is bought) (see packaging/README.md).
#
# Everything runs inside a script block so `irm | iex` does not leak
# variables or $ErrorActionPreference into the user's session, and
# failures throw (non-zero exit) instead of silently returning.
# This file is plain ASCII on purpose: Windows PowerShell 5.1 reads
# BOM-less files as ANSI, so non-ASCII here would turn into mojibake.

& {
    $ErrorActionPreference = "Stop"

    $Version = if ($env:DIAMMANY_VERSION) { $env:DIAMMANY_VERSION } else { "0.4.1" }
    if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+$') {
        throw "Bad DIAMMANY_VERSION '$Version' (expected a version like 0.4.0)."
    }
    $Base = if ($env:DIAMMANY_RELEASE_BASE) { $env:DIAMMANY_RELEASE_BASE }
            else { "https://diammany.vercel.app/releases/v$Version" }
    $Base = $Base.TrimEnd('/')
    # https only; plain http is refused except for a localhost test server.
    $LocalHttp = $false
    if ($Base -match '^https://') {
        # ok
    } elseif ($Base -match '^http://(127\.0\.0\.1|localhost)(:[0-9]+)?(/.*)?$') {
        $LocalHttp = $true
    } else {
        throw "Refusing release base '$Base': downloads must use https."
    }

    if (-not $env:LOCALAPPDATA) { throw "LOCALAPPDATA is not set; cannot find your app folder." }
    $InstallDir = Join-Path $env:LOCALAPPDATA "Diammany"
    $BinDir = Join-Path $InstallDir "bin"
    $ModelsDir = if ($env:DIAMMANY_HOME) { Join-Path $env:DIAMMANY_HOME "models" }
                 else { Join-Path $InstallDir "models" }

    # --- user PATH editing that preserves the registry value kind ---
    # [Environment]::SetEnvironmentVariable rewrites a REG_EXPAND_SZ
    # PATH as REG_SZ, permanently expanding %VAR% entries. Edit the
    # registry value directly and keep its kind.
    function Get-UserPathEntry {
        $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey("Environment", $true)
        try {
            $raw = $key.GetValue("Path", $null,
                [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            $kind = $null
            if ($null -ne $raw) { $kind = $key.GetValueKind("Path") }
            return @{ Key = $key; Raw = $raw; Kind = $kind }
        } catch {
            $key.Close()
            throw
        }
    }
    function Set-UserPath([string]$NewPath, $Entry) {
        $kind = $Entry.Kind
        if ($null -eq $kind) {
            # New value: expandable only if it actually contains %VAR%.
            $kind = if ($NewPath -match '%[^%]+%') {
                [Microsoft.Win32.RegistryValueKind]::ExpandString
            } else {
                [Microsoft.Win32.RegistryValueKind]::String
            }
        }
        $Entry.Key.SetValue("Path", $NewPath, $kind)
    }
    function Test-PathContains([string]$PathValue, [string]$Dir) {
        if ([string]::IsNullOrEmpty($PathValue)) { return $false }
        $want = $Dir.TrimEnd('\')
        foreach ($part in ($PathValue -split ';')) {
            if ($part.TrimEnd('\') -ieq $want) { return $true }
        }
        return $false
    }
    function Add-ToUserPath([string]$Dir) {
        $entry = Get-UserPathEntry
        try {
            if (Test-PathContains $entry.Raw $Dir) { return $false }
            $new = if ([string]::IsNullOrEmpty($entry.Raw)) { $Dir }
                   else { $entry.Raw.TrimEnd(';') + ";" + $Dir }
            Set-UserPath $new $entry
            return $true
        } finally { $entry.Key.Close() }
    }
    function Remove-FromUserPath([string]$Dir) {
        $entry = Get-UserPathEntry
        try {
            if ([string]::IsNullOrEmpty($entry.Raw)) { return }
            $want = $Dir.TrimEnd('\')
            $kept = @($entry.Raw -split ';' | Where-Object {
                $_ -ne '' -and $_.TrimEnd('\') -ine $want
            })
            Set-UserPath ($kept -join ';') $entry
        } finally { $entry.Key.Close() }
    }

    Write-Host ""
    Write-Host "  Diammany - AI for any computer  v$Version"

    # --------------------------------------------------------- uninstall
    if ($env:DIAMMANY_UNINSTALL -eq "1") {
        $removed = $false
        # Remove ONLY the programs we installed. Models in
        # $InstallDir\models (and anything else of the user's) stay.
        $diammanyExe = Join-Path $BinDir "diammany.exe"
        $engineExe = Join-Path $BinDir "engine.exe"
        # engine.exe is our alias copy only if it is byte-identical to
        # diammany.exe; never delete somebody else's program.
        $engineIsOurs = $false
        if ((Test-Path $engineExe) -and (Test-Path $diammanyExe)) {
            $engineIsOurs = (Get-FileHash $engineExe -Algorithm SHA256).Hash -eq
                            (Get-FileHash $diammanyExe -Algorithm SHA256).Hash
        }
        foreach ($name in @("diammany.exe", "engine-core.exe", "demo.gguf",
                            ".diammany-install")) {
            $p = Join-Path $BinDir $name
            if (Test-Path $p) {
                Remove-Item -Force $p
                Write-Host "  Removed $p"
                $removed = $true
            }
        }
        if ($engineIsOurs) {
            Remove-Item -Force $engineExe
            Write-Host "  Removed $engineExe (alias)"
            $removed = $true
        } elseif (Test-Path $engineExe) {
            Write-Host "  Kept $engineExe (it is not our alias copy any more)."
        }
        # Docs/completions/examples folders the installer added.
        foreach ($name in @("docs", "completions", "examples", "man")) {
            $p = Join-Path $InstallDir $name
            if (Test-Path $p) {
                Remove-Item -Recurse -Force $p
                Write-Host "  Removed $p"
                $removed = $true
            }
        }
        $marker = Join-Path $InstallDir ".diammany-install"
        if (Test-Path $marker) { Remove-Item -Force $marker; $removed = $true }
        # Remove bin/ and the parent only if they are now empty
        # (models/ keeps the parent alive, as it should).
        foreach ($dir in @($BinDir, $InstallDir)) {
            if ((Test-Path $dir) -and
                -not (Get-ChildItem -Force $dir | Select-Object -First 1)) {
                Remove-Item -Force $dir
            }
        }
        Remove-FromUserPath $BinDir
        if ($removed) {
            Write-Host "  Removed Diammany. Downloaded models were kept in:"
            Write-Host "    $ModelsDir"
            Write-Host "  Delete that folder too if you want everything gone."
        } else {
            Write-Host "  Diammany was not found in $BinDir. Nothing was removed."
            Write-Host "  (Models, if any, are in $ModelsDir.)"
        }
        Write-Host ""
        return
    }

    # ------------------------------------------------------ check machine
    $arch = $null
    try {
        $arch = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()
    } catch {
        $arch = $env:PROCESSOR_ARCHITECTURE
    }
    if ($arch -ne "X64" -and $arch -ne "AMD64") {
        throw "Sorry: Diammany v$Version is ready for 64-bit Intel/AMD (x64) PCs only (yours: $arch). ARM64/other builds are planned - we won't install something broken."
    }
    $build = [Environment]::OSVersion.Version.Build
    if ($build -lt 10240) {
        throw "Sorry: Diammany needs Windows 10 or 11 (your build: $build). Older Windows is not planned - we say so honestly."
    }
    Write-Host "  Checking your computer: Windows build $build, x64"

    # TLS 1.2 floor for older PowerShell 5.1 / .NET (add, never remove
    # newer protocols the system already allows).
    try {
        [Net.ServicePointManager]::SecurityProtocol =
            [Net.ServicePointManager]::SecurityProtocol -bor
            [Net.SecurityProtocolType]::Tls12
    } catch { }

    # ----------------------------------------------------------- download
    $File = "diammany-$Version-windows-x64.zip"
    $Tmp = Join-Path $env:TEMP ("diammany-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force $Tmp | Out-Null
    try {
        function Download-File([string]$Url, [string]$Dest) {
            # -UseBasicParsing: no IE engine needed on fresh profiles.
            $resp = Invoke-WebRequest $Url -OutFile $Dest -UseBasicParsing -PassThru
            # Refuse an https -> http redirect downgrade.
            if (-not $LocalHttp) {
                $final = $null
                try { $final = $resp.BaseResponse.ResponseUri } catch { }
                if ($final -and $final.Scheme -ne "https") {
                    throw "Download was redirected to $($final.Scheme) - refusing."
                }
            }
        }
        Write-Host "  Downloading $File ..."
        try {
            Download-File "$Base/$File" (Join-Path $Tmp $File)
            Download-File "$Base/SHA256SUMS" (Join-Path $Tmp "SHA256SUMS")
        } catch {
            if ($_.Exception.Message -match 'redirected') { throw }
            throw "Could not download Diammany from $Base (check internet / release address). If the public release is not live yet, nothing was installed. Check back soon."
        }

        Write-Host "  Verifying download (SHA256) ..."
        $expected = (Get-Content (Join-Path $Tmp "SHA256SUMS") |
            Where-Object { $_ -match ([regex]::Escape($File) + "$") } |
            ForEach-Object { ($_ -split "\s+")[0] } | Select-Object -First 1)
        $actual = (Get-FileHash (Join-Path $Tmp $File) -Algorithm SHA256).Hash.ToLower()
        if (-not $expected -or $actual -ne $expected.ToLower()) {
            throw "Checksum does not match - refusing to install a broken/changed file."
        }
        Write-Host "  Verified."

        # -------------------------------------------------------- install
        Expand-Archive -Force (Join-Path $Tmp $File) $Tmp
        $src = Get-ChildItem -Recurse $Tmp -Filter "diammany.exe" |
            Select-Object -First 1
        if (-not $src) { throw "Package has no diammany.exe - refusing to install." }
        $srcDir = $src.DirectoryName
        if (-not (Test-Path (Join-Path $srcDir "engine-core.exe"))) {
            throw "Package has no engine-core.exe next to diammany.exe - refusing to install."
        }
        New-Item -ItemType Directory -Force $BinDir | Out-Null

        # Replace via temp name + move, so an upgrade never leaves a
        # half-written .exe. If the server is running the move fails;
        # say so instead of leaving mismatched versions.
        function Install-File([string]$Src, [string]$Dest) {
            $tmpDest = "$Dest.new-$PID"
            Copy-Item -Force $Src $tmpDest
            try {
                Move-Item -Force $tmpDest $Dest
            } catch {
                Remove-Item -Force $tmpDest -ErrorAction SilentlyContinue
                throw "Could not replace $Dest. If 'diammany serve' is running, stop it (Ctrl+C) and re-run the installer."
            }
        }
        Install-File (Join-Path $srcDir "diammany.exe") (Join-Path $BinDir "diammany.exe")
        Install-File (Join-Path $srcDir "engine-core.exe") (Join-Path $BinDir "engine-core.exe")
        if (Test-Path (Join-Path $srcDir "demo.gguf")) {
            Install-File (Join-Path $srcDir "demo.gguf") (Join-Path $BinDir "demo.gguf")
        }
        # engine alias: never overwrite somebody else's program.
        $engineDest = Join-Path $BinDir "engine.exe"
        $engineIsOurs = $false
        if (Test-Path $engineDest) {
            $engineIsOurs = (Get-FileHash $engineDest -Algorithm SHA256).Hash -eq
                (Get-FileHash (Join-Path $BinDir "diammany.exe") -Algorithm SHA256).Hash
        }
        if (-not (Test-Path $engineDest) -or $engineIsOurs) {
            Install-File (Join-Path $BinDir "diammany.exe") $engineDest
        } else {
            Write-Host "  Note: $engineDest already exists and is not ours - kept it."
        }
        # Docs/completions/examples next to bin/ (not inside it).
        foreach ($pair in @(
            @("completions", "completions"), @("man", "man"),
            @("examples", "examples"))) {
            $from = Join-Path $srcDir $pair[0]
            if (Test-Path $from) {
                Copy-Item -Recurse -Force $from (Join-Path $InstallDir $pair[1])
            }
        }
        $docsDir = Join-Path $InstallDir "docs"
        New-Item -ItemType Directory -Force $docsDir | Out-Null
        foreach ($name in @("README.md", "INSTALL.md", "FEATURE_MATRIX.md",
                            "CHANGELOG.md", "LICENSE")) {
            $from = Join-Path $srcDir $name
            if (Test-Path $from) { Copy-Item -Force $from $docsDir }
        }
        Set-Content -Path (Join-Path $InstallDir ".diammany-install") `
            -Value @("method=zip", "version=$Version") -Encoding ASCII

        if (Add-ToUserPath $BinDir) {
            Write-Host "  Added Diammany to your PATH (new terminals will see it)."
        }
        if (-not (Test-PathContains $env:Path $BinDir)) {
            $env:Path = if ([string]::IsNullOrEmpty($env:Path)) { $BinDir }
                        else { $env:Path.TrimEnd(';') + ";" + $BinDir }
        }

        # ---------------------------------------------------- smoke test
        # A broken install must fail loudly, not print success. Native
        # exit codes do not trip $ErrorActionPreference, so check them.
        $exe = Join-Path $BinDir "diammany.exe"
        $versionOut = & $exe version 2>&1 | Out-String
        if ($LASTEXITCODE -ne 0) {
            throw "Installed program does not run (exit $LASTEXITCODE): $versionOut"
        }
        if ($versionOut -notmatch [regex]::Escape($Version)) {
            throw "Installed version does not match the download: got '$($versionOut.Trim())', expected $Version."
        }
        Write-Host "  Installed: $exe"
        Write-Host ""
        & $exe doctor
        if ($LASTEXITCODE -ne 0) {
            throw "'diammany doctor' failed (exit $LASTEXITCODE) - the install is not healthy."
        }
        Write-Host "  Next, three commands:"
        Write-Host "    diammany models              see models + approx speed on YOUR pc"
        Write-Host "    diammany pull smollm2-135m   download a small model (~92 MB)"
        Write-Host "    diammany chat smollm2-135m   talk to it"
        Write-Host ""
    } finally {
        Remove-Item -Recurse -Force $Tmp -ErrorAction SilentlyContinue
    }
}
