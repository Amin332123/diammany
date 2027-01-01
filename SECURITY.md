# Security Policy

Diammany runs AI models entirely on the user's own computer. Keeping
that promise — private, offline, and safe on old hardware — is a
security feature, not just a slogan.

## Reporting a vulnerability

Please report security problems **privately**. Do not open a public
issue, pull request, or discussion that describes an exploitable flaw.

- Preferred: use GitHub's private vulnerability reporting for this
  repository ("Security" tab → "Report a vulnerability"), if enabled.
- Otherwise, contact the repository owner directly through the private
  channel you were given when you were invited.

> Owner action before public release: publish a dedicated security
> contact address here (for example `security@<domain>`) and enable
> GitHub private vulnerability reporting. No address is listed yet
> because none has been set up; we will not invent one.

Please include, where you can:

- Diammany version (`diammany version`) and operating system
- What the problem is, and what an attacker could do with it
- Steps to reproduce, ideally with the smallest model/input that
  triggers it
- Whether it needs network access, a malicious model file, or local
  access to the machine

We will acknowledge reports, investigate, and coordinate a fix and
disclosure with you. Please give us a reasonable chance to fix the
problem before disclosing it publicly. We do not currently offer a
paid bug bounty, and we will say so plainly rather than implying one.

## Supported versions

| Version | Supported |
|---|---|
| 0.4.1 (current release) | Yes — fixes land here first |
| 0.4.0 | Please upgrade to 0.4.1 (audit-fix release) |
| 0.3.x | Security fixes where practical |
| 0.2.x and older | No — please upgrade |

Only the current release line is guaranteed security fixes. There is
no long-term-support branch yet.

## Our security design (what to hold us to)

- **No telemetry, no account, no cloud.** The only network traffic is
  downloading Diammany and models the user explicitly requested.
- **Localhost by default.** `diammany serve` binds to `127.0.0.1`.
  Binding to other interfaces is an explicit user choice and should
  be treated as exposing an unauthenticated API unless additional
  controls are in place.
- **Verified downloads.** Installers and `diammany pull` verify
  SHA-256 checksums before installing or using a file, and refuse to
  continue on a mismatch. Binaries are not code-signed or notarized
  yet; checksums are the trust mechanism today, and signing is
  planned before wide public release.
- **Untrusted model files.** GGUF files are treated as untrusted
  input: the parser must fail with a clean error on corrupt or
  malicious files, never crash or read/write out of bounds. A crash
  on a crafted model file is a security bug; please report it.
- **Resource caps.** The server enforces request-body (256 KB),
  header (16 KB), context, and max-token (1024) limits, refuses
  chunked request bodies, and queues generation on weak CPUs, so a
  client cannot trivially freeze or exhaust an old computer.
- **No source in user packages.** Release packages contain binaries,
  examples, and simple docs only.
- **Minimal supply chain.** The Rust shell is std-only (zero crates)
  and the C++ core uses the standard library. New dependencies need
  owner approval and a licence check.

## Out of scope

- Attacks that already require full control of the user's machine or
  account.
- Model behaviour itself (wrong or offensive generated text). Models
  are third-party artefacts with their own licences; Diammany's job
  is to run them safely and privately.
- Denial of service by a user against their own machine through
  settings they explicitly chose beyond the safe defaults.
