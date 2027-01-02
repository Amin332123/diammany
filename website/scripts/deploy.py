#!/usr/bin/env python3
"""Deploy diammany-website to Vercel production via connector CLI.
Packages >128KB cannot pass as one CLI argument, so release files are
uploaded in 80KB chunks (upload_file) and reassembled by api/release.js."""
import base64, hashlib, json, os, pathlib, subprocess, sys
FAST=os.environ.get("FAST")=="1"
ROOT = pathlib.Path(__file__).resolve().parent.parent
TEAM = "team_FeNwI6H2ovTlc2JJGuGgdNRm"
CHUNK = 80_000
def call(name, args):
    r = subprocess.run(["vercel","call-tool","--name",name,"--arguments-json",json.dumps(args)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"{name} failed: {r.stdout[:500]} {r.stderr[:500]}")
    return r.stdout
files, manifest, uploaded = [], {}, set()
for p in sorted(ROOT.rglob("*")):
    if not p.is_file() or p.name == "README.md" or "scripts" in p.parts or p.name == "manifest.json": continue
    rel = p.relative_to(ROOT).as_posix(); data = p.read_bytes()
    if len(data) <= CHUNK:
        sha = hashlib.sha1(data).hexdigest()
        if sha not in uploaded:
            call("upload_file", {"teamId": TEAM, "contentLength": len(data),
                 "xVercelDigest": sha, "requestBody": base64.b64encode(data).decode()})
            uploaded.add(sha)
        files.append({"file": rel, "sha": sha, "size": len(data)})
    else:
        parts = [data[i:i+CHUNK] for i in range(0, len(data), CHUNK)]
        manifest[p.name] = {"path": rel, "size": len(data), "chunks": len(parts)}
        for i, part in enumerate(parts):
            sha = hashlib.sha1(part).hexdigest()
            if FAST:
                files.append({"file": f"{rel}.part{i:03d}", "sha": sha, "size": len(part)}); continue
            if sha not in uploaded:
                call("upload_file", {"teamId": TEAM, "contentLength": len(part),
                     "xVercelDigest": sha, "requestBody": base64.b64encode(part).decode()})
                uploaded.add(sha)
            files.append({"file": f"{rel}.part{i:03d}", "sha": sha, "size": len(part)})
        print(f"uploaded {rel}: {len(parts)} chunks", flush=True)
(ROOT/"api"/"manifest.json").write_text(json.dumps(manifest, indent=1))
mdata=json.dumps(manifest).encode(); msha=hashlib.sha1(mdata).hexdigest()
call("upload_file", {"teamId": TEAM, "contentLength": len(mdata), "xVercelDigest": msha,
     "requestBody": base64.b64encode(mdata).decode()})
files.append({"file":"api/manifest.json","sha":msha,"size":len(mdata)})
out = call("create_deployment", {"teamId": TEAM, "forceNew": "1", "requestBody": {
    "name": "diammany", "project": "diammany", "target": "production", "files": files,
    "projectSettings": {"framework": None, "buildCommand": None, "outputDirectory": "."}}})
print(out[:3000])
