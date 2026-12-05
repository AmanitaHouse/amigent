# Option D — standalone SystemTags FileHandle harness

## Purpose

Executable native proof vehicle for C-REQ-3 option D, **separate from**
`amigentd`. Uses a real DOS `FileHandle` whose `fh_Type` MsgPort handles
`ACTION_WRITE` / flush / end via `amigent_bounded_sink_write()`.

## Build

```bash
m68k-amigaos-gcc -O2 -m68020 -noixemul -s \
  -o out/bounded_output_systemtags_harness \
  tests/native/amiga/bounded_output_systemtags_harness.c
```

Produces an Amiga Hunk binary. Does not modify production daemon sources.

## Run prerequisites (AmigaOS 3.9 recommended)

1. AmigaOS 3.9 (or documented compatible) environment with working `SystemTags`,
   `Echo` (internal), `NIL:`, and CLI.
2. Copy `bounded_output_systemtags_harness` to a shell path (e.g. `RAM:` or `C:`).
3. From CLI: `bounded_output_systemtags_harness`
4. Expect `ALL PASS` and per-case lines; non-zero exit on failure.

### Emulator note

WinUAE / AmiKit AmigaOS 3.x configs may be used as an **isolated disposable**
host for this binary. **Do not** treat AmigaOS 3.9 emulator success as ApolloOS
R10 verification. ApolloOS R10 requires a separate native or authorised path.

## Cases

| Case | Intent |
| --- | --- |
| `alloc_bound` | Capture allocation including DOS buffer overhead is modest |
| `exact_limit` | Fill exactly to ceiling; one-past fails; no growth |
| `echo_oracle` | `SystemTags("Echo ATEST_ORACLE_OK")` → rc 0 + exact stdout |
| `over_limit_flood_finite` | Finite Write flood trips ceiling; sticky fail; post-trip Echo rc recorded without claiming termination |

## Explicit non-claims

- Write failure ≠ verified command termination.
- Host-only / FakeAmiga tests do not satisfy this harness.
- `resource_safe_ready()` stays false until this (or equivalent) passes on a
  real AmigaOS/ApolloOS runtime and daemon integration is accepted separately.
