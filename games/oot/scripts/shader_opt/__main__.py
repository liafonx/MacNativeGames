"""python3 -m shader_opt [--relaxed] <in.metal> <out.metal>: rewrite one text (--relaxed: one that compiles with relaxed math);
a refusal prints its reason and exits with 1."""
import sys
from . import Refused, optimize

relaxed = '--relaxed' in sys.argv
source, target = (a for a in sys.argv[1:] if a != '--relaxed')
try:
    open(target, 'w', encoding='utf8').write(optimize(open(source, encoding='utf8').read(), relaxed))
except Refused as e:
    sys.exit(f'refused: {e}')
