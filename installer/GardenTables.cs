// Reads settings tables of The Sims 4 from the player's own game files, changes
// single numbers in them and writes a small package. C# 5, for Windows PowerShell.
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Text;

public static class GardenTables
{
    const uint Type = 0x545AC67A;                  // SimData
    const ulong Instance = 0xDEAD4915C9C6C0D8UL;   // shared by all renderer settings
    const uint Zlib = 0x5A42;

    static uint U(byte[] b, long p) { return BitConverter.ToUInt32(b, checked((int)p)); }
    static int I(byte[] b, long p) { return BitConverter.ToInt32(b, checked((int)p)); }
    static byte[] Take(Stream f, long pos, long n)
    {
        if (n < 0 || n > 256L * 1024 * 1024 || pos < 0 || pos + n > f.Length) throw new InvalidDataException("Damaged package");
        var b = new byte[n]; f.Position = pos;
        for (int got = 0; got < b.Length;)
        {
            int k = f.Read(b, got, b.Length - got);
            if (k <= 0) throw new EndOfStreamException();
            got += k;
        }
        return b;
    }

    delegate void Row(uint type, uint group, ulong instance, uint offset, uint stored, uint raw, uint codec);
    static void Index(Stream f, Row row)
    {
        if (f.Length < 96) return;
        var h = Take(f, 0, 96);
        if (h[0] != 'D' || h[1] != 'B' || h[2] != 'P' || h[3] != 'F') throw new InvalidDataException("Not a package");
        uint count = U(h, 36), size = U(h, 44);
        if (count == 0 || size < 4) return;
        long at = BitConverter.ToInt64(h, 64); if (at == 0) at = U(h, 40);
        var t = Take(f, at, size);
        uint flags = U(t, 0); int p = 4;
        var same = new uint[7]; var shared = new bool[7];
        for (int i = 0; i < 7; i++) if ((flags >> i & 1) != 0) { same[i] = U(t, p); shared[i] = true; p += 4; }
        for (uint n = 0; n < count; n++)
        {
            var r = new uint[7];
            for (int i = 0; i < 7; i++) { if (shared[i]) r[i] = same[i]; else { r[i] = U(t, p); p += 4; } }
            uint codec = 0;
            if ((r[5] & 0x80000000) != 0) { codec = U(t, p); p += 4; }
            row(r[0], r[1], (ulong)r[2] << 32 | r[3], r[4], r[5] & 0x7fffffff, r[6], codec & 0xffff);
        }
    }

    static FileStream Open(string path) { return new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete); }

    // Groups of renderer settings which a package replaces.
    public static uint[] Settings(string path)
    {
        var found = new List<uint>();
        using (var f = Open(path)) Index(f, delegate(uint t, uint g, ulong i, uint o, uint s, uint r, uint c) { if (t == Type && i == Instance) found.Add(g); });
        return found.ToArray();
    }

    public static byte[] Read(string path, uint group)
    {
        using (var f = Open(path))
        {
            long at = -1; uint stored = 0, raw = 0, codec = 0;
            Index(f, delegate(uint t, uint g, ulong i, uint o, uint s, uint r, uint c) { if (t == Type && g == group && i == Instance) { at = o; stored = s; raw = r; codec = c; } });
            if (at < 0) return null;
            var b = Take(f, at, stored);
            if (codec == 0) return b;
            if (codec != Zlib) throw new InvalidDataException("Unknown compression in " + Path.GetFileName(path));
            var result = new byte[raw];
            using (var z = new DeflateStream(new MemoryStream(b, 2, b.Length - 2), CompressionMode.Decompress))
                for (int got = 0; got < result.Length;)
                {
                    int k = z.Read(result, got, result.Length - got);
                    if (k <= 0) throw new InvalidDataException("Damaged resource");
                    got += k;
                }
            return result;
        }
    }

    static string Name(byte[] b, long p)
    {
        int rel = I(b, p); if (rel == int.MinValue) return "";
        int s = checked((int)(p + rel)), e = s; while (b[e] != 0) e++;
        return Encoding.ASCII.GetString(b, s, e - s);
    }

    // Offset of the value and the number of floats in it.
    static int Find(byte[] b, string table, int row, string column, out int floats)
    {
        long tables = 8 + U(b, 8);
        for (uint k = 0; k < U(b, 12); k++)
        {
            long q = tables + 28 * k;
            if (I(b, q + 8) == int.MinValue) continue;
            long schema = q + 8 + I(b, q + 8);
            if (Name(b, schema) != table) continue;
            if (row >= U(b, q + 24)) throw new InvalidDataException(table + " has fewer rows");
            long at = q + 20 + I(b, q + 20) + row * (long)U(b, q + 16), cols = schema + 16 + I(b, schema + 16);
            for (uint j = 0; j < U(b, schema + 20); j++)
            {
                long c = cols + 20 * j;
                if (Name(b, c) != column) continue;
                switch (U(b, c + 8))
                {
                    case 10: floats = 1; break;
                    case 11: floats = 2; break;
                    case 12: case 16: floats = 3; break;
                    case 13: case 17: case 20: floats = 4; break;
                    default: throw new InvalidDataException(column + " is not a number");
                }
                return checked((int)(at + U(b, c + 12)));
            }
        }
        throw new InvalidDataException(table + "." + column + " is missing");
    }

    // The old value has to be the one this mod was made for.
    public static void Set(byte[] b, string table, int row, string column, float[] old, float[] now)
    {
        int n, p = Find(b, table, row, column, out n);
        if (now.Length != n || old.Length != n) throw new InvalidDataException(column + " has another size");
        for (int i = 0; i < n; i++)
            if (Math.Abs(BitConverter.ToSingle(b, p + 4 * i) - old[i]) > 1e-4f) throw new InvalidDataException(column + " has another value in this game version");
        for (int i = 0; i < n; i++) Array.Copy(BitConverter.GetBytes(now[i]), 0, b, p + 4 * i, 4);
    }

    static byte[] Pack(byte[] raw)
    {
        var o = new MemoryStream(); o.WriteByte(0x78); o.WriteByte(0x9C);
        using (var z = new DeflateStream(o, CompressionMode.Compress, true)) z.Write(raw, 0, raw.Length);
        uint a = 1, c = 0; foreach (var x in raw) { a = (a + x) % 65521; c = (c + a) % 65521; }
        foreach (var x in new[] { c >> 8, c & 255, a >> 8, a & 255 }) o.WriteByte((byte)x);
        return o.ToArray();
    }

    public static void Write(string path, uint[] groups, byte[][] data)
    {
        var body = new MemoryStream(); var w = new BinaryWriter(body);
        var index = new MemoryStream(); var x = new BinaryWriter(index);
        w.Write(new byte[96]); x.Write(0u);
        Array.Sort(groups, data);
        for (int i = 0; i < groups.Length; i++)
        {
            var c = Pack(data[i]);
            x.Write(Type); x.Write(groups[i]); x.Write((uint)(Instance >> 32)); x.Write((uint)(Instance & 0xFFFFFFFFUL));
            x.Write((uint)body.Position); x.Write(0x80000000u | (uint)c.Length); x.Write((uint)data[i].Length); x.Write(0x10000u | Zlib);
            w.Write(c);
        }
        long at = body.Position; w.Write(index.ToArray());
        w.Seek(0, SeekOrigin.Begin); w.Write(Encoding.ASCII.GetBytes("DBPF")); w.Write(2u); w.Write(1u);
        w.Seek(36, SeekOrigin.Begin); w.Write((uint)groups.Length); w.Write(0u); w.Write((uint)index.Length);
        w.Seek(60, SeekOrigin.Begin); w.Write(3u); w.Write(at);
        w.Flush(); File.WriteAllBytes(path, body.ToArray());
    }
}
