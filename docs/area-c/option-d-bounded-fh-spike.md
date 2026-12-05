# C-REQ-3 option D spike (bounded output FileHandle / Write sink)

Base: `594a6ef` (draft PR #32). Branch: `spike/creq3-option-d-bounded-fh` (PR #33).

## Result

- Host Write-ceiling logic: **feasible**.
- m68k cross-build + Apollo `-nostdlib` `amigentd.o` compile: **ok**.
- Standalone AmigaOS 3.1 native harness: **accepted**.
- Reusable `bounded_output_capture.h` + confined `runner_main` integration: **on this branch**.
- Classic interactive EXEC path: **unchanged**.
- ApolloOS R10: **not executed** (plan only).
- `resource_safe_ready()` remains **false**. PRs #32/#33 stay draft.

## Files

- `src/native/amiga/daemon/bounded_output_fh.h`
- `src/native/amiga/daemon/bounded_output_capture.h`
- `src/native/amiga/daemon/amigentd.c` (confined SYS_Output → bounded capture)
- `tests/native/test_bounded_output_fh_harness.c`
- `tests/native/amiga/bounded_output_systemtags_harness.c`
- `tests/native/amiga/bounded_flood_writer.c`
- `tests/native/amiga/bounded_daemon_capture_smoke.c`
- `docs/area-c/option-d-native-systemtags-harness.md`
- `docs/area-c/option-d-daemon-integration.md`
