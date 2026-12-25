// A read through a guest pointer looks up the pool of its base pointer, once.
//
// Shaders that read guest memory through pointers find an address's pool in the range table (nvn_gmem_index.h) with a search
// that is inlined at every read. Ocarina of Time's light probe grid stands behind five pointers in a small storage buffer, and
// about 2,100 of its shaders read it 56 to 112 times: Link's vertex shader was 54,857 instructions with 3,128 loads.
//
// A read whose address is "pointer + offset", with the pointer a word pair at a fixed place of a storage buffer, becomes
// dm_read<words>(address, pointer): dm_find gives the pool record of the POINTER, and an address inside that pool is read with
// its delta. The record is read as `constant` data, so Metal's compiler does the lookup once for a draw. An address outside the
// pointer's pool takes a lookup of its own in dm_word. The pointer is thus only a hint: any value gives the same result, a bad
// one costs time. The search of the remaining reads becomes the same lookup, behind the range cache of patch 0023.
//
// dm_word is not inlined on purpose: with the lookup inlined, mesh shader f85bb2e8 ends Apple's compiler service on an M1
// (docs/mesh-compiler-investigation.md). The table is nvn_gmem_pages.h; its address stands in words 0 and 1 of the range table.
// A mesh shader with fewer than MeshReads such reads keeps its text: the gain is nothing there (65a079a2: 2,906 -> 2,930
// instructions with one read), and ac2f3feb, with five, ends the compiler service in the new form.
// The two buffers are named without "&(*spvDescriptorSet0.x)": the reflection takes that form for a store (MslStoresThrough), and
// a buffer marked as written gets no copy at the encode, so the GPU could read words the game is changing.
// Raw writes keep their own search. Measured in Kokiri Forest on an M1 Pro: GPU 24.6 -> 19.9 ms.
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;

static class RawBase
{
    const int MeshReads = 8;
    const string Lookup =
        "struct dm_rec { ulong lo, size, delta, pad; };   // see RawBase.cs\n" +
        "struct dm_tab { ulong page, rec, first, count; };\n" +
        "static inline __attribute__((always_inline)) dm_rec dm_find(ulong tab, ulong a) {\n" +
        "    constant dm_tab* h = reinterpret_cast<constant dm_tab*>(*reinterpret_cast<constant ulong*>(tab)); ulong i = (a >> 12) - h->first;\n" +
        "    uint s = reinterpret_cast<constant ushort*>(h->page)[i < h->count ? i + 1 : 0]; return reinterpret_cast<constant dm_rec*>(h->rec)[s];\n}\n" +
        "static __attribute__((noinline)) uint dm_word(ulong tab, ulong a) { dm_rec r = dm_find(tab, a); return r.size ? *reinterpret_cast<const device uint*>(a + r.delta) : 0u; }\n";
    // the translator's read helpers (GlobalToStorage.cs): one word, or 2 to 4 words with the later ones in out parameters
    static readonly Regex Helper = new(@"static inline __attribute__\(\(always_inline\)\)\nint (_\d+)\(thread const int& (_\d+), thread const int& (_\d+)((?:, thread int& _\d+){0,3}), (?:const )?device _\d+& (\w+), thread spvUnsafeArray<uint, 8>& (_\d+)\)\n\{\n.*?\n\}\n", RegexOptions.Compiled | RegexOptions.Singleline);
    static readonly Regex Entry = new(@"void dm_stage_body\(|\b(?:vertex|fragment|kernel)\s+\S+\s+main0\s*\(", RegexOptions.Compiled);
    static readonly Regex Assign = new(@"^\s*(?:(?:const )?(?:int|uint|float|bool) )?(_\d+) = (.*);$", RegexOptions.Compiled | RegexOptions.Multiline);
    static readonly Regex Cast = new(@"^(?:int|uint|as_type<(?:int|uint|float)>)\((.*)\)$", RegexOptions.Compiled);
    static readonly Regex Name = new(@"^_\d+$", RegexOptions.Compiled), Literal = new(@"^\(?-?\d+u?\)?$", RegexOptions.Compiled);
    static readonly Regex Pointer = new(@"^\(\*spvDescriptorSet0\.([a-z]p_s\d+)\)\._m0\[(\d+)\]$", RegexOptions.Compiled);
    static readonly Regex Table = new(@"^((?:_\d+, )*)\(\*spvDescriptorSet0\.(\w+)\), _\d+$", RegexOptions.Compiled);

    /// <summary>The MSL with each traceable read based on its pointer's pool, and the number of reads rewritten.</summary>
    public static string Rewrite(string msl, out int count)
    {
        count = 0;
        var helpers = Helper.Matches(msl);
        if (helpers.Count == 0) return msl;
        Match entry = Entry.Match(msl);
        if (!entry.Success || entry.Index < helpers[^1].Index) return msl;
        int first = helpers[0].Index, body = entry.Index, reads = 0;
        var words = helpers.ToDictionary(m => m.Groups[1].Value, m => m.Groups[4].Value.Count(c => c == '&') + 1);
        string main = msl[body..];
        var value = new Dictionary<string, string>();
        foreach (Match m in Assign.Matches(main)) value[m.Groups[1].Value] = value.ContainsKey(m.Groups[1].Value) ? null : m.Groups[2].Value;   // null: assigned more than once
        var used = new SortedSet<int>();
        main = Regex.Replace(main, @"\b(" + string.Join("|", words.Keys) + @")\((_\d+), (_\d+), ([^;]*)\)(?=;)", m =>
        {
            Match at = Pointer.Match(Base(m.Groups[2].Value, value, 0) ?? ""), rest = Table.Match(m.Groups[4].Value);
            if (!at.Success || !rest.Success) return m.Value;
            int n = words[m.Groups[1].Value]; used.Add(n); reads++;
            return $"dm_read{n}({m.Groups[2].Value}, {m.Groups[3].Value}, {rest.Groups[1].Value}as_type<ulong>(uint2(*reinterpret_cast<constant packed_uint2*>(reinterpret_cast<ulong>(spvDescriptorSet0.{at.Groups[1].Value}) + {4 * long.Parse(at.Groups[2].Value, CultureInfo.InvariantCulture)}ul))), reinterpret_cast<ulong>(spvDescriptorSet0.{rest.Groups[2].Value}))";
        });
        if (reads < MeshReads && msl.Contains("[[mesh]] void main0(")) return msl;
        count = reads;
        string head = Helper.Replace(msl[first..body], m => m.Groups[4].Length > 0 ? m.Value : Scalar(m));
        return msl[..first] + Lookup + string.Concat(used.Select(Read)) + head + main;
    }

    // The storage buffer word that an address's low half comes from, through copies, casts and additions of an offset.
    static string Base(string v, Dictionary<string, string> value, int depth)
    {
        for (; ; v = Bare(v))
        {
            v = Bare(v);
            if (Pointer.IsMatch(v)) return v;
            if (!Name.IsMatch(v)) break;
            if (++depth > 60 || !value.TryGetValue(v, out string e) || e == null) return null;
            v = e;
        }
        int plus = TopLevelPlus(v);
        if (plus < 0 || TopLevelPlus(v[(plus + 3)..]) >= 0) return null;
        string a = Bare(v[..plus]), b = Bare(v[(plus + 3)..]);
        string ra = Literal.IsMatch(a) ? null : Base(a, value, depth), rb = Literal.IsMatch(b) ? null : Base(b, value, depth);
        return ra == null ? rb : rb == null ? ra : null;   // two pointers added: neither is a base
    }

    static string Bare(string e)
    {
        for (e = e.Trim(); ; e = e.Trim())
        {
            Match m = Cast.Match(e);
            if (!m.Success || !Balanced(m.Groups[1].Value)) return e;
            e = m.Groups[1].Value;
        }
    }

    static bool Balanced(string s)
    {
        int d = 0;
        foreach (char c in s) if (c == '(') d++; else if (c == ')' && --d < 0) return false;
        return d == 0;
    }

    static int TopLevelPlus(string s)
    {
        int d = 0;
        for (int i = 0; i < s.Length; i++)
        {
            if (s[i] is '(' or '[') d++;
            else if (s[i] is ')' or ']') d--;
            else if (d == 0 && string.CompareOrdinal(s, i, " + ", 0, 3) == 0) return i;
        }
        return -1;
    }

    static string Read(int n)
    {
        var s = new StringBuilder(); string type = n == 1 ? "uint" : "uint" + n.ToString(CultureInfo.InvariantCulture), packed = n == 1 ? "uint" : "packed_" + type; int last = 4 * (n - 1);
        s.Append($"static inline __attribute__((always_inline)) int dm_read{n}(int lo, int hi{string.Concat(Enumerable.Range(1, n - 1).Select(i => $", thread int& o{i}"))}, ulong base, ulong tab) {{\n");
        s.Append($"    ulong a = as_type<ulong>(uint2(uint(lo), uint(hi))); dm_rec r = dm_find(tab, base); {type} v;\n");
        s.Append($"    if (__builtin_expect(a - r.lo < {(n == 1 ? "r.size" : $"(r.size > {last}ul ? r.size - {last}ul : 0ul)")}, true)) v = {type}(*reinterpret_cast<const device {packed}*>(a + r.delta));\n");
        s.Append($"    else v = {(n == 1 ? "dm_word(tab, a)" : type + "(" + string.Join(", ", Enumerable.Range(0, n).Select(i => $"dm_word(tab, a + {4 * i}ul)")) + ")")};\n");
        for (int i = 1; i < n; i++) s.Append($"    o{i} = int(v.{"xyzw"[i]});\n");
        return s.Append($"    return int(v{(n == 1 ? "" : ".x")});\n}}\n").ToString();
    }

    // The one-word helper: the range cache of patch 0023 as it was, dm_find instead of the search.
    static string Scalar(Match m)
    {
        string lo = m.Groups[2].Value, hi = m.Groups[3].Value, tab = m.Groups[5].Value, c = m.Groups[6].Value;
        return m.Value[..(m.Value.IndexOf("\n{\n", System.StringComparison.Ordinal) + 1)] +
            $"{{\n    ulong a = as_type<ulong>(uint2(uint({lo}), uint({hi}))), d;\n" +
            $"    if ({c}[0] != 0u && a >= as_type<ulong>(uint2({c}[2], {c}[3])) && a < as_type<ulong>(uint2({c}[4], {c}[5]))) d = as_type<ulong>(uint2({c}[6], {c}[7]));\n" +
            $"    else {{\n        dm_rec r = dm_find(reinterpret_cast<ulong>(&{tab}._m0[0]), a);\n        if (a - r.lo >= r.size) return 0;\n" +
            $"        d = r.delta; uint2 l = as_type<uint2>(r.lo), e = as_type<uint2>(r.lo + r.size), w = as_type<uint2>(d);\n" +
            $"        {c}[2] = l.x; {c}[3] = l.y; {c}[4] = e.x; {c}[5] = e.y; {c}[6] = w.x; {c}[7] = w.y; {c}[0] = 1u;\n    }}\n" +
            "    return int(*reinterpret_cast<const device uint*>(a + d));\n}\n";
    }
}
