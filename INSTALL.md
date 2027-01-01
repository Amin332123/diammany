# Install — very simple steps

Current release: **0.4.1**, ready now on Ubuntu/Debian (x86_64).
Other systems: see the honest OS matrix below.

## One command (the way)

Linux — copy, paste, done:

```sh
curl -fsSL https://diammany.vercel.app/install.sh | sh
```

The installer checks your computer, chooses the best package,
verifies the download (SHA-256), installs without sudo by default
(to `~/.local/bin`), and runs `diammany doctor` at the end.
Uninstall:
`curl -fsSL https://diammany.vercel.app/install.sh | sh -s -- --uninstall`

> Status note: the `get.diammany.com` host is being set up. Until it
> is live, use the manual package below. The website's main button
> will be "Copy install command" per OS; manual downloads are
> secondary, for people who prefer them.
>
> Windows 10/11: the port is done and tested under Wine, and CI
> builds the package, but it is not published until it is tested on
> a real Windows machine. Then the command will be
> `irm https://diammany.vercel.app/install.ps1 | iex`. There is no
> honest Windows download yet.

## Ubuntu manual download (secondary)

You need: Ubuntu/Debian on a normal PC (x86_64). Nothing else. No GPU.
(Python is only needed if you want the Python example client.)

### Option A — tarball

1. Download `diammany-0.4.1-ubuntu-x86_64.tar.gz`.
2. Open a terminal in your Downloads folder:

   ```sh
   tar -xzf diammany-0.4.1-ubuntu-x86_64.tar.gz
   cd diammany
   mkdir -p ~/.local/bin
   cp diammany engine-core demo.gguf ~/.local/bin/
   ln -sf diammany ~/.local/bin/engine   # optional alias
   ```

3. Use it like a normal tool:

   ```sh
   diammany doctor                # check this computer
   diammany models                # models + approx speed on YOUR computer
   diammany pull smollm2-135m     # download a small model (~92 MB)
   diammany chat smollm2-135m     # talk to it
   ```

   If `diammany` is "command not found", `~/.local/bin` is not on
   your PATH yet. Run `export PATH="$HOME/.local/bin:$PATH"` and
   try again (add that line to `~/.bashrc` to keep it).

### Option B — .deb package

```sh
sudo apt install ./diammany_0.4.1_amd64.deb
diammany doctor
```

The .deb also installs the examples
(`/usr/share/diammany/examples/`), the man page (`man diammany`),
and bash tab-completion. For other shells, run
`diammany completions zsh` (or `fish` / `powershell`) and follow
your shell's usual way to load it.

### Just try it, no install

```sh
tar -xzf diammany-0.4.1-ubuntu-x86_64.tar.gz
cd diammany
./run-demo.sh        # computer check + tiny offline demo
./diammany models
```

## The server link (like vLLM)

```sh
diammany pull smollm2-135m     # one time, if you have not yet
diammany serve smollm2-135m --port 8080
#   Your link: http://127.0.0.1:8080
```

Keep that terminal open. In a **second terminal**, ask it a question.
Where the example file is depends on how you installed:

```sh
# tarball / extracted folder:
python3 examples/python_client.py "What is the capital of France?"

# .deb package:
python3 /usr/share/diammany/examples/python_client.py "What is the capital of France?"

# one-command install (no example file needed; plain curl):
curl -fsS http://127.0.0.1:8080/v1/chat/completions \
  -H 'Content-Type: application/json' \
  -d '{"messages":[{"role":"user","content":"What is the capital of France?"}],"max_tokens":64,"temperature":0}'
```

Or open the link in your browser. Stop the server with `Ctrl+C`.
The link is private to your computer (127.0.0.1). The API is an
OpenAI-style subset — see `README.md` ("API") for exactly which
fields work and which are ignored.

## Settings (optional)

```sh
diammany config        # show settings + where the file lives
diammany config init   # create the file with simple defaults
```

You can set `threads`, `ctx`, `max_tokens`, `temperature`, `port`,
and `default_model`. Command-line flags always win over the file.

## Which systems? (honest OS matrix)

Same on every OS: the `diammany` commands, model catalog, chat,
server link/API, and the Rust+C++ core. Different per OS: only the
installer and the small "check this computer" code. (Same table as
`README.md`, the source of truth.)

| System | Download | Status |
|---|---|---|
| Ubuntu / Debian (x86_64) | `diammany-0.4.1-ubuntu-x86_64.tar.gz` or `diammany_0.4.1_amd64.deb` | **Ready now** |
| Fedora / RHEL-family (x86_64) | `.rpm` | Package exists (spec + build script); not yet tested on Fedora/RHEL, so not a supported download yet |
| Arch / Manjaro (x86_64) | `PKGBUILD` | Package recipe exists; not yet tested on Arch |
| Other Linux (x86_64) | Linux `.tar.gz` | Should work; not yet tested on each distribution. AppImage script exists (needs `appimagetool`), untested |
| Windows 10 / 11 (x86_64) | `.zip` + one-command installer | Port done, tested under Wine, CI builds it; **not published** until tested on a real Windows machine |
| macOS (Apple Silicon / Intel) | `.tar.gz` | Platform code + CI builds exist; not yet tested on a real Mac, not a published release |
| Windows 7/8, 32-bit PCs, ARM | — | Not supported yet; we say so honestly instead of shipping something broken |

Binaries are not code-signed or notarized yet. Downloads are
verified with SHA-256 checksums (`SHA256SUMS`); the installers
refuse to install on a mismatch, and you can check a manual
download with `sha256sum -c SHA256SUMS`.

## Where things live

| What | Linux | Windows | macOS |
|---|---|---|---|
| Programs (one-command install) | `~/.local/bin/diammany` + `engine-core` (+ `engine` alias, `demo.gguf`) | `%LOCALAPPDATA%\Diammany\` | — (not published yet) |
| Programs (.deb) | `/usr/bin/diammany` + `engine-core` (+ `engine` alias); examples/man/completion under `/usr/share/` | — | — |
| Models | `~/.local/share/diammany/models` | `%LOCALAPPDATA%\Diammany\models` | `~/Library/Application Support/Diammany/models` |
| Settings | `~/.config/diammany/config.toml` | `%APPDATA%\Diammany\config.toml` | `~/Library/Application Support/Diammany/config.toml` |

Delete one model: `diammany rm smollm2-135m` (asks first).

**Uninstall completely:**

- One-command install: run the uninstall command at the top, then
  delete the models folder and settings file above if you also want
  those gone (the uninstaller keeps your models on purpose).
- .deb: `sudo apt remove diammany`, then delete models + settings
  as above.
- Manual tarball copy: delete `~/.local/bin/diammany`,
  `~/.local/bin/engine-core`, `~/.local/bin/engine`,
  `~/.local/bin/demo.gguf`, plus models + settings as above.

## Problems?

- "command not found: diammany" → `~/.local/bin` is not on your
  PATH; run the `export PATH=...` line above, or use `./diammany`
  inside the extracted folder.
- "cannot find engine-core" → keep `diammany` and `engine-core`
  together in the same folder.
- Download stopped → run `diammany pull <model>` again; it resumes.
- Port busy → `diammany serve smollm2-135m --port 8090`.
- Slow answers → smaller model (`diammany models` shows approx speed),
  or `--threads 2 --ctx 512` (good settings for old computers).
- Model refused with "Q4_K not implemented" → that format arrives in
  Phase 1. The 4 models in `diammany models` all work today.
