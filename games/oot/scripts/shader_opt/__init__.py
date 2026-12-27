"""Rewrites the text of a translated pixel shader so that fewer values are alive at once, and that of a mesh shader so that it
needs no stage memory (mesh.py).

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
from . import fission, march, mesh, meshdraw, prepare, rewrite as _rewrite

DEPTH = 200000     # the rewrite recurses once for each statement of a path
LEAST_WORK = 150   # a shorter pixel shader without a lamp loop gains nothing
LEAST_PARTS = 3    # two draws repeat more of the shader than their fewer registers win back (measured)
MOST_PARTS = 4     # that the renderer draws one shader in (OOT_PARTS_MOST in nvn_mtl.m)
STAGES = 'cull', 'mesh', 'vertex'   # the libraries that draw a task and a mesh shader without Metal's stages for them (meshdraw.py)
MOST_LEFT = 0.97   # without a lamp loop, a rewrite that leaves more of the operations than this can be slower than the original
_WATER = '-0.00999999977648'   # a reflection march: the longest shaders, where fewer registers are worth more operations
_WATERS = re.compile(re.escape(_WATER) + r'|\b0\.(?:046496473252773284912109375|14893616735935211181640625)\b')   # water with or without it
_LAMPS = re.compile(r'as_type<int>\(_\d+\) \+ \(-100\)')
_MESH = re.compile(r'^\[\[mesh\]\] void main0', re.M)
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
    """A mesh shader with stage memory, a pixel shader with a lamp loop, or a long one."""
    if _MESH.search(text):
        return 'dm_stage_body(' in text
    return bool(_FRAGMENT.search(text)) and (bool(_LAMPS.search(text)) or work(text) >= LEAST_WORK)


def gains(text, result):
    """Is result, the rewritten text, worth its place? A mesh shader and a lamp loop always gain."""
    return bool(_MESH.search(text)) or bool(_LAMPS.search(text)) or work(result) <= MOST_LEFT * work(text)


def optimize(text, relaxed=False):
    """The rewritten text, or Refused(reason). relaxed: the text compiles with relaxed math."""
    if sys.getrecursionlimit() < DEPTH:
        sys.setrecursionlimit(DEPTH)
    try:
        if _MESH.search(text):
            return mesh.rewrite(text)
        water = _WATER in text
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
    except (_rewrite.Un, mesh.NoMesh) as e:
        raise Refused(str(e)) from None
    except Exception as e:
        raise Refused(f'{type(e).__name__}: {e}') from None


def parts(text, relaxed):
    """The optimized text of a water shader cut into draws (fission.py), or [] for a text that stays whole."""
    if not relaxed or not _WATERS.search(text):
        return []
    try:
        texts = fission.parts(text)
    except fission.NoParts:
        return []
    return texts if LEAST_PARTS <= len(texts) <= MOST_PARTS else []


def part_name(digest, part, count):
    """What the library of a part (1 to count) is called; digest: SHA-256 of the translator's text (oot_parts.inc)."""
    return hashlib.sha256(f'{digest}.part{part}of{count}'.encode()).hexdigest()


def stages(text, result=None):
    """The texts that draw a task or mesh shader without Metal's object and mesh stages, by their names in STAGES; {} for any
    other text and for a shader that keeps those stages. result: the optimized text, None without one."""
    try:
        if '[[mesh]]' in text:
            return {'mesh': meshdraw.kernel(result or text), 'vertex': meshdraw.vertex(result or text)}
        return {'cull': meshdraw.cull(text)} if '[[object]]' in text else {}
    except meshdraw.NoDraw:
        return {}


def stage_name(digest, stage):
    """What the library of one of STAGES is called; digest: SHA-256 of the translator's text (oot_mesh_draw.inc)."""
    return hashlib.sha256(f'{digest}.{stage}'.encode()).hexdigest()
