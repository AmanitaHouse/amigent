"""Controlled temporary storage for AmiGent-managed EXEC artefacts (Area C).

Confines AmiGent's own EXEC output-capture files to caller-authorised RAM:
locations under an exclusive per-run namespace. Writes performed by the
executed application itself remain outside this module.

C-REQ-3 architectural blocker: SystemTags `SYS_Output` capture is a growing
file for the whole command duration. Host timeouts, reply-size refusals and
post-receive checks are *not* hard runtime storage limits. Confined EXEC is
therefore incomplete for resource-safe testing admission; call
`refuse_resource_safe_admission()` (or treat `resource_safe_ready()` as false)
before any orchestrator admits EXEC as resource-bounded. ATestFramework work
must not wait on Area C completion.
"""

from __future__ import annotations

import math
import os
import re
import struct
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
ERR_VOLATILE = "AMIGENT_EXEC_ERR=volatile_unconfirmed"
ERR_CREQ3 = "AMIGENT_EXEC_ERR=creq3_unbounded_during_run"

CLEANUP_REMOVED = "removed"
CLEANUP_RETAINED = "retained"
CLEANUP_UNCERTAIN = "uncertain"

# Wire cleanup byte (confined EXEC reply).
WIRE_CLEANUP_UNCERTAIN = 0
WIRE_CLEANUP_REMOVED = 1
WIRE_CLEANUP_RETAINED = 2

ENV_SCRATCH = "AMIGENT_EXEC_SCRATCH"
ENV_MAX_OUTPUT = "AMIGENT_EXEC_MAX_OUTPUT"
ENV_MAX_TIMEOUT = "AMIGENT_EXEC_MAX_TIMEOUT"
# Operator attestation: scratch root is on genuine volatile RAM: (not a
# redirected Assign). Native ram-handler check still applies on the Amiga.
ENV_VOLATILE_OK = "AMIGENT_EXEC_VOLATILE_OK"

MAX_ARTEFACT_PATH = 95
DEFAULT_MAX_OUTPUT = 256 * 1024
DEFAULT_MAX_TIMEOUT = 120.0
WIRE_TIMEOUT_MAX = 0xFFFF

# Exclusive namespace leaf: RAM:<root>/amigent-<token>-<n>/out
_NS = re.compile(r"^amigent-[0-9a-f]+-[0-9]+$", re.I)

_lock = threading.Lock()
_seq = 0
_token = f"{os.getpid():x}"

CREQ3_NOTE = (
    "C-REQ-3 incomplete: draft confined EXEC now has a bounded Write-ceiling "
    "capture path on the spike branch, but resource-safe admission stays closed "
    "until daemon integration review, ApolloOS R10 verification, and explicit "
    "acceptance. Do not treat bounded capture alone as arbitrary-command "
    "resource safety; resource_safe_ready() remains false."
)


@dataclass(frozen=True)
class ExecBounds:
    max_output: int
    max_timeout: float


@dataclass(frozen=True)
class ScratchPlan:
    root: str
    artefact: str  # .../amigent-<id>/out
    namespace: str  # .../amigent-<id>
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
    if not math.isfinite(value) or value <= 0:
        raise AmigaError(f"{ERR_UNAUTHORISED} {name} must be a finite positive number")
    return value


def bounds() -> ExecBounds:
    return ExecBounds(
        max_output=_env_int(ENV_MAX_OUTPUT, DEFAULT_MAX_OUTPUT),
        max_timeout=_env_float(ENV_MAX_TIMEOUT, DEFAULT_MAX_TIMEOUT),
    )


def volatile_confirmed() -> bool:
    return os.environ.get(ENV_VOLATILE_OK, "").strip().lower() not in (
        "", "0", "false", "no", "off",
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
    root = "RAM:" + body
    if not root.endswith((":", "/")):
        root += "/"
    if len(root) >= MAX_ARTEFACT_PATH - 20:
        raise AmigaError(f"{ERR_UNAUTHORISED} scratch root is too long for the wire")
    return root


def validate_artefact(path: str, root: str | None = None) -> str:
    """Validate RAM:<root>/amigent-<id>/out under an authorised root."""
    if path is None or not str(path).strip():
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact path is empty")
    text = path.strip().replace("\\", "/")
    if not text.lower().startswith("ram:"):
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact must be under RAM: (got {path!r})")
    body = text[4:]
    if ":" in body or ".." in body.split("/") or "//" in body or "\0" in text:
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact path is not confined")
    if not text.endswith("/out"):
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact must end with /out")
    parent = text[: -len("/out")]
    name = parent.rsplit("/", 1)[-1]
    if not _NS.match(name):
        raise AmigaError(
            f"{ERR_UNAUTHORISED} artefact namespace must match amigent-<token>-<n>"
        )
    normalised = "RAM:" + body
    if len(normalised) > MAX_ARTEFACT_PATH:
        raise AmigaError(f"{ERR_UNAUTHORISED} artefact path is too long for the wire")
    if root is not None:
        expected = normalize_root(root)
        if not parent.lower().startswith(expected.lower().rstrip("/")):
            raise AmigaError(
                f"{ERR_UNAUTHORISED} artefact {normalised!r} is outside root {expected!r}"
            )
    return normalised


def allocate_artefact(root: str) -> tuple[str, str]:
    """Allocate exclusive namespace + capture path (does not contact the Amiga)."""
    base = normalize_root(root)
    with _lock:
        global _seq
        _seq += 1
        seq = _seq
    namespace = join_path(base, f"amigent-{_token}-{seq}")
    artefact = join_path(namespace, "out")
    return validate_artefact(artefact, base), namespace


def plan(scratch: str | None = None, *, require: bool = False) -> ScratchPlan | None:
    """Build a scratch plan. require=True fails closed without root + volatile OK."""
    chosen = (scratch or "").strip() or os.environ.get(ENV_SCRATCH, "").strip()
    if not chosen:
        if require:
            raise AmigaError(
                f"{ERR_MISSING} testing-compatible EXEC needs an authorised "
                f"RAM: scratch root via scratch= or {ENV_SCRATCH}"
            )
        return None
    # Any confined capture (testing or explicit scratch=) needs the operator
    # attestation; native ram-handler check still runs on the Amiga.
    if not volatile_confirmed():
        raise AmigaError(
            f"{ERR_VOLATILE} set {ENV_VOLATILE_OK}=1 after confirming the scratch "
            "root is on the genuine RAM: ram-handler volume (do not redirect RAM:)"
        )
    root = normalize_root(chosen)
    artefact, namespace = allocate_artefact(root)
    return ScratchPlan(root=root, artefact=artefact, namespace=namespace, bounds=bounds())


def admit_confined_timeout(timeout: float | None, limit: float) -> int:
    """Finite whole-second timeout in 1..min(limit, 65535). Never unlimited."""
    if timeout is None:
        raise AmigaError(
            f"{ERR_TIMEOUT_LIMIT} confined EXEC requires a finite timeout "
            "(None/unlimited refused)"
        )
    try:
        value = float(timeout)
    except (TypeError, ValueError) as e:
        raise AmigaError(f"{ERR_TIMEOUT_LIMIT} timeout is not a number") from e
    if not math.isfinite(value):
        raise AmigaError(f"{ERR_TIMEOUT_LIMIT} timeout must be finite")
    if value <= 0:
        raise AmigaError(f"{ERR_TIMEOUT_LIMIT} timeout must be >= 1 second")
    if value != math.floor(value):
        raise AmigaError(
            f"{ERR_TIMEOUT_LIMIT} timeout must be a whole number of seconds "
            f"(got {value!r}; fractional values are refused)"
        )
    seconds = int(value)
    cap = min(int(limit), WIRE_TIMEOUT_MAX)
    if seconds > cap:
        raise AmigaError(
            f"{ERR_TIMEOUT_LIMIT} timeout {seconds}s exceeds admission limit {cap}s"
        )
    return seconds


def admit_timeout(timeout: float | None, limit: float) -> float | None:
    """Interactive (non-confined) timeout admission; None stays unlimited."""
    if timeout is None:
        return None
    return float(admit_confined_timeout(timeout, limit))


def enforce_output(output: str, limit: int, *, artefact: str) -> None:
    """Post-receive size check; preserves artefact identity in the error."""
    size = len(output.encode("iso-8859-1", errors="replace"))
    if size > limit:
        raise AmigaError(
            annotate(
                f"{ERR_OUTPUT_LIMIT} captured output {size} bytes exceeds limit {limit}",
                artefact=artefact,
                cleanup=CLEANUP_UNCERTAIN,
            )
        )


def ownership_pattern(root: str) -> str:
    return join_path(normalize_root(root), "amigent-*-*/out")


def annotate(message: str, *, artefact: str, cleanup: str) -> str:
    return (
        f"{message} AMIGENT_EXEC_ARTEFACT={artefact} "
        f"AMIGENT_EXEC_CLEANUP={cleanup} "
        f"AMIGENT_EXEC_CREQ3=growth_during_run"
    )


def cleanup_from_wire(code: int) -> str:
    if code == WIRE_CLEANUP_REMOVED:
        return CLEANUP_REMOVED
    if code == WIRE_CLEANUP_RETAINED:
        return CLEANUP_RETAINED
    return CLEANUP_UNCERTAIN


def max_bytes_payload(max_output: int) -> bytes:
    return struct.pack(">I", max(1, int(max_output)))


def resource_safe_ready() -> bool:
    """False until a stream-bounded capture replaces SystemTags file growth."""
    return False


def refuse_resource_safe_admission(*, purpose: str = "testing execution") -> None:
    """Fail closed: confined EXEC is not resource-safe under C-REQ-3."""
    raise AmigaError(
        f"{ERR_CREQ3} confined EXEC is incomplete for resource-safe {purpose}; "
        f"{CREQ3_NOTE}"
    )


def admit_exec_request(req, *, supports_scratch: bool, testing: bool) -> None:
    """Admission policy at the common EXEC transmission boundary (`_put`).

    Manually constructed `Request.exec(..., out_path=...)` calls cannot bypass
    volatility attestation, authorised-root checks, payload length, timeout or
    configured max-output limits.
    """
    if not (getattr(req, "arg", 0) & 1):
        if testing:
            raise AmigaError(
                f"{ERR_MISSING} AMIGENT_TESTING refuses classic T: EXEC "
                "capture; use AmigaChannel.exec with an authorised RAM: scratch root"
            )
        return

    if not supports_scratch:
        raise AmigaError(
            f"{ERR_UNSUPPORTED} confined EXEC arg=1 refused: "
            "daemon did not advertise exec_scratch=1"
        )
    if not volatile_confirmed():
        raise AmigaError(
            f"{ERR_VOLATILE} set {ENV_VOLATILE_OK}=1 after confirming the scratch "
            "root is on the genuine RAM: ram-handler volume (do not redirect RAM:)"
        )

    y = int(getattr(req, "y", 0) or 0)
    h = int(getattr(req, "h", 0) or 0)
    w = int(getattr(req, "w", 0) or 0)
    payload = getattr(req, "payload", b"") or b""
    if h <= 0:
        raise AmigaError(f"{ERR_UNAUTHORISED} confined EXEC missing capture path")
    if len(payload) < y + h + 4:
        raise AmigaError(
            f"{ERR_UNAUTHORISED} confined EXEC payload truncated "
            f"(need directory + path + max_bytes; got {len(payload)} bytes)"
        )

    scratch = payload[y:y + h].decode("iso-8859-1", errors="replace")
    root = os.environ.get(ENV_SCRATCH, "").strip() or None
    validate_artefact(scratch, root)

    limit = bounds()
    if not w:
        raise AmigaError(
            f"{ERR_TIMEOUT_LIMIT} confined EXEC requires a finite wire timeout"
        )
    cap = min(int(limit.max_timeout), WIRE_TIMEOUT_MAX)
    if w > cap:
        raise AmigaError(
            f"{ERR_TIMEOUT_LIMIT} timeout {w}s exceeds admission limit {cap}s"
        )

    max_bytes = struct.unpack(">I", payload[y + h:y + h + 4])[0]
    if max_bytes < 1:
        raise AmigaError(
            f"{ERR_OUTPUT_LIMIT} confined EXEC max_bytes must be at least 1"
        )
    if max_bytes > limit.max_output:
        raise AmigaError(
            f"{ERR_OUTPUT_LIMIT} confined EXEC max_bytes {max_bytes} exceeds "
            f"configured limit {limit.max_output}"
        )
