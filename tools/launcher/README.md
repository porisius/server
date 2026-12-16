# Launcher manifest

xi_world can serve the launcher's `manifest.json` itself, so there is no generator
script or systemd unit to keep in sync. Every request builds the manifest from:

| Manifest field | Source |
|---|---|
| `serverName` | `launcher.SERVER_NAME`, or `main.SERVER_NAME` when blank |
| `serverHost` | `launcher.SERVER_HOST` |
| `ports` | `network.LOGIN_DATA_PORT`, `LOGIN_VIEW_PORT`, `LOGIN_AUTH_PORT`, `PROFILE_PORT` |
| `client.requiredVersion` | `login.CLIENT_VER` |
| `xiloader.sha256` | hashed from `FILES_ROOT/XILOADER_FILE` |
| `verification` | `PUBLIC_BASE_URL/VERIFY_DIR/<CLIENT_VER>.json`; disabled when that file is missing |
| `maintenance` | `launcher.MAINTENANCE` or `login.MAINT_MODE ~= 0` |
| `launcher` | version from `LAUNCHER_VERSION_FILE`, SHA-256 of `LAUNCHER_FILE`; omitted if either is missing |
| `lsbCommit` | the git commit xi_world was built from |
| `serverFingerprint` | the key in `LOGIN_CERT_FILE` (`login.cert`), in xiloader 3's `SHA256:...` form |
| `clientMirror` | `PUBLIC_BASE_URL/MIRROR_DIR/objects/`; left out unless `MIRROR_ENABLED` |

Hashes are cached per file and recomputed when its size or modification time changes.

Launchers that read `serverFingerprint` pass it to xiloader 3 as `--fingerprint`: players are never
asked to trust the server, and a server presenting a different key is refused. That makes
`login.key` precious: back it up. If it's lost or regenerated, the fingerprint changes and players
who pinned the old one are refused until their launcher reads the new manifest.

## Setup

1. Copy `settings/default/launcher.lua` to `settings/launcher.lua` and fill it in:

   ```lua
   xi.settings.launcher =
   {
       ENABLED          = true,
       SERVER_NAME      = 'My Home LSB',
       SERVER_HOST      = 'ffxi.example.com',
       PUBLIC_BASE_URL  = 'https://ffxi.example.com',
       FILES_ROOT       = '/var/www/lsb-launcher',
       XILOADER_VERSION = '2.2.0',
       LAN_CIDRS        = '192.168.2.0/24',
   }
   ```

   Keys you leave out keep their defaults.

2. In `settings/network.lua`, set `ENABLE_HTTP = true`. Keep `HTTP_HOST = 'localhost'`.
3. Rebuild and restart xi_world. It logs
   `Serving launcher manifest on http://localhost:8088/api/launcher/manifest.json`.
4. Install `nginx-launcher.conf.example` as a site (or use `Caddyfile.example` with Caddy). It maps the public `/manifest.json` to that
   route, so existing launchers keep working with no change.
5. Check: `curl -s https://ffxi.example.com/manifest.json`

## Day to day

| You did | What to do |
|---|---|
| Changed `login.CLIENT_VER`, `MAINT_MODE`, or anything in `launcher.lua` | Type `reload_settings` in the xi_world console |
| Uploaded a new `xiloader.exe` | Nothing |
| Published a new launcher (`LSBLauncher.exe` + `LSBLauncher.version`) | Nothing |
| Generated a verify manifest for a new client version | Put it in `verify/<CLIENT_VER>.json`; nothing else |
| Pulled and rebuilt LSB | Restart xi_world; `lsbCommit` updates |

Upload new files under a temporary name and `mv` them into place, so a request never
hashes a half-copied EXE. (One that does is re-hashed on the next request rather than cached.)

`login.CLIENT_VER` and `MAINT_MODE` are read separately by xi_connect and xi_world. After changing
them, reload or restart both so the login check and the manifest agree.

## xiloader updates

`xiloader_update.py` checks [LandSandBoat/xiloader](https://github.com/LandSandBoat/xiloader)
releases, downloads a newer `xiloader.exe` to `FILES_ROOT/staging/` and verifies it against
the hash the release publishes. Players only get it once it's promoted into `downloads/`,
which also writes `downloads/xiloader.version` (the label in the manifest). The previous
release is kept in `archive/` for rollback.

```
python3 tools/launcher/xiloader_update.py status
python3 tools/launcher/xiloader_update.py check      # exit 10 = staged, waiting for you
python3 tools/launcher/xiloader_update.py promote    # publish the newest staged release
python3 tools/launcher/xiloader_update.py rollback   # put the previous one back
```

After a rollback, `check` skips the version you rolled back from (and older), so the nightly
timer won't put it back. The next newer release is staged as usual.

Before the first promote, give the current EXE its version so it can be archived:

```
echo 2.2.0 > /srv/lsb-launcher/downloads/xiloader.version
```

`--auto-promote patch` publishes 3.0.0 -> 3.0.1 without asking, `minor` also 3.0 -> 3.1.
A new major version always waits for `promote`: read its release notes and test one
launch first.

Daily check with systemd (adjust the path in the service if your checkout isn't `/home/lsb/server`):

```
sudo cp tools/launcher/systemd/xiloader-update.{service,timer} /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now xiloader-update.timer
journalctl -u xiloader-update     # what the last checks found
```

## Admin API (Crystal's Settings → Server tab)

Crystal can run the day-to-day jobs from its Settings → Server tab: approve or hold client
updates, set maintenance and the server message, promote or roll back xiloader, and generate and
upload the verification manifest for the current client version.

1. Make a token and put it in `settings/launcher.lua`, then restart xi_world:

   ```
   openssl rand -base64 33
   ```
   ```lua
   ADMIN_TOKEN = '<that output>',
   ```

2. Add the `location /api/launcher/admin/` block (and the `limit_req_zone` line) from
   `nginx-launcher.conf.example`, then `sudo nginx -t && sudo systemctl reload nginx`.

3. For xiloader promote/rollback from Crystal, install the request watcher:

   ```
   sudo cp tools/launcher/systemd/xiloader-request.{path,service} /etc/systemd/system/
   sudo systemctl daemon-reload
   sudo systemctl enable --now xiloader-request.path
   ```

4. In Crystal: Settings → Server, enter the server (`ffxi.example.com`) and the token.

Changes made there are kept in `launcher.STATE_FILE` (`launcher-state.json` next to xi_world) and
win over `settings/launcher.lua` until cleared from the same screen. They show in the manifest on
the next request; nothing needs `reload_settings`.

"Maintenance" here is the launcher's notice. The login lock itself is `login.MAINT_MODE`, which
xi_connect enforces; the screen shows when it is on.

Treat the token like a password: anyone holding it can hold updates, post a message, switch
xiloader between versions you've staged, and replace verification manifests. It can't run
commands or read anything else on the server. To change it, edit `ADMIN_TOKEN` and run
`reload_settings`; to turn the API off, blank it and restart xi_world.

## Client file mirror

PlayOnline's patch servers are slow, and their protocol isn't HTTP, so a LAN cache can't help.
Instead, one PC that has updated uploads the FFXI files that changed, and every launcher that
plays on this server downloads them from here.

1. In `settings/launcher.lua`: `MIRROR_ENABLED = true` (and `MIRROR_DIR` if `client` doesn't suit),
   then `reload_settings`. `FILES_ROOT` and `PUBLIC_BASE_URL` must be set.
2. Serve `FILES_ROOT/client/objects/` at `PUBLIC_BASE_URL/client/objects/`: the
   `/client/objects/` block in `Caddyfile.example` or `nginx-launcher.conf.example`. Allow
   request bodies of 40 MB on `/api/launcher/admin/` for uploads.
3. In Crystal, after updating FFXI: Settings -> Server -> **Upload changed files**. Choose
   "Newest version" for a normal patch, or "Everything updated since install" to seed the mirror.

How it stays safe and simple:

- Files are named by the signature PlayOnline's own file list (`patch.cfg`) gives them:
  `objects/<two hex>/<length>-<byte sum>-<md5 word>`. A name never changes meaning, so there are no
  per-version folders and nothing to clean up when a version moves on. Old objects are only
  dead weight; delete the `objects` folder to start over.
- A launcher checks each mirrored file against the official list before using it, exactly as
  for a PlayOnline download. Anything missing, stale or damaged here just comes from PlayOnline.
- xi_world checks an upload's signature against its name before publishing it, and discards it
  otherwise. Uploads go in 32 MB pieces, so httplib's 100 MB body limit stays untouched.
- The files are served to anyone who can reach the URL. They're Square Enix's client files: to
  keep them in the house, restrict `/client/objects/` to your LAN in Caddy or nginx; launchers
  elsewhere then fall back to PlayOnline.

In a container (AMP), `FILES_ROOT` has to be a persistent volume, and the web server needs to
read the same folder.
