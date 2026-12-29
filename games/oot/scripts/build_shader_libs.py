#!/usr/bin/env python3
"""Compile a translation cache's shaders into Metal libraries ahead of time, for a game binary run from a work folder.

The runtime loads <folder of the game binary>/shader-libs/<SHA-256 of the MSL>.metallib instead of compiling a translated
shader's MSL when a draw first needs it (nvn_mtl.m shader_lib_prebuilt; build_app.py step_shader_libs does the same for
the startup shaders it packs into the app, with the same compiler flags). After `seed-shaders` (scripts/ns2_shader_corpus.py)
has translated every shader a Switch 2 game ships, this compiles those variants. Additional binding states and patched
pipeline variants may still need compilation during play.
Each library is named by its source, so a run reuses every one already built; a different compiler starts over.

  build_shader_libs.py --cache <translation cache (TOTK_SHADER_CACHE)> --out <folder of the game binary>/shader-libs
"""
import argparse
import collections
import concurrent.futures
import functools
import hashlib
import json
import os
import platform
import re
import shutil
from pathlib import Path
import subprocess
import sys

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO))
from build_app import (FRAG_MATH_RELAXED, METAL_FLAGS as BASE_METAL_FLAGS, METAL_FLAGS_RELAXED,   # noqa: E402
                       OOT_FRAG_MATH_RULE as MATH_RULE, frag_math_verdict, metal_compiler, shader_lib_options, shader_libs_restart)
sys.path.insert(0, str(Path(__file__).resolve().parent / 'dev'))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from game_slot import GameSlot
import shader_opt

# Match totk_precise_opts: the invariant position attribute requires this option.
# -fwrapv: SPIR-V, GLSL and the Switch's GPUs wrap on signed overflow; spirv-cross writes signed OpIMul / OpIAdd as plain int
# arithmetic, where overflow is undefined in MSL and Metal's front end optimizes as if it cannot happen. Ocarina's mesh
# shader 35785cddc971290c sign-extends a packed 16-bit light-probe coordinate with `as_type<int>(w) * 65536` and a shift;
# the compiler took the sign from the wrong bits and a wall in the Deku Tree (Gohma's room) was lit brightly. From
# seedds/nxnative docs/reference/shaders.md "Signed integer overflow in translated shaders" (MIT, PR #1844), which measured
# no GPU cost. The runtime's own compiles (nvn_mtl.m totk_precise_opts, a variant no library holds) go through
# MTLCompileOptions, which has no such option: a shader first met in play is compiled without it until the next build.
METAL_FLAGS = [*BASE_METAL_FLAGS, "-fpreserve-invariance", "-fwrapv"]

# Shared with the Mac runtime. This is a complete source digest, not a prefix;
# a changed translation must be investigated before it receives the workaround.
SIZE_POLICY = REPO/'games/totk/third_party/d2r_gfx/gfx/nvn/oot_mesh_size.h'
SIZE_SOURCE = re.search(r'#define OOT_MESH_SIZE_SOURCE_SHA256 "([0-9a-f]{64})"', SIZE_POLICY.read_text())[1]
NOWRAP_SOURCE = re.search(r'#define OOT_MESH_NOWRAP_SOURCE_SHA256 "([0-9a-f]{64})"', SIZE_POLICY.read_text())[1]
SIZE_MACOS_MAJOR = int(re.search(r'#define OOT_MESH_SIZE_MACOS_MAJOR (\d+)', SIZE_POLICY.read_text())[1])
HOST_MACOS_MAJOR = int(platform.mac_ver()[0].split('.')[0] or 0)


def optimization_flags(source_sha):
    """What this source is compiled with after METAL_FLAGS (the last option of a pair counts)."""
    if HOST_MACOS_MAJOR != SIZE_MACOS_MAJOR:
        return []
    return ['-Os'] if source_sha == SIZE_SOURCE else ['-fno-wrapv'] if source_sha == NOWRAP_SOURCE else []


@functools.lru_cache(maxsize=1)
def mac_sdk_root():
    # Match `xcrun --sdk macosx metal`, including its environment. A bare
    # MetalToolchain driver used a different AIR target; -Os alone still failed.
    found = metal_compiler()
    if not found:
        raise RuntimeError('no Metal compiler for the mesh SDK selection')
    root = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'],
                                   env=found[2], text=True).strip()
    if not Path(root).is_dir():
        raise RuntimeError('macOS SDK directory is missing: '+root)
    return root


def source_verdict(src):
    return frag_math_verdict(src.read_bytes(), loaded=True)


def relaxed_sources(sources, prior):
    """The digests of the sources (digest -> file) that compile with relaxed math: the pixel shaders that
    oot_frag_math_verdict (nvn_frag_math.h) allows. The runtime compiles the variants it makes of them by the same rule.
    A source that the last run judged by this rule is not read again."""
    judged = {*prior.get('sources', {}).values(), *prior.get('variants', ())} if prior.get('math_rule') == MATH_RULE else set()
    rest = {sha: src for sha, src in sources.items() if sha not in judged}
    if len(rest) > 1000:   # worth the start of worker processes
        with concurrent.futures.ProcessPoolExecutor() as pool:
            verdicts = list(pool.map(source_verdict, rest.values(), chunksize=64))
    else:
        verdicts = map(source_verdict, rest.values())
    return judged & set(prior.get('relaxed_math', ())) & set(sources) | {
        sha for sha, verdict in zip(rest, verdicts) if verdict == FRAG_MATH_RELAXED}


def source_sdk_root(source_sha):
    return mac_sdk_root() if '-Os' in optimization_flags(source_sha) else ''


def stamp_math_rule(stamp):
    """The math rule that compiler.txt names, or None."""
    words = stamp.read_text().split() if stamp.is_file() else []
    return next((word.split('=', 1)[1] for word in words if word.startswith('math-rule=')), None)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def variant_texts(folders):
    """The texts that the game made of translated ones for a draw's bindings and had no library for (digest -> file). It keeps
    them as <digest>.metal in <translation cache>/variants (nvn_mtl.m variant_record)."""
    files = [src for folder in folders for src in sorted(folder.glob('*.metal')) if re.fullmatch('[0-9a-f]{64}', src.stem)]
    with concurrent.futures.ThreadPoolExecutor(min(16, (os.cpu_count() or 4) * 2)) as pool:
        return {src.stem: src for src, sha in zip(files, pool.map(digest, files, chunksize=64)) if sha == src.stem}


def write_atomic(path, text):
    temp = path.with_name(f'{path.name}.tmp-{os.getpid()}')
    temp.write_text(text, encoding='utf8')
    temp.replace(path)


def optimizer_rule():
    """Names the optimized texts: by the rewrite and by the rule that says which texts compile with relaxed math."""
    return hashlib.sha256(f'{shader_opt.RULE} {MATH_RULE}'.encode()).hexdigest()[:16]


def optimize_source(job):
    """Worker: writes <folder>/<digest>.metal (optimized text) or <digest>.refused (reason), and to <folder>/parts, under the
    names of their libraries, the texts of a shader drawn in parts and those that draw a task or mesh shader without Metal's
    stages for them; a text not wanted is 'plain'."""
    folder, sha, src, relaxed = job
    text = Path(src).read_text(encoding='utf8')

    def write_stages(result=None):
        for stage, own in shader_opt.stages(text, result).items():
            write_atomic(Path(folder)/'parts'/f'{shader_opt.stage_name(sha, stage)}.metal', own)
    if not shader_opt.wanted(text):
        write_stages()
        return sha, 'plain'
    try:
        result = shader_opt.optimize(text, relaxed)
        reason = '' if shader_opt.gains(text, result) else 'no gain'
    except shader_opt.Refused as e:
        reason = ' '.join(str(e).split())[:300]
    for part, own in enumerate(texts := [] if reason else shader_opt.parts(result, relaxed), 1):
        write_atomic(Path(folder)/'parts'/f'{shader_opt.part_name(sha, part, len(texts))}.metal', own)
    write_stages(None if reason else result)
    write_atomic(Path(folder)/f'{sha}.{"refused" if reason else "metal"}', reason or result)
    return sha, 'refused' if reason else 'metal'


def prepare_optimized(folder, by_sha, relaxed, jobs):
    """The optimized texts (digest -> file) of the sources (digest -> file), kept in <folder> = shader-opt/<optimizer_rule()>; a
    text with no file there is rewritten now, on `jobs` processes; relaxed: the digests that compile with relaxed math. plain.txt
    holds the digests of the texts that are not wanted, so a later run reads none of them. Folders of other rules go when this
    one is complete. Returns (texts, texts of the parts and texts of the stages by the names of their libraries, one line about the work)."""
    (folder/'parts').mkdir(parents=True, exist_ok=True)

    def listing():
        names = os.listdir(folder)
        return {n[:-6] for n in names if n.endswith('.metal')}, {n[:-8] for n in names if n.endswith('.refused')}
    plain_file = folder/'plain.txt'
    plain = set(plain_file.read_text().split()) if plain_file.is_file() else set()
    metal, refused = listing()
    have = plain | metal | refused
    missing = [(str(folder), sha, str(src), sha in relaxed) for sha, src in by_sha.items() if sha not in have]
    if len(missing) > 32:   # worth the start of worker processes
        with concurrent.futures.ProcessPoolExecutor(jobs) as pool:
            made = list(pool.map(optimize_source, missing, chunksize=16))
    else:
        made = list(map(optimize_source, missing))
    if any(kind == 'plain' for _, kind in made):
        write_atomic(plain_file, '\n'.join(sorted(plain | {sha for sha, kind in made if kind == 'plain'})) + '\n')
    for other in folder.parent.iterdir():
        if other != folder and other.is_dir() and re.fullmatch('[0-9a-f]{16}', other.name):
            shutil.rmtree(other)
    metal, refused = listing()
    texts = {sha: folder/f'{sha}.metal' for sha in by_sha if sha in metal and sha not in refused}
    written, parts = {n[:-6] for n in os.listdir(folder/'parts') if n.endswith('.metal')}, {}
    for sha in texts:
        for count in range(2, shader_opt.MOST_PARTS + 1):
            own = [shader_opt.part_name(sha, part, count) for part in range(1, count + 1)]
            if written.issuperset(own):
                parts.update({name: folder/'parts'/f'{name}.metal' for name in own})
    stages = {name: folder/'parts'/f'{name}.metal' for sha in by_sha for stage in shader_opt.STAGES
              if (name := shader_opt.stage_name(sha, stage)) in written}
    reasons = collections.Counter(re.sub(r'\d+', 'N', (folder/f'{sha}.refused').read_text())[:60] for sha in by_sha if sha in refused)
    top = ', '.join(f'{reason} x{n}' for reason, n in reasons.most_common(3))
    return texts, parts, stages, (f'shader text optimizer {folder.name}: {len(texts):,} optimized, {len(parts):,} parts of long shaders, '
                   f'{len(stages):,} stages of mesh draws, {sum(reasons.values()):,} refused'
                   + (f' ({top})' if top else '') + f', {len(by_sha) - len(missing):,} of {len(by_sha):,} texts kept from the last run')


# libraries-verified.json: each library's device, inode, size and modification time with the digest it was checked with.
# A library still that file keeps the digest instead of being read again (user 2026-11-11 "极速更新": reading 42,891
# sources and every library took 2 minutes of each update that compiled none). The change time is not compared: packing
# links the libraries into the app's shader data bundle, which changes their inodes'.
def lib_identity(path):
    s = path.stat()
    return [s.st_dev, s.st_ino, s.st_size, s.st_mtime_ns]


def seed_record(seed):
    """name -> SHA-256 of the seed's files that are still the files its .verified.json recorded (prepare_ns2_seed.py,
    record_verified): same device, inode, size and modification time. Not the change time: the old seed, removed in the
    background after a publish, shares these files' inodes, and each link it drops moves their change time."""
    try:
        record = json.loads(seed.with_name(seed.name + '.verified.json').read_text())
        files = record['files'] if record.get('schema') == 1 else {}
    except (OSError, ValueError, KeyError):
        return {}
    def same(item):   # a stat each, on all cores (2026-11-16: 117 us a stat on the external disk, 42,910 sources)
        name, entry = item
        if not name.endswith('_b.metal') or not isinstance(entry, list) or len(entry) != 6:
            return None
        try:
            return entry[5] if entry[:4] == lib_identity(seed / name) else None
        except OSError:
            return None
    items = list(files.items())
    with concurrent.futures.ThreadPoolExecutor(min(16, (os.cpu_count() or 4) * 2)) as pool:
        return {name: sha for (name, _), sha in zip(items, pool.map(same, items, chunksize=512)) if sha}


def recorded_libraries(out):
    try:
        record = json.loads((out/'libraries-verified.json').read_text())
        return record['files'] if record.get('schema') == 1 and isinstance(record.get('files'), dict) else {}
    except (OSError, ValueError, KeyError):
        return {}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--cache', type=Path, action='append', required=True,
                   help='translation cache; repeat to include recorded binding variants')
    p.add_argument('--variants', type=Path, action='append', default=[],
                   help='texts that the game made of translated shaders and recorded (<translation cache>/variants); repeat for more folders')
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--jobs', type=int, default=4)
    p.add_argument('--only', type=Path, help='compile only these shaders (one 64-hex key per line); the rest are compiled by the game at first use')
    a = p.parse_args()
    if not 1 <= a.jobs <= 32:
        p.error('--jobs must be between 1 and 32')
    found = metal_compiler()
    if not found:
        sys.exit('[RED] no Metal compiler (Xcode -> Settings -> Components: Metal Toolchain)')
    metal, compiler, env = found
    source_files = {}
    for cache in a.cache:
        for src in sorted(cache.glob('*_b.metal')):
            previous = source_files.get(src.name)
            if previous and digest(previous) != digest(src):
                sys.exit('conflicting translation caches for ' + src.name)
            source_files[src.name] = src
    if a.only:
        wanted = {line.strip() for line in a.only.read_text().splitlines() if line.strip()}
        source_files = {n: s for n, s in source_files.items() if n.split('-')[0].split('_')[0] in wanted}
    sources = list(source_files.values())
    if not sources:
        sys.exit(f'[RED] {a.cache}: no translated shaders (*_b.metal)')
    variants = {} if a.only else variant_texts(a.variants)
    identity = ' '.join([compiler, *METAL_FLAGS, f'math-rule={MATH_RULE}'])
    stamp = a.out/'compiler.txt'
    # Another math rule is no restart: only the libraries whose verdict it changes compile again (relaxed_sources).
    restart = shader_libs_restart(stamp, METAL_FLAGS, stamp_math_rule(stamp))
    if restart:
        print(f'compiling every shader again: {restart}', flush=True)
        a.out.rename(a.out.with_name(a.out.name + '.previous-' + str(os.getpid())))
    elif stamp.is_file() and stamp.read_text() != identity:
        print(f'another Metal compiler ({compiler}): the libraries already compiled are kept', flush=True)
    a.out.mkdir(parents=True, exist_ok=True)
    stamp.write_text(identity)
    manifest = a.out/'libraries-manifest.json'
    prior = json.loads(manifest.read_text()) if manifest.exists() else {}
    # The libraries the last run recorded stay this run's, also when another Metal compiler made them: only other options
    # make them another generation (build_app.shader_libs_restart; the manifest's compiler names the last run's).
    known = prior.get('files', {}) if shader_lib_options(prior.get('compiler', '')) == METAL_FLAGS else {}
    parser_depths = dict(prior.get('parser_depths', {})) if known else {}
    prior_options = prior.get('optimization_flags', {}) if known else {}
    prior_sdks = prior.get('sdk_roots', {}) if known else {}
    prior_relaxed = set(prior.get('relaxed_math', ())) if known else set()
    prior_optimized = prior.get('optimized', {}) if known else {}
    todo, source_hashes = {}, {}
    # A source the seed recorded as checked (prepare_ns2_seed.py record_verified) keeps that digest; the rest, and every
    # library not recorded as unchanged, are hashed on all cores (one thread took minutes per build).
    seed_known = {}
    for cache in a.cache:
        seed_known.update(seed_record(cache))
    lib_record = recorded_libraries(a.out)
    read = [0, 0]
    with concurrent.futures.ThreadPoolExecutor(min(16, (os.cpu_count() or 4) * 2)) as pool:
        def source_digest(src):
            if seed_known.get(src.name) and src.parent.resolve() in {c.resolve() for c in a.cache}:
                return seed_known[src.name]
            read[0] += 1
            return digest(src)
        source_digests = list(pool.map(source_digest, sources))
        relaxed = relaxed_sources({**variants, **dict(zip(source_digests, sources))}, prior)
        def lib_ok(sha):
            lib = a.out/f'{sha}.metallib'
            if not (lib.is_file() and lib.name in known):
                return False
            if prior_options.get(lib.name, []) != optimization_flags(sha) or (sha in prior_relaxed) != (sha in relaxed):
                return False   # source unchanged, but this library needs different compiler options
            if prior_sdks.get(lib.name, '') != source_sdk_root(sha):
                return False
            entry = lib_record.get(lib.name)
            try:
                if isinstance(entry, list) and len(entry) == 5 and entry[:4] == lib_identity(lib) and entry[4] == known[lib.name]:
                    return True
            except OSError:
                return False
            read[1] += 1
            return digest(lib) == known[lib.name]
        unique = sorted({*source_digests, *variants})
        lib_states = dict(zip(unique, pool.map(lib_ok, unique)))
    by_sha = {}
    for src, sha in zip(sources, source_digests):
        source_hashes[src.name] = sha
        by_sha.setdefault(sha, src)
    variants = {sha: src for sha, src in variants.items() if sha not in by_sha}
    by_sha.update(variants)

    made = set()   # the libraries compiled now: only they are hashed again for the manifest below
    # The optimized text of a source (shader_opt) is compiled under the digest of the original, which the game looks up. A
    # library made from another text than this run would use is compiled again; OOT_SHADER_OPT=0 uses every original.
    parts = {}   # the texts of the shaders drawn in parts and of the mesh draws' stages, by the names of their libraries; without all of them the whole shader draws
    optimized_texts, optimized_digests, folder = {}, {}, a.out.with_name('shader-opt')/optimizer_rule()

    def compile_one(item):
        digest, src = item
        partial = a.out/f'{digest}.partial'
        flags = [*METAL_FLAGS, *(METAL_FLAGS_RELAXED if digest in relaxed else []), *optimization_flags(digest)]
        sdk = source_sdk_root(digest)
        compile_env = dict(env, SDKROOT=sdk) if sdk else env

        def compile_text(text):
            r = subprocess.run([metal, *flags, '-o', partial, text], capture_output=True, text=True, env=compile_env)
            parser_depth = None
            if r.returncode and 'bracket nesting level exceeded maximum of 256' in r.stderr:
                # Two genuine OOT shaders have deeper structured control flow. This
                # changes only the compiler's parser limit, not their code or math.
                partial.unlink(missing_ok=True)
                parser_depth = 1024
                r = subprocess.run([metal, *flags, '-fbracket-depth=1024', '-o', partial, text],
                                   capture_output=True, text=True, env=compile_env)
            return r, parser_depth
        r, parser_depth = compile_text(optimized_texts.get(digest, src))
        fell_back = bool(r.returncode) and digest in optimized_texts and digest not in parts
        if fell_back:   # the original text keeps the library; the refusal keeps the next run from trying the optimized one
            write_atomic(folder/f'{digest}.refused', next((x for x in r.stderr.splitlines() if x.strip()), 'did not compile'))
            optimized_texts[digest].unlink(missing_ok=True)
            partial.unlink(missing_ok=True)
            r, parser_depth = compile_text(src)
        if r.returncode and digest in parts:
            partial.unlink(missing_ok=True)
            (a.out/f'{digest}.metallib').unlink(missing_ok=True)
            return digest, parser_depth, None, False
        if r.returncode:
            partial.unlink(missing_ok=True)
            (a.out/f'{digest}.metallib').unlink(missing_ok=True)
            return digest, parser_depth, f'{src.name}\n{r.stdout}{r.stderr}', fell_back
        partial.replace(a.out/f'{digest}.metallib')
        return digest, parser_depth, None, fell_back

    failed, done, fell, stale = [], 0, 0, set()
    os.environ.setdefault('TOTK_GAME_SLOT_DIR', str(Path.home() / 'Library/Application Support/MacNativeGames/TOTK/game-slot'))
    with GameSlot(owner='build', purpose='OOT offline Metal libraries', expect_seconds=1800):
        if os.environ.get('OOT_SHADER_OPT') != '0':
            found, parts, stages, summary = prepare_optimized(folder, by_sha, relaxed, a.jobs)
            print(summary, flush=True)
            relaxed.update(parts)
            parts.update(stages)   # like a part: without them the shader draws as it did
            by_sha.update(parts)
            lib_states.update({name: lib_ok(name) for name in parts})
            found.update(parts)
            optimized_texts.update(found)
            with concurrent.futures.ThreadPoolExecutor(min(16, (os.cpu_count() or 4) * 2)) as pool:
                optimized_digests.update(zip(found, pool.map(digest, found.values(), chunksize=256)))
        todo = {sha: src for sha, src in by_sha.items()
                if not lib_states[sha] or prior_optimized.get(sha + '.metallib') != optimized_digests.get(sha)}
        print(f'{len(sources)} translated shaders and {len(variants)} recorded variants, {len(todo)} to compile with {compiler} '
              f'({read[0]} sources and {read[1]} libraries read; the rest kept the digests recorded with them)', flush=True)
        with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
            for source_hash, parser_depth, f, fell_back in pool.map(compile_one, todo.items()):
                done += 1
                if parser_depth:
                    parser_depths[source_hash + '.metallib'] = parser_depth
                if fell_back:
                    fell += 1
                    del optimized_texts[source_hash], optimized_digests[source_hash]
                if f:
                    failed.append(f)
                else:
                    made.add(source_hash)
                if done % 250 == 0:
                    print(f'  {done} / {len(todo)}', flush=True)
    if not a.only:   # the parts that the optimizer of an earlier run made and this one does not
        stale = {name + '.metallib' for name in {*prior.get('parts', ())}.difference(parts)}
        for name in stale:
            (a.out/name).unlink(missing_ok=True)
    log = a.out/'failed.log'
    log.write_text('\n'.join(failed))
    print(f'{len(todo) - len(failed)} compiled, {len(failed)} failed' + (f' (incomplete; {log})' if failed else '')
          + (f'; {fell} optimized texts did not compile, their originals did' if fell else ''))
    # Preserve verified successes even when another shader failed; a retry only
    # compiles the missing/changed outputs. Incomplete manifests cannot be packed.
    # The manifest's digests. A library lib_ok checked above (against libraries-verified.json or by its digest) and not
    # compiled now keeps the digest it was checked with; only the ones compiled now are read, on all cores. Until
    # 2026-11-16 every library was read again here, one thread, also when none was compiled (most of this step's 41 s).
    def library_digest(sha):
        lib = a.out/(sha + '.metallib')
        if not lib.is_file():
            return None
        if sha not in made and lib_states.get(sha):
            return known[lib.name]
        return digest(lib)
    present = sorted(by_sha)
    # Keep previously verified binding variants too, when the last run followed the same math rule (their sources are not
    # here to judge). Runtime lookup requires the
    # exact MSL hash, so unrelated libraries cannot be selected by a shader. One still the file libraries-verified.json
    # recorded keeps its digest without being read (as lib_ok does).
    def variant_digest(item):
        name, expected = item
        library = a.out/name
        if not library.is_file():
            return None
        if prior_options.get(name, []) != optimization_flags(name.removesuffix('.metallib')):
            return None
        if prior_sdks.get(name, '') != source_sdk_root(name.removesuffix('.metallib')):
            return None
        entry = lib_record.get(name)
        try:
            if isinstance(entry, list) and len(entry) == 5 and entry[:4] == lib_identity(library) and entry[4] == expected:
                return expected
        except OSError:
            return None
        return expected if digest(library) == expected else None
    with concurrent.futures.ThreadPoolExecutor(min(16, (os.cpu_count() or 4) * 2)) as pool:
        files = {sha + '.metallib': d for sha, d in zip(present, pool.map(library_digest, present, chunksize=256)) if d}
        others = [(name, expected) for name, expected in known.items() if prior.get('math_rule') == MATH_RULE
                  and name not in files and name not in stale and Path(name).name == name and name.endswith('.metallib')]
        files.update({name: d for (name, _), d in zip(others, pool.map(variant_digest, others, chunksize=256)) if d})
    # The text each library was compiled from, where it is not the original. A binding variant keeps its entry.
    optimized = {name: optimized_digests[name[:-9]] for name in files if name[:-9] in optimized_digests}
    optimized.update({name: prior_optimized[name] for name in files if name[:-9] not in by_sha and name in prior_optimized})
    optimized = dict(sorted(optimized.items()))
    report = dict(schema=1, compiler=identity, complete=not failed, subset=bool(a.only), sources=source_hashes, variants=sorted(variants), files=files,
                  math_rule=MATH_RULE, relaxed_math=sorted(relaxed | {n.removesuffix('.metallib') for n, _ in others} & prior_relaxed),
                  optimization_flags={name: optimization_flags(name.removesuffix('.metallib')) for name in files
                                      if optimization_flags(name.removesuffix('.metallib'))},
                  sdk_roots={name: source_sdk_root(name.removesuffix('.metallib')) for name in files
                             if source_sdk_root(name.removesuffix('.metallib'))},
                  parser_depths={k: v for k, v in parser_depths.items() if k in files},
                  optimized=optimized, parts=sorted({*parts, *(prior.get('parts', ()) if a.only else ())}),
                  preparation_sha256=digest(Path(__file__).resolve()))
    partial = manifest.with_suffix('.partial')
    partial.write_text(json.dumps(report, indent=2) + '\n')
    partial.replace(manifest)
    record = dict(schema=1, files={name: lib_identity(a.out/name) + [sha] for name, sha in sorted(files.items())})
    (a.out/'libraries-verified.json.tmp').write_text(json.dumps(record, separators=(',', ':')))
    (a.out/'libraries-verified.json.tmp').replace(a.out/'libraries-verified.json')
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
