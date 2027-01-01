# Website copy notes

Notes for whoever builds the Diammany website. This is guidance and
draft copy, not a live page. Nothing here may go public until the
owner approves it and the claims match the OS matrix in `README.md`.

## The one rule

**The hero is one command.** The visitor's job is: choose their OS,
copy one command, paste it, done. No manual download hunt, no
account, no source code, no installer wizard.

- Primary call to action, per OS: **"Copy install command"**.
- Manual downloads are secondary, below the fold, for people who
  prefer them.
- Never show a download or command for a system that is not ready.
  A "coming soon" note is honest; a broken download is not.

## Hero (draft copy)

> # Diammany — AI for any computer
>
> Private, offline AI that runs on old and low-cost computers.
> No GPU. No account. No cloud.
>
> **[ Linux ]**  Windows — in progress  ·  macOS — in progress
>
> ```sh
> curl -fsSL https://get.diammany.com/install.sh | sh
> ```
>
> **[ Copy install command ]**
>
> (Only Linux shows a command today, per the rule above: Windows
> and macOS get an honest "in progress" note with no command until
> their builds are tested on the real systems and published. Do
> not ship a three-OS picker before then.)
>
> Then: `diammany doctor` checks your computer, `diammany models`
> shows what fits and how fast it will run, `diammany chat` talks.

Per-OS command shown by the picker:

| OS | Command shown | Show it when |
|---|---|---|
| Linux | `curl -fsSL https://get.diammany.com/install.sh \| sh` | Ready (Ubuntu/Debian today; Fedora `.rpm` when tested) |
| Windows 10/11 | `irm https://get.diammany.com/install.ps1 \| iex` | Only when the Windows build is tested on real Windows and published. Until then: "Windows is in progress — port done, real-Windows test pending" with **no command shown** |
| macOS | One-command installer when it exists | Only when a macOS build is tested and published. Until then: "macOS is in progress" |

> Hosting status: `get.diammany.com` must actually serve
> `install.sh`, `install.ps1`, the release packages, and
> `SHA256SUMS` before any of these commands are shown as live.
> Domain and hosting are owner decisions (spend involved).

## Sections below the hero (draft)

1. **Made for the computer you already have.** Design target: 8 GB
   RAM, 1–2 CPU cores, no GPU. `diammany doctor` checks your machine
   and recommends a model tier; `diammany models` shows download
   size, RAM, and approx. speed **on your computer** before you
   download anything.
2. **Private by design.** No account, no telemetry, no cloud. After
   a model downloads, everything runs offline. Conversations never
   leave the computer.
3. **Simple commands.** Show the short table: `doctor`, `models`,
   `pull`, `list`, `chat`, `run`, `serve`, `bench`, `rm`, `config`,
   `completions`, `version`. Simple English only.
4. **A link for your apps.** `diammany serve smollm2-135m` prints
   a local link (`http://127.0.0.1:8080`) with an OpenAI-style API
   (chat/completions subset — do not claim full OpenAI
   compatibility; unsupported fields are listed in `README.md`),
   so Python and other apps can ask questions while the model
   stays loaded in the background.
5. **Honest numbers.** Speed predictions are labelled approx. and
   measured on the visitor's own machine; `diammany bench` shows
   the real number. Never market a model size without speed, RAM,
   and context. No "70B on 4 GB!" style claims, ever.
6. **Which systems?** The OS matrix, copied from `README.md` and
   kept in sync with it:

   | System | Status |
   |---|---|
   | Ubuntu / Debian (x86_64) | Ready now (0.4.1) |
   | Fedora / RHEL-family (x86_64) | `.rpm` package exists; not yet tested on Fedora/RHEL |
   | Arch / Manjaro (x86_64) | `PKGBUILD` exists; not yet tested on Arch |
   | Other Linux (x86_64) | Tarball should work; untested per distribution |
   | Windows 10 / 11 (x86_64) | Port done, Wine-tested, CI builds; not published until tested on real Windows |
   | macOS | Platform code + CI builds; untested on a real Mac, not published |
   | Windows 7/8, 32-bit, ARM | Not supported yet |

7. **Manual downloads (secondary).** Package links plus
   `SHA256SUMS`, with one line: "Verify your download:
   `sha256sum -c SHA256SUMS`." Link to `INSTALL.md` content for
   uninstall and common problems.

## Copy rules

- Simple English. Short sentences. No jargon without a plain
  explanation. If a sentence needs a technical word, explain it in
  the same breath.
- Every claim must be true today, on the systems named, with
  evidence behind it (a test, a measured number, a real-OS run).
  Planned features are labelled "in progress" or left off the page.
- Name is **Diammany** (double m). Tagline: "AI for any computer".
- Do not promise prices, dates, or a free/paid split until the owner
  decides them. Do not invent testimonials, user counts, or press.
- Show the terminal as a designed tool (real screenshots/output of
  `doctor`, `models`, `chat`), never source code.
- Accessibility: the copy button must work with keyboard and screen
  readers, command text must be selectable plain text (not an
  image), and colour must not be the only signal for OS status.
