# C-REQ-3 option D spike (bounded output FileHandle / Write sink)

Base: `594a6ef` (draft PR #32). Branch: `spike/creq3-option-d-bounded-fh` (PR #33).

## Result

- Host Write-ceiling logic: **feasible**.
- m68k cross-build + Apollo `-nostdlib` full `amigentd.apollo` link: **ok**.
- Standalone AmigaOS 3.1 native harness (R94 finalize/metrics): **ALL PASS**.
- Integrated disposable WinUAE protocol (`c_exec`/`runner_main`/`send_output`)
  on private `127.0.0.1:16801` bsdsocket_emu: **10/10 PASS** (R94/R95/R96).
- Classic interactive EXEC path: **unchanged**.
- ApolloOS R10: **not executed** (plan revised: standalone vs integrated tracks;
  no classic unconfined EXEC on physical target).
- `resource_safe_ready()` remains **false**. PRs #32/#33 stay draft.

## R94 / R95 / R96

- Finalize before materialise; independent rc / capture / materialise / cleanup.
- Orphan handover copies sig/name before Permit; never touch `r` when orphaned.
- Positive finite admit + simultaneous budget; uncertain-session gate.
- ROM/resident RAM: accepted via live `dol_Task` when Handler/SegList cleared.

## Files

- `src/native/amiga/daemon/bounded_output_fh.h`
- `src/native/amiga/daemon/bounded_output_capture.h`
- `src/native/amiga/daemon/amigentd.c`
- `tests/native/amiga/bounded_output_systemtags_harness.c`
- `tests/native/amiga/bounded_daemon_capture_smoke.c`
- `docs/area-c/option-d-daemon-integration.md`
- `docs/area-c/option-d-native-systemtags-harness.md`
