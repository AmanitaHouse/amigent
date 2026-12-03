"""Restricted amiga_baseline: SYSINFO/VOLUMES without EXEC or recovery probes."""

from __future__ import annotations

import asyncio
import json

import pytest

import amigent.server as server
from amigent import baseline, safety
from amigent.channel import EXEC, SYSINFO, VOLUMES, Commands, read_only_allows
from amigent.client import ExecResult
from amigent.errors import AmigaError, UncertainCompletion
from amigent.sessions import MachineSession, active, bound
from fakeamiga import FakeAmiga
from mcp.server.fastmcp.exceptions import ToolError


HOST = "127.0.0.1"


def _tool_text(result) -> str:
    """FastMCP call_tool may return (content, structured) or a content list."""
    if isinstance(result, tuple):
        result = result[0]
    if isinstance(result, list):
        item = result[0]
        return item.text if hasattr(item, "text") else item["text"]
    return result


@pytest.fixture
def fake_world(monkeypatch, machine_session):
    fake = FakeAmiga()
    fake.protocol = 6
    fake.info = {
        "exec_version": "47.30",
        "kickstart": "47.115",
        "os": "ApolloOS",
        "cpu": "68080",
        "chip_free": "1048576",
        "chip_total": "2097152",
        "fast_free": "8388608",
        "fast_total": "16777216",
        "total_free": "9437184",
        "uptime": "120",
        "daemon_uptime": "60",
        "self": "SYS:WBStartup/amigentd",
        "deflate_fast": "200",
        "loaded": "1",
    }
    fake.volume_lines = ["RAM Disk:\t1024\t2048\t3072\t512", "DH0:\t100\t900\t1000\t512"]
    fake.add("SYS:C/Dir", b"dir")
    ctl = Commands(HOST, 1, fake.port, timeout=5)
    monkeypatch.setattr(machine_session, "ctl", ctl)
    monkeypatch.setattr(machine_session, "refresh_address", lambda: None)
    yield fake, machine_session
    ctl.close()
    fake.close()


def test_build_report_separates_identities_and_marks_missing():
    report = baseline.build_report(
        host_id="id-1", host_name="Box", host_address="192.0.2.10",
        protocol=6,
        info={"kickstart": "47.115", "chip_free": "100", "self": "PROGDIR:amigentd"},
        volumes=[{"name": "RAM:", "used": 1, "free": 2, "capacity": 3, "blocksize": 512}],
        packing_policy_known=True,
    )
    assert report["target"]["id"] == "id-1"
    assert report["os"] == {"kickstart": "47.115"}
    assert "exec_version" not in report["os"]
    assert "os.exec_version" in report["unavailable"]
    assert report["memory"]["chip_free"] == 100
    assert report["memory"]["unit"] == "bytes"
    assert "memory.total_free" in report["unavailable"]
    assert report["daemon"]["protocol"] == 6
    assert report["daemon"]["sysinfo"]["self"] == "PROGDIR:amigentd"
    assert report["volumes"][0]["free_bytes"] == 2
    assert report["assignments"]["status"] == "not_provided"
    assert any("SYSINFO" in line for line in report["side_effects"])


def test_zero_chip_free_is_kept_not_treated_as_missing():
    memory, missing = baseline.memory_section({"chip_free": "0"})
    assert memory["chip_free"] == 0
    assert "chip_free" not in missing


def test_volumes_allowed_under_read_only_commands():
    assert read_only_allows(4, VOLUMES)
    assert read_only_allows(6, VOLUMES)
    assert not read_only_allows(6, EXEC)


def test_amiga_baseline_success_and_no_exec(fake_world, monkeypatch):
    fake, session = fake_world
    monkeypatch.setattr(server.machines, "identity", lambda h: "id-box")
    monkeypatch.setattr(server.machines, "name_of", lambda h: "Box")
    monkeypatch.setattr(server.machines, "address", lambda h: "192.0.2.10")
    with bound(session):
        text = server.amiga_baseline()
    report = json.loads(text)
    assert report["os"]["kickstart"] == "47.115"
    assert report["os"]["os"] == "ApolloOS"
    assert report["memory"]["chip_free"] == 1048576
    assert report["volumes"][0]["name"] == "RAM Disk:"
    assert report["daemon"]["protocol"] == 6
    assert report["daemon"]["sysinfo"]["self"] == "SYS:WBStartup/amigentd"
    assert report["target"]["name"] == "Box"
    assert EXEC not in fake.counts
    assert SYSINFO in fake.counts
    assert VOLUMES in fake.counts


def test_amiga_baseline_exposed_in_read_only_and_testing(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    assert "amiga_baseline" in server.TESTING_TOOLS
    assert "amiga_baseline" in server.READ_ONLY_TOOLS
    shown = {t.name for t in asyncio.run(server.mcp.list_tools())}
    assert "amiga_baseline" in shown


def test_amiga_baseline_read_only_door(monkeypatch, fake_world):
    fake, session = fake_world
    monkeypatch.setattr(server, "READ_ONLY", True)
    monkeypatch.setattr(server.sessions, "resolve", lambda machine="": (session, ""))
    monkeypatch.setattr(server.machines, "identity", lambda h: "id-box")
    monkeypatch.setattr(server.machines, "name_of", lambda h: "Box")
    monkeypatch.setattr(server.machines, "address", lambda h: "192.0.2.10")
    token = active.set(None)
    try:
        shown = {t.name for t in asyncio.run(server.mcp.list_tools())}
        assert shown == server.READ_ONLY_TOOLS
        assert "amiga_baseline" in shown
        result = asyncio.run(server.mcp.call_tool("amiga_baseline", {}))
        report = json.loads(_tool_text(result))
        assert report["volumes"]
        assert EXEC not in fake.counts
        with pytest.raises(Exception, match="not offered"):
            asyncio.run(server.mcp.call_tool("amiga_exec", {"command": "Version"}))
    finally:
        active.reset(token)
        monkeypatch.setattr(server, "READ_ONLY", False)


def test_amiga_baseline_mcp_call_parses(monkeypatch, fake_world):
    fake, session = fake_world
    monkeypatch.setattr(server.sessions, "resolve", lambda machine="": (session, ""))
    monkeypatch.setattr(server.machines, "identity", lambda h: "id-box")
    monkeypatch.setattr(server.machines, "name_of", lambda h: "Box")
    monkeypatch.setattr(server.machines, "address", lambda h: "192.0.2.10")
    token = active.set(None)
    try:
        result = asyncio.run(server.mcp.call_tool("amiga_baseline", {}))
        report = json.loads(_tool_text(result))
        assert report["memory"]["unit"] == "bytes"
        assert report["volumes"][1]["name"] == "DH0:"
        assert EXEC not in fake.counts
    finally:
        active.reset(token)


def test_amiga_baseline_comms_failure_markers(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession("baseline-host")

    class Boom:
        connected = True
        backend = None

        def sysinfo(self):
            raise AmigaError("connection closed by amigentd")

        def volumes(self):
            raise AmigaError("connection closed by amigentd")

        def close(self):
            self.connected = False

    session.ctl = Boom()
    monkeypatch.setattr(session, "refresh_address", lambda: None)
    monkeypatch.setattr(server.sessions, "resolve", lambda machine="": (session, ""))
    token = active.set(None)
    try:
        with pytest.raises(ToolError) as raised:
            asyncio.run(server.mcp.call_tool("amiga_baseline", {}))
        assert safety.ERR_UNCERTAIN in str(raised.value)
        assert safety.held("baseline-host")
        with pytest.raises(ToolError) as held:
            asyncio.run(server.mcp.call_tool("amiga_baseline", {}))
        assert safety.ERR_HELD in str(held.value)
    finally:
        active.reset(token)
        safety.resume()
        session.lookout._pool.shutdown(wait=True)


def test_amiga_baseline_default_still_reconnects(monkeypatch):
    session = MachineSession("baseline-host")
    state = {"n": 0}

    class Flaky:
        connected = True
        backend = None

        def sysinfo(self):
            state["n"] += 1
            if state["n"] == 1:
                raise AmigaError("connection closed by amigentd")
            return {"kickstart": "47.115", "chip_free": "1"}

        def volumes(self):
            return [{"name": "RAM:", "used": 0, "free": 1, "capacity": 1, "blocksize": 512}]

        def connect(self):
            self.connected = True

        def close(self):
            self.connected = False

    session.ctl = Flaky()
    with bound(session):
        report = json.loads(server.amiga_baseline())
    assert state["n"] == 2
    assert report["os"]["kickstart"] == "47.115"
    assert not safety.held("baseline-host")
    session.lookout._pool.shutdown(wait=True)


def test_unsupported_protocol_fields_listed(fake_world, monkeypatch):
    fake, session = fake_world
    fake.protocol = 4
    fake.info = {"kickstart": "40.60"}  # no protocol-6 capability flags
    monkeypatch.setattr(server.machines, "identity", lambda h: "id")
    monkeypatch.setattr(server.machines, "name_of", lambda h: "A")
    monkeypatch.setattr(server.machines, "address", lambda h: "127.0.0.1")
    with bound(session):
        report = json.loads(server.amiga_baseline())
    assert report["daemon"]["protocol"] == 4
    assert report["os"]["kickstart"] == "40.60"
    assert "daemon.sysinfo.loaded" in report["unavailable"]
    assert "daemon.sysinfo.poke" in report["unavailable"]
    assert "assignments" in report and report["assignments"]["status"] == "not_provided"
