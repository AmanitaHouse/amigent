# Option D — standalone SystemTags harness (R92/R93)

Uses reusable `bounded_output_capture.h`. See daemon integration notes in
`option-d-daemon-integration.md`.

## Build

```bash
m68k-amigaos-gcc -O2 -m68020 -noixemul -s \
  -o out/bounded_output_systemtags_harness \
  tests/native/amiga/bounded_output_systemtags_harness.c
m68k-amigaos-gcc -O2 -m68020 -noixemul -s \
  -o out/bounded_flood_writer tests/native/amiga/bounded_flood_writer.c
m68k-amigaos-gcc -O2 -m68020 -noixemul -s \
  -o out/bounded_daemon_capture_smoke \
  tests/native/amiga/bounded_daemon_capture_smoke.c
```

## Echo note

Shell-internal `Echo` did not deliver bytes to custom `SYS_Output` on AmigaOS
3.1. Accepted oracle / smoke uses external `C:Echo`.

## Native regression (disposable WinUAE)

Harness + daemon-capture smoke: **ALL PASS** after ownership reuse (handler
stack accounted as 4096). Not a repeat of the original feasibility experiment
for its own sake — focused regression of the reusable module.
