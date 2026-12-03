"""Opt-in switches for a server that should do less.

AMIGENT_REQUIRE_TLS, AMIGENT_READ_ONLY and AMIGENT_TESTING.

Unset, empty, 0, false, no or off is off; any other value is on, so a typo in a
switch that adds safety errs on the safe side. Mode flags are read on every
call, never cached. A leaf module: tls, channel, amigactl, power, machines,
server and amigentd all ask it.

AMIGENT_TESTING also keeps a process-local hold after communications loss.
That hold stays until resume() even if the environment variable is later
cleared, so the mode cannot silently fall back to interactive reconnect.
"""

from __future__ import annotations

import os
import threading

from .errors import AmigaError, UncertainCompletion
from .roster import identity

OFF = ("", "0", "false", "no", "off")

_lock = threading.Lock()
_held: set[str] = set()  # Amigas that must not be contacted again until resume()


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


def held(host: str) -> bool:
    """True when this Amiga is blocked after a testing-mode communications loss."""
    with _lock:
        return identity(host) in _held


def guard(host: str) -> None:
    """Refuse further target contact until resume() after a testing-mode loss."""
    if held(host):
        raise AmigaError(
            "AMIGENT_TESTING: this Amiga is held after a communications loss; "
            "call amigent.safety.resume(...) only after recovery is authorised"
        )


def mark_held(host: str) -> None:
    """Record a hold. Only called while AMIGENT_TESTING is on."""
    with _lock:
        _held.add(identity(host))


def resume(host: str | None = "") -> list[str]:
    """Clear the hold for one Amiga, or every hold when host is empty or None.

    Returns the identities that were cleared. Does not contact the Amiga.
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


def fail_closed(host: str, original: BaseException, *, stage: str, sent: bool) -> None:
    """Hold the Amiga and raise; never returns.

    sent=False: the request was not known to have left this PC.
    sent=True: the Amiga may already have run the command (uncertain completion).
    """
    mark_held(host)
    detail = str(original) or type(original).__name__
    common = (
        f"({stage}): {detail}. No reconnect, repeat, fallback or follow-up was "
        "attempted. Call amigent.safety.resume(...) before further operations "
        "on this Amiga."
    )
    if sent:
        raise UncertainCompletion(f"AMIGENT_TESTING: uncertain completion {common}") from original
    raise AmigaError(f"AMIGENT_TESTING: not attempted {common}") from original
