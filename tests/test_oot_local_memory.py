"""A compute or mesh shader has the local memory the game gives it (the translator's "lmem").

Ocarina of Time's control sections (+0x68) and shader headers (words 1 to 3) name the bytes of local memory a thread has.
The translator gave every compute, task and mesh shader Ryujinx's 4,096: ten mesh shaders use 7,472 to 9,264 bytes and one
kernel 4,752, so their arrays were cut (after seedds/nxnative 14decbda). Synthetic instructions only: a word goes to local
memory at an address the host supplies and comes back, for a request with a size and one without."""
import json
import re
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SERVICE = ROOT / 'games/oot/prebuilt/macos-arm64/totk_xlate'
SHADER_RT = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn/totk_shader_rt.m'
MESH = ROOT / 'games/oot/tools/totk_xlate/MeshStage.cs'


def inst(op, rd=0, ra=0, b=0, c=0):
    return struct.pack('<IIII', op | 7 << 12 | rd << 16 | ra << 24, b, c, 0x000fe200)


def kernel():
    code = inst(0xa02, 0, b=0x310 << 6, c=0xf00) + inst(0xa02, 1, b=0x314 << 6, c=0xf00)   # R0, R1 = an SSBO's address
    code += inst(0x381, 4, 0, b=8 << 8, c=0x900)          # LDG.E R4, [R0 + 8]: the address in local memory
    code += inst(0x381, 5, 0, b=16 << 8, c=0x900)         # LDG.E R5, [R0 + 16]: the word
    code += inst(0x387, ra=4, b=5, c=0x800)               # STL [R4], R5
    code += inst(0x983, 6, 4, c=0x800)                    # LDL R6, [R4]
    return code + inst(0x386, ra=0, b=6, c=0x900) + inst(0x94d, c=0x03800000)   # STG.E [R0], R6; EXIT


class LocalMemory(unittest.TestCase):
    def words(self, request):
        """The length of the shader's local memory array, in words."""
        with tempfile.TemporaryDirectory() as folder:
            work = Path(folder)
            (work / 'lmem.code').write_bytes(kernel())
            rq = dict(variant='lmem', stage='cs', arch='sm86', code=str(work / 'lmem.code'), c1='', local=[1, 1, 1], depth_minus_w=False, **request)
            out = subprocess.run([str(SERVICE), '--service', '--spirv-cross', '/usr/bin/true', '--out', folder, '--chain', 'oot-local-memory-test'],
                                 input=json.dumps(rq) + '\n', text=True, stdout=subprocess.PIPE, check=True).stdout
            reply = json.loads(out.splitlines()[0])
            self.assertTrue(reply['ok'], reply)
            found = re.findall(r'^    spvUnsafeArray<uint, (\d+)> \w+;', (work / 'lmem_b.metal').read_text(), re.M)   # the kernel's only array
        self.assertEqual(len(found), 1, found)
        return int(found[0])

    def test_the_array_has_the_requested_size(self):
        self.assertEqual(self.words(dict(lmem=0x1290)) * 4, 0x1290)   # 4,752 bytes: more than the old fixed size
        self.assertEqual(self.words(dict(lmem=0x40)) * 4, 0x40)

    def test_without_a_size_the_array_stays_4096_bytes(self):
        self.assertEqual(self.words({}) * 4, 0x1000)

    def test_the_runtime_and_the_mesh_stage_name_the_size(self):
        source = SHADER_RT.read_text(encoding='utf-8')
        at = source.index('rq[@"lmem"]')
        self.assertIn('#ifdef GAME_OOT', source[at - 700:at])   # another game's requests stay as they are: a new key translates its shaders again
        self.assertIn('job["lmem"]=lmem', MESH.read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
