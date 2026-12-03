"""Restricted baseline telemetry from SYSINFO and VOLUMES only.

Builds a machine-readable report for testing / read-only profiles without EXEC,
LAN probes, update checks or arbitrary memory inspection. Missing daemon fields
are listed under unavailable; values are never invented.
"""

from __future__ import annotations

from typing import Any

# SYSINFO memory counters: bytes (PROTOCOL.md). Absence must not become 0.
MEMORY_BYTE_KEYS = (
    "chip_free", "chip_total", "chip_largest",
    "fast_free", "fast_total", "fast_largest",
    "total_free",
)

# OS / exec identity from SYSINFO — not the amigentd binary and not the host roster.
OS_KEYS = (
    "os", "exec_version", "kickstart", "bsdsocket", "graphics", "cpu", "attn_flags",
)

# Daemon / protocol capability hints present on SYSINFO (not OS identity).
DAEMON_SYSINFO_KEYS = (
    "self", "daemon_uptime", "note", "text", "debug", "readfrom", "exec_scratch",
    "loaded", "poke", "probe", "emu68", "zz9000", "screen_paused", "last_alert",
    "last_alert_where", "execbase", "deflate_fast", "deflate_best", "inflate",
)

# Amiga uptime is target runtime, not daemon identity.
TARGET_RUNTIME_KEYS = ("uptime",)

# Packing-rate fields: first SYSINFO on protocol 5+ may measure these once on the Amiga.
PACKING_MEASURE_KEYS = ("deflate_fast", "deflate_best", "inflate")


def _int_or_none(raw: str | None) -> int | None:
    if raw is None or raw == "":
        return None
    try:
        return int(raw)
    except ValueError:
        return None


def _copy_present(info: dict[str, str], keys: tuple[str, ...]) -> tuple[dict[str, Any], list[str]]:
    out: dict[str, Any] = {}
    missing: list[str] = []
    for key in keys:
        if key not in info:
            missing.append(key)
            continue
        out[key] = info[key]
    return out, missing


def memory_section(info: dict[str, str]) -> tuple[dict[str, Any], list[str]]:
    """Memory headroom from SYSINFO. Values are bytes when present."""
    section: dict[str, Any] = {"unit": "bytes"}
    missing: list[str] = []
    for key in MEMORY_BYTE_KEYS:
        if key not in info:
            missing.append(key)
            continue
        value = _int_or_none(info[key])
        if value is None:
            missing.append(key)
            continue
        section[key] = value
    return section, missing


def volumes_section(rows: list[dict]) -> list[dict[str, Any]]:
    """Normalise VOLUMES rows; sizes are bytes, blocksize is bytes per block."""
    out = []
    for row in rows:
        item = {
            "name": row.get("name"),
            "used_bytes": row.get("used"),
            "free_bytes": row.get("free"),
            "capacity_bytes": row.get("capacity"),
            "blocksize_bytes": row.get("blocksize"),
        }
        out.append(item)
    return out


def build_report(*, host_id: str, host_name: str, host_address: str,
                 protocol: int | None, info: dict[str, str],
                 volumes: list[dict],
                 packing_policy_known: bool | None = None) -> dict[str, Any]:
    """Assemble the baseline report. Does not contact the Amiga."""
    unavailable: list[str] = []
    os_id, miss_os = _copy_present(info, OS_KEYS)
    unavailable.extend(f"os.{k}" for k in miss_os)

    memory, miss_mem = memory_section(info)
    unavailable.extend(f"memory.{k}" for k in miss_mem)

    daemon_fields, miss_daemon = _copy_present(info, DAEMON_SYSINFO_KEYS)
    unavailable.extend(f"daemon.sysinfo.{k}" for k in miss_daemon)

    runtime, miss_runtime = _copy_present(info, TARGET_RUNTIME_KEYS)
    unavailable.extend(f"target.{k}" for k in miss_runtime)
    if "uptime" in runtime:
        runtime["uptime_seconds"] = _int_or_none(runtime.pop("uptime"))
        if runtime["uptime_seconds"] is None:
            unavailable.append("target.uptime")
            runtime.pop("uptime_seconds", None)

    if "daemon_uptime" in daemon_fields:
        seconds = _int_or_none(daemon_fields.pop("daemon_uptime"))
        if seconds is None:
            unavailable.append("daemon.sysinfo.daemon_uptime")
        else:
            daemon_fields["daemon_uptime_seconds"] = seconds

    daemon: dict[str, Any] = {"sysinfo": daemon_fields}
    if protocol is None:
        unavailable.append("daemon.protocol")
    else:
        daemon["protocol"] = protocol
    # Path (self), protocol and capability flags are not the binary revision.
    unavailable.append("daemon.revision")
    daemon["revision"] = {
        "status": "unavailable",
        "note": "Neither SYSINFO self= (install path), the handshake protocol "
                "number, nor capability flags such as exec_scratch=1 identify "
                "the daemon binary revision.",
    }
    if "exec_scratch" in daemon_fields:
        daemon["exec_scratch"] = daemon_fields.get("exec_scratch")
        daemon["exec_scratch_note"] = (
            "SYSINFO capability only; not proof of daemon revision or that RAM: "
            "is unreassigned on this boot."
        )

    side_effects = [
        "Wire scope for this tool: command-channel open (hello/auth/CMD_CHANNEL), "
        "optional connect-time SYSINFO for packing-rate learning (policy.learn), "
        "SYSINFO and VOLUMES for the report, and COMPRESS when the host packing "
        "level changes (_sync_packing). No EXEC, NOTE, DIR, screen client, agent "
        "scans or update checks.",
        "On protocol 5+ the daemon may measure deflate/inflate rates once per "
        "boot on the first SYSINFO (documented residual effect).",
    ]
    if packing_policy_known is False:
        side_effects.append(
            "Packing rates were not yet known on this host for this Amiga before "
            "connect; the connect-time SYSINFO may have been the first measurement."
        )
    measured = [k for k in PACKING_MEASURE_KEYS if k in info]
    if measured:
        side_effects.append(
            "SYSINFO included packing rate fields (" + ", ".join(measured) + "); "
            "units are KB/s as reported by amigentd."
        )

    return {
        "target": {
            "id": host_id,
            "name": host_name,
            "address": host_address,
            "runtime": runtime,
            "note": "Roster id/name/address are host-side; they are not OS or daemon identity.",
        },
        "os": os_id,
        "daemon": daemon,
        "memory": memory,
        "volumes": volumes_section(volumes),
        "unavailable": unavailable,
        "side_effects": side_effects,
        "assignments": {
            "status": "not_provided",
            "note": "Live assignment resolution (including T:) is not part of this "
                    "increment; use operator-assisted Assign inspection.",
        },
    }
