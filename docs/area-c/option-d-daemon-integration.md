# Option D — daemon integration (draft confined EXEC)

## R94/R95/R96 residual

1. **Finalize** — Flush, Close, handler shutdown ack (final shared-state handover),
   then latch authoritative `final_*` metrics. Unexpected Flush/Close failure
   (non-overflow) → `capture io failure` / incomplete; overflow Flush while
   tripped is recorded as `overflow_flush` and does not masquerade as success
   without trip handling.
2. **Materialise** — Write final store; **Close** outcome recorded (`mat_close_ok`).
3. **send_output** — Copy failure category before `FreeVec(r)`; require
   `size == final_store_len` before transmission; sticky overflow still
   `output limit`.
4. **Handler exit** — Clear parent/sig, set `dead` (handover), signal using
   locals only; `signal_die` re-checks against exit; uncertain detaches parent.
5. **Admit** — Explicit `AMIGENT_BOUND_CEILING_MAX`; overflow-safe budget;
   exclusive `confined_live` through runner completion including orphan;
   any `uncertain_live` blocks further confined admits.
6. **RAM:** — `ram-handler` path or SegList = verified; empty Handler+SegList
   with live task requires create/delete probe (operator-attested bound).
   Arbitrary `dol_Task` alone is not volatility proof.

## Non-claims

- Bounded capture ≠ arbitrary-command resource safety.
- `resource_safe_ready()` stays false. PRs #32/#33 remain draft.
- Reconnect/post-orphan disposable tests ≠ ATF halt-on-uncertainty exception.
