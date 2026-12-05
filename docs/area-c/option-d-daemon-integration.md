# Option D — daemon integration (draft confined EXEC)

## What changed

Confined EXEC (`arg=1`) no longer opens an unbounded scratch file for
`SYS_Output`. It uses `amigent_bounded_capture_open()`:

- Handler owns MsgPort (Wait + `tc_UserData` handshake).
- Hard Write ceiling during SystemTags; sticky `overflow_tripped`.
- Materialise accepted bytes into the owned scratch path, then Close with
  shutdown acknowledgement before freeing store/DOS buffer.
- `NP_CloseOutput FALSE`; error stream is `NIL:` (not capture).
- Sticky overflow refuses the send with `output limit` (same wire as oversize),
  independent of command return code; evidence retained via abandon.
- Classic interactive EXEC (`arg=0`) keeps historical `T:` Open + shared NP_Error.

## Ownership rules

- No free of shared capture buffers without positive shutdown ack.
- Uncertain shutdown ⇒ leak conservatively; session not reused.
- Flush/Close outcomes are recorded honestly (not inferred from `!tripped`).
- Overhead accounts for store, DOS buffer, **4096-byte handler stack**,
  process band, and FileHandle band.

## Non-claims

- Bounded capture ≠ arbitrary-command resource safety.
- AmigaOS 3.1 success ≠ ApolloOS R10.
- `resource_safe_ready()` stays false until review + ApolloOS plan execution.
