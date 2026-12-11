"""Exceptions shared by the DISPLAY patcher package."""


class PatchError(Exception):
    """A user-facing patch failure (bad input, wrong version, no free hole)."""
