# Option D — daemon integration (draft confined EXEC)

## R97 — exclusive reservation ownership

1. **New-execution admission** — `amigent_bound_reserve(ceiling, budget, owner)`
   acquires the exclusive slot bound to the admitted `struct run *`.
2. **Owned-reservation validation** — `amigent_bound_owned_ok` lets the owner
   proceed (runner + `capture_open`); competing reserves are refused (`exec capture busy`).
3. **Lifetime lifetime** — held through transmission, cleanup, and orphan
   dispose (`release_run_reservation`); not released at command completion alone.
4. **Handler signals** — `parent_sig` preserved until parent `FreeSignal` after
   ack; parent pointer detached before Signal so no late signal to a departed parent.
5. **RAM volatility** — Handler BSTR `ram-handler` (non-mutating). Cleared path
   requires operator attestation via shared Lock of `S:amigent.ram-volatile`.
   No `RAM:.amigent-volprobe` create/delete; SegList alone is insufficient.

## Prior residual (R94–R96)

Finalize metrics after Flush/Close/handover; unexpected I/O vs overflow;
`mat_close_ok` + exact length before send; copy failure category before
`FreeVec(r)`; ceiling/overflow-safe budget arithmetic.

## Non-claims

- Bounded capture ≠ arbitrary-command resource safety.
- `resource_safe_ready()` stays false. PRs #32/#33 remain draft.
- Reconnect/post-orphan disposable tests ≠ ATF halt-on-uncertainty exception.

## Daemon scope freeze

R97 exclusive-admission correction and native integrated protocol milestone accepted.
Further AmiGent work on this spike is limited to the physical standalone harness /
capture sync supporting the ApolloOS proposal. No further confined-EXEC daemon
feature work under this freeze.
