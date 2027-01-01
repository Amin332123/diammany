<!--
Thank you. Keep this pull request to one clear change.
Read CONTRIBUTING.md first: our own engine, old computers first,
honest claims, simple English, no Python in the runtime.
-->

## What this changes

<!-- One or two sentences in simple English. Link the issue, if any. -->

## Why

<!-- The user problem this solves, especially on an old computer
     (8 GB RAM, 1–2 cores, no GPU). -->

## How it was tested

<!-- Be specific and honest. Include commands and results.
     State plainly what you did NOT test. -->

- [ ] C++ unit tests pass (`ctest --test-dir build --output-on-failure`)
- [ ] Rust tests pass (`cargo test --manifest-path shell/Cargo.toml`)
- [ ] Smoke test passes (`diammany doctor`, `diammany version`)
- [ ] Tested like a user (built tool / package), not only internals
- [ ] Tested under constrained CPU/memory, or explained why not
- [ ] Server/CLI test scripts run, if this touches server or CLI

Test evidence (numbers with hardware + model + settings, if speed
or memory is claimed):

```text

```

## Checklist

- [ ] No copied code, comments, or assets from another project
- [ ] No new dependency without owner approval and a licence check
- [ ] No downloaded models, build outputs, packages, or secrets committed
- [ ] User-facing text is simple English; errors say what to do next
- [ ] Safe defaults kept (localhost bind, resource caps, no telemetry)
- [ ] Docs updated where this change makes them untrue
      (`README.md`, `INSTALL.md`, `FEATURE_MATRIX.md`, `CHANGELOG.md`)
- [ ] Nothing planned is described as done; OS support claims match
      what was actually tested on that OS
