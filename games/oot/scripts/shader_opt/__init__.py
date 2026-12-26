"""Rewrites the text of a translated pixel shader so that fewer values are alive at once.

Many values alive at once cost GPU time on the Mac: a shader that needs more registers runs on fewer pixels at a time.
optimize() moves each value to the innermost place that needs it, drops values that no path reads, writes out the first turn
of a loop and orders each block for few live values. Every operation and its inputs stay as they are, so the results are the
same bit for bit. For a text that compiles with relaxed math, it also changes the order of sums and products after a loop
(linear.py), as the compiler may do there. The game looks a library up by the SHA-256 of the translator's text, so the library
of the rewritten text is stored under that name."""
import hashlib
import re
import sys
from pathlib import Path
from . import march, prepare, rewrite as _rewrite

DEPTH = 200000     # the rewrite recurses once for each statement of a path
LEAST_WORK = 150   # a shorter pixel shader without a lamp loop gains nothing
MOST_LEFT = 0.97   # without a lamp loop, a rewrite that leaves more of the operations than this can be slower than the original
_LAMPS = re.compile(r'as_type<int>\(_\d+\) \+ \(-100\)')
_FRAGMENT = re.compile(r'^(?:\[\[ early_fragment_tests \]\] )?fragment', re.M)
_VALUE = re.compile(r' = ([^\n]*;)')
_COPY = re.compile(r'(?:-?\w+(?:\.\w+)?|\(-?\w+\));')


class Refused(Exception):
    """The text cannot be rewritten; the message names the reason."""


def _rule():
    files = sorted(Path(__file__).parent.glob('*.py'), key=lambda p: p.name)
    return hashlib.sha256(b''.join(f.name.encode() + b'\0' + f.read_bytes() for f in files)).hexdigest()[:16]


RULE = _rule()   # names the rewrite: a change of any module makes a new rule


def work(text):
    """The number of statements of the pixel shader that compute a value; a copy costs nothing."""
    return sum(not _COPY.fullmatch(value) for value in _VALUE.findall(text, _FRAGMENT.search(text).start()))


def wanted(text):
    """A pixel shader with a lamp loop, or a long one."""
    return bool(_FRAGMENT.search(text)) and (bool(_LAMPS.search(text)) or work(text) >= LEAST_WORK)


def gains(text, result):
    """Is result, the rewritten text, worth its place? A lamp loop always gains."""
    return bool(_LAMPS.search(text)) or work(result) <= MOST_LEFT * work(text)


def optimize(text, relaxed=False):
    """The rewritten text, or Refused(reason). relaxed: the text compiles with relaxed math."""
    if sys.getrecursionlimit() < DEPTH:
        sys.setrecursionlimit(DEPTH)
    try:
        water = '-0.00999999977648' in text   # a reflection march: the longest shaders, where fewer registers are worth more operations
        if water:
            try:
                text = march.rewrite(text)
            except march.NoMarch:
                pass
        text = _rewrite.rewrite(prepare.rewrite(text), sums=relaxed, narrow=water)
        if water and relaxed:
            try:
                text = march.straight(text)
            except march.NoMarch:
                pass
        return text
    except _rewrite.Un as e:
        raise Refused(str(e)) from None
    except Exception as e:
        raise Refused(f'{type(e).__name__}: {e}') from None
