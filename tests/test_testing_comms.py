"""AMIGENT_TESTING: no reconnect, repeat, fallback or follow-up after a drop.

Fault injection uses in-process fakes only. No physical Amiga is contacted.
"""

from __future__ import annotations

import pytest

import amigent.server as server
from amigent import follow, safety
from amigent.amigentd import Amigentd, AmigentdError
from amigent.channel import Commands
from amigent.client import ExecResult
from amigent.errors import AmigaError, UncertainCompletion
from amigent.sessions import MachineSession, bound


HOST = "testing-amiga.local"


@pytest.fixture(autouse=True)
def _clean_holds(monkeypatch):
    monkeypatch.delenv("AMIGENT_TESTING", raising=False)
    monkeypatch.delenv("AMIGENT_REQUIRE_TLS", raising=False)
    monkeypatch.delenv("AMIGENT_READ_ONLY", raising=False)
    safety.resume()
    yield
    safety.resume()
    monkeypatch.delenv("AMIGENT_TESTING", raising=False)


class _ScriptedCtl:
    """Command backend that fails on chosen calls without opening a socket."""

    def __init__(self, host=HOST):
        self.host = host
        self.connected = True
        self.connects = 0
        self.execs = 0
        self.closed = 0
        self._fail_exec = None
        self._fail_connect = None

    def connect(self):
        self.connects += 1
        if self._fail_connect is not None:
            err, self._fail_connect = self._fail_connect, None
            raise err
        self.connected = True

    def close(self):
        self.closed += 1
        self.connected = False

    def exec(self, command, cd=None, timeout=30):
        self.execs += 1
        if self._fail_exec is not None:
            err, self._fail_exec = self._fail_exec, None
            raise err
        return ExecResult(0, f"ran {command}")


def test_testing_off_reconnects_and_repeats_once():
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    ctl._fail_exec = AmigaError("connection closed by amigentd")
    session.ctl = ctl

    with bound(session):
        assert server._with_ctl(lambda: session.ctl.exec("Version")) == ExecResult(0, "ran Version")
    assert ctl.execs == 2
    assert ctl.connects == 1
    assert ctl.closed == 1
    assert not safety.held(HOST)


def test_testing_on_no_reconnect_during_command(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    original = AmigaError("connection closed by amigentd")
    ctl._fail_exec = original
    session.ctl = ctl

    with bound(session), pytest.raises(UncertainCompletion) as raised:
        server._with_ctl(lambda: session.ctl.exec("Version"))
    text = str(raised.value)
    assert "uncertain completion" in text
    assert "connection closed by amigentd" in text
    assert raised.value.__cause__ is original
    assert ctl.execs == 1
    assert ctl.connects == 0
    assert ctl.closed == 1
    assert safety.held(HOST)


def test_testing_on_before_transmission(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    ctl.connected = False
    ctl._fail_connect = AmigaError("cannot reach amigentd")
    session.ctl = ctl

    with bound(session), pytest.raises(AmigaError) as raised:
        server._with_ctl(lambda: session.ctl.exec("Version"))
    assert "not attempted" in str(raised.value)
    assert "before transmission" in str(raised.value)
    assert not isinstance(raised.value, UncertainCompletion)
    assert ctl.execs == 0
    assert ctl.connects == 1
    assert safety.held(HOST)


def test_testing_on_timeout_is_uncertain_without_repeat(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    ctl._fail_exec = TimeoutError("timed out")
    session.ctl = ctl

    with bound(session), pytest.raises(UncertainCompletion) as raised:
        server._with_ctl(lambda: session.ctl.exec("Dir", timeout=1))
    assert "waiting for reply" in str(raised.value)
    assert ctl.execs == 1
    assert ctl.connects == 0
    assert safety.held(HOST)


def test_held_blocks_further_ops_even_if_testing_env_cleared(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    ctl._fail_exec = AmigaError("connection closed by amigentd")
    session.ctl = ctl
    with bound(session), pytest.raises(UncertainCompletion):
        server._with_ctl(lambda: session.ctl.exec("Version"))

    monkeypatch.delenv("AMIGENT_TESTING")
    ctl2 = _ScriptedCtl()
    session.ctl = ctl2
    with bound(session), pytest.raises(AmigaError, match="held after a communications loss"):
        server._with_ctl(lambda: session.ctl.exec("Version"))
    assert ctl2.execs == 0
    assert ctl2.connects == 0

    assert safety.resume(HOST) == [HOST]
    with bound(session):
        assert server._with_ctl(lambda: session.ctl.exec("Version")) == ExecResult(0, "ran Version")
    assert ctl2.execs == 1


def test_commands_connect_skips_amigactld_fallback(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    dials = {"amiga": 0, "ctl": 0}

    class BoomChannel:
        def __init__(self, *a, **k):
            self.read_only = False

        def connect(self):
            dials["amiga"] += 1
            raise AmigaError("amigentd not answering")

    class BoomCtl:
        def __init__(self, *a, **k):
            pass

        def connect(self):
            dials["ctl"] += 1
            raise AmigaError("amigactld not answering")

    monkeypatch.setattr("amigent.channel.AmigaChannel", BoomChannel)
    monkeypatch.setattr("amigent.channel.AmigaCtl", BoomCtl)
    cmds = Commands(HOST, 6800, 6801, timeout=1)
    with pytest.raises(AmigaError, match="amigentd not answering"):
        cmds.connect()
    assert dials == {"amiga": 1, "ctl": 0}


def test_default_commands_connect_still_falls_back(monkeypatch):
    dials = {"amiga": 0, "ctl": 0}

    class BoomChannel:
        def __init__(self, *a, **k):
            self.read_only = False

        def connect(self):
            dials["amiga"] += 1
            raise AmigaError("amigentd not answering")

    class OkCtl:
        def __init__(self, *a, **k):
            self.banner = "AMIGACTL ok"
            self._sock = object()

        def connect(self):
            dials["ctl"] += 1

    monkeypatch.setattr("amigent.channel.AmigaChannel", BoomChannel)
    monkeypatch.setattr("amigent.channel.AmigaCtl", OkCtl)
    cmds = Commands(HOST, 6800, 6801, timeout=1)
    cmds.connect()
    assert dials == {"amiga": 1, "ctl": 1}
    assert isinstance(cmds.backend, OkCtl)


def test_screen_retry_disabled_under_testing(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    screen = Amigentd(HOST, 6801, timeout=1)
    screen._sock = object()
    screen.protocol = 6
    screen._last_used = 0.0
    connects = {"n": 0}

    def boom():
        raise AmigentdError("connection closed by amigentd")

    def connect():
        connects["n"] += 1

    monkeypatch.setattr(screen, "connect", connect)
    monkeypatch.setattr(screen, "close", lambda: None)
    with pytest.raises(UncertainCompletion):
        screen._retry(boom)
    assert connects["n"] == 0
    assert safety.held(HOST)


def test_screen_retry_still_reconnects_by_default(monkeypatch):
    screen = Amigentd(HOST, 6801, timeout=1)
    screen._sock = object()
    screen.protocol = 6
    screen._last_used = 0.0
    state = {"phase": 0, "connects": 0}

    def flaky():
        state["phase"] += 1
        if state["phase"] == 1:
            raise AmigentdError("connection closed by amigentd")
        return "ok"

    def connect():
        state["connects"] += 1
        screen._sock = object()

    monkeypatch.setattr(screen, "connect", connect)
    monkeypatch.setattr(screen, "close", lambda: None)
    assert screen._retry(flaky) == "ok"
    assert state["connects"] == 1
    assert not safety.held(HOST)


def test_amiga_run_skips_status_followup(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    ctl._fail_exec = AmigaError("connection closed by amigentd")
    session.ctl = ctl
    status_calls = []

    monkeypatch.setattr(server, "_fpu_check", lambda *a, **k: ("", False))
    monkeypatch.setattr(server, "_ppc_program_note", lambda path: "")
    monkeypatch.setattr(server, "_window_titles", lambda: [])
    monkeypatch.setattr(server, "amiga_status", lambda: status_calls.append(1) or "status")
    monkeypatch.setattr(server.time, "sleep", lambda s: status_calls.append(("sleep", s)))

    with bound(session):
        text = server.amiga_run("SYS:C/Version")
    assert "AMIGENT_TESTING: no automatic amiga_status" in text
    assert status_calls == []
    assert safety.held(HOST)


def test_amiga_run_default_still_follows_up(monkeypatch):
    session = MachineSession(HOST)
    monkeypatch.setattr(server, "_with_ctl", lambda fn: (_ for _ in ()).throw(AmigaError("link gone")))
    monkeypatch.setattr(server, "_fpu_check", lambda *a, **k: ("", False))
    monkeypatch.setattr(server, "_ppc_program_note", lambda path: "")
    monkeypatch.setattr(server, "_window_titles", lambda: [])
    slept = []
    monkeypatch.setattr(server.time, "sleep", lambda s: slept.append(s))
    monkeypatch.setattr(server, "amiga_status", lambda: "sysinfo ok")

    with bound(session):
        text = server.amiga_run("SYS:C/Version")
    assert slept == [5]
    assert "after reconnecting:\nsysinfo ok" in text


def test_follower_stops_polling_under_testing(tmp_path, monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    calls = {"n": 0}

    def fetch(position):
        calls["n"] += 1
        raise AmigaError("connection closed by amigentd")

    follower = follow.Follower("debug", tmp_path / "log", fetch, every=0.01)
    follower.tick()
    follower.tick()
    follower.tick()
    assert calls["n"] == 1
    assert follower.lost_since is not None
    assert follower._stop.is_set()
    log = (tmp_path / "log").read_text(encoding="iso-8859-1")
    assert "AMIGENT_TESTING: stopped following" in log


def test_follower_keeps_polling_by_default(tmp_path):
    calls = {"n": 0}

    def fetch(position):
        calls["n"] += 1
        raise AmigaError("connection closed by amigentd")

    follower = follow.Follower("debug", tmp_path / "log", fetch, every=0.01)
    follower.tick()
    follower.tick()
    assert calls["n"] == 2
    assert not follower._stop.is_set()
