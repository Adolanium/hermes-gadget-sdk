"""How long each stage of a turn took, from the end of what the user said to the end of the reply.

The hub marks the stages as they pass it; nothing is asked of the device. Only times are kept, never
what was said. The gateway logs a line per turn, and ``hermes gadget timing`` shows the last ones.
"""

from __future__ import annotations

import statistics
import time
from collections import deque
from typing import Any, Callable, Iterable

KEEP = 20  # turns remembered per connection

# In the order they usually happen, with the words a person reads. All but the first two are seconds
# since the recording (or the typed message) was complete.
STAGES = (
    ("spoke", "recording"),       # how long the user spoke
    ("upload", "upload lag"),     # what the link added: from start to end of the upload, beyond the speech itself
    ("transcript", "transcript"),
    ("first_text", "first text"),
    ("first_audio", "first audio"),
    ("total", "done"),
)
_MARKS = {"transcript", "first_text", "first_audio"}


class TurnTimer:
    """One connection's turns. A request opens a turn, and the ``turn.start`` that follows names it."""

    def __init__(self, clock: Callable[[], float] = time.monotonic):
        self._clock = clock
        self._open: dict[str, Any] | None = None
        self._turn: str | None = None  # the open turn's id, once Hermes started it
        self._at = 0.0
        self.turns: deque[dict[str, Any]] = deque(maxlen=KEEP)

    def request(self, kind: str, *, spoke: float | None = None, upload: float | None = None) -> None:
        """The user's words are all here. ``upload`` is how long they took to arrive, None when that
        says nothing about the link (a recording sent again after a lost connection)."""
        self._at, self._turn = self._clock(), None
        self._open = {"kind": kind}
        if spoke is not None:
            self._open["spoke"] = round(spoke, 2)
            if upload is not None:
                self._open["upload"] = round(max(0.0, upload - spoke), 2)

    def started(self, turn: str) -> None:
        if self._open is not None and self._turn is None:
            self._turn = turn

    def mark(self, stage: str, turn: str | None = None) -> None:
        """The first time counts. Text and audio carry their turn, so a reply still arriving for the
        turn before is not taken for this one's."""
        if self._open is None or stage not in _MARKS or stage in self._open:
            return
        if stage != "transcript" and (self._turn is None or turn != self._turn):
            return
        self._open[stage] = round(self._clock() - self._at, 2)

    def ended(self, turn: str, outcome: str) -> dict[str, Any] | None:
        """The finished turn, or None when ``turn`` is not the one being timed."""
        if self._open is None or self._turn is None or turn != self._turn:
            return None
        done, self._open, self._turn = self._open, None, None
        done["total"] = round(self._clock() - self._at, 2)
        done["outcome"] = outcome
        self.turns.append(done)
        return done

    def drop(self) -> None:
        self._open = self._turn = None

    def summary(self) -> dict[str, Any] | None:
        """For status.json: the last turns, newest last."""
        return {"turns": list(self.turns)} if self.turns else None


def line(turn: dict[str, Any]) -> str:
    parts = [f"{label} {turn[key]:.2f} s" for key, label in STAGES if isinstance(turn.get(key), (int, float))]
    return f"{turn.get('kind', 'turn')} turn ({turn.get('outcome', '?')}): " + ", ".join(parts)


def medians(turns: Iterable[dict[str, Any]]) -> dict[str, float]:
    """The median of each stage over the turns that reached it and succeeded."""
    good = [t for t in turns if t.get("outcome") == "success"]
    out = {}
    for key, _ in STAGES:
        values = [t[key] for t in good if isinstance(t.get(key), (int, float)) and not isinstance(t.get(key), bool)]
        if values:
            out[key] = round(statistics.median(values), 2)
    return out


def table(turns: list[dict[str, Any]]) -> str:
    """The turns and their medians as text columns."""
    head = ["turn", *(label for _, label in STAGES), "outcome"]
    rows = [[str(t.get("kind", "")), *(_cell(t.get(key)) for key, _ in STAGES), str(t.get("outcome", ""))]
            for t in turns]
    mid = medians(turns)
    if mid:
        rows.append(["median", *(_cell(mid.get(key)) for key, _ in STAGES), ""])
    widths = [max(len(r[i]) for r in [head, *rows]) for i in range(len(head))]
    return "\n".join("  ".join(c.ljust(w) for c, w in zip(r, widths)).rstrip() for r in [head, *rows])


def _cell(value: Any) -> str:
    return f"{value:.2f}" if isinstance(value, (int, float)) and not isinstance(value, bool) else "-"
