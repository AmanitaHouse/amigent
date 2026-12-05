# Option D — daemon integration (draft confined EXEC)

## What changed (R94/R95/R96)

Confined EXEC (`arg=1`) uses `amigent_bounded_capture_*` with positive finite
admission before allocation:

1. `amigent_bound_admit(ceiling)` — refuse zero ceiling, refuse when uncertain
   sessions are at cap, refuse when free mem cannot cover simultaneous budget.
2. Open bounded SYS_Output FH; open error stream as `NIL:` and record whether
   that open succeeded (do not assume filtered `NP_Error` tags guarantee NIL:
   routing — capture rides on SYS_Output alone).
3. `SystemTags` with `NP_CloseOutput FALSE`.
4. **Finalize** — Flush/Close, retain authoritative `final_*` evidence, await
   handler shutdown ack (final shared-state ownership handover).
5. **Materialise** final store bytes into owned scratch.
6. **Release** parent-owned buffers only after successful finalize.

Command `rc`, capture completion, materialisation, and cleanup status are
independent. Uncertain handler shutdown or incomplete capture refuses ordinary
EXEC success (`capture uncertain` / `capture incomplete` / materialise fault).
Sticky overflow still refuses send with `output limit`, independent of `rc`.

## Ownership (R95)

- `c_exec` copies channel-owned values (`sig`, `name`) before orphan handover;
  never accesses `r` after `Permit` when orphaned.
- Shutdown acknowledgement ends shared capture ownership — no further handler
  accesses.
- Startup failure when the handler has already exited does not signal a stale
  process pointer (`amigent_bound_signal_die`).
- Uncertain sessions retain full capture state (not buffers alone) and gate
  further admissions (`AMIGENT_BOUND_UNCERTAIN_MAX`).
- Harness/smoke allocate capture via `AllocVec` (not stack).

## Budget (R96)

`amigent_bound_budget_bytes(ceiling)` accounts for:

- simultaneous capture store + RAM scratch materialisation twin (`2 * ceiling`)
- handler stack 4096, runner stack 8192, command stack 65536
- process/FH bands, default DOS buffer band, protocol band

`amigent_bound_echo_reserve()` is the minimum reserve for the narrow Echo test
(Echo capture + safety margin). Bounded capture ≠ arbitrary-command resource
safety.

## Non-claims

- AmigaOS 3.1 success ≠ ApolloOS R10.
- `resource_safe_ready()` stays false until review + ApolloOS plan execution.
- PRs #32/#33 remain draft/unmerged.
