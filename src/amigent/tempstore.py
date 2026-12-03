"""Controlled temporary storage for AmiGent-managed EXEC artefacts (Area C).

Confines AmiGent's own EXEC output-capture files to caller-authorised RAM:
locations. Writes performed by the executed application itself are outside
this module — those remain subject to ATestFramework admission rules.

Live assignment resolution (including whether RAM: has been redirected) is
deferred; confinement is enforced on the literal path text the host sends.
"""

from __future__ import annotations

import os
import re
import threading
from dataclasses import dataclass

from .client import join_path
from .errors import AmigaError

# Stable markers for MCP / orchestrator parsing.
ERR_UNAUTHORISED = "AMIGENT_EXEC_ERR=unauthorised_scratch"
ERR_UNSUPPORTED = "AMIGENT_EXEC_ERR=unsupported_daemon"
ERR_OUTPUT_LIMIT = "AMIGENT_EXEC_ERR=output_limit"
ERR_TIMEOUT_LIMIT = "AMIGENT_EXEC_ERR=timeout_limit"
ERR_COLLISION = "AMIGENT_EXEC_ERR=collision"
ERR_MISSING = "AMIGENT_EXEC_ERR=scratch_required"

CLEANUP_REMOVED = "removed"
CLEANUP_RETAINED = "retained"
CLEANUP_UNCERTAIN = "uncertain"

ENV_SCRATCH = "AMIGENT_EXEC_SCRATCH"
ENV_MAX_OUTPUT = "AMIGENT_EXEC_MAX_OUTPUT"
ENV_MAX_TIMEOUT = "AMIGENT_EXEC_MAX_TIMEOUT"

# Wire path fits in the daemon's out[] buffer (see amigentd.c).
MAX_ARTEFACT_PATH = 95

DEFAULT_MAX_OUTPUT = 256 * 1024  # bytes of captured output (Latin-1)
DEFAULT_MAX_TIMEOUT = 120.0  # seconds; admission clamp for testing-compatible EXEC

# Owned AmiGent capture files under an authorised root.
_OWNED = re.compile(r"^amigent-[0-9a-f]+-[0-9]+\.out$", re.I)

_lock = threading.Lock()
_seq = 0
_token = f"{os.getpid():x}"


@dataclass(frozen=True)
class ExecBounds:
    """Admission bounds. Runtime enforcement of Amiga-side growth is limited
    by the existing protocol (output is collected then sent in one reply)."""

    max_output: int
    max_timeout: float


@dataclass(frozen=True)
class ScratchPlan:
    """Host-side plan for one confined EXEC."""

    root: str
    artefact: str
    bounds: ExecBounds


def _env_int(name: str, default: int) -> int:
    raw = os.environ.get(name, "").strip()
    if not raw:
        return default
    try:
        value = int(raw, 10)
    except ValueError as e:
        raise AmigaError(f"{ERR_UNAUTHORISED} invalid {name}={raw!r}") from e
    if value <= 0:
        raise AmigaError(f"{ERR_UNAUTHORISED} {name} must be positive")
    return value


def _env_float(name: str, default: float) -> float:
    raw = os.environ.get(name, "").strip()
    if not raw:
        return default
    try:
        value = float(raw)
    except ValueError as e:
        raise AmigaError(f"{ERR_UNAUTHORISED} invalid {name}={raw!r}") from e
    if value <= 0:
        raise AmigaError(f"{ERR_UNAUTHORISED} {name} must be positive")
    return value


def bounds() -> ExecBounds:
    return ExecBounds(
        max_output=_env_int(ENV_MAX_OUTPUT, DEFAULT_MAX_OUTPUT),
        max_timeout=_env_float(ENV_MAX_TIMEOUT, DEFAULT_MAX_TIMEOUT),
    )


def normalize_root(path: str) -> str:
    """Return a canonical authorised RAM: directory root, or raise."""
    if path is None:
        raise AmigaError(f"{ERR_UNAUTHORISED} scratch root is missing")
    text = path.strip().replace("\\", "/")
    if not text:
        raise AmigaError(f"{ERR_UNAUTHORISED} scratch root is empty")
    if "\0" in text or "\n" in text or "\r" in text or "\t" in text:
        raise AmigaError(f"{ERR_UNAUTHORISED} scratch root has control characters")
    if text.lower().startswith("t:"):
        raise AmigaError(
            f"{ERR_UNAUTHORISED} T: is not an authorised scratch root; "
            "AmiGent does not treat the live T: assignment as volatile"
        )
    if not text.lower().startswith("ram:"):
        raise AmigaError(
            f"{ERR_UNAUTHORISED} scratch root must be under RAM: (got {path!r})"
        )
    # Preserve the caller's RAM: spelling only for the volume; rest as given.
    body = text[4:]
    if body.startswith("/"):
        raise AmigaError(f"{ERR_UNAUTHORISED} scratch root must not use RAM:/")
    if ":" in body:
        raise AmigaError(
            f"{ERR_UNAUTHORISED} scratch root must not contain further volume marks"
        )
    if ".." in body.split("/"):
        raise AmigaError(f"{ERR_UNAUTHORISED} scratch root must not contain ..")
    if "//" in body:
        raise AmigaError(f"{ERR_UNAUTHORISED} scratch root must not contain empty path parts")
    # Force the volume prefix to RAM: so the daemon's case check matches policy.
    root = "RAM:" + body
    if not root.endswith((":", "/")):
        root += "/"
    if len(root) >= MAX_ARTEFACT_PATH:
        raise AmigaError(f"{ERR_UNAUTHORISED} scratch root is too long for the wire")
    return root


def validate_artefact(path: str, root: str | None = None) -> str:
    """Validate a full owned artefact path under an authorised root."""
    if path is None or not str(path).strip():
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact path is empty")
    text = path.strip().replace("\\", "/")
    if not text.lower().startswith("ram:"):
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact must be under RAM: (got {path!r})")
    body = text[4:]
    if ":" in body or ".." in body.split("/") or "//" in body or "\0" in text:
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact path is not confined")
    name = body.rsplit("/", 1)[-1]
    if not _OWNED.match(name):
        raise AmigaError(
            f"{ERR_UNAUTHORISED} artefact name must match amigent-<token>-<n>.out"
        )
    normalised = "RAM:" + body
    if len(normalised) > MAX_ARTEFACT_PATH:
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact path is too long for the wire")
    if root is not None:
        expected = normalize_root(root)
        if not normalised.lower().startswith(expected.lower()):
            raise AmigaError(
                f"{ERR_UNAUTHORISED} artefact {normalised!r} is outside root {expected!r}"
            )
    return normalised


def allocate_artefact(root: str) -> str:
    """Allocate a new owned artefact path under root (does not contact the Amiga)."""
    base = normalize_root(root)
    with _lock:
        global _seq
        _seq += 1
        seq = _seq
    path = join_path(base, f"amigent-{_token}-{seq}.out")
    return validate_artefact(path, base)


def plan(scratch: str | None = None, *, require: bool = False) -> ScratchPlan | None:
    """Build a scratch plan.

    require=True (testing-compatible EXEC): a root must come from *scratch* or
    AMIGENT_EXEC_SCRATCH; missing/unauthorised roots fail closed.

    require=False: empty scratch means classic interactive T: capture (None).
    An explicit scratch still fails closed if unauthorised.
    """
    chosen = (scratch or "").strip() or os.environ.get(ENV_SCRATCH, "").strip()
    if not chosen:
        if require:
            raise AmigaError(
                f"{ERR_MISSING} testing-compatible EXEC needs an authorised "
                f"RAM: scratch root via scratch= or {ENV_SCRATCH}"
            )
        return None
    root = normalize_root(chosen)
    return ScratchPlan(root=root, artefact=allocate_artefact(root), bounds=bounds())


def admit_timeout(timeout: float | None, limit: float) -> float | None:
    """Admission check for duration. None means no wire timeout (interactive)."""
    if timeout is None:
        return None
    value = float(timeout)
    if value < 0:
        raise AmigaError(f"{ERR_TIMEOUT_LIMIT} timeout must not be negative")
    if value > limit:
        raise AmigaError(
            f"{ERR_TIMEOUT_LIMIT} timeout {value:g}s exceeds admission limit {limit:g}s"
        )
    return value


def enforce_output(output: str, limit: int) -> None:
    """Runtime check on captured output size (bytes as sent on the wire)."""
    size = len(output.encode("iso-8859-1", errors="replace"))
    if size > limit:
        raise AmigaError(
            f"{ERR_OUTPUT_LIMIT} captured output {size} bytes exceeds limit {limit}"
        )


def ownership_pattern(root: str) -> str:
    """Documented inventory pattern for operator-authorised recovery."""
    return join_path(normalize_root(root), "amigent-*-*.out")


def annotate(message: str, *, artefact: str, cleanup: str) -> str:
    return (
        f"{message} AMIGENT_EXEC_ARTEFACT={artefact} "
        f"AMIGENT_EXEC_CLEANUP={cleanup}"
    )
