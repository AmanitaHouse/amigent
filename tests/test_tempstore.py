"""Area C: controlled temporary storage for AmiGent-managed EXEC artefacts."""

from __future__ import annotations

import os
import shutil
import subprocess
import threading
import time
from pathlib import Path

import pytest

from amigent import safety, tempstore
from amigent.channel import AmigaChannel, EXEC, Request
from amigent.errors import AmigaError, UncertainCompletion
from fakeamiga import FakeAmiga

ROOT = Path(__file__).resolve().parents[1]


@pytest.fixture(autouse=True)
def _clear_modes(monkeypatch):
    for name in (
        "AMIGENT_TESTING", "AMIGENT_READ_ONLY", "AMIGENT_REQUIRE_TLS",
        "AMIGENT_EXEC_SCRATCH", "AMIGENT_EXEC_MAX_OUTPUT", "AMIGENT_EXEC_MAX_TIMEOUT",
        "AMIGENT_EXEC_VOLATILE_OK",
    ):
        monkeypatch.delenv(name, raising=False)
    safety.resume()
    yield
    safety.resume()


def _volatile(monkeypatch, root="RAM:amigent-tmp/"):
    monkeypatch.setenv("AMIGENT_EXEC_VOLATILE_OK", "1")
    monkeypatch.setenv("AMIGENT_EXEC_SCRATCH", root)


def test_authorised_and_unauthorised_roots():
    assert tempstore.normalize_root("RAM:amigent-tmp") == "RAM:amigent-tmp/"
    for bad in ("T:", "T:tmp/", "DH0:tmp/", "RAM:/x", "RAM:a:b", "RAM:../x", "", "SYS:"):
        with pytest.raises(AmigaError) as raised:
            tempstore.normalize_root(bad)
        assert tempstore.ERR_UNAUTHORISED in str(raised.value)


def test_ownership_allocation_exclusive_namespace(monkeypatch):
    _volatile(monkeypatch)
    a, ns_a = tempstore.allocate_artefact("RAM:amigent-tmp/")
    b, ns_b = tempstore.allocate_artefact("RAM:amigent-tmp/")
    assert a != b and ns_a != ns_b
    assert a.endswith("/out") and a.startswith("RAM:amigent-tmp/amigent-")
    assert tempstore.ownership_pattern("RAM:amigent-tmp/") == "RAM:amigent-tmp/amigent-*-*/out"


def test_plan_requires_volatile_attestation(monkeypatch):
    monkeypatch.setenv("AMIGENT_EXEC_SCRATCH", "RAM:ok/")
    with pytest.raises(AmigaError) as raised:
        tempstore.plan(None, require=True)
    assert tempstore.ERR_VOLATILE in str(raised.value)
    monkeypatch.setenv("AMIGENT_EXEC_VOLATILE_OK", "1")
    planned = tempstore.plan(None, require=True)
    assert planned.artefact.endswith("/out")


def test_confined_timeout_rejects_unlimited_and_fractional():
    with pytest.raises(AmigaError) as raised:
        tempstore.admit_confined_timeout(None, 30)
    assert tempstore.ERR_TIMEOUT_LIMIT in str(raised.value)
    with pytest.raises(AmigaError):
        tempstore.admit_confined_timeout(0, 30)
    with pytest.raises(AmigaError):
        tempstore.admit_confined_timeout(1.5, 30)
    with pytest.raises(AmigaError):
        tempstore.admit_confined_timeout(float("inf"), 30)
    assert tempstore.admit_confined_timeout(4, 30) == 4


def test_channel_confined_exec_cleanup_from_daemon(monkeypatch):
    _volatile(monkeypatch)
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1", "deflate_fast": "1"}
    fake.answers["Version"] = (0, "47.96")
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        result = chan.exec("Version", timeout=5, scratch="RAM:amigent-tmp/")
        assert result.rc == 0
        assert result.output == "47.96"
        assert result.cleanup == tempstore.CLEANUP_REMOVED  # FakeAmiga reports wire cleanup
        assert result.artefact.endswith("/out")
        assert result.artefact not in fake.files
    finally:
        chan.close()
        fake.close()


def test_collision_preserves_foreign_object(monkeypatch):
    _volatile(monkeypatch)
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1"}
    path = "RAM:amigent-tmp/amigent-deadbeef-1/out"
    ns = "RAM:amigent-tmp/amigent-deadbeef-1"
    fake.files[path] = b"foreign-contents"
    fake.dirs.add(ns)
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        chan.connect()
        with pytest.raises(AmigaError) as raised:
            chan._one(Request.exec("Version", timeout=5, out_path=path, max_output=100))
        assert "exist" in str(raised.value).lower() or raised.value.code == 1
        assert fake.files[path] == b"foreign-contents"
    finally:
        chan.close()
        fake.close()


def test_pipeline_arg1_without_capability_refused(monkeypatch):
    _volatile(monkeypatch)
    fake = FakeAmiga()
    fake.info = {}  # no exec_scratch
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        chan.connect()
        path = "RAM:amigent-tmp/amigent-abc-1/out"
        with pytest.raises(AmigaError) as raised:
            chan.pipeline([Request.exec("Version", timeout=5, out_path=path, max_output=64)])
        assert tempstore.ERR_UNSUPPORTED in str(raised.value)
    finally:
        chan.close()
        fake.close()


def test_testing_mode_refuses_classic_exec(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    _volatile(monkeypatch)
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1"}
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        chan.connect()
        with pytest.raises(AmigaError) as raised:
            chan.pipeline([Request.exec("Version")])
        assert tempstore.ERR_MISSING in str(raised.value)
    finally:
        chan.close()
        fake.close()


def test_default_interactive_still_uses_t_capture():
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


def test_output_limit_preserves_artefact_identity(monkeypatch):
    _volatile(monkeypatch)
    monkeypatch.setenv("AMIGENT_EXEC_MAX_OUTPUT", "4")
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1"}
    fake.answers["Version"] = (0, "too-long")
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        with pytest.raises(AmigaError) as raised:
            chan.exec("Version", timeout=5, scratch="RAM:amigent-tmp/")
        assert tempstore.ERR_OUTPUT_LIMIT in str(raised.value)
        assert "AMIGENT_EXEC_ARTEFACT=" in str(raised.value)
        assert "AMIGENT_EXEC_CLEANUP=" in str(raised.value)
        # Oversize refuse retains owned evidence on the target mock.
        assert any(p.endswith("/out") for p in fake.files)
    finally:
        chan.close()
        fake.close()


@pytest.mark.parametrize("mode", ["off", "best"])
def test_confined_exec_packing_matches_host_read(monkeypatch, mode, tmp_path):
    """Confined body uses the same COMPRESS-aware path as classic EXEC/_read_blob."""
    from amigent import pack

    _volatile(monkeypatch)
    fake = FakeAmiga()
    fake.protocol = 5
    fake.info = {
        "exec_scratch": "1",
        "deflate_fast": "20000",
        "deflate_best": "9000",
        "inflate": "20000",
        "cpu": "68040",
    }
    fake.answers["Version"] = (0, "packed-out-" + ("x" * 200))
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=5, address="127.0.0.1")
    chan.policy = pack.Policy("test", "127.0.0.1", mode=mode, path=tmp_path / "link.json")
    try:
        result = chan.exec("Version", timeout=5, scratch="RAM:amigent-tmp/")
        assert result.rc == 0
        assert result.output.startswith("packed-out-")
        assert result.cleanup == tempstore.CLEANUP_REMOVED
        if mode == "best":
            assert chan.zlevel >= 1
        else:
            assert chan.zlevel == 0
    finally:
        chan.close()
        fake.close()


def test_put_admits_manual_request_limits(monkeypatch):
    _volatile(monkeypatch)
    monkeypatch.setenv("AMIGENT_EXEC_MAX_OUTPUT", "32")
    monkeypatch.setenv("AMIGENT_EXEC_MAX_TIMEOUT", "10")
    fake = FakeAmiga()
    fake.info = {"exec_scratch": "1"}
    chan = AmigaChannel("127.0.0.1", fake.port, timeout=2, address="127.0.0.1")
    try:
        chan.connect()
        path = "RAM:amigent-tmp/amigent-abc-1/out"
        with pytest.raises(AmigaError) as raised:
            chan.pipeline([Request.exec("Version", timeout=5, out_path=path, max_output=64)])
        assert tempstore.ERR_OUTPUT_LIMIT in str(raised.value)
        with pytest.raises(AmigaError) as raised:
            chan.pipeline([Request.exec("Version", timeout=60, out_path=path, max_output=16)])
        assert tempstore.ERR_TIMEOUT_LIMIT in str(raised.value)
        # Outside authorised root when ENV_SCRATCH is set.
        with pytest.raises(AmigaError) as raised:
            chan.pipeline([Request.exec(
                "Version", timeout=5,
                out_path="RAM:other/amigent-abc-1/out", max_output=16,
            )])
        assert tempstore.ERR_UNAUTHORISED in str(raised.value)
    finally:
        chan.close()
        fake.close()


def test_resource_safe_admission_refused():
    assert tempstore.resource_safe_ready() is False
    with pytest.raises(AmigaError) as raised:
        tempstore.refuse_resource_safe_admission()
    assert tempstore.ERR_CREQ3 in str(raised.value)


def test_uncertain_completion_no_cleanup_traffic(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    _volatile(monkeypatch)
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
            chan.exec("Version", timeout=5)
        text = str(raised.value)
        assert "AMIGENT_EXEC_CLEANUP=uncertain" in text
        assert "AMIGENT_EXEC_ARTEFACT=RAM:amigent-tmp/" in text
        assert safety.held("127.0.0.1")
        before = dict(fake.counts)
        with pytest.raises(AmigaError):
            chan.exec("Version", timeout=5)
        assert fake.counts.get(26, 0) == before.get(26, 0)
    finally:
        chan.close()
        fake.close()


def test_stdio_testing_confined_exec(tmp_path, monkeypatch):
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
        AMIGENT_EXEC_VOLATILE_OK="1",
    )
    mcp = Stdio(env)
    try:
        mcp.start()
        listed = mcp.call("amiga_exec", {"command": "Version", "timeout": 5})
        assert not listed.get("isError"), listed
        text = listed["content"][0]["text"]
        assert "rc=0" in text
        assert "AMIGENT_EXEC_ARTEFACT=RAM:amigent-tmp/" in text
        assert "confined-ok" in text
        assert EXEC in fake.counts
    finally:
        mcp.stop()
        ctl.close()
        fake.close()


def test_native_ownership_harness():
    """Compile and run the shared exec_scratch.h logic with mocked deletes."""
    cc = shutil.which("gcc") or shutil.which("cc") or shutil.which("clang")
    if not cc:
        pytest.skip("no host C compiler for native harness")
    src = ROOT / "tests" / "native" / "test_exec_scratch_harness.c"
    inc = ROOT / "src" / "native" / "amiga" / "daemon"
    out = ROOT / "build" / "test_exec_scratch_harness.exe"
    out.parent.mkdir(parents=True, exist_ok=True)
    subprocess.check_call([
        cc, "-DAMIGENT_EXEC_SCRATCH_HOST", f"-I{inc}", "-o", str(out), str(src),
    ])
    subprocess.check_call([str(out)])
