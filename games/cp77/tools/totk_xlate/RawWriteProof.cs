// Conservative address analysis for the translator's raw global-write ABI.
// This interprets shader value ranges, never guest CPU code. Unsupported types,
// mutable inputs, missing writers and budget exhaustion reject the proof.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using static Spv.Specification;

static class RawWriteProof
{
    const ulong Mask = uint.MaxValue;
    readonly record struct Range(ulong Lo, ulong Hi);
    sealed record Value(Range[] R = null, Value[] P = null);
    static readonly Value Full = new(new[] { new Range(0, Mask) });
    static readonly Value Bool = new(new[] { new Range(0, 1) });
    static readonly Value Empty = new(Array.Empty<Range>());
    static readonly Value Unsupported = new();
    static readonly uint[] Whole = Array.Empty<uint>(); // the path to a whole variable
    static Value Const(ulong n) => new(new[] { new Range(n & Mask, n & Mask) });
    // The ranges in order, joined where they touch; more than 64 of them count as any value. Uses `r` as its workspace.
    static Value Normal(Span<Range> r)
    {
        int n = 0, last = 0;
        foreach (Range x in r) if (x.Lo <= x.Hi) { if (x.Hi > Mask) return Full; r[n++] = x; }
        if (n == 0) return Empty;
        r = r[..n];
        if (n > 1) r.Sort(static (a, b) => a.Lo.CompareTo(b.Lo));
        for (int i = 1; i < n; i++)
            if (r[i].Lo <= r[last].Hi + 1) r[last] = new(r[last].Lo, Math.Max(r[last].Hi, r[i].Hi));
            else r[++last] = r[i];
        return last >= 64 ? Full : new(r[..(last + 1)].ToArray());
    }
    static Value Normal(List<Range> r) => Normal(CollectionsMarshal.AsSpan(r));
    static Value Union(List<Value> ds)
    {
        if (ds.Count == 0) return Unsupported;
        foreach (Value d in ds) if (d == null || d.R == null && d.P == null) return Unsupported;
        if (ds.Count == 1) return ds[0];
        if (ds[0].P != null)
        {
            var parts = new Value[ds[0].P.Length]; var part = new List<Value>(ds.Count);
            foreach (Value d in ds) if (d.P == null || d.P.Length != parts.Length) return Unsupported;
            for (int i = 0; i < parts.Length; i++) { part.Clear(); foreach (Value d in ds) part.Add(d.P[i]); parts[i] = Union(part); }
            return new(P: parts);
        }
        var all = new List<Range>();
        foreach (Value d in ds) { if (d.R == null) return Unsupported; all.AddRange(d.R); }
        return Normal(all);
    }
    static ulong[] Values(Value d, uint limit = 64)
    {
        if (d?.R == null) return null;
        ulong n = 0; int at = 0;
        foreach (Range r in d.R) if ((n += r.Hi - r.Lo + 1) > limit) return null;
        var all = new ulong[n];
        foreach (Range r in d.R) for (ulong v = r.Lo; v <= r.Hi; v++) all[at++] = v;
        return all;
    }
    static bool Contains(Value d, ulong n)
    {
        if (d.R == null) return true;
        foreach (Range r in d.R) if (r.Lo <= n && n <= r.Hi) return true;
        return false;
    }
    static Value Intersect(Value a, Value b)
    {
        if (a.R == null || b.R == null) return Unsupported;
        var both = new List<Range>();
        foreach (Range x in a.R) foreach (Range y in b.R)
            if (Math.Max(x.Lo, y.Lo) <= Math.Min(x.Hi, y.Hi)) both.Add(new(Math.Max(x.Lo, y.Lo), Math.Min(x.Hi, y.Hi)));
        return Normal(both);
    }
    // lo..hi modulo 2^32, as one or two ranges.
    static void Wrap(List<Range> to, ulong lo, ulong hi) => Wrap(to, hi - lo, lo >> 32 == hi >> 32, lo & Mask, hi & Mask);
    static void Wrap(List<Range> to, long lo, long hi) => Wrap(to, (ulong)(hi - lo), lo >> 32 == hi >> 32, (ulong)lo & Mask, (ulong)hi & Mask);
    static void Wrap(List<Range> to, ulong length, bool same, ulong a, ulong b)
    {
        if (length > Mask) to.Add(new(0, Mask));
        else if (same) to.Add(new(a, b));
        else { to.Add(new(0, b)); to.Add(new(a, Mask)); }
    }
    static void Signed(List<(long Lo, long Hi)> to, ReadOnlySpan<Range> ranges)
    {
        foreach (Range r in ranges)
        {
            if (r.Lo < 1UL << 31) to.Add(((long)r.Lo, (long)Math.Min(r.Hi, (1UL << 31) - 1)));
            if (r.Hi >= 1UL << 31) to.Add(((long)Math.Max(r.Lo, 1UL << 31) - (1L << 32), (long)r.Hi - (1L << 32)));
        }
    }
    static ulong Word(Op op, ulong x, ulong y) => Mask & op switch
    {
        Op.OpIAdd => x + y, Op.OpISub => unchecked(x - y), Op.OpIMul => x * y,
        Op.OpBitwiseAnd => x & y, Op.OpBitwiseOr => x | y, Op.OpBitwiseXor => x ^ y,
        Op.OpShiftLeftLogical => x << (int)y, Op.OpShiftRightLogical => x >> (int)y,
        Op.OpShiftRightArithmetic => unchecked((ulong)(unchecked((int)x) >> (int)y)), _ => throw new InvalidOperationException("binary operation")
    };
    static Value Binary(Op op, Value a, Value b)
    {
        if (a.R == null || b.R == null) return Unsupported;
        if (op is Op.OpShiftLeftLogical or Op.OpShiftRightLogical or Op.OpShiftRightArithmetic)
            foreach (Range y in b.R) if (y.Hi >= 32) return Full; // undefined shifts cannot authorize pruning
        ulong[] av = Values(a), bv = Values(b);
        if (av != null && bv != null && av.Length * bv.Length <= 64)
        {
            Span<Range> words = stackalloc Range[av.Length * bv.Length]; int n = 0;
            foreach (ulong x in av) foreach (ulong y in bv) { ulong z = Word(op, x, y); words[n++] = new(z, z); }
            return Normal(words);
        }
        var result = new List<Range>(); var signed = new List<(long Lo, long Hi)>();
        foreach (Range x in a.R) foreach (Range y in b.R)
        {
            switch (op)
            {
                case Op.OpIAdd: Wrap(result, x.Lo + y.Lo, x.Hi + y.Hi); break;
                case Op.OpISub: Wrap(result, (long)x.Lo - (long)y.Hi, (long)x.Hi - (long)y.Lo); break;
                case Op.OpIMul: Wrap(result, x.Lo * y.Lo, x.Hi * y.Hi); break;
                case Op.OpBitwiseAnd: result.Add(new(0, Math.Min(x.Hi, y.Hi))); break;
                case Op.OpBitwiseOr: case Op.OpBitwiseXor:
                    ulong bits = Math.Max(x.Hi, y.Hi), top = 0;
                    while (bits != 0) { top = (top << 1) | 1; bits >>= 1; }
                    result.Add(new(0, top)); break;
                case Op.OpShiftLeftLogical: case Op.OpShiftRightLogical: case Op.OpShiftRightArithmetic:
                    signed.Clear(); if (op == Op.OpShiftRightArithmetic) Signed(signed, new(in x));
                    for (int s = (int)y.Lo; s <= (int)y.Hi; s++)
                        if (op == Op.OpShiftLeftLogical) Wrap(result, x.Lo << s, x.Hi << s);
                        else if (op == Op.OpShiftRightLogical) result.Add(new(x.Lo >> s, x.Hi >> s));
                        else foreach (var v in signed) Wrap(result, v.Lo >> s, v.Hi >> s);
                    break;
                default: return Full;
            }
        }
        return Normal(result);
    }
    sealed class Inst
    {
        public uint Id, Type, Block; public Op Op; public uint[] A; public int Index;
        public Function F; public int B = -1;                       // its function, and the number of its block there
        public Inst Base; public uint[] Path;                       // of a load: the variable, and the way to the part
        public (uint Value, Inst At)[] Stores; public bool Bad;     // of a variable: its whole stores; Bad: other writes too
    }
    sealed class Function
    {
        public uint Id; public int N;
        public readonly List<uint> Params = new(), Labels = new();
        public readonly List<Inst> Last = new();                    // the instruction that ends each block
        public int[][] Next;                                        // the blocks after each block, before any pruning
        public int[] Before;                                        // the one block before a block; -1: none or several
    }
    // The dominators of the blocks that were reachable when it was made (Cooper, Harvey and Kennedy).
    sealed class Tree
    {
        readonly int[] first, last;                                 // a block's place in a walk of the tree, and its last child's; 0: not reachable
        public bool Contains(int a, int b) => first[a] != 0 && first[a] <= first[b] && first[b] <= last[a]; // a dominates b
        public Tree(int[][] next, int count, Action<int> tick)
        {
            // Reverse postorder of the reachable blocks.
            var order = new int[count]; var place = new int[next.Length]; int left = count;
            var walk = new Stack<(int B, int K)>(); Array.Fill(place, -1); place[0] = count; walk.Push((0, 0));
            while (walk.TryPop(out var at))
                if (at.K < next[at.B].Length)
                {
                    walk.Push((at.B, at.K + 1)); int s = next[at.B][at.K];
                    if (place[s] < 0) { place[s] = count; walk.Push((s, 0)); }
                }
                else order[place[at.B] = --left] = at.B;
            var into = new List<int>[count];                        // from here on, a block is its place in the order
            for (int i = 0; i < count; i++) foreach (int s in next[order[i]]) (into[place[s]] ??= new()).Add(i);
            var above = new int[count]; Array.Fill(above, -1); above[0] = 0;
            for (bool change = true; change;)
            {
                change = false; tick(count);
                for (int i = 1; i < count; i++)
                {
                    int up = -1;
                    foreach (int p in into[i])
                    {
                        if (above[p] < 0) continue;
                        if (up < 0) { up = p; continue; }
                        for (int q = p; q != up;) if (q > up) q = above[q]; else up = above[up];
                    }
                    if (above[i] != up) { above[i] = up; change = true; }
                }
            }
            var size = new int[count]; var start = new int[count];
            for (int i = count - 1; i > 0; i--) size[above[i]] += ++size[i];
            size[0]++; first = new int[next.Length]; last = new int[next.Length];
            var used = new int[count]; start[0] = 1;                // places after a parent's own are given to its children in turn
            for (int i = 0; i < count; i++)
            {
                if (i != 0) { int up = above[i]; start[i] = start[up] + 1 + used[up]; used[up] += size[i]; }
                first[order[i]] = start[i]; last[order[i]] = start[i] + size[i] - 1;
            }
        }
    }
    // The blocks of a function that can run, and the ways between them that are left.
    sealed class Flow
    {
        public int[][] Next; public bool[] Reach; public List<int> Order = new(); public Tree Dom;
        public void Set(Flow f) { Next = (int[][])f.Next.Clone(); Reach = f.Reach; Order = f.Order; Dom = f.Dom; }
    }
    // The branch decisions on the way to a value: condition id << 32 | 0 or 1, in order of the ids.
    sealed class Trail : IEquatable<Trail>
    {
        public static readonly Trail None = new(Array.Empty<ulong>());
        readonly ulong[] steps; readonly int hash;
        Trail(ulong[] s) { steps = s; var h = new HashCode(); foreach (ulong x in s) h.Add(x); hash = h.ToHashCode(); }
        public bool Equals(Trail o) => steps.AsSpan().SequenceEqual(o.steps);
        public override bool Equals(object o) => o is Trail t && Equals(t);
        public override int GetHashCode() => hash;
        // With one more decision; null when the way already holds the opposite one.
        public Trail With(uint condition, uint value)
        {
            ulong step = (ulong)condition << 32 | value; int k = Array.BinarySearch(steps, step);
            if (k >= 0) return this;
            if (Array.BinarySearch(steps, step ^ 1) >= 0) return null;
            var next = new ulong[steps.Length + 1]; k = ~k;
            Array.Copy(steps, next, k); next[k] = step; Array.Copy(steps, k, next, k + 1, steps.Length - k);
            return new(next);
        }
    }
    // The shader and its uniform bytes: the same for every analysis of a request.
    sealed class Code
    {
        public sealed record Buffer(byte[] Data, int Reg, int Aid);
        readonly List<Inst> lines = new();
        readonly List<Function> functions = new();
        readonly Dictionary<uint, Function> byId = new();
        readonly Dictionary<uint, string> names = new();
        readonly Dictionary<uint, Value> shapes = new();
        readonly List<Buffer> bound = new();
        readonly uint[] local;
        public readonly Inst[] Defs; readonly byte[] kind; public readonly Value[] Constants;
        public readonly Dictionary<uint, uint> Numbers = new();     // the 32-bit constants
        public readonly Dictionary<(uint, uint, uint), uint> Members = new();
        public readonly Dictionary<uint, uint> Strides = new(), BuiltIns = new();
        public readonly Dictionary<uint, Buffer> Buffers = new();
        public readonly Value LocalId, GroupId, Lane;
        public readonly uint[] Grid; public uint[] Local => local; public readonly uint Simd;
        public Function[] Functions; public Inst[] Calls; public Function Entry;
        uint entry;
        public Inst Def(uint id) => id < Defs.Length && Defs[id] is { } x ? x : throw new InvalidOperationException("undefined SPIR-V id");
        public bool Bits32(uint t) => t < kind.Length && kind[t] != 0;
        public bool Int32(uint t) => t < kind.Length && kind[t] == 2;
        public int Number(uint label, Function f) => label < Defs.Length && Defs[label] is { Op: Op.OpLabel } x && x.F == f ? x.B : -1;
        static uint[] Triplet(JsonNode n)
        {
            if (n is not JsonArray a || a.Count != 3) throw new InvalidOperationException("dispatch shape missing");
            uint[] r = a.Select(v => v.GetValue<uint>()).ToArray();
            if (r.Any(v => v == 0 || v > 1_048_576)) throw new InvalidOperationException("dispatch shape unsupported");
            return r;
        }
        // The word of a bound uniform buffer, or null.
        public uint? Word((int Reg, int Arg, uint Offset) key)
        {
            foreach (Buffer b in bound)
                if (b.Reg == key.Reg && b.Aid == key.Arg)
                    return key.Offset + 4 <= b.Data.Length ? BitConverter.ToUInt32(b.Data, (int)key.Offset) : null;
            return null;
        }
        public Code(JsonObject request)
        {
            if ((int?)request["abi"] != 1) throw new InvalidOperationException("raw write ABI missing");
            Grid = Triplet(request["grid"]); local = Triplet(request["local"]);
            Simd = (uint?)request["simd_width"] ?? 0;
            if (Simd != 32 || local.Aggregate(1UL, (a, b) => a * b) > 1024) throw new InvalidOperationException("execution width unsupported");
            byte[] bytes = Convert.FromBase64String((string)request["spirv"]);
            if (bytes.Length < 20 || bytes.Length > 2_097_152 || bytes.Length % 4 != 0 || BitConverter.ToUInt32(bytes) != MagicNumber)
                throw new InvalidOperationException("invalid SPIR-V");
            uint ids = BitConverter.ToUInt32(bytes, 12);
            if (ids > 500_000) throw new InvalidOperationException("SPIR-V id budget");
            Defs = new Inst[ids]; kind = new byte[ids]; Constants = new Value[ids];
            Parse(bytes);
            if (request["bindings"] is JsonArray bindings)
                foreach (JsonObject b in bindings)
                {
                    byte[] data = Convert.FromBase64String((string)b["data"]);
                    if (data.Length > 65536) throw new InvalidOperationException("uniform too large");
                    int reg = (int)b["reg"];
                    int aid = (int?)b["arg_id"] ?? 0;
                    if (aid < 0 || aid >= 64) throw new InvalidOperationException("uniform argument id unsupported");
                    if (reg < -1 || reg >= 16 || !(bool)b["immutable"]) throw new InvalidOperationException("uniform is not immutable");
                    var buffer = new Buffer(data, reg, aid); bound.Add(buffer); string name = (string)b["name"];
                    foreach (var (id, text) in names) if (text == name) Buffers.Add(id, buffer);
                }
            BuildCfg(); TrackStores(); FindWriters();
            LocalId = Ids(local); GroupId = Ids(Grid); Lane = new(new[] { new Range(0, Simd - 1) });
            static Value Ids(uint[] n) => new(P: n.Select(v => new Value(new[] { new Range(0, v - 1) })).ToArray());
        }
        void Parse(byte[] bytes)
        {
            Function f = null; uint block = 0;
            for (int pos = 20; pos < bytes.Length;)
            {
                uint header = BitConverter.ToUInt32(bytes, pos);
                int count = (int)(header >> 16); Op op = (Op)(header & 65535);
                if (count == 0 || (long)pos + count * 4 > bytes.Length) throw new InvalidOperationException("truncated SPIR-V");
                var words = MemoryMarshal.Cast<byte, uint>(bytes.AsSpan(pos + 4, 4 * (count - 1)));
                int layout = SpirvResultLayout.Get(op);
                if (words.Length < layout) throw new InvalidOperationException("SPIR-V result missing");
                uint id = layout == 0 ? 0 : words[layout - 1], type = layout == 2 ? words[0] : 0;
                if (layout != 0 && (id == 0 || id >= Defs.Length)) throw new InvalidOperationException("invalid SPIR-V result");
                uint[] a = words[layout..].ToArray();
                if (op == Op.OpFunction) { f = new() { Id = id, N = functions.Count }; block = 0; functions.Add(f); byId.Add(id, f); }
                if (op == Op.OpLabel) { block = id; f.Labels.Add(id); f.Last.Add(null); }
                var x = new Inst { Id = id, Type = type, Op = op, A = a, Index = lines.Count, F = f, Block = block, B = block == 0 ? -1 : f.Labels.Count - 1 };
                lines.Add(x);
                if (id != 0) { if (Defs[id] != null) throw new InvalidOperationException("SPIR-V id defined twice"); Defs[id] = x; }
                if (block != 0 && op != Op.OpFunctionEnd) f.Last[x.B] = x;
                if (op == Op.OpFunctionParameter) f.Params.Add(id);
                if (op == Op.OpFunctionEnd) { f = null; block = 0; }
                if (op == Op.OpName)
                {
                    var text = MemoryMarshal.AsBytes(a.AsSpan(1)); int end = text.IndexOf((byte)0);
                    if (end < 0) throw new InvalidOperationException("unterminated SPIR-V name");
                    names.Add(a[0], Encoding.UTF8.GetString(text[..end]));
                }
                if (op == Op.OpDecorate && a.Length > 2 && a[1] == (uint)Decoration.BuiltIn) BuiltIns[a[0]] = a[2];
                if (op == Op.OpDecorate && a.Length > 2 && a[1] == (uint)Decoration.ArrayStride) Strides[a[0]] = a[2];
                if (op == Op.OpMemberDecorate && a.Length == 4) Members[(a[0], a[1], a[2])] = a[3];
                if (op == Op.OpEntryPoint)
                {
                    if (entry != 0 || a[0] != (uint)ExecutionModel.GLCompute) throw new InvalidOperationException("only one compute entry supported");
                    entry = a[1];
                }
                if (op == Op.OpTypeBool || op is Op.OpTypeInt or Op.OpTypeFloat && a[0] == 32) kind[id] = (byte)(op == Op.OpTypeInt ? 2 : 1);
                if (op == Op.OpConstant && a.Length == 1 && Bits32(type)) Numbers[id] = a[0];
                if (op is Op.OpConstantTrue or Op.OpConstantFalse) Numbers[id] = op == Op.OpConstantTrue ? 1u : 0;
                pos += count * 4;
            }
            if (entry == 0) throw new InvalidOperationException("compute entry missing");
            foreach (var (id, n) in Numbers) Constants[id] = Const(n);
            // Specialization constants and alternate local sizes require a separate ABI.
            foreach (Inst x in lines)
                if (x.Op is >= Op.OpSpecConstantTrue and <= Op.OpSpecConstantOp or Op.OpExecutionModeId)
                    throw new InvalidOperationException("specialized execution unsupported");
            var localMode = lines.Where(x => x.Op == Op.OpExecutionMode && x.A[0] == entry && x.A[1] == (uint)ExecutionMode.LocalSize).ToArray();
            if (localMode.Length != 1 || !localMode[0].A.Skip(2).SequenceEqual(local)) throw new InvalidOperationException("local size differs from shader");
        }
        public Value Shape(uint t)
        {
            if (!shapes.TryGetValue(t, out Value d)) shapes[t] = d = Shape(t, 0);
            return d;
        }
        Value Shape(uint t, int depth)
        {
            if (depth > 16 || t == 0) return Unsupported;
            Inst x = Def(t);
            if (x.Op is Op.OpTypePointer) return Shape(x.A[1], depth + 1);
            if (x.Op is Op.OpTypeVector or Op.OpTypeMatrix)
                return x.A[1] > 16 ? Unsupported : new(P: Enumerable.Range(0, (int)x.A[1]).Select(_ => Shape(x.A[0], depth + 1)).ToArray());
            if (x.Op == Op.OpTypeStruct)
                return x.A.Length > 16 ? Unsupported : new(P: x.A.Select(v => Shape(v, depth + 1)).ToArray());
            return x.Op == Op.OpTypeBool ? Bool : Bits32(t) ? Full : Unsupported;
        }
        void BuildCfg()
        {
            foreach (Function f in functions)
            {
                if (f.Labels.Count == 0) throw new InvalidOperationException("function without a body");
                f.Next = new int[f.Labels.Count][]; f.Before = new int[f.Labels.Count]; var into = new int[f.Labels.Count];
                for (int b = 0; b < f.Next.Length; b++)
                {
                    Inst x = f.Last[b];
                    uint[] labels = x.Op switch
                    {
                        Op.OpBranch => new[] { x.A[0] }, Op.OpBranchConditional => x.A.Skip(1).Take(2).ToArray(),
                        Op.OpSwitch => new[] { x.A[1] }.Concat(x.A.Skip(3).Where((_, i) => i % 2 == 0)).ToArray(),
                        Op.OpReturn or Op.OpReturnValue or Op.OpUnreachable or Op.OpKill or Op.OpTerminateInvocation => Array.Empty<uint>(),
                        _ => throw new InvalidOperationException("unsupported block terminator")
                    };
                    f.Next[b] = labels.Select(v => Number(v, f)).ToArray();
                    if (f.Next[b].Contains(-1)) throw new InvalidOperationException("invalid branch target");
                    foreach (int s in f.Next[b].Distinct()) { into[s]++; f.Before[s] = b; }
                }
                for (int b = 0; b < into.Length; b++) if (into[b] != 1) f.Before[b] = -1;
            }
            Functions = functions.ToArray();
            Entry = byId.TryGetValue(entry, out Function main) ? main : throw new InvalidOperationException("compute entry missing");
        }
        public uint Root(uint p)
        {
            for (int n = 0; n <= lines.Count; n++)
            {
                Inst x = Def(p);
                if (x.Op is Op.OpAccessChain or Op.OpInBoundsAccessChain or Op.OpPtrAccessChain or Op.OpCopyObject) p = x.A[0];
                else return p;
            }
            throw new InvalidOperationException("cyclic pointer");
        }
        void TrackStores()
        {
            var stores = new Dictionary<uint, List<(uint, Inst)>>(); var mayWrite = functions.ToDictionary(f => f, _ => new HashSet<uint>());
            foreach (Inst x in lines)
            {
                if (x.Op == Op.OpStore)
                {
                    uint p = x.A[0], root = Root(p);
                    if (p == root) { if (!stores.TryGetValue(p, out var ss)) stores[p] = ss = new(); ss.Add((x.A[1], x)); }
                    else if (Def(root).Op == Op.OpVariable && Def(root).A[0] == (uint)StorageClass.Function) Def(root).Bad = true;
                    if (x.F != null && x.F.Params.Contains(root)) mayWrite[x.F].Add(root);
                }
                if (x.Op is Op.OpCopyMemory or Op.OpCopyMemorySized) Def(Root(x.A[0])).Bad = true;
                if (x.Op == Op.OpVariable && x.A.Length > 1) x.Bad = true; // explicit initializers are not analyzed
                if (x.Op == Op.OpLoad)
                {
                    var path = new List<uint>(); Inst v = Def(x.A[0]);
                    for (int n = 0; v.Op is Op.OpAccessChain or Op.OpInBoundsAccessChain; v = Def(v.A[0]))
                    { if (n++ > lines.Count) throw new InvalidOperationException("cyclic access chain"); path.InsertRange(0, v.A.Skip(1)); }
                    x.Base = v; x.Path = path.ToArray();
                }
            }
            foreach (var (p, ss) in stores) Def(p).Stores = ss.ToArray();
            var called = lines.Where(x => x.Op == Op.OpFunctionCall).ToArray(); bool change;
            do
            {
                change = false;
                foreach (Inst x in called)
                {
                    Function f = byId[x.A[0]];
                    if (x.A.Length != f.Params.Count + 1) throw new InvalidOperationException("call arity");
                    for (int k = 0; k < f.Params.Count; k++) if (mayWrite[f].Contains(f.Params[k]))
                    {
                        uint r = Root(x.A[k + 1]);
                        if (x.F.Params.Contains(r)) change |= mayWrite[x.F].Add(r);
                        else if (Def(r).Op == Op.OpVariable) Def(r).Bad = true;
                    }
                }
            } while (change);
        }
        // Every physical store must be in a writer that the translator named, called from the entry.
        void FindWriters()
        {
            var writers = new HashSet<uint>();
            foreach (Inst x in lines)
            {
                bool atomic = x.Op is > Op.OpAtomicLoad and <= Op.OpAtomicXor or Op.OpAtomicFlagTestAndSet or Op.OpAtomicFlagClear or Op.OpAtomicFAddEXT;
                if (!atomic && x.Op is not (Op.OpStore or Op.OpCopyMemory or Op.OpCopyMemorySized)) continue;
                Inst pt = Def(Def(x.A[0]).Type);
                if (pt.Op != Op.OpTypePointer || pt.A[0] != (uint)StorageClass.PhysicalStorageBuffer) continue;
                Inst storedType = Def(pt.A[1]);
                if ((storedType.Op is not (Op.OpTypeInt or Op.OpTypeFloat)) || storedType.A[0] > 32 || storedType.A[0] == 0)
                    throw new InvalidOperationException("physical write width unsupported");
                if (x.F == null || !names.TryGetValue(x.F.Id, out string name) || !name.StartsWith("dmsh_raw_write_", StringComparison.Ordinal))
                    throw new InvalidOperationException("unattested physical writer");
                if (x.Op is Op.OpCopyMemory or Op.OpCopyMemorySized) throw new InvalidOperationException("physical copy unsupported");
                writers.Add(x.F.Id);
            }
            if (writers.Count == 0) throw new InvalidOperationException("no physical writes");
            foreach (uint id in writers)
            {
                Function f = byId[id];
                if (f.Params.Count < 2) throw new InvalidOperationException("writer ABI arity");
                foreach (uint p in f.Params.Take(2))
                { Inst pt = Def(Def(p).Type); if (pt.Op != Op.OpTypePointer || pt.A[0] != (uint)StorageClass.Function || !Int32(pt.A[1])) throw new InvalidOperationException("writer ABI type"); }
            }
            Calls = lines.Where(x => x.Op == Op.OpFunctionCall && writers.Contains(x.A[0])).ToArray();
            if (Calls.Length == 0 || Calls.Length > 256 || Calls.Any(x => x.F != Entry)) throw new InvalidOperationException("nested raw writer unsupported");
        }
    }
    // One analysis: Run() gives the proof with the words of `loose` widened.
    sealed class Analyzer
    {
        const int Budget = 2_000_000;
        readonly Code code;
        readonly Flow[] flow, start;                                // now, and with every branch that the uniform words decide
        readonly bool[][] loops;                                    // the blocks that can run more than once
        readonly Value[] memo, facts, limits;                       // by id: computed, decided by a branch before the call, bounded by one
        readonly int[] memoAt, activeAt;
        readonly List<uint> factIds = new(), limitIds = new();
        Dictionary<(int, int, uint), Range> loose;
        Dictionary<(uint, uint), uint> reads; Dictionary<(uint, uint), Range> spans;
        int round, active, budget;
        bool loopsKnown;
        public Analyzer(Code c)
        {
            code = c; int ids = c.Defs.Length, n = c.Functions.Length;
            memo = new Value[ids]; facts = new Value[ids]; limits = new Value[ids]; memoAt = new int[ids]; activeAt = new int[ids];
            flow = new Flow[n]; start = new Flow[n]; loops = new bool[n][];
            for (int i = 0; i < n; i++) { flow[i] = new(); start[i] = new(); }
        }
        void Tick(int n = 1) { if ((budget -= n) < 0) throw new InvalidOperationException("analysis budget exhausted"); }
        Inst Def(uint id) => code.Def(id);
        // The blocks that the first one reaches, in the order of the walk.
        void Walk(Flow f, bool dom)
        {
            f.Reach = new bool[f.Next.Length]; f.Order = new(); f.Reach[0] = true; f.Order.Add(0);
            var todo = new Stack<int>(); todo.Push(0);
            while (todo.TryPop(out int b)) foreach (int s in f.Next[b]) { Tick(); if (!f.Reach[s]) { f.Reach[s] = true; f.Order.Add(s); todo.Push(s); } }
            if (dom) f.Dom = new(f.Next, f.Order.Count, Tick);
        }
        Value SelectPart(Value d, uint[] path)
        {
            foreach (uint index in path)
            {
                ulong[] iv = Values(Eval(index));
                if (iv == null || iv.Length == 0 || d.P == null) return Unsupported;
                var parts = new List<Value>(iv.Length);
                foreach (ulong i in iv) { if (i >= (ulong)d.P.Length) return Unsupported; parts.Add(d.P[i]); }
                d = Union(parts);
            }
            return d;
        }
        Value LocalLoad(Inst v, uint[] path, Inst at)
        {
            if (v.Bad || v.Stores == null) return code.Shape(v.Type);
            bool set = false; Tree dom = flow[at.F.N].Dom;          // set: a store runs before `at` on every way
            foreach (var (_, s) in v.Stores)
                if (flow[s.F.N].Reach[s.B] && s.F == at.F && dom.Contains(s.B, at.B) && (s.B != at.B || s.Index < at.Index)) { set = true; break; }
            if (!set) return code.Shape(v.Type);
            var stored = new List<Value>(v.Stores.Length);
            foreach (var (value, s) in v.Stores) if (flow[s.F.N].Reach[s.B]) stored.Add(SelectPart(Eval(value), path));
            return Union(stored);
        }
        Value UniformLoad(Inst p, uint[] path)
        {
            if (!code.Buffers.TryGetValue(p.Id, out Code.Buffer buffer)) return Unsupported;
            uint t = Def(p.Type).A[1]; var offsets = new List<ulong> { 0 };
            foreach (uint idx in path)
            {
                Inst v = Def(t); ulong[] iv = Values(Eval(idx)); ulong step;
                if (iv == null) return Unsupported;
                if (iv.Length == 0) return Empty; // the load never runs
                if (v.Op == Op.OpTypeStruct)
                {
                    if (iv.Length != 1 || iv[0] >= (ulong)v.A.Length || !code.Members.TryGetValue((t, (uint)iv[0], (uint)Decoration.Offset), out uint delta)) return Unsupported;
                    t = v.A[iv[0]]; iv[0] = delta; step = 1;
                }
                else if (v.Op == Op.OpTypeArray)
                {
                    if (!code.Strides.TryGetValue(t, out uint stride) || !code.Numbers.TryGetValue(v.A[1], out uint size) || iv[^1] >= size) return Unsupported;
                    t = v.A[0]; step = stride;
                }
                else if (v.Op == Op.OpTypeVector && code.Bits32(v.A[0]))
                {
                    if (iv[^1] >= v.A[1]) return Unsupported;
                    t = v.A[0]; step = 4;
                }
                else return Unsupported;
                if (iv.Length == 1) for (int k = 0; k < offsets.Count; k++) offsets[k] += iv[0] * step;
                else offsets = (from o in offsets from i in iv select o + i * step).Distinct().ToList();
                if (offsets.Count > 256) return Unsupported;
            }
            byte[] data = buffer.Data;
            if (!code.Bits32(t) || Def(t).Op == Op.OpTypeBool) return Unsupported;
            foreach (ulong o in offsets) if (o > (ulong)data.Length || (ulong)data.Length - o < 4) return Unsupported;
            var result = new List<Value>(offsets.Count);
            foreach (ulong off in offsets)
            {
                if (loose.TryGetValue((buffer.Reg, buffer.Aid, (uint)off), out Range span))
                {
                    result.Add(new(new[] { span }));
                    if (span.Hi - span.Lo < Mask) spans[(p.Id, (uint)off)] = span;
                    continue;
                }
                uint word = BitConverter.ToUInt32(data, (int)off);
                reads[(p.Id, (uint)off)] = word; result.Add(Const(word));
            }
            CheckReads(reads);
            return Union(result);
        }
        static void CheckReads(Dictionary<(uint, uint), uint> words) { if (words.Count > 256) throw new InvalidOperationException("uniform guard budget"); }
        Value Eval(uint id)
        {
            Tick();
            Inst x = Def(id);
            if ((facts[id] ?? code.Constants[id]) is { } known) return known;
            if (memoAt[id] == round) return memo[id];
            if (active > 512 || activeAt[id] == round) return code.Shape(x.Type);
            activeAt[id] = round; active++;
            Value d = Evaluate(x);
            if (limits[id] != null) d = Intersect(d, limits[id]);
            activeAt[id] = 0; active--; memoAt[id] = round;
            return memo[id] = d;
        }
        bool Int32(uint id) => code.Int32(Def(id).Type);
        bool Copies(Inst x) => code.Bits32(x.Type) && code.Bits32(Def(x.A[0]).Type);
        Value Evaluate(Inst x)
        {
            uint[] a = x.A; Op op = x.Op;
            if (op == Op.OpLoad)
            {
                Inst v = x.Base; bool variable = v.Op == Op.OpVariable;
                if (variable && v.A[0] == (uint)StorageClass.Function) return LocalLoad(v, x.Path, x);
                if (code.BuiltIns.TryGetValue(v.Id, out uint builtin))
                    return SelectPart((BuiltIn)builtin switch
                    {
                        BuiltIn.LocalInvocationId => code.LocalId,
                        BuiltIn.WorkgroupId => code.GroupId,
                        BuiltIn.SubgroupLocalInvocationId => code.Lane,
                        BuiltIn.SubgroupLtMask => new(P: new[] { Full, Const(0), Const(0), Const(0) }),
                        _ => code.Shape(x.Type)
                    }, x.Path);
                return variable && v.A[0] == (uint)StorageClass.Uniform ? UniformLoad(v, x.Path) : code.Shape(x.Type);
            }
            if (op == Op.OpVariable) return LocalLoad(x, Whole, x);
            if (op is Op.OpCopyObject or Op.OpBitcast or Op.OpUConvert or Op.OpSConvert) return Copies(x) ? Eval(a[0]) : code.Shape(x.Type);
            if (op is Op.OpCompositeConstruct or Op.OpConstantComposite) { var p = new Value[a.Length]; for (int i = 0; i < p.Length; i++) p[i] = Eval(a[i]); return new(P: p); }
            if (op == Op.OpCompositeExtract)
            {
                Value d = Eval(a[0]);
                for (int i = 1; i < a.Length; i++) { if (d.P == null || a[i] >= d.P.Length) return code.Shape(x.Type); d = d.P[a[i]]; }
                return d;
            }
            if (op is Op.OpIAdd or Op.OpISub or Op.OpIMul or Op.OpBitwiseAnd or Op.OpBitwiseOr or Op.OpBitwiseXor or Op.OpShiftLeftLogical or Op.OpShiftRightLogical or Op.OpShiftRightArithmetic)
                return code.Int32(x.Type) && Int32(a[0]) && Int32(a[1]) ? Binary(op, Eval(a[0]), Eval(a[1])) : code.Shape(x.Type);
            if (op == Op.OpUMulExtended && Int32(a[0]) && Int32(a[1]))
            {
                Value aa = Eval(a[0]), bb = Eval(a[1]);
                if (aa.R == null || bb.R == null) return code.Shape(x.Type);
                var high = new List<Range>();
                foreach (Range p in aa.R) foreach (Range q in bb.R) high.Add(new(p.Lo * q.Lo >> 32, p.Hi * q.Hi >> 32));
                return new(P: new[] { Binary(Op.OpIMul, aa, bb), Normal(high) });
            }
            if (op == Op.OpPhi)
            {
                // Each arm keeps the branch decisions on its way: "if (c) r = 9; if (!c) r = 8;" never keeps the old r.
                var leaves = new List<Value>(); var seen = new HashSet<(uint, Trail)>();
                var pending = new Stack<(uint Id, Trail Path)>(); pending.Push((x.Id, Trail.None));
                while (pending.TryPop(out var item))
                {
                    var (id, path) = item;
                    if (seen.Count > 512) path = Trail.None; // many paths: go on without decisions
                    Tick(); if (!seen.Add((id, path))) continue;
                    Inst v = Def(id);
                    if (v.Op == Op.OpPhi)
                    {
                        Flow f = flow[v.F.N];
                        for (int k = 0; k < v.A.Length; k += 2)
                        {
                            int from = code.Number(v.A[k + 1], v.F);
                            if (from >= 0 && f.Reach[from] && Array.IndexOf(f.Next[from], v.B) >= 0 && Follow(path, from, v.B, v.F) is { } next) pending.Push((v.A[k], next));
                        }
                    }
                    else if (v.Op is Op.OpCopyObject or Op.OpBitcast && Copies(v)) pending.Push((v.A[0], path));
                    else leaves.Add(Eval(id));
                }
                return leaves.Count == 0 ? code.Shape(x.Type) : Union(leaves);
            }
            if (op == Op.OpSelect)
            {
                // Both literal Boolean arms bound a carry without reading its operands.
                // A branch that dominates this call may already decide the condition: then only one arm is live.
                if (code.Numbers.TryGetValue(a[1], out uint t) && code.Numbers.TryGetValue(a[2], out uint f) && t <= 1 && f <= 1)
                    return facts[a[0]] is { } known ? Const(known.R[0].Lo != 0 ? t : f) : Union(new() { Const(t), Const(f) });
                Value cond = Eval(a[0]); var ds = new List<Value>(2);
                if (Contains(cond, 1)) ds.Add(Eval(a[1]));
                if (Contains(cond, 0)) ds.Add(Eval(a[2]));
                return ds.Count == 0 ? code.Shape(x.Type) : Union(ds);
            }
            if (op is Op.OpULessThan or Op.OpULessThanEqual or Op.OpUGreaterThan or Op.OpUGreaterThanEqual or Op.OpSLessThan or Op.OpSLessThanEqual or Op.OpSGreaterThan or Op.OpSGreaterThanEqual or Op.OpIEqual or Op.OpINotEqual)
            {
                if (!Int32(a[0]) || !Int32(a[1])) return Bool;
                Value aa = Eval(a[0]), bb = Eval(a[1]);
                if (aa.R == null || bb.R == null || aa.R.Length == 0 || bb.R.Length == 0) return Bool;
                bool signed = op is Op.OpSLessThan or Op.OpSLessThanEqual or Op.OpSGreaterThan or Op.OpSGreaterThanEqual;
                var (la, ha) = Ends(aa, signed); var (lb, hb) = Ends(bb, signed);
                if (op is Op.OpULessThan or Op.OpSLessThan) { if (ha < lb) return Const(1); if (la >= hb) return Const(0); }
                if (op is Op.OpULessThanEqual or Op.OpSLessThanEqual) { if (ha <= lb) return Const(1); if (la > hb) return Const(0); }
                if (op is Op.OpUGreaterThan or Op.OpSGreaterThan) { if (la > hb) return Const(1); if (ha <= lb) return Const(0); }
                if (op is Op.OpUGreaterThanEqual or Op.OpSGreaterThanEqual) { if (la >= hb) return Const(1); if (ha < lb) return Const(0); }
                if (op is Op.OpIEqual or Op.OpINotEqual)
                {
                    bool apart = true;
                    foreach (Range p in aa.R) foreach (Range q in bb.R) if (p.Hi >= q.Lo && q.Hi >= p.Lo) apart = false;
                    if (apart || la == ha && lb == hb && la == lb) return Const(apart == (op == Op.OpINotEqual) ? 1u : 0);
                }
                return Bool;
            }
            if (op is Op.OpLogicalAnd or Op.OpLogicalOr or Op.OpLogicalEqual or Op.OpLogicalNotEqual)
            {
                ulong[] av = Values(Eval(a[0])), bv = Values(Eval(a[1]));
                if (av == null || bv == null || av.Any(v => v > 1) || bv.Any(v => v > 1)) return Bool;
                var z = new List<Range>();
                foreach (ulong p in av) foreach (ulong q in bv)
                {
                    ulong v = op switch { Op.OpLogicalAnd => p & q, Op.OpLogicalOr => p | q, Op.OpLogicalEqual => p == q ? 1u : 0, _ => p ^ q };
                    z.Add(new(v, v));
                }
                return Normal(z);
            }
            if (op == Op.OpLogicalNot)
            {
                ulong[] vs = Values(Eval(a[0]));
                if (vs == null || vs.Any(v => v > 1)) return Bool;
                return Normal(vs.Select(v => new Range(1 - v, 1 - v)).ToList());
            }
            if (op == Op.OpBitCount && Int32(a[0])) return new(new[] { new Range(0, 32) });
            if (op == Op.OpNot && code.Int32(x.Type))
            { Value d = Eval(a[0]); return d.R == null ? Full : Normal(d.R.Select(r => new Range(Mask ^ r.Hi, Mask ^ r.Lo)).ToList()); }
            if (op == Op.OpSNegate && code.Int32(x.Type)) return Binary(Op.OpISub, Const(0), Eval(a[0]));
            return code.Shape(x.Type);
        }
        // The smallest and the largest value.
        static (long, long) Ends(Value d, bool signed)
        {
            if (!signed) return ((long)d.R[0].Lo, (long)d.R[^1].Hi);
            var parts = new List<(long Lo, long Hi)>(); Signed(parts, d.R); long lo = long.MaxValue, hi = long.MinValue;
            foreach (var r in parts) { lo = Math.Min(lo, r.Lo); hi = Math.Max(hi, r.Hi); }
            return (lo, hi);
        }
        // The decisions of `path` and those that lead over the edge from -> to; null when they contradict each other.
        // Only conditions outside loops count: they have one value in an invocation.
        Trail Follow(Trail path, int from, int to, Function f)
        {
            if (!loopsKnown) return path;
            for (int n = 0; n < 8; n++)
            {
                Inst x = f.Last[from];
                if (x.Op == Op.OpBranchConditional && x.A[1] != x.A[2] && Stable(x.A[0]))
                {
                    uint c = x.A[0], v = to == code.Number(x.A[1], f) ? 1u : 0;
                    for (Inst d = Def(c); d.Op is Op.OpLogicalNot or Op.OpCopyObject; d = Def(c)) { if (d.Op == Op.OpLogicalNot) v = 1 - v; c = d.A[0]; }
                    if ((path = path.With(c, v)) == null) return null;
                }
                if (f.Before[from] < 0) break;
                to = from; from = f.Before[from];
            }
            return path;
        }
        void Clear() { round++; active = 0; }
        void Prune(bool dom, int iterations)
        {
            for (int i = 0; i < iterations; i++)
            {
                bool changed = false; Clear();
                foreach (Function fn in code.Functions)
                {
                    Flow f = flow[fn.N]; bool cut = false;
                    foreach (int b in f.Order)
                    {
                        Inst x = fn.Last[b];
                        if (x.Op != Op.OpBranchConditional || Eval(x.A[0]).R is not { Length: 1 } r || r[0].Lo != r[0].Hi || r[0].Lo > 1) continue;
                        int keep = code.Number(x.A[r[0].Lo == 0 ? 2 : 1], fn);
                        if (f.Next[b].All(v => v == keep)) continue;
                        f.Next[b] = f.Next[b].Where(v => v == keep).ToArray(); cut = true;
                    }
                    if (cut) { changed = true; Walk(f, dom); }
                }
                if (!changed) break;
            }
            Clear();
        }
        // The blocks from which `to` can still be reached.
        static bool[] Into(int[][] next, int to)
        {
            var before = new List<int>[next.Length]; var into = new bool[next.Length]; var todo = new Stack<int>();
            for (int b = 0; b < next.Length; b++) foreach (int s in next[b]) (before[s] ??= new()).Add(b);
            into[to] = true; todo.Push(to);
            while (todo.TryPop(out int b)) if (before[b] != null) foreach (int p in before[b]) if (!into[p]) { into[p] = true; todo.Push(p); }
            return into;
        }
        // The blocks that lie on a cycle (Tarjan's strongly connected components, without recursion).
        static bool[] Cycles(Flow f)
        {
            int n = f.Next.Length, seen = 0; var cycle = new bool[n]; var place = new int[n]; var low = new int[n]; var open = new bool[n];
            var part = new Stack<int>(); var walk = new Stack<(int B, int K)>(); walk.Push((0, 0));
            while (walk.TryPop(out var at))
            {
                int b = at.B;
                if (at.K == 0) { place[b] = low[b] = ++seen; open[b] = true; part.Push(b); }
                else { int s = f.Next[b][at.K - 1]; if (open[s]) low[b] = Math.Min(low[b], low[s]); }
                if (at.K < f.Next[b].Length)
                {
                    int s = f.Next[b][at.K]; walk.Push((b, at.K + 1));
                    if (s == b) cycle[b] = true;
                    if (place[s] == 0) walk.Push((s, 0));
                    continue;
                }
                if (low[b] != place[b]) continue;
                bool alone = part.Peek() == b; int m;
                do { m = part.Pop(); open[m] = false; if (!alone) cycle[m] = true; } while (m != b);
            }
            return cycle;
        }
        uint CopySource(Inst x) => x.Op is Op.OpCopyObject or Op.OpBitcast && Copies(x) ? x.A[0] : 0;
        bool Stable(uint id) { Inst x = Def(id); return x.B < 0 || !loops[x.F.N][x.B]; }
        bool Learn(uint id, uint value) { if (facts[id] != null) return false; facts[id] = Const(value); factIds.Add(id); return true; }
        void Forget() { foreach (uint id in factIds) facts[id] = null; foreach (uint id in limitIds) limits[id] = null; factIds.Clear(); limitIds.Clear(); }
        void Limit(uint id, Value d) { if (limits[id] == null) limitIds.Add(id); limits[id] = d; }
        void Context(Inst call)
        {
            Forget(); Clear();
            for (int i = 0; i < flow.Length; i++) flow[i].Set(start[i]);
            Function caller = call.F; Flow at = start[caller.N]; bool[] into = Into(at.Next, call.B); Tick(at.Order.Count);
            foreach (int b in at.Order)
            {
                Inst x = caller.Last[b];
                // The branch that ends the call's own block comes after the call and decides nothing about it.
                if (x.Op != Op.OpBranchConditional || b == call.B || !Stable(x.A[0]) || !at.Dom.Contains(b, call.B)) continue;
                bool t = into[code.Number(x.A[1], caller)], f = into[code.Number(x.A[2], caller)];
                if (t != f && !Learn(x.A[0], t ? 1u : 0)) facts[x.A[0]] = Const(t ? 1u : 0);
            }
            var todo = new Stack<uint>(factIds);
            while (todo.TryPop(out uint q))
            {
                Tick(); Inst x = Def(q); bool value = facts[q].R[0].Lo != 0; uint copied = CopySource(x);
                if (copied != 0 && Def(x.Type).Op == Op.OpTypeBool) Follows(copied, value);
                if (x.Op == Op.OpLogicalNot) Follows(x.A[0], !value);
                if (x.Op == Op.OpLogicalAnd && value || x.Op == Op.OpLogicalOr && !value) foreach (uint v in x.A) Follows(v, value);
                void Follows(uint id, bool v) { if (Stable(id) && Learn(id, v ? 1u : 0)) todo.Push(id); }
            }
            foreach (uint q in factIds)
            {
                Inst x = Def(q); bool value = facts[q].R[0].Lo != 0;
                if (x.Op is not (Op.OpULessThan or Op.OpULessThanEqual or Op.OpUGreaterThan or Op.OpUGreaterThanEqual)) continue;
                uint lhs = x.A[0], rhs = x.A[1];
                if (!Stable(lhs) || !Int32(lhs) || !Int32(rhs)) continue;
                Value d = Eval(rhs);
                if (d.R == null || d.R.Length == 0) continue;
                long lo = (long)d.R[0].Lo, hi = (long)d.R[^1].Hi, a = 0, b = (long)Mask;
                if (x.Op == Op.OpULessThan) { if (value) b = hi - 1; else a = lo; }
                if (x.Op == Op.OpULessThanEqual) { if (value) b = hi; else a = lo + 1; }
                if (x.Op == Op.OpUGreaterThan) { if (value) a = lo + 1; else b = hi; }
                if (x.Op == Op.OpUGreaterThanEqual) { if (value) a = lo; else b = hi - 1; }
                Value bound = a > b || a > (long)Mask || b < 0 ? Empty : new(new[] { new Range((ulong)Math.Max(0, a), (ulong)Math.Min((long)Mask, b)) });
                Limit(lhs, Intersect(limits[lhs] ?? Full, bound));
            }
            var pending = new Stack<uint>(limitIds);
            while (pending.TryPop(out uint id))
            {
                Tick(); uint src = CopySource(Def(id));
                if (src == 0 || !Stable(src)) continue;
                Value old = limits[src] ?? Full, next = Intersect(old, limits[id]);
                if (!old.R.AsSpan().SequenceEqual(next.R)) { Limit(src, next); pending.Push(src); }
            }
            Clear(); Prune(false, 12);
        }
        public JsonObject Run(Dictionary<(int, int, uint), Range> widened)
        {
            loose = widened; reads = new(); spans = new(); budget = Budget; loopsKnown = false; Forget();
            for (int i = 0; i < flow.Length; i++) { flow[i].Next = (int[][])code.Functions[i].Next.Clone(); Walk(flow[i], true); }
            Prune(true, 16);
            for (int i = 0; i < flow.Length; i++) { start[i].Set(flow[i]); loops[i] = Cycles(flow[i]); }
            loopsKnown = true;
            var results = new List<Value>(); var callResults = new JsonArray(); var exact = new Exact(this);
            foreach (Inst call in code.Calls)
            {
                if (!start[call.F.N].Reach[call.B]) continue;
                Context(call); uint p = call.A[2]; Inst var = Def(p);
                if (var.Op != Op.OpVariable || var.A[0] != (uint)StorageClass.Function) throw new InvalidOperationException("writer high argument unsupported");
                Value d = LocalLoad(var, Whole, call);
                if (d.R is { Length: 0 }) continue; // no value fits the branches before this call: it never runs
                if (d.R == null || d.R[^1].Hi == Mask) throw new InvalidOperationException("unbounded write address at call " + call.Id + " high=" + p);
                exact.Add(call, d);
                // A scalar store may cross the 4-GiB boundary. The ABI promises a
                // maximum 4-byte access per helper, so include its successor stripe.
                d = Normal(d.R.SelectMany(r => new[] { r, new Range(r.Lo + 1, r.Hi + 1) }).ToList());
                results.Add(d); callResults.Add((JsonNode)new JsonObject { ["call"] = call.Id, ["helper"] = call.A[0], ["high_intervals"] = JsonRanges(d) });
            }
            Value domain = Union(results);
            if (domain.R == null || domain.R.Length == 0 || domain.R[^1].Hi == Mask) throw new InvalidOperationException("empty or unbounded proof");
            // The write ranges only grow with the grid: the proof holds for every smaller grid too.
            var proof = new JsonObject { ["ok"] = true, ["abi"] = 1, ["grid"] = JsonTriplet(code.Grid), ["grid_max"] = 1, ["local"] = JsonTriplet(code.Local), ["simd_width"] = code.Simd,
                ["guards"] = Guards(reads, spans), ["high_intervals"] = JsonRanges(domain), ["calls"] = callResults, ["analysis_steps"] = Budget - budget, ["refine_steps"] = exact.Steps };
            // The exact ranges have guards of their own: when they do not match at a dispatch,
            // the runtime keeps the stripes above, so the refinement can never widen waits.
            var bytes = exact.Ranges(out string why);
            if (bytes == null) proof["byte_reject"] = why;
            else
            {
                proof["byte_intervals"] = new JsonArray(bytes.Select(r => (JsonNode)new JsonArray(JsonValue.Create(r.Lo), JsonValue.Create(r.Hi))).ToArray());
                proof["byte_guards"] = Guards(exact.Reads, exact.Spans);
            }
            return proof;
        }
        // A word that the proof read: one value, or any value from "word" to "max".
        JsonArray Guards(Dictionary<(uint, uint), uint> words, Dictionary<(uint, uint), Range> ranges)
        {
            var guards = new JsonArray();
            foreach (var (key, span) in words.Select(v => (v.Key, new Range(v.Value, v.Value))).Concat(ranges.Select(v => (v.Key, v.Value))).OrderBy(v => v.Item1.Item1).ThenBy(v => v.Item1.Item2))
            {
                var (p, off) = key; Code.Buffer b = code.Buffers[p];
                if (b.Reg < 0) continue; // c1 is part of the source-identity capsule
                if (off % 4 != 0) throw new InvalidOperationException("unaligned uniform guard");
                var guard = new JsonObject { ["reg"] = b.Reg, ["arg_id"] = b.Aid, ["offset"] = off, ["word"] = span.Lo };
                if (span.Hi != span.Lo) guard["max"] = span.Hi;
                guards.Add((JsonNode)guard);
            }
            return guards;
        }
        // Refinement (2026-11-08): the helper writes the 4-byte word at (high << 32) + low, so the low word's range narrows
        // each 4-GiB stripe to exact byte ranges [Lo, Hi). It has its own bounded budget, and the words it reads are its own
        // guards. No ranges when any call's low or high word is not a small bounded set: the stripes then stand.
        sealed class Exact
        {
            readonly Analyzer of; readonly List<(ulong Lo, ulong Hi)> found = new(); string why; int left = Budget;
            public Dictionary<(uint, uint), uint> Reads = new(); public Dictionary<(uint, uint), Range> Spans = new();
            public int Steps => Budget - left;
            public Exact(Analyzer a) { of = a; }
            // Right after the high word of the call was computed: both see the same branches.
            public void Add(Inst call, Value high)
            {
                if (why != null) return;
                var (reads, spans, budget) = (of.reads, of.spans, of.budget); (of.reads, of.spans, of.budget) = (Reads, Spans, left);
                try
                {
                    Inst v = of.Def(call.A[1]);
                    if (v.Op != Op.OpVariable || v.A[0] != (uint)StorageClass.Function) { why = "low argument at call " + call.Id; return; }
                    Value low = of.LocalLoad(v, Whole, call);
                    if (low.R is { Length: 0 }) return; // never runs
                    ulong[] hv = Values(high);
                    if (hv == null) { why = "high not a small set at call " + call.Id; return; }
                    if (low.R == null) { why = "low unsupported at call " + call.Id; return; }
                    foreach (ulong h in hv) foreach (Range r in low.R)
                        found.Add(((h << 32) + r.Lo, (h << 32) + r.Hi + 4)); // a 4-byte word may carry into the next stripe
                }
                catch (InvalidOperationException e) { why = e.Message; } // budget exhausted: keep the stripe proof
                finally { left = of.budget; (of.reads, of.spans, of.budget) = (reads, spans, budget); }
            }
            public List<(ulong Lo, ulong Hi)> Ranges(out string reason)
            {
                foreach (var (k, v) in of.reads) Reads[k] = v;
                foreach (var (k, v) in of.spans) Spans[k] = v;
                if (why == null && Reads.Count > 256) why = "uniform guard budget";
                reason = why; if (why != null) return null;
                found.Sort();
                var merged = new List<(ulong Lo, ulong Hi)>();
                foreach (var s in found)
                    if (merged.Count != 0 && s.Lo <= merged[^1].Hi) merged[^1] = (merged[^1].Lo, Math.Max(merged[^1].Hi, s.Hi));
                    else merged.Add(s);
                while (merged.Count > 64)
                {   // widening is always sound: join the two neighbours with the smallest gap
                    int best = 0; ulong gap = ulong.MaxValue;
                    for (int i = 0; i + 1 < merged.Count; i++) if (merged[i + 1].Lo - merged[i].Hi < gap) { gap = merged[i + 1].Lo - merged[i].Hi; best = i; }
                    merged[best] = (merged[best].Lo, merged[best + 1].Hi); merged.RemoveAt(best + 1);
                }
                return merged;
            }
        }
    }
    // An exact guard makes the proof fit one frame only when the word is an item count or a fade weight in a reused
    // register. Prove again with such words loose: any value for a large word (a float), 0..max for a small one.
    // The proof with loose words stands when its byte ranges stay narrow; the words of an address never pass that test.
    // What a shader's words turned out to be is kept, so that its next proof (new buffers, a new place) takes one run.
    static readonly Dictionary<string, (HashSet<(int, int, uint)> Loose, HashSet<(int, int, uint)> Exact)> learned = new();
    static JsonObject Prove(JsonObject request)
    {
        static (int, int, uint) Key(JsonNode g) => ((int)g["reg"], (int)g["arg_id"], (uint)g["offset"]);
        static double Size(JsonObject p) => p["byte_intervals"] is JsonArray a ? a.Sum(r => (double)((ulong)r[1] - (ulong)r[0])) : double.PositiveInfinity;
        static Range Span(uint word)
        {
            if (word > ushort.MaxValue) return new(0, Mask);
            ulong hi = 1024; while (hi <= word) hi *= 2;
            return new(0, hi - 1);
        }
        const double limit = 1 << 28; // bytes in all ranges; one unbounded low word alone makes 4 GiB
        var code = new Code(request); var analyzer = new Analyzer(code);
        var loose = new Dictionary<(int, int, uint), Range>(); JsonObject proof = null;
        bool Try(IEnumerable<(int, int, uint)> words)
        {
            var trial = new Dictionary<(int, int, uint), Range>(loose); JsonObject wide;
            foreach (var key in words) if (code.Word(key) is { } word) trial[key] = Span(word);
            try { wide = analyzer.Run(trial); } catch (InvalidOperationException) { return false; }
            if (Size(wide) > limit || wide["guards"].AsArray().Count == 0 || wide["byte_guards"].AsArray().Count == 0) return false;
            loose = trial; proof = wide; return true;
        }
        string shader = Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(Encoding.ASCII.GetBytes((string)request["spirv"])));
        if (!learned.TryGetValue(shader, out var known) || known.Loose.Count != 0 && !Try(known.Loose)) known = (new(), new());
        proof ??= analyzer.Run(loose);
        if (Size(proof) > limit) return proof;
        for (int round = 0; round < 4; round++)
        {
            var open = proof["guards"].AsArray().Concat(proof["byte_guards"].AsArray()).Where(g => g["max"] == null).Select(Key).Distinct().Where(k => !known.Exact.Contains(k)).ToArray();
            if (open.Length == 0) break;
            foreach (var buffer in open.GroupBy(k => (k.Item1, k.Item2)))
            {
                var small = buffer.Where(k => code.Word(k) <= ushort.MaxValue).ToArray();
                if (Try(buffer)) { known.Loose.UnionWith(buffer); continue; }
                if (small.Length != 0 && !Try(small)) { known.Exact.UnionWith(buffer); continue; } // an address table
                known.Loose.UnionWith(small);
                foreach (var word in buffer.Except(small)) (Try(new[] { word }) ? known.Loose : known.Exact).Add(word);
            }
        }
        learned[shader] = known;
        return proof;
    }
    static JsonArray JsonTriplet(uint[] a) => new(a.Select(v => (JsonNode)JsonValue.Create(v)).ToArray());
    static JsonArray JsonRanges(Value d) => new(d.R.Select(r => (JsonNode)new JsonArray(JsonValue.Create(r.Lo), JsonValue.Create(r.Hi))).ToArray());
    public static string Handle(string json)
    {
        try
        {
            if (json == null || json.Length > 4_194_304) throw new InvalidOperationException("proof request too large");
            JsonObject request = JsonNode.Parse(json).AsObject();
            lock (learned) return Prove(request).ToJsonString();
        }
        catch (Exception e) when (e is not OutOfMemoryException && e is not StackOverflowException)
        { return new JsonObject { ["ok"] = false, ["error"] = e.GetBaseException().Message }.ToJsonString(); }
    }
}
