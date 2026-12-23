# Automatic firmware update (TBOT builds)

Three builds of this fork update themselves from a signed manifest on TBOT's
DATA hub, without a cable and without asking anyone:

| PlatformIO env           | Board id        | How the image is installed                        |
|--------------------------|-----------------|---------------------------------------------------|
| `murphy`                 | `murphy-m3`     | Into the other app slot, then the slot is switched |
| `lilygo_t5s3-launcher`   | `t5s3`          | Handed to the updater app (Launcher layout)        |
| `tdeckpro_v10-launcher`  | `tdeck-pro-v10` | Handed to the updater app (board id `tdeck-pro`)   |

The `-test` twins in `platformio.local.ini` (any build with
`CROSSPOINT_SERIAL_TEST_HOOKS`) carry the same board id with the app id
`crosspoint-test` and never update themselves. Every other build is unchanged. In these three builds the stock **Check for Updates** entry
is gone: it installs upstream's GitHub release, which would replace this fork.

The feature is switched on by `-DTBOT_FW_OTA=1` and `-DTBOT_FW_BOARD=...` (the
`[tbot_fw]` section of `platformio.ini`). `scripts/git_branch.py` then passes
`-DTBOT_FW_BUILD=<Unix time of the HEAD commit>` and replaces any character
of the version outside `[A-Za-z0-9._+-]` (a `/` in a branch name) with `-`,
capped at 64 characters. The build stops if the version still breaks that rule.

## Settings

Under **Settings > General**:

- **Automatic Updates** (on by default).
- **Update Server**: the folder that serves `manifest.json` and the images.
  Default `https://10.0.0.20:8097/fw/`. Also in the web settings page.
- **Check Now**: joins Wi-Fi, checks, and installs what it finds without a
  question. Its value column shows the result of the last check or install.
  With Automatic Updates off, Check Now is the only way anything is fetched.

## When it runs

On the way to sleep, after Sync On Sleep, at most once every 6 hours, with the
battery at 30 % or more (or on external power where the board can tell). It
uses the sleep Wi-Fi join. Murphy installs and then sleeps as planned; the new
slot starts at the next wake. A Launcher build restarts into the updater app,
which installs the image and starts CrossPoint again. A 429 from the server or
a download cut short is tried again 10 minutes later (on the next sleep after
that), at most 3 times, then at the next 6-hour check. Turning Automatic
Updates off stops an automatic download and install at once.

## Contract (v1, shared with the hub, the release tool and the updater app)

- Every image carries the marker `TBOTFW1|<board>|crosspoint|<version>|<build>|`
  once (`TBOT_FW_MARKER` in `src/network/FwAutoUpdater.cpp`). `board` and `app`
  are `[a-z0-9-]{1,32}`, `version` is `[A-Za-z0-9._+-]{1,64}`, `build` is 1 to
  4294967295.
- `GET <server>/manifest.json` (at most 16 KB):
  `{"v":1,"entries":[{"board","app","version","build","size","sha256","file","sig"}]}`.
- `sig` is base64 of a DER ECDSA P-256 signature with SHA-256 over
  `TBOTFW1\n<board>\n<app>\n<version>\n<build>\n<size>\n<sha256>\n`. The public
  key is compiled in (`lib/FwUpdate/FwSignature.cpp`).
- An entry is taken only when board and app match, the signature verifies,
  `build` is greater than the running build, and `file` is exactly
  `<app>-<board>-<build>.bin`. The image is fetched and stored under that
  derived name only. Requests send `Connection: close`; a download stops as
  soon as more than the signed `size` arrives. After the download the size, the
  SHA-256 and the marker (board, app, build) must match. Any failure deletes the
  download and the next check tries again. TLS certificates are not checked; the
  signature carries the trust.
- Launcher handoff: the image goes to `/update/<file>.part`, is verified on the
  card and renamed to `/update/<file>`. The updater is another OTA app partition
  that holds a valid image with a complete marker
  `TBOTFW1|<updater board>|updater|<version>|<build>|` within the image's length. `/update/job.json` is written
  (through `job.json.new`), the boot partition is set to the updater, and the
  device restarts. On the next start CrossPoint reads `/update/result.json`,
  shows the result and deletes the file. A build is not downloaded again only
  when the result says `"retry":false` (a signature, board/app, marker or
  size-versus-slot refusal) or reports success for a build other than the one
  now running. A failure with `"retry":true`, or without the field, is tried
  again at the next check. A failed handoff deletes the image.
- No updater app installed: the image stays on the card, the settings screen
  says it waits for the updater app, and that build is not downloaded again.
- An image larger than the slot is refused before anything is downloaded or
  erased: "Needs a reinstall from Launcher".

## Not in v1

Rollback after a bad boot, delta updates, updating the updater app itself,
updates away from the home network, and growing a Launcher slot.

## Tests

`test/fw_update` covers the manifest parser, the signed string, the decision,
the schedule, retry and battery rules, the download size limit, the marker
scanner, the job file and the result file. `test/test_git_branch_version.py`
checks the version clean-up in `scripts/git_branch.py`. `FwSignatureTest` checks signatures with the wolfCrypt release the
firmware links, using throwaway keys only:

```bash
cmake -S test -B build/test
cmake --build build/test --target FwUpdateTest FwSignatureTest
ctest --test-dir build/test -R 'FwUpdate|FwManifest|FwSignature' --output-on-failure
```
