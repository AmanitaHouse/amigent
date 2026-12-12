"""The donation address is the same everywhere it is named."""

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
URL = "https://paypal.me/akustikrausch"


def test_the_donation_address_is_the_same_everywhere():
    for name in (".github/FUNDING.yml", "README.md", "pyproject.toml", "scripts/make_release.py",
                 "src/amigent/web/index.html"):
        found = set(re.findall(r"https://paypal\.me/\w+", (ROOT / name).read_text(encoding="utf-8")))
        assert found == {URL}, name


def test_the_menu_opens_the_address_of_the_about_window():
    page = (ROOT / "src/amigent/web/index.html").read_text(encoding="utf-8")
    script = (ROOT / "src/amigent/web/viewer.js").read_text(encoding="utf-8")
    assert f'id="about-donate" href="{URL}"' in page and 'id="m-donate"' in page
    assert '$("m-donate").addEventListener("click", () => window.open($("about-donate").href' in script
