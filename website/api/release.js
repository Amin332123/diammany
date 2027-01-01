// Reassembles release packages uploaded in chunks (see scripts/deploy.py).
const manifest = require("./manifest.json");
module.exports = async (req, res) => {
  const name = new URL(req.url, "https://x").searchParams.get("f") || "";
  const entry = manifest[name];
  if (!entry) { res.status(404).send("not found"); return; }
  const host = req.headers["x-forwarded-host"] || req.headers.host;
  res.setHeader("Content-Type", "application/octet-stream");
  res.setHeader("Content-Disposition", `attachment; filename="${name}"`);
  res.setHeader("Content-Length", entry.size);
  res.setHeader("Cache-Control", "public, max-age=31536000, immutable");
  for (let i = 0; i < entry.chunks; i++) {
    const part = String(i).padStart(3, "0");
    const r = await fetch(`https://${host}/${entry.path}.part${part}`);
    if (!r.ok) { res.destroy(new Error("chunk " + part)); return; }
    res.write(Buffer.from(await r.arrayBuffer()));
  }
  res.end();
};
