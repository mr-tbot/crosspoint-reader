# Board notes

Device pages for boards whose support lives on this branch and has not run on
hardware yet. Each page says what is built and why, the key map, the order to
bring the board up on a bench, and what is left.

- [Murphy M3](murphy-m3.md): `pio run -e murphy`
- [LilyGo T-Deck Pro, hardware V1.0](lilygo-tdeck-pro-v10.md): `pio run -e tdeckpro_v10`,
  `pio run -e tdeckpro_v10-launcher`

## FreeInk SDK revision

Both boards need FreeInk SDK work that is not in Free-Ink's repository yet:
branch `tbot/small-panel-boards` (upstream main `0a463016` plus the Murphy M3
rework, the T-Deck Pro V1.0 support and the T5 S3 clean waveform). The
`freeink-sdk` submodule is pinned to a commit of that branch, but `.gitmodules`
still names Free-Ink, so a fresh clone cannot fetch it from there. The branch is
on the fork; these two commands, run in a fresh clone of this branch, fetch the
pinned commit from the fork without changing `.gitmodules`:

```sh
git config submodule.freeink-sdk.url https://github.com/mr-tbot/freeink-sdk.git
git submodule update --init freeink-sdk
```

In a checkout whose submodule was already cloned from Free-Ink, the submodule
keeps fetching from Free-Ink; fetch the branch into it directly instead, then
check out the pin with `git submodule update freeink-sdk`:

```sh
git -C freeink-sdk fetch https://github.com/mr-tbot/freeink-sdk.git tbot/small-panel-boards
```
