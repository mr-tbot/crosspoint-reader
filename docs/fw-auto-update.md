# Automatic firmware update (TBOT builds)

Three builds of this fork update themselves from a signed manifest on TBOT's
DATA hub, without a cable and without asking anyone:

| PlatformIO env           | Board id        | How the image is installed                        |
|--------------------------|-----------------|---------------------------------------------------|
| `murphy`                 | `murphy-m3`     | Into the other app slot, then the slot is switched |
| `lilygo_t5s3-launcher`   | `t5s3`          | Handed to the updater app (Launcher layout)        |
| `tdeckpro_v10-launcher`  | `tdeck-pro-v10` | Handed to the updater app (board id `tdeck-pro`)   |

The `-test` twins in `platformio.local.ini` inherit the feature. Every other
build is unchanged. In these three builds the stock **Check for Updates** entry
is gone: it installs upstream's GitHub release, which would replace this fork.

The feature is switched on by `-DTBOT_FW_OTA=1` and `-DTBOT_FW_BOARD=...` (the
`[tbot_fw]` section of `platformio.ini`). `scripts/git_branch.py` then passes
`-DTBOT_FW_BUILD=<Unix time of the HEAD commit>`.

## Settings

Under **Settings > General**:

- **Automatic Updates** (on by default).
- **Update Server**: the folder that serves `manifest.json` and the images.
  Default `https://10.0.0.20:8097/fw/`. Also in the web settings page.
- **Check Now**: joins Wi-Fi, checks, and installs after a confirmation. Its
  value column shows the result of the last check or install.

## When it runs

On the way to sleep, after Sync On Sleep, at most once every 6 hours, with the
battery at 30 % or more (or on external power where the board can tell). It
uses the sleep Wi-Fi join. Murphy installs and then sleeps as planned; the new
slot starts at the next wake. A Launcher build restarts into the updater app,
which installs the image and starts CrossPoint again.

## Contract (v1, shared with the hub, the release tool and the updater app)

- Every image carries the marker `TBOTFW1|<board>|crosspoint|<version>|<build>|`
  once (`TBOT_FW_MARKER` in `src/network/FwAutoUpdater.cpp`).
- `GET <server>/manifest.json` (at most 16 KB):
  `{"v":1,"entries":[{"board","app","version","build","size","sha256","file","sig"}]}`.
- `sig` is base64 of a DER ECDSA P-256 signature with SHA-256 over
  `TBOTFW1\n<board>\n<app>\n<version>\n<build>\n<size>\n<sha256>\n`. The public
  key is compiled in (`lib/FwUpdate/FwSignature.cpp`).
- An entry is taken only when board and app match, the signature verifies, and
  `build` is greater than the running build. After the download the size, the
  SHA-256 and the marker (board, app, build) must match. Any failure deletes the
  download and the next check tries again. TLS certificates are not checked; the
  signature carries the trust.
- Launcher handoff: the image goes to `/update/<file>.part`, is verified and
  renamed to `/update/<file>`. The updater is the other OTA app partition whose
  image holds `TBOTFW1|<updater board>|updater|`. `/update/job.json` is written
  (through `job.json.new`), the boot partition is set to the updater, and the
  device restarts. On the next start CrossPoint reads `/update/result.json`,
  shows the result and deletes the file; a build the updater failed is not
  downloaded again.
- No updater app installed: the image stays on the card, the settings screen
  says it waits for the updater app, and that build is not downloaded again.
- An image larger than the slot is refused before anything is downloaded or
  erased: "Needs a reinstall from Launcher".

## Not in v1

Rollback after a bad boot, delta updates, updating the updater app itself,
updates away from the home network, and growing a Launcher slot.

## Tests

`test/fw_update` covers the manifest parser, the signed string, the decision,
the schedule and battery rules, the marker scanner, the job file and the result
file. `FwSignatureTest` checks signatures with the wolfCrypt release the
firmware links, using throwaway keys only:

```bash
cmake -S test -B build/test
cmake --build build/test --target FwUpdateTest FwSignatureTest
ctest --test-dir build/test -R 'FwUpdate|FwManifest|FwSignature' --output-on-failure
```
