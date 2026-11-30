using System.Globalization;

namespace DbCowboy;

/// <summary>
/// Where the space in a SQLite file goes (README, SQLite space): every table and index by the pages it uses, read
/// from the dbstat virtual table, plus the free pages a VACUUM would give back. Builds without dbstat get the file
/// totals only.
/// </summary>
internal static class SqliteSpace
{
    internal sealed record Item(string Name, string Kind, string Table, long Pages, long Bytes, long Unused, long Payload);
    internal sealed record Measure(long PageSize, long PageCount, long FreePages, string AutoVacuum, string JournalMode,
        long FileBytes, bool Measured, IReadOnlyList<Item> Items, string Reason = "");

    /// <summary>The dbstat query: pages, bytes, unused and payload bytes per b-tree.</summary>
    public const string DbstatQuery = "SELECT name, count(*), sum(pgsize), sum(unused), sum(payload) FROM dbstat('main') GROUP BY name";

    public static string AutoVacuumName(long mode) => mode switch { 1 => "Full", 2 => "Incremental", _ => "None" };

    public static InsightReport Report(Measure space)
    {
        long used = space.PageCount - space.FreePages;
        double freeShare = space.PageCount > 0 ? (double)space.FreePages / space.PageCount : 0;
        var largest = space.Items.Where(i => i.Kind != "internal").OrderByDescending(i => i.Bytes).FirstOrDefault();
        var facts = ServerFacts.Kept(
            ("File size", ServerFacts.Bytes(space.FileBytes)),
            ("Page size", ServerFacts.Bytes(space.PageSize)),
            ("Pages in use", $"{used:N0} of {space.PageCount:N0}"),
            ("Free pages", $"{space.FreePages:N0} ({Share(freeShare)})"),
            ("Auto-vacuum", space.AutoVacuum),
            ("Journal mode", space.JournalMode.ToUpperInvariant()),
            ("Largest", largest is null ? "" : $"{largest.Name} · {ServerFacts.Bytes(largest.Bytes)}"),
            ("Tables and indexes", space.Measured ? space.Items.Count(i => i.Kind != "internal").ToString("N0", CultureInfo.InvariantCulture) : ""));
        var tiles = space.Items.Select(i => new Figures.Tile(i.Name, i.Bytes,
                i.Kind switch { "table" => Figures.Series(0), "index" => Figures.Series(1), _ => "muted" }, i.Table,
                $"{i.Name} ({i.Kind}) · {ServerFacts.Bytes(i.Bytes)}"))
            .Append(new Figures.Tile("Free pages", space.FreePages * space.PageSize, "accent", "", $"Free pages · {ServerFacts.Bytes(space.FreePages * space.PageSize)}"))
            .ToList();
        if (!space.Measured)
            tiles.Insert(0, new Figures.Tile("Pages in use", used * space.PageSize, Figures.Series(0), "", "Pages in use"));
        var hints = new List<string>
        {
            space.Measured ? "Each tile is a table (green) or index (blue), sized by the pages it uses; free pages are copper. Click a table's tile to open it."
                : space.Reason.Length > 0 ? space.Reason : "This SQLite build has no dbstat table, so only the file totals are shown."
        };
        if (freeShare >= .1)
            hints.Add($"{Share(freeShare)} of the file ({ServerFacts.Bytes(space.FreePages * space.PageSize)}) is free pages. VACUUM would give that space back; DB Cowboy opens files read-only, so run it from a tool that writes.");
        var sparse = space.Items.Where(i => i.Pages >= 64 && Fill(i) < .5).OrderByDescending(i => i.Bytes).FirstOrDefault();
        if (sparse is not null)
            hints.Add($"{sparse.Name} fills only {Share(Fill(sparse))} of its pages, which usually follows many deletes or random-order inserts.");

        var table = ServerFacts.Table("Name", "Kind", "Table", "Size", "Pages", "Share of file", "Fill");
        table.Columns["Pages"]!.DataType = typeof(long);
        foreach (var item in space.Items.OrderByDescending(i => i.Bytes))
            table.Rows.Add(item.Name, item.Kind, item.Table, ServerFacts.Bytes(item.Bytes), item.Pages,
                Share(space.PageCount > 0 ? (double)item.Pages / space.PageCount : 0), Share(Fill(item)));
        var note = space.Measured ? "Fill is the share of each object's page bytes that holds data." : space.Reason.Length > 0 ? space.Reason : "Per-object sizes need the dbstat virtual table, which this SQLite build leaves out.";
        return new InsightReport(facts, Figures.Treemap(tiles, 860, 260), string.Join(" ", hints), [new InsightSection("Tables and indexes", note, table)]);
    }

    /// <summary>
    /// Counts the pages of each b-tree by reading the file in the documented SQLite format, for SQLite builds without
    /// dbstat (the one bundled with the Windows app). It gives the same pages and unused bytes dbstat does: b-tree
    /// pages from each root, plus the overflow pages their cells spill into. The caller holds a read transaction so
    /// no writer commits meanwhile. Damaged or unexpected pages stop the walk with an error rather than a guess.
    /// </summary>
    public static Dictionary<long, (long Pages, long Unused, long Payload)> WalkPages(Stream file, long pageSize, int reserved,
        IEnumerable<long> roots, long pageCount, CancellationToken token)
    {
        long usable = pageSize - reserved;
        var page = new byte[pageSize];
        var seen = new HashSet<long>();
        var result = new Dictionary<long, (long Pages, long Unused, long Payload)>();
        void Load(long number)
        {
            if (number < 1 || number > pageCount) throw new InvalidDataException($"Page {number} is outside the file.");
            if (!seen.Add(number)) throw new InvalidDataException($"Page {number} is used twice.");
            file.Position = (number - 1) * pageSize;
            file.ReadExactly(page, 0, (int)pageSize);
        }
        static int U16(byte[] b, long at) => b[at] << 8 | b[at + 1];
        static long U32(byte[] b, long at) => (long)b[at] << 24 | (long)b[at + 1] << 16 | (long)b[at + 2] << 8 | b[at + 3];
        static long Varint(byte[] b, ref long at)
        {
            long value = 0;
            for (int i = 0; i < 8; i++) { var octet = b[at++]; value = value << 7 | (long)(octet & 0x7f); if (octet < 0x80) return value; }
            return value << 8 | b[at++];
        }
        foreach (var root in roots.Distinct())
        {
            long pages = 0, unused = 0, payload = 0;
            var pending = new Stack<long>([root]);
            while (pending.Count > 0)
            {
                token.ThrowIfCancellationRequested();
                long number = pending.Pop();
                Load(number);
                pages++;
                long header = number == 1 ? 100 : 0;
                byte kind = page[header];
                bool interior = kind is 2 or 5, table = kind is 5 or 13;
                if (kind is not (2 or 5 or 10 or 13)) throw new InvalidDataException($"Page {number} is not a b-tree page.");
                int cells = U16(page, header + 3);
                long content = U16(page, header + 5) is var start && start == 0 ? 65536 : start;
                long pointers = header + (interior ? 12 : 8);
                unused += content - pointers - 2L * cells + page[header + 7] + reserved;
                for (long free = U16(page, header + 1), guard = 0; free != 0 && guard < pageSize; guard++)
                {
                    unused += U16(page, free + 2);
                    free = U16(page, free);
                }
                var overflows = new List<(long First, long Remaining)>();
                for (int i = 0; i < cells; i++)
                {
                    long at = U16(page, pointers + 2L * i);
                    if (interior) { pending.Push(U32(page, at)); at += 4; }
                    if (kind == 5) continue;  // table interior cells hold only a key
                    long size = Varint(page, ref at);
                    if (table) Varint(page, ref at);
                    payload += size;
                    long most = table ? usable - 35 : (usable - 12) * 64 / 255 - 23, least = (usable - 12) * 32 / 255 - 23;
                    if (size <= most) continue;
                    long spill = least + (size - least) % (usable - 4), local = spill <= most ? spill : least;
                    overflows.Add((U32(page, at + local), size - local));
                }
                if (interior) pending.Push(U32(page, header + 8));
                foreach (var (first, remaining) in overflows)
                {
                    long next = first, left = remaining;
                    while (next != 0 && left > 0)
                    {
                        token.ThrowIfCancellationRequested();
                        Load(next);
                        pages++;
                        long here = Math.Min(left, usable - 4);
                        left -= here;
                        unused += usable - 4 - here + reserved;
                        next = U32(page, 0);
                    }
                }
            }
            result[root] = (pages, unused, payload);
        }
        return result;
    }

    /// <summary>The share of an object's page bytes that is in use.</summary>
    public static double Fill(Item item) => item.Bytes > 0 ? Math.Clamp(1 - (double)item.Unused / item.Bytes, 0, 1) : 0;

    static string Share(double share) => share.ToString(share is > 0 and < .1 ? "P1" : "P0", CultureInfo.InvariantCulture);
}
