"""The viewer's page is well formed: an unclosed dialog hides every dialog after it."""

from collections import Counter
from html.parser import HTMLParser
from pathlib import Path

PAGE = Path(__file__).resolve().parents[1] / "src" / "amigent" / "web" / "index.html"
VOID = {"meta", "link", "input", "br", "img", "hr"}


class Structure(HTMLParser):
    def __init__(self):
        super().__init__()
        self.open, self.problems, self.ids = [], [], Counter()

    def handle_starttag(self, tag, attrs):
        name = dict(attrs).get("id")
        if name:
            self.ids[name] += 1
        if tag == "dialog" and [t for t, _ in self.open] != ["html", "body"]:
            self.problems.append(f"dialog {name} is inside {self.open[-1]}")
        if tag not in VOID:
            self.open.append((tag, self.getpos()[0]))

    def handle_startendtag(self, tag, attrs):
        name = dict(attrs).get("id")
        if name:
            self.ids[name] += 1

    def handle_endtag(self, tag):
        if self.open and self.open[-1][0] == tag:
            self.open.pop()
        else:
            self.problems.append(f"</{tag}> in line {self.getpos()[0]} closes nothing, open: {self.open[-1:]}")


def test_every_element_is_closed_and_every_id_is_there_once():
    page = Structure()
    page.feed(PAGE.read_text(encoding="utf-8"))
    assert page.problems == []
    assert page.open == []
    assert [name for name, count in page.ids.items() if count > 1] == []
