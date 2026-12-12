"""amigent-setup --serve: the folder it offers."""

from amigent import serve


def test_serve_offers_every_build(monkeypatch, tmp_path):
    monkeypatch.setattr(serve, "in_wsl", lambda: False)
    monkeypatch.setattr(serve.tempfile, "mkdtemp", lambda prefix: str(tmp_path))
    _, folder = serve.server_command(8001)
    for name in ("amigentd", "amigentd.000", "amigentd.os4"):
        assert (folder / name).read_bytes() == (serve.AMIGA_BIN / name).read_bytes()
