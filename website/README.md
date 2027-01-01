# Diammany website

Static product site for **Diammany — AI for any computer**. Zero build step,
no external fonts/CDN/trackers. Ready for Vercel.

## Structure

```text
index.html          page
assets/             style.css, main.js, logo/favicon/og SVG
public/             install.sh, install.ps1, robots.txt, sitemap.xml
vercel.json         clean URLs, security headers, cache, /install.* rewrites
```

`/install.sh` and `/install.ps1` are served from `public/` via rewrites, so the
one-command install can point at this deployment (e.g. `get.diammany.com`)
once the domain exists. **Re-sync the installers from the engine repo release
after every version bump** (currently copied from goal `files/`, pre-audit).

## Deploy on Vercel (owner browser steps)

1. Go to vercel.com → **Add New → Project**.
2. Import the private GitHub repo (once this folder is in it) — or drag-and-drop
   this folder with **Deploy** from the Vercel dashboard / `vercel` CLI.
3. Framework preset: **Other**. Build command: *none*. Output directory: `.`
4. Deploy. You get a `*.vercel.app` link immediately.
5. Later: Project → Settings → Domains → add `diammany.com` and
   `get.diammany.com` after buying the domain; update the install commands /
   sitemap if the final host differs.

CLI alternative: `npm i -g vercel && vercel --prod` inside this folder.

## Honesty rules on this page

- Install address `get.diammany.com` is labelled "goes live at launch".
- Speeds are labelled approximations; terminal predicts per-machine.
- No fake download links, prices, or testimonials.
- macOS = coming; Windows 7/8 + 32-bit = not supported, said plainly.

## Local preview

```bash
python3 -m http.server 8000   # then open http://127.0.0.1:8000
```

## Install host (no domain yet)
Live install commands use the Vercel domain:
- Linux: `curl -fsSL https://diammany.vercel.app/install.sh | sh`
- Windows: `irm https://diammany.vercel.app/install.ps1 | iex`
Packages live in `public/releases/v<version>/` (+ `SHA256SUMS`); installers default
`DIAMMANY_RELEASE_BASE=https://diammany.vercel.app/releases/v<version>`.
Re-sync after a rebuild: copy new packages + installers from goal `files/` into
`public/releases/v<new>/`, copy installers to `public/`, regenerate `SHA256SUMS`
in the release folder, bump default version in both installers, redeploy.
TODO when domain bought: point `get.diammany.com` at this deployment and swap
the host in hero commands + installer defaults.
