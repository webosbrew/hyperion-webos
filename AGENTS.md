# Working on hyperion-webos

Read [CONTRIBUTING.md](CONTRIBUTING.md) and its
[AI guidelines](CONTRIBUTING.md#ai-guidelines) first.
Use English only for issue and PR titles, descriptions and comments.

- Start with one observed failure or requested outcome. Leave the opening
  statement and its checkbox to the submitter. Ask for missing observations.
  Distinguish a hypothesis from a result verified on a named TV and firmware.
- Trace changes through `src/` (service, settings and clients), `unicapture/`
  (capture loop and conversion) and `unicapture/backends/` as needed. Keep
  the diff local. Handle PicCap UI or packaging separately in its repo.
- Preserve the ARM target, fallback when a backend is missing, independent
  video/UI capture and pre-3.5 `LSRegisterPubPriv` support. Keep the Luna API,
  CLI, settings and `src/quirks.h` bit values compatible with older clients.
- For capture changes check frame ownership, callback lifetime and cleanup
  on failure, stop and restart. Keep workarounds specific to the affected
  backend. Avoid new per-frame logging or allocations without measurements.
- Follow the [checks for this change](CONTRIBUTING.md#check-the-change).
  Use clang-format 14 on touched code. Report exactly what was built, run
  or left untested. Don't run commands on a TV without permission.
- Review the full diff and `git status --short`. Exclude unrelated edits,
  generated headers, binaries, logs, screenshots and submodule changes.
  The service version comes from Git. Don't bump CMake's project version.
