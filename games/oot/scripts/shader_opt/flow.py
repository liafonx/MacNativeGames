"""Maximum flow on a small graph (Dinic), used for minimum cuts, and the register width of each shader type.

A minimum cut picks the fewest values that are alive across a loop, or the fewest operations that a loop repeats. The
cut only chooses where an operation stands; the operation itself and its inputs stay as they are."""
# registers a value of this type takes (a bool is half a register)
WID = {'float': 1, 'int': 1, 'uint': 1, 'bool': .5, 'half': .5}
for t in ('float', 'int', 'uint', 'half', 'bool'):
    for n in (2, 3, 4): WID[f'{t}{n}'] = n * WID[t]
class Flow:
    """Flow network: node() adds a node, edge(a, b, capacity) an edge, run(source, sink) returns (max flow, level of each node); a node with level >= 0 is on the source side of the cut."""
    def __init__(s): s.g = []; s.to = []; s.cap = []
    def node(s): s.g.append([]); return len(s.g) - 1
    def edge(s, a, b, c): s.g[a].append(len(s.to)); s.to.append(b); s.cap.append(c); s.g[b].append(len(s.to)); s.to.append(a); s.cap.append(0)
    def run(s, S, T):
        flow = 0
        while True:
            lev = [-1] * len(s.g); lev[S] = 0; q = [S]
            for u in q:
                for e in s.g[u]:
                    if s.cap[e] > 0 and lev[s.to[e]] < 0: lev[s.to[e]] = lev[u] + 1; q.append(s.to[e])
            if lev[T] < 0: return flow, lev
            it = [0] * len(s.g); stack = [S]; path = []
            while stack:
                u = stack[-1]
                if u == T:
                    f = min(s.cap[e] for e in path); flow += f
                    for e in path: s.cap[e] -= f; s.cap[e ^ 1] += f
                    k = next(i for i, e in enumerate(path) if s.cap[e] == 0); del path[k:]; del stack[k + 1:]; continue
                while it[u] < len(s.g[u]):
                    e = s.g[u][it[u]]
                    if s.cap[e] > 0 and lev[s.to[e]] == lev[u] + 1: break
                    it[u] += 1
                if it[u] == len(s.g[u]):
                    stack.pop()
                    if path: path.pop(); it[stack[-1]] += 1
                    continue
                path.append(e); stack.append(s.to[e])
INF = 1 << 40   # capacity of an edge that a cut must not break
