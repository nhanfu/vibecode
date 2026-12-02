# Releasing VIBE CODE

Two channels, one tag each. A tag makes one GitHub release with every artifact of that version: the app, the plugins
that changed, `index.json` (the registry) and `install.sh`.

| Channel | Tag | Branch the tag's commit must be on | GitHub | Installed by |
|---|---|---|---|---|
| **prod** | `v<X.Y.Z>`, e.g. `v0.3.0` | `master` | normal release, marked **Latest** | `install.sh` (default) |
| **beta** | `v<X.Y.Z>-beta.<N>`, e.g. `v0.3.0-beta.1` | `develop` | **prerelease**, never Latest | `install.sh --beta` |

Rules:

- The version in the tag is the version in the code: `native/build.zig.zon` for the app, `plugins/<id>/plugin.json`
  for each plugin. Bump them in the commit you tag. The release fails if the app's version does not match the tag.
- Betas come from `develop`. Prod comes from `master` after the merge. A prod tag is the same version as the beta it
  came from, without the suffix.
- `N` counts from 1 for each version. Do not reuse a tag. Do not move one.
- Only prod releases are "Latest", so `releases/latest/download/install.sh` always gives the newest prod.

## Cut a release

The CI workflow (`.github/workflows/release.yml`) runs on every `v*` tag. It checks that the tag is on the right branch,
finds what changed since the previous tag, and runs `scripts/release.sh`:

```bash
git tag -a v0.3.0-beta.1 -m "VIBE CODE 0.3.0-beta.1" && git push origin v0.3.0-beta.1
```

What gets built: a plugin is built when a file under `plugins/<id>/` changed; the app when `native/`, `resources/` or
`scripts/release.sh` changed. Nothing else is rebuilt. A plugin that did not change keeps the URL and digest it has in
the registry, which point at the release that built it, so keep the old releases.

Run it by hand the same way (needs `gh`, logged in, and the build dependencies):

```bash
scripts/release.sh --tag v0.3.0-beta.1 --only browser,adblock --app
scripts/release.sh --only browser --no-publish        # build and package only
```

## The registry

The CI run updates `plugins/index.json` in its own checkout and uploads it to the release. The release's `index.json`
is the one the installer reads. After a release, commit the updated `plugins/index.json` to the branch you tagged, so
the next run starts from the same registry.

## Install a channel

```bash
curl -fsSL https://github.com/nhanfu/vibecode/releases/latest/download/install.sh | sh          # prod
curl -fsSL https://github.com/nhanfu/vibecode/releases/latest/download/install.sh | sh -s -- --beta  # the newest beta
```

Windows (PowerShell) installs the Windows shell from the same release, with its SHA-256 checked. It has no plugins yet:

```powershell
powershell -ExecutionPolicy Bypass -Command "irm https://github.com/nhanfu/vibecode/releases/latest/download/install.ps1 | iex"
powershell -ExecutionPolicy Bypass -File install.ps1 -Beta   # the newest beta (from a downloaded install.ps1)
```

It goes to `%LOCALAPPDATA%\Programs\VIBE CODE` with a Start menu shortcut. Close the app before running it again.
