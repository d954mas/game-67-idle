---
name: nt-app-tunnel
description: "Give a public link to a build or page from this PC, to open it on a phone or another device. Only when the user asks for a link, a tunnel or a phone; opening on this PC needs a local launch only."
---

# NT App Tunnel

The link is public and has no password while it is up. Raise it only when the lead has
asked for a link to this content; if they asked only to run or show it, ask first.

1. Choose a self-contained web build or static page with relative URLs. Look through the
   folder: no sources, secrets, private assets or account-gated files.
2. Run it in the background:

   ```powershell
   node .codex/skills/nt-app-tunnel/scripts/serve_tunnel.mjs --dir <folder> [--port <n>]
   ```

   It serves the folder on this machine only and holds a `cloudflared` tunnel. If the
   program is missing, it prints the install command. Do not use another tunnel service.
3. The line `TUNNEL_URL https://...` appears once the address answers, within 90 seconds.
   Open it, check that the page and its files load, then give it to the lead. If the
   script exits saying the address does not answer, try once more, then tell the lead.
4. Stop the background task when the lead is done, or at once when the page fails. Say
   that the link is closed.
