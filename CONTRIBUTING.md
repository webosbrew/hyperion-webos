# Contributing to hyperion-webos

Use **hyperion-webos** if the preview is black, the picture freezes or
the LEDs react to TV menus but ignore the video. This service captures
the TV picture and sends it to Hyperion or HyperHDR.
For problems installing the app, using the remote or saving settings, use
[PicCap](https://github.com/TBSniller/piccap/issues/new/choose).
If you're unsure, report it once where it seems to fit. We'll help you find the right place.

## Start with the problem

Use **English only** for issue and pull request titles, descriptions and comments.
Search [open and closed issues](https://github.com/webosbrew/hyperion-webos/issues?q=is%3Aissue)
and [pull requests](https://github.com/webosbrew/hyperion-webos/pulls?q=is%3Apr).
Give one concrete example of what happened and why it matters.

> When I play a video, the LEDs go dark. They still change colour when I
> open the TV menu, and everything works when I switch to HDMI.

Give the shortest steps, expected result and [setup details](README.md#issues-reporting).
Tell us if it affects the video, the TV menus or both. If one input works
and another fails, that comparison helps. You don't need to know why.

## AI guidelines

The checkbox applies **only to the first answer** in an issue or the opening
problem description in a PR. Write that part in your own words, without AI.
One or two sentences in plain English are enough.

You can use AI for the rest, including supporting details, code and tests. Follow
[webOS Brew’s guide to contributing with AI](https://www.webosbrew.org/develop/guides/contributing-with-ai/).
Say where AI helped and what you verified. Review the full diff and be ready
to explain each change. Leave out chat transcripts and generated reports.

## Keep the change small

- One PR should solve one problem. Keep the fix, relevant tests and necessary
  docs together. Split independent changes such as a new backend and a socket
  fix. Avoid unrelated formatting, dependency and submodule updates.
- Discuss new backends and interface changes in an issue first. Link related
  work, including any separate PicCap PR. Explain why this fix fits the
  observed problem. Skip the file-by-file summary. We may ask for a smaller
  diff or clearer use case.
- Attach redacted log excerpts, screenshots and clips directly to GitHub.
  Keep review evidence, frame dumps and build output out of Git.

## Keep older TVs working

- Keep the [webOS 3.x backends](README.md#backends) (`libdile_vt` and `libgm`)
  working alongside `libvtcapture` and `libhalgal` on newer TVs. Handle missing
  libraries and symbols, preserve automatic fallback and allow UI and video
  capture to be disabled independently. Limit workarounds to affected models.
  Verify capture on the TV before claiming support for a new model.
- Keep the ARM build compatible with the project's webOS toolchain. Preserve
  legacy Luna registration before webOS 3.5, existing CLI flags, saved settings,
  quirk bit values and the Luna messages PicCap uses.
- For changes to the rooted service, follow the
  [webOS Brew publishing guidelines](https://www.webosbrew.org/develop/guides/publishing/guidelines/).
  Keep PicCap autostart reversible via the existing symlink. Test missing
  targets, repeated starts and removal when changing it.

## Check the change

Report the checks you ran, results and any gaps. Add a focused regression
test where possible.

- Use the [build instructions](README.md#building) with buildroot-nc4 and a
  recursive checkout. CI builds the service and all four backends in Debug
  and Release. Check [formatting](README.md#code-style--linting) on touched code.
- For frame rate logic, run this host test from the repo root.

  ```sh
  mkdir -p build
  cc -Iunicapture tests/rate_check_test.c unicapture/rate_check.c -o build/rate_check_test
  ./build/rate_check_test
  ```

- For runtime changes, compare before and after on a real TV. Include model,
  webOS, firmware, source, backends and relevant settings. Exercise affected
  transitions such as standby, a source switch or server reconnect. If hardware
  is unavailable, state which checks remain and how to run them.

## Versioning

[GenerateVersionHeader.cmake](GenerateVersionHeader.cmake) derives the service
version from Git. Leave the CMake project version alone and keep the generated
`version.h` out of Git. Report `./hyperion-webos --version` or the commit you
tested. PicCap updates its submodule pin and app version in its own repo.
