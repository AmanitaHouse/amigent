# Option D — standalone SystemTags harness (R94/R95/R96)

Uses reusable `bounded_output_capture.h` with finalize-before-materialise and
heap-owned capture state. See `option-d-daemon-integration.md`.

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
3.1. Accepted oracle / smoke uses external `C:Echo` (subject to command
availability and independent oracle confirmation).

## Assertions

- Post-flush `final_written` / `final_tripped` / `final_store_len`
- Exact materialised file bytes == final store
- Budget admit / refuse-zero / echo reserve
- Sticky overflow independent of command `rc`

## Native protocol verification

Harness + daemon-capture smoke exercise the capture module. Full
`c_exec` / `runner_main` / `send_output` path is verified separately on the
disposable WinUAE environment with a private isolated host-emulator network.
