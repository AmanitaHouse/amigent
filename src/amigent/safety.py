"""Opt-in switches for a server that should do less.

AMIGENT_REQUIRE_TLS, AMIGENT_READ_ONLY and AMIGENT_TESTING.

Unset, empty, 0, false, no or off is off; any other value is on, so a typo in a
switch that adds safety errs on the safe side. Mode flags are read on every
call, never cached. A leaf module: tls, channel, amigactl, power, machines,
server and amigentd all ask it.

AMIGENT_TESTING also keeps a process-local hold after communications loss.
That hold stays until resume() even if the environment variable is later
cleared, so the mode cannot silently fall back to interactive reconnect.

Hold lifecycle (initial implementation):
- Process-local only: terminating or restarting this process clears the hold.
- ATestFramework (or any orchestrator) must keep its own target-taint record.
- Other processes are outside this protection unless they also run with
  AMIGENT_TESTING and share no sockets with this process.
- resume() is for a trusted host-side controller in this same process after
  recovery is authorised. There is no MCP resume tool.
"""

from __future__ import annotations

import os
import threading

from .errors import AmigaError, UncertainCompletion
from .roster import identity

OFF = ("", "0", "false", "no", "off")

# Stable machine-readable markers for MCP tool error text (survive JSON-RPC
# serialisation; clients must not rely on Python exception types).
ERR_UNCERTAIN = "AMIGENT_TESTING_ERR=uncertain_completion"
ERR_NOT_ATTEMPTED = "AMIGENT_TESTING_ERR=not_attempted"
ERR_HELD = "AMIGENT_TESTING_ERR=held"
ERR_UNSUPPORTED = "AMIGENT_TESTING_ERR=unsupported"

_lock = threading.Lock()
_held: set[str] = set()  # Amigas that must not be contacted again until resume()

# Local/config refusals and hold notices — not communications loss.
_NOT_COMMS = (
    "refused the key",
    "wants a key",
    "amigent_require_tls",
    "amigent_read_only",
    "amigent_testing: this amiga is held",
    "amigent_testing_err=held",
    "amigent_testing is set and amigactld",
    "amigent_testing_err=unsupported",
    "speaks protocol",
    "refused a command channel",
    "read_only",
    "command refused",
    "could not write",
    "amigent_exec_err=",
)


def _on(name: str) -> bool:
    return os.environ.get(name, "").strip().lower() not in OFF


def require_tls() -> bool:
    """Every connection to amigentd goes over TLS with the pinned certificate, or not at all."""
    return _on("AMIGENT_REQUIRE_TLS")


def read_only() -> bool:
    """The MCP server offers only tools that change nothing, and the channel refuses the rest."""
    return _on("AMIGENT_READ_ONLY")


def testing() -> bool:
    """No automatic reconnect, repeat, transport fallback or follow-up after a drop."""
    return _on("AMIGENT_TESTING")


def blocks_rediscovery() -> bool:
    """No LAN sweep, address relocate or plain-port diagnostic hello."""
    return require_tls() or testing()


def held(host: str) -> bool:
    """True when this Amiga is blocked after a testing-mode communications loss."""
    with _lock:
        return identity(host) in _held


def guard(host: str) -> None:
    """Refuse further target contact until resume() after a testing-mode loss."""
    if held(host):
        raise AmigaError(
            f"{ERR_HELD} AMIGENT_TESTING: this Amiga is held after a communications "
            "loss; call amigent.safety.resume(...) only after recovery is authorised"
        )


def mark_held(host: str) -> None:
    """Record a hold. Only called while AMIGENT_TESTING is on at the failure."""
    with _lock:
        _held.add(identity(host))


def resume(host: str | None = "") -> list[str]:
    """Clear the hold for one Amiga, or every hold when host is empty or None.

    Returns the identities that were cleared. Does not contact the Amiga.
    Intended for a trusted host-side controller in this process after recovery
    verification — not for general MCP tool use.
    """
    with _lock:
        if host:
            name = identity(host)
            if name in _held:
                _held.discard(name)
                return [name]
            return []
        cleared = sorted(_held)
        _held.clear()
        return cleared


def is_comms_failure(exc: BaseException) -> bool:
    """True when the failure is a broken link / unreachable host, not a daemon refusal."""
    if isinstance(exc, UncertainCompletion):
        return True
    if isinstance(exc, (OSError, EOFError, TimeoutError)):
        return True
    if getattr(exc, "code", None) is not None:
        return False  # the Amiga answered with a DOS/command error
    name = type(exc).__name__
    # Local/config outcomes: not a mid-operation communications drop.
    if name in ("AmigentdRefused", "ReadOnlyRefused", "RegistryError", "TlsRequired", "TlsDown"):
        return False
    msg = str(exc).lower()
    if any(s in msg for s in _NOT_COMMS):
        return False
    if isinstance(exc, AmigaError) or name == "AmigentdError":
        return True
    return False


def fail_closed(host: str, original: BaseException, *, stage: str, sent: bool) -> None:
    """Hold the Amiga and raise; never returns.

    sent=False: the request was not known to have left this PC.
    sent=True: the Amiga may already have run the command (uncertain completion).
    """
    mark_held(host)
    detail = str(original) or type(original).__name__
    common = (
        f"({stage}): {detail}. No reconnect, repeat, fallback, rediscovery or "
        "follow-up was attempted. Call amigent.safety.resume(...) before further "
        "operations on this Amiga."
    )
    if sent:
        raise UncertainCompletion(
            f"{ERR_UNCERTAIN} AMIGENT_TESTING: uncertain completion {common}"
        ) from original
    raise AmigaError(
        f"{ERR_NOT_ATTEMPTED} AMIGENT_TESTING: not attempted {common}"
    ) from original
