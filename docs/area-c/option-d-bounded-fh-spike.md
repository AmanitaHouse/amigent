# C-REQ-3 option D spike (bounded output FileHandle / Write sink)

Base: `594a6ef` (draft PR #32). Branch: `spike/creq3-option-d-bounded-fh` (PR #33).

## Result

- Host Write-ceiling logic: **feasible** (`tests/native/test_bounded_output_fh_harness.c` → ok).
- m68k cross-build of spike + SystemTags harness + flood writer: **ok**.
- Native SystemTags + custom FileHandle on AmigaOS 3.1 (WinUAE disposable): **PASS** (R92/R93).
- ApolloOS R10: **not verified**.
- `resource_safe_ready()` remains **false**. Do not merge as C-REQ-3 complete.

## Files

- `src/native/amiga/daemon/bounded_output_fh.h`
- `tests/native/test_bounded_output_fh_harness.c`
- `tests/native/amiga/bounded_output_fh_spike.c`
- `tests/native/amiga/bounded_output_systemtags_harness.c`
- `tests/native/amiga/bounded_flood_writer.c`
- `docs/area-c/option-d-native-systemtags-harness.md`

ATestFramework tracking: `docs/discovery/phase3-area-c-option-d-feasibility.md`.
