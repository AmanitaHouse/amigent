"""The one error everybody throws, whichever daemon is on the other end."""

from __future__ import annotations


class AmigaError(Exception):
    """The daemon said no, or the wire went dead. code is set when the Amiga answered."""

    def __init__(self, message: str, code: int | None = None):
        super().__init__(message)
        self.code = code


class UncertainCompletion(AmigaError):
    """The link failed after the request may already have reached the Amiga.

    Raised under AMIGENT_TESTING instead of reconnecting or repeating. code is
    always None: the Amiga's answer is unknown.
    """
