"""AMIGENT_TESTING: no reconnect, repeat, fallback, rediscovery or follow-up.

Fault injection uses in-process fakes only. No physical Amiga is contacted.
"""

from __future__ import annotations

import pytest

import amigent.server as server
from amigent import follow, machines, safety, tls
from amigent.amigentd import Amigentd, AmigentdError, AmigentdRefused
from amigent.channel import DIR, AmigaChannel, Commands, Request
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
        self.notes = 0
        self._fail_exec = None
        self._fail_connect = None
        self.backend = self

    def note(self, line):
        self.notes += 1

    def connect(self):
        self.connects += 1
        if self._fail_connect is not None:
            err, self._fail_connect = self._fail_connect, None
            raise err
        self.connected = True

    def close(self):
        self.closed += 1
        self.connected = False

    def exec(self, command, cd=None, timeout=30, scratch=None):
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


def test_daemon_refusal_is_not_comms_loss(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    ctl._fail_exec = AmigaError("object not found", code=205)
    session.ctl = ctl

    with bound(session), pytest.raises(AmigaError) as raised:
        server._with_ctl(lambda: session.ctl.exec("Dir"))
    assert raised.value.code == 205
    assert not isinstance(raised.value, UncertainCompletion)
    assert not safety.held(HOST)
    assert ctl.connects == 0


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


def test_hold_blocks_already_connected_socket(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    session.ctl = ctl
    safety.mark_held(HOST)

    with bound(session), pytest.raises(AmigaError, match="held after a communications loss"):
        server._with_ctl(lambda: session.ctl.exec("Version"))
    assert ctl.execs == 0
    assert ctl.connects == 0


def test_guard_inside_lock_sees_hold_set_while_entering(monkeypatch):
    """Hold established as the exclusive lock is taken must still block transmission."""
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    session.ctl = ctl
    real_exclusive = server._exclusive

    class Wrap:
        def __enter__(self):
            safety.mark_held(HOST)
            self.cm = real_exclusive()
            return self.cm.__enter__()

        def __exit__(self, *a):
            return self.cm.__exit__(*a)

    monkeypatch.setattr(server, "_exclusive", lambda: Wrap())
    with bound(session), pytest.raises(AmigaError, match="held after a communications loss"):
        server._with_ctl(lambda: session.ctl.exec("Version"))
    assert ctl.execs == 0
    assert ctl.connects == 0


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


@pytest.mark.parametrize("switch", ["AMIGENT_TESTING", "AMIGENT_REQUIRE_TLS", "both"])
def test_blocks_rediscovery_combinations(monkeypatch, switch):
    if switch in ("AMIGENT_TESTING", "both"):
        monkeypatch.setenv("AMIGENT_TESTING", "1")
    if switch in ("AMIGENT_REQUIRE_TLS", "both"):
        monkeypatch.setenv("AMIGENT_REQUIRE_TLS", "1")
    assert safety.blocks_rediscovery()
    dials = {"n": 0}

    def boom_relocate(host):
        dials["n"] += 1
        return "10.0.0.99"

    monkeypatch.setattr(machines, "relocate", boom_relocate)
    monkeypatch.setattr(tls, "_dial", lambda *a, **k: (_ for _ in ()).throw(OSError("down")))
    monkeypatch.setattr(tls.roster, "identity", lambda h: h)
    monkeypatch.setattr(tls.roster, "address", lambda h: "10.0.0.5")
    monkeypatch.setattr(tls.roster, "is_id", lambda h: True)
    with pytest.raises(OSError):
        tls.connect(HOST, 6801, 1)
    assert dials["n"] == 0


def test_testing_skips_plain_tls_diagnostic(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    called = {"n": 0}

    def fake_why(address, port):
        called["n"] += 1
        return "plain closed"

    monkeypatch.setattr(tls, "_why_tls_refused", fake_why)
    monkeypatch.setattr(tls, "wanted", lambda host: True)

    def refuse(*a, **k):
        raise ConnectionRefusedError("refused")

    monkeypatch.setattr(tls.socket, "create_connection", refuse)
    with pytest.raises(ConnectionRefusedError):
        tls._dial("10.0.0.5", HOST, 6801, 1)
    assert called["n"] == 0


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


def test_screen_once_holds_under_testing(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    screen = Amigentd(HOST, 6801, timeout=1)
    screen._sock = object()
    puts = {"n": 0}

    def boom():
        puts["n"] += 1
        raise AmigentdError("connection closed by amigentd")

    monkeypatch.setattr(screen, "close", lambda: None)
    with pytest.raises(UncertainCompletion):
        screen._once(boom)
    assert puts["n"] == 1
    assert safety.held(HOST)


def test_screen_refused_is_not_hold(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    screen = Amigentd(HOST, 6801, timeout=1)
    screen._sock = object()

    def boom():
        raise AmigentdRefused("command 5 refused")

    with pytest.raises(AmigentdRefused):
        screen._once(boom)
    assert not safety.held(HOST)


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


def test_channel_one_guards_held_before_put(monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    safety.mark_held(HOST)
    chan = AmigaChannel(HOST, 6801, timeout=1)
    chan._sock = object()
    puts = {"n": 0}
    monkeypatch.setattr(chan, "_put", lambda req: puts.__setitem__("n", puts["n"] + 1))
    monkeypatch.setattr(chan, "_sync_packing", lambda: None)
    with pytest.raises(AmigaError, match="held"):
        chan._one(Request(DIR, "RAM:"))
    assert puts["n"] == 0


def test_note_skips_held_target(monkeypatch):
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    session.ctl = ctl
    safety.mark_held(HOST)
    with bound(session):
        assert server._note("amiga_list") is False
    assert ctl.notes == 0


def test_amiga_run_raises_uncertain_not_success_string(monkeypatch):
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

    with bound(session), pytest.raises(UncertainCompletion) as raised:
        server.amiga_run("SYS:C/Version")
    assert "uncertain completion" in str(raised.value) or "did not finish" in str(raised.value)
    assert "AMIGENT_TESTING: no automatic amiga_status" in str(raised.value)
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


def test_held_request_with_existing_socket(monkeypatch):
    """Acceptance 1: held _request() must not put on an already-open socket."""
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    safety.mark_held(HOST)
    chan = AmigaChannel(HOST, 6801, timeout=1)
    chan._sock = object()
    puts = {"n": 0}
    monkeypatch.setattr(chan, "_put", lambda req: puts.__setitem__("n", puts["n"] + 1))
    monkeypatch.setattr(chan, "_sync_packing", lambda: None)
    with pytest.raises(AmigaError, match="held"):
        chan._request(DIR, "RAM:")
    assert puts["n"] == 0


def test_held_retry_with_existing_socket(monkeypatch):
    """Acceptance 2: held _retry() must not run fn on an already-open socket."""
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    safety.mark_held(HOST)
    screen = Amigentd(HOST, 6801, timeout=1)
    screen._sock = object()
    ran = {"n": 0}

    def fn():
        ran["n"] += 1
        return "ok"

    with pytest.raises(AmigaError, match="held"):
        screen._retry(fn)
    assert ran["n"] == 0


class _Sock:
    """Stand-in socket: enough for settimeout before a scripted _put failure."""

    def settimeout(self, value):
        self.timeout = value


def test_partial_put_in_one_is_uncertain(monkeypatch):
    """Acceptance 3a: failure inside _put after transmission began is uncertain."""
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    chan = AmigaChannel(HOST, 6801, timeout=1)
    chan._sock = _Sock()
    monkeypatch.setattr(chan, "_sync_packing", lambda: None)

    def boom_put(req):
        raise OSError("partial sendall")

    monkeypatch.setattr(chan, "_put", boom_put)
    monkeypatch.setattr(chan, "close", lambda: None)
    with pytest.raises(UncertainCompletion) as raised:
        chan._one(Request(DIR, "RAM:"))
    assert "uncertain completion" in str(raised.value)
    assert "not attempted" not in str(raised.value)
    assert isinstance(raised.value.__cause__, OSError)
    assert safety.held(HOST)


def test_partial_put_first_pipeline_is_uncertain(monkeypatch):
    """Acceptance 3b: failure on the first pipeline _put is uncertain, not 'not attempted'."""
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    chan = AmigaChannel(HOST, 6801, timeout=1)
    chan._sock = _Sock()
    chan.protocol = 6
    monkeypatch.setattr(chan, "_sync_packing", lambda: None)
    monkeypatch.setattr(chan, "_allow", lambda cmd: None)

    def boom_put(req):
        raise OSError("broken pipe on first write")

    monkeypatch.setattr(chan, "_put", boom_put)
    monkeypatch.setattr(chan, "close", lambda: None)
    with pytest.raises(UncertainCompletion) as raised:
        chan.pipeline([Request(DIR, "RAM:")])
    assert "uncertain completion" in str(raised.value)
    assert "not attempted" not in str(raised.value)
    assert safety.held(HOST)


def test_testing_suppresses_monitor_notes(monkeypatch):
    """Acceptance 4: under testing, notes never hit the target; diary stays host-side."""
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    session.ctl = ctl
    with bound(session):
        assert server._note("amiga_list SYS:") is False
    assert ctl.notes == 0
    # Channel.note likewise skips the wire while testing.
    chan = AmigaChannel(HOST, 6801, timeout=1)
    chan._sock = object()
    chan.protocol = 6
    chan._notes = True
    sends = {"n": 0}
    monkeypatch.setattr(chan, "_send", lambda data: sends.__setitem__("n", sends["n"] + 1))
    chan.note("should stay local")
    assert sends["n"] == 0


def test_mcp_uncertain_and_labelled_dispatch(monkeypatch):
    """Acceptance 5: real MCP call_tool + labelled wrapper preserve failure classes."""
    import asyncio

    from amigent.sessions import active
    from mcp.server.fastmcp.exceptions import ToolError

    monkeypatch.setenv("AMIGENT_TESTING", "1")
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    original = AmigaError("connection closed by amigentd")
    ctl._fail_exec = original
    session.ctl = ctl
    monkeypatch.setattr(session, "refresh_address", lambda: None)
    label = "Box (192.0.2.10)"
    monkeypatch.setattr(server.sessions, "resolve",
                        lambda machine="": (session, label if machine else ""))
    # call_tool must not inherit a leftover bound session from other tests.
    token = active.set(None)
    try:
        # FastMCP wraps tool exceptions in ToolError; clients distinguish by markers.
        with pytest.raises(ToolError) as plain:
            asyncio.run(server.mcp.call_tool("amiga_exec", {"command": "Version"}))
        plain_text = str(plain.value)
        assert safety.ERR_UNCERTAIN in plain_text
        assert safety.ERR_NOT_ATTEMPTED not in plain_text
        assert safety.held(HOST)

        safety.resume(HOST)
        ctl2 = _ScriptedCtl()
        ctl2._fail_exec = AmigaError("connection closed by amigentd")
        session.ctl = ctl2
        # Real labelled wrapper (sync path): type preserved, not a hand-built exception.
        with pytest.raises(UncertainCompletion) as labelled:
            server.amiga_exec("Version", machine="Box")
        text = str(labelled.value)
        assert text.startswith(f"{label}:")
        assert safety.ERR_UNCERTAIN in text
        assert isinstance(labelled.value, UncertainCompletion)
        assert safety.held(HOST)

        # Known non-execution marker, not uncertain completion.
        safety.resume(HOST)
        ctl3 = _ScriptedCtl()
        ctl3.connected = False
        ctl3._fail_connect = AmigaError("cannot reach amigentd")
        session.ctl = ctl3
        with pytest.raises(ToolError) as missing:
            asyncio.run(server.mcp.call_tool("amiga_exec", {"command": "Version"}))
        assert safety.ERR_NOT_ATTEMPTED in str(missing.value)
        assert safety.ERR_UNCERTAIN not in str(missing.value)

        # Allowlist: amiga_restart and amiga_follow are refused (positive list).
        safety.resume()
        for name, args in (
            ("amiga_restart", {}),
            ("amiga_follow", {"source": "debug"}),
            ("amiga_power", {"action": "off"}),
        ):
            with pytest.raises(ToolError) as refused:
                asyncio.run(server.mcp.call_tool(name, args))
            assert safety.ERR_UNSUPPORTED in str(refused.value), name
    finally:
        active.reset(token)
        session.lookout._pool.shutdown(wait=True)


def test_testing_tools_allowlist_is_positive(monkeypatch):
    """Unassessed tools are absent from the testing profile by default."""
    import asyncio

    monkeypatch.setenv("AMIGENT_TESTING", "1")
    shown = {t.name for t in asyncio.run(server.mcp.list_tools())}
    assert shown == server.TESTING_TOOLS
    assert "amiga_restart" not in shown
    assert "amiga_follow" not in shown
    assert "amiga_exec" in shown


def test_default_interactive_regression(monkeypatch):
    """Acceptance 6: with testing off, reconnect/repeat and notes behave as before."""
    session = MachineSession(HOST)
    ctl = _ScriptedCtl()
    ctl._fail_exec = AmigaError("connection closed by amigentd")
    session.ctl = ctl
    with bound(session):
        assert server._with_ctl(lambda: session.ctl.exec("Version")) == ExecResult(0, "ran Version")
    assert ctl.execs == 2
    assert ctl.connects == 1
    assert not safety.held(HOST)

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

    # Notes still reach an up link when testing is off.
    ctl.connected = True
    with bound(session):
        assert server._note("amiga_list") is True
    assert ctl.notes == 1


def test_follower_stops_polling_under_testing(tmp_path, monkeypatch):
    monkeypatch.setenv("AMIGENT_TESTING", "1")
    calls = {"n": 0}

    def fetch(position):
        calls["n"] += 1
        raise AmigaError("connection closed by amigentd")

    follower = follow.Follower("debug", tmp_path / "log", fetch, every=0.01, host=HOST)
    follower.tick()
    follower.tick()
    follower.tick()
    assert calls["n"] == 1
    assert follower.lost_since is not None
    assert follower._stop.is_set()
    assert safety.held(HOST)
    log = (tmp_path / "log").read_text(encoding="iso-8859-1")
    assert "AMIGENT_TESTING: stopped following" in log


def test_follower_respects_existing_hold(tmp_path):
    safety.mark_held(HOST)
    calls = {"n": 0}

    def fetch(position):
        calls["n"] += 1
        return position, b""

    follower = follow.Follower("debug", tmp_path / "log", fetch, every=0.01, host=HOST)
    follower.tick()
    assert calls["n"] == 0
    assert follower._stop.is_set()


def test_follower_keeps_polling_by_default(tmp_path):
    calls = {"n": 0}

    def fetch(position):
        calls["n"] += 1
        raise AmigaError("connection closed by amigentd")

    follower = follow.Follower("debug", tmp_path / "log", fetch, every=0.01, host=HOST)
    follower.tick()
    follower.tick()
    assert calls["n"] == 2
    assert not follower._stop.is_set()
    assert not safety.held(HOST)


def test_stdio_mcp_testing_failure_markers(tmp_path):
    """Actual local MCP stdio exchange: success, not-attempted, uncertain, held, unsupported.

    Distinguishes outcomes by AMIGENT_TESTING_ERR=* markers in tool error text,
    not by Python exception types (those do not survive JSON-RPC).
    """
    import socket
    import threading
    import time

    from fakeamiga import FakeAmiga
    from test_mcp_safety import Stdio, Tripwire, _child_config, _server_env

    # 1. Successful tool result + allowlist via tools/list
    fake = FakeAmiga()
    fake.add("SYS:C/Dir", b"dir")
    ctl = Tripwire()
    _child_config(tmp_path, None)
    scratch_env = dict(AMIGENT_TESTING="1", AMIGENT_NO_UPDATE_CHECK="1",
                       AMIGENT_EXEC_SCRATCH="RAM:amigent-tmp/",
                       AMIGENT_EXEC_VOLATILE_OK="1")
    mcp = Stdio(_server_env(tmp_path, fake.port, ctl.port, **scratch_env))
    try:
        mcp.start()
        tools = {t["name"] for t in mcp.request("tools/list")["result"]["tools"]}
        assert tools == server.TESTING_TOOLS
        assert "amiga_restart" not in tools
        listed = mcp.call("amiga_list", {"path": "SYS:"})
        assert not listed.get("isError")
        assert "C" in listed["content"][0]["text"]
    finally:
        mcp.stop()
        ctl.close()
        fake.close()

    # 2 / 4 / 5. Known non-execution, held refusal, unsupported (dead screen port)
    ctl2 = Tripwire()
    dead = socket.socket()
    dead.bind(("127.0.0.1", 0))
    dead_port = dead.getsockname()[1]
    dead.close()
    _child_config(tmp_path / "dead", None)
    mcp2 = Stdio(_server_env(tmp_path / "dead", dead_port, ctl2.port, **scratch_env))
    try:
        mcp2.start()
        failed = mcp2.call("amiga_exec", {"command": "Version"})
        assert failed.get("isError")
        text = failed["content"][0]["text"]
        assert safety.ERR_NOT_ATTEMPTED in text
        assert safety.ERR_UNCERTAIN not in text

        held = mcp2.call("amiga_exec", {"command": "Version"})
        assert held.get("isError")
        assert safety.ERR_HELD in held["content"][0]["text"]

        unsupported = mcp2.call("amiga_restart", {})
        assert unsupported.get("isError")
        assert safety.ERR_UNSUPPORTED in unsupported["content"][0]["text"]
        follow_refused = mcp2.call("amiga_follow", {"source": "debug"})
        assert follow_refused.get("isError")
        assert safety.ERR_UNSUPPORTED in follow_refused["content"][0]["text"]
    finally:
        mcp2.stop()
        ctl2.close()

    # 3. Uncertain completion: drop the socket after transmission has begun
    fake3 = FakeAmiga(exec_delay=3.0)
    fake3.info = {"exec_scratch": "1"}
    fake3.add("SYS:C/Dir", b"dir")
    fake3.answers["Version"] = (0, "amigaOS")
    ctl3 = Tripwire()
    _child_config(tmp_path / "drop", None)
    mcp3 = Stdio(_server_env(tmp_path / "drop", fake3.port, ctl3.port, **scratch_env))
    try:
        mcp3.start()
        warm = mcp3.call("amiga_list", {"path": "SYS:"})
        assert not warm.get("isError")

        result_box = {}

        def call_exec():
            result_box["r"] = mcp3.call("amiga_exec", {"command": "Version"})

        worker = threading.Thread(target=call_exec)
        worker.start()
        time.sleep(0.4)
        fake3.drop_clients()
        worker.join(timeout=30)
        assert not worker.is_alive()
        uncertain = result_box["r"]
        assert uncertain.get("isError")
        utext = uncertain["content"][0]["text"]
        assert safety.ERR_UNCERTAIN in utext
        assert safety.ERR_NOT_ATTEMPTED not in utext
        assert "AMIGENT_EXEC_CLEANUP=uncertain" in utext
        assert "AMIGENT_EXEC_ARTEFACT=RAM:amigent-tmp/" in utext
    finally:
        mcp3.stop()
        ctl3.close()
        fake3.close()
