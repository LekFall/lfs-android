# Release verification

This is a checklist for maintainers and testers, not a claim that every item has passed.

## Current baseline

Build 14 (`1.0.0-alpha`, commit `795084aa43312d7f6f06a9a8df79bcf63fb33557`) is an experimental pre-release. The released APK and corresponding-source archive are linked from the release page. Linux/Mesa rendering and driving on Blackwood, and 38 shader tests, were reported passing. The full Android device test and end-to-end online test remain outstanding. Prior 40–50 FPS observations on Helio G99 do not establish build 14 performance.

## Device smoke test

- [ ] Back up game data; install over the earlier alpha without clearing storage.
- [ ] Launch with existing game data and test a separate clean import where feasible.
- [ ] Verify menu, car selection, Blackwood loading, first visible 3D frame and normal race start; no persistent black screen or loading message over a running race.
- [ ] Drive, steer, brake, shift, check audio and touch/menu HUD.
- [ ] Try Performance, Balanced and Quality; record FPS, resolution, device, track and duration.
- [ ] Background and resume a solo session; verify no stuck inputs or broken surface.
- [ ] Export diagnostics; review privacy filtering before sharing.
- [ ] Record license activation, multiplayer, mods and larger tracks separately if legally available; mark untested features as such.

## Build and distribution

- [ ] Build from a clean checkout using the documented toolchain and pinned Unicorn; record the exact commands and any manual steps.
- [ ] Run native regression tests, including Flat Arena and SoftMMU. Record failures or environmental restrictions.
- [ ] Inspect APK manifest, ABI, certificate, zip alignment, actual dependencies and contents.
- [ ] Verify no proprietary game files, secrets or signing keys in public history or release artifacts.
- [ ] Verify the archive contains corresponding sources, pinned Unicorn, patches, build scripts and required license notices; test its build instructions.
- [ ] Verify APK and source SHA-256 after downloading from GitHub.
- [ ] Keep the automatic installer disabled in distributed builds pending clarification of download terms.
- [ ] Retain the signing key securely offline; decide stable release key migration separately.
- [ ] Keep pre-release notes accurate and identify the exact binary source commit. Documentation-only commits can follow a tagged binary without moving its tag.
- [ ] Obtain maintainer approval before changing repository visibility or distributing a new binary.

A public alpha can explicitly list unsupported features. A stable release requires broader real-device coverage and resolution of critical failures; a Linux test alone does not establish Android compatibility.
