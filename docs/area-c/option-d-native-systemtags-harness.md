# Option D — standalone SystemTags FileHandle harness (R92/R93)

## Purpose

Executable native proof vehicle for C-REQ-3 option D, **separate from**
`amigentd`. Uses a real DOS `FileHandle` whose `fh_Type` MsgPort handles
`ACTION_WRITE` / flush / end via `amigent_bounded_sink_write()`.

`resource_safe_ready()` stays **false**. No production daemon changes.

## Build

```bash
m68k-amigaos-gcc -O2 -m68020 -noixemul -s \
  -o out/bounded_output_systemtags_harness \
  tests/native/amiga/bounded_output_systemtags_harness.c
m68k-amigaos-gcc -O2 -m68020 -noixemul -s \
  -o out/bounded_flood_writer \
  tests/native/amiga/bounded_flood_writer.c
```

Produces Amiga Hunk binaries.

## R92 — ownership and lifetime

- Handler task creates its own `MsgPort` (signal owned by handler).
- Explicit ready / dead handshakes (finite Delay poll — not Delay-as-startup).
- `fh_Buf` is a BPTR; `fh_Pos` / `fh_End` are offsets (or -1 when unbuffered).
- Snapshot capture **before** `Close()`; `Close()` deallocates the FileHandle
  — no use-after-close / no duplicate `FreeDosObject`.
- Parent frees store/dosbuf only after positive shutdown acknowledgement;
  otherwise fail closed without unsafe free.
- `pr_WindowPtr = (APTR)-1` so `ERROR_DISK_FULL` does not raise a requester.

## R93 — verification completeness

| Case | Intent |
| --- | --- |
| `alloc_accounting` | store / dosbuf / handler band accounted separately |
| `dos_exact_span` | exact-limit + spanning rejection via DOS `Write` |
| `buffered_flush` | buffered path respects ceiling across Flush/Close |
| `echo_oracle` | `SystemTags("C:Echo ATEST_ORACLE_OK")` → rc 0 + exact stdout (≤1 trailing CR/LF/CRLF) |
| `systemtags_flood_writer` | finite `bounded_flood_writer` via SystemTags; sticky overflow ≠ termination |

Requires `NIL:`. Per-case: packet counts, accepted/rejected bytes, overflow,
return code, close/shutdown flags.

### Echo note

Shell-internal `Echo` did not deliver bytes to custom `SYS_Output` on AmigaOS
3.1 under SystemTags. External `C:Echo` (GetArgStr-based) is required for the
oracle case. Trailing-EOL match remains the locked oracle rule.

## Native AmigaOS 3.1 result (WinUAE disposable A4000Test)

| Field | Value |
| --- | --- |
| OS | Kickstart 40.68 / Workbench 40.42 |
| dos.library | 40.3 |
| Harness SHA-256 | `4fd554be310299024ef6399bf56a18e69daed714399bb7f33fb858c7ca10597b` |
| Result | `ALL PASS` |
| Termination | UserStartup marker start→done; `uae-configuration SPC_QUIT` |

**Not ApolloOS R10.** Emulator success does not satisfy ApolloOS verification.

## Explicit non-claims

- Write failure ≠ verified command termination.
- Host-only / FakeAmiga tests do not satisfy native C-REQ-3 alone.
- Daemon integration and `resource_safe_ready()==true` remain open.
