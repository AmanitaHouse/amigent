"""Area C: controlled temporary storage for AmiGent-managed EXEC artefacts."""

from __future__ import annotations

import threading
import time

import pytest

from amigent import safety, tempstore
from amigent.channel import AmigaChannel, EXEC, Request
from amigent.errors import AmigaError, UncertainCompletion
from fakeamiga import FakeAmiga


HOST = "192.0.2.50"


@pytest.fixture(autouse=True)
def _clear_modes(monkeypatch):
    monkeypatch.delenv("AMIGENT_TESTING", raising=False)
    monkeypatch.delenv("AMIGENT_READ_ONLY", raising=False)
    monkeypatch.delenv("AMIGENT_REQUIRE_TLS", raising=False)
    monkeypatch.delenv("AMIGENT_EXEC_SCRATCH", raising=False)
    monkeypatch.delenv("AMIGENT_EXEC_MAX_OUTPUT", raising=False)
    monkeypatch.delenv("AMIGENT_EXEC_MAX_TIMEOUT", raising=False)
    safety.resume()
    yield
    safety.resume()


def test_authorised_and_unauthorised_roots():
    assert tempstore.normalize_root("RAM:amigent-tmp") == "RAM:amigent-tmp/"
    assert tempstore.normalize_root("ram:X/") == "RAM:X/"
    for bad in ("T:", "T:tmp/", "DH0:tmp/", "RAM:/x", "RAM:a:b", "RAM:../x", "", "SYS:"):
        with pytest.raises(AmigaError) as raised:
            tempstore.normalize_root(bad)
        assert tempstore.ERR_UNAUTHORISED in str(raised.value)


def test_ownership_allocation_and_collision_pattern():
    root = "RAM:amigent-tmp/"
    a = tempstore.allocate_artefact(root)
    b = tempstore.allocate_artefact(root)
    assert a != b
    assert a.startswith("RAM:amigent-tmp/amigent-")
    assert a.endswith(".out")
    assert tempstore.ownership_pattern(root) == "RAM:amigent-tmp/amigent-*-*.out"
    with pytest.raises(AmigaError):
        tempstore.validate_artefact("RAM:amigent-tmp/foreign.txt", root)


def test_plan_require_fail_closed_without_root(monkeypatch):
    with pytest.raises(AmigaError) as raised:
        tempstore.plan(None, require=True)
    assert tempstore.ERR_MISSING in str(raised.value)
    monkeypatch.setenv("AMIGENT_EXEC_SCRATCH", "RAM:ok/")
    planned = tempstore.plan(None, require=True)
    assert planned is not None
    assert planned.artefact.startswith("RAM:ok/")


def test_plan_interactive_none_without_scratch():
    assert tempstore.plan(None, require=False) is None


def test_admission_timeout_and_output_limits(monkeypatch):
    monkeypatch.setenv("AMIGENT_EXEC_MAX_TIMEOUT", "5")
    monkeypatch.setenv("AMIGENT_EXEC_MAX_OUTPUT", "8")
    bounds = tempstore.bounds()
    assert tempstore.admit_timeout(4, bounds.max_timeout) == 4
    with pytest.raises(AmigaError) as raised:
        tempstore.admit_timeout(6, bounds.max_timeout)
    assert tempstore.ERR_TIMEOUT_LIMIT in str(raised.value)
    tempstore.enforce_output("12345678", bounds.max_output)
    with pytest.raises(AmigaError) as raised:
        tempstore.enforce_output("123456789", bounds.max_output)
    assert tempstore.ERR_OUTPUT_LIMIT in str(raised.value)


def test_channel_confined_exec_success_and_cleanup():
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1", "deflate_fast": "1"}
    fake.answers["Version"] = (0, "47.96")
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        result = chan.exec("Version", scratch="RAM:amigent-tmp/")
        assert result.rc == 0
        assert result.output == "47.96"
        assert result.cleanup == tempstore.CLEANUP_REMOVED
        assert result.artefact.startswith("RAM:amigent-tmp/amigent-")
        assert result.artefact not in fake.files  # removed after success
        assert fake.last_exec_out == result.artefact
        assert EXEC in fake.counts
    finally:
        chan.close()
        fake.close()


def test_channel_refuses_unauthorised_and_unsupported(monkeypatch):
    fake = FakeAmiga()
    fake.info = {}  # no exec_scratch
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        with pytest.raises(AmigaError) as raised:
            chan.exec("Version", scratch="T:tmp/")
        assert tempstore.ERR_UNAUTHORISED in str(raised.value)

        monkeypatch.setenv("AMIGENT_TESTING", "1")
        monkeypatch.setenv("AMIGENT_EXEC_SCRATCH", "RAM:amigent-tmp/")
        with pytest.raises(AmigaError) as raised:
            chan.exec("Version")
        assert tempstore.ERR_UNSUPPORTED in str(raised.value)
    finally:
        chan.close()
        fake.close()


def test_testing_mode_refuses_classic_pipeline_exec(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    monkeypatch.setenv("AMIGENT_EXEC_SCRATCH", "RAM:amigent-tmp/")
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1"}
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        chan.connect()
        with pytest.raises(AmigaError) as raised:
            chan.pipeline([Request.exec("Version")])
        assert tempstore.ERR_MISSING in str(raised.value)
        assert "classic T:" in str(raised.value)
    finally:
        chan.close()
        fake.close()


def test_default_interactive_still_uses_t_capture(monkeypatch):
    fake = FakeAmiga()
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        result = chan.exec("Version")
        assert result.rc == 0
        assert result.artefact is None
        assert fake.last_exec_out is None
    finally:
        chan.close()
        fake.close()


def test_output_limit_runtime_breach(monkeypatch):
    monkeypatch.setenv("AMIGENT_EXEC_MAX_OUTPUT", "4")
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1"}
    fake.answers["Version"] = (0, "too-long")
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        with pytest.raises(AmigaError) as raised:
            chan.exec("Version", scratch="RAM:amigent-tmp/")
        assert tempstore.ERR_OUTPUT_LIMIT in str(raised.value)
    finally:
        chan.close()
        fake.close()


def test_collision_does_not_overwrite():
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1"}
    path = "RAM:amigent-tmp/amigent-deadbeef-1.out"
    fake.files[path] = b"foreign"
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    # Force the allocator to that name by validating a hand-built Request.
    try:
        chan.connect()
        with pytest.raises(AmigaError) as raised:
            chan._one(Request.exec("Version", out_path=path))
        assert "exist" in str(raised.value).lower() or raised.value.code in (1, 203)
        assert fake.files[path] == b"foreign"
    finally:
        chan.close()
        fake.close()


def test_uncertain_completion_no_cleanup_traffic(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    monkeypatch.setenv("AMIGENT_EXEC_SCRATCH", "RAM:amigent-tmp/")
    fake = FakeAmiga(exec_delay=2.0)
    fake.info = {"exec_scratch": "1"}
    fake.answers["Version"] = (0, "ok")
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        def drop():
            time.sleep(0.3)
            fake.drop_clients()

        threading.Thread(target=drop, daemon=True).start()
        with pytest.raises(UncertainCompletion) as raised:
            chan.exec("Version")
        text = str(raised.value)
        assert safety.ERR_UNCERTAIN in text or "connection" in text.lower()
        assert "AMIGENT_EXEC_CLEANUP=uncertain" in text
        assert "AMIGENT_EXEC_ARTEFACT=RAM:amigent-tmp/" in text
        # No automatic follow-up DELETE after the hold.
        assert safety.held("127.0.0.1")
        before = dict(fake.counts)
        with pytest.raises(AmigaError):
            chan.exec("Version")
        assert fake.counts.get(26, 0) == before.get(26, 0)  # DELETE
    finally:
        chan.close()
        fake.close()


def test_amigactl_fails_closed_for_scratch(monkeypatch):
    from amigent.amigactl import AmigaCtl

    monkeypatch.setenv("AMIGENT_TESTING", "1")
    monkeypatch.setenv("AMIGENT_EXEC_SCRATCH", "RAM:amigent-tmp/")
    ctl = AmigaCtl("127.0.0.1", 9)
    with pytest.raises(AmigaError) as raised:
        ctl.exec("Version")
    assert tempstore.ERR_UNSUPPORTED in str(raised.value)


def test_stdio_testing_confined_exec(tmp_path):
    """Simulated transport: READ_ONLY off, TESTING on, confined EXEC success."""
    from test_mcp_safety import Stdio, Tripwire, _child_config, _server_env

    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1", "note": "1"}
    fake.answers["Version"] = (0, "confined-ok")
    ctl = Tripwire()
    _child_config(tmp_path, None)
    env = _server_env(
        tmp_path, fake.port, ctl.port,
        AMIGENT_TESTING="1", AMIGENT_NO_UPDATE_CHECK="1",
        AMIGENT_EXEC_SCRATCH="RAM:amigent-tmp/",
    )
    mcp = Stdio(env)
    try:
        mcp.start()
        tools = {t["name"] for t in mcp.request("tools/list")["result"]["tools"]}
        assert "amiga_exec" in tools
        listed = mcp.call("amiga_exec", {"command": "Version"})
        assert not listed.get("isError"), listed
        text = listed["content"][0]["text"]
        assert "rc=0" in text
        assert "AMIGENT_EXEC_CLEANUP=removed" in text
        assert "AMIGENT_EXEC_ARTEFACT=RAM:amigent-tmp/" in text
        assert "confined-ok" in text
        assert EXEC in fake.counts
        # Capture file must not remain after successful cleanup.
        assert not any(p.startswith("RAM:amigent-tmp/") for p in fake.files)
    finally:
        mcp.stop()
        ctl.close()
        fake.close()


def test_older_daemon_compatibility_documented(monkeypatch):
    """Host-only: missing exec_scratch fails closed; interactive T: still works."""
    fake = FakeAmiga()
    fake.info = {"kickstart": "40.60"}  # no exec_scratch
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        assert chan.exec("Version").artefact is None
        monkeypatch.setenv("AMIGENT_TESTING", "1")
        monkeypatch.setenv("AMIGENT_EXEC_SCRATCH", "RAM:amigent-tmp/")
        with pytest.raises(AmigaError) as raised:
            chan.exec("Version")
        assert tempstore.ERR_UNSUPPORTED in str(raised.value)
    finally:
        chan.close()
        fake.close()
