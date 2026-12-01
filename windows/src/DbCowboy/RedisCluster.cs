using System.Globalization;
using System.Text;

namespace DbCowboy;

/// <summary>
/// Redis Cluster (README, Redis cluster): CLUSTER INFO, the shards with their slot ranges and nodes from CLUSTER
/// SHARDS (CLUSTER NODES before Redis 7), each node's role and health, and which slot a key hashes to (CLUSTER
/// KEYSLOT) and which node owns it. Key browsing on a cluster lists the keys of the node connected to only.
/// </summary>
internal static class RedisCluster
{
    public const int Slots = 16384;
    public const string Denied = "Reading the cluster needs the CLUSTER INFO, CLUSTER SHARDS (or CLUSTER NODES) and CLUSTER KEYSLOT permissions (+cluster|info, +cluster|shards, +cluster|nodes, +cluster|keyslot) for this account.";

    public sealed record Node(string Id, string Endpoint, string Role, string Health, long Offset);
    public sealed record Shard(IReadOnlyList<(int Start, int End)> Ranges, IReadOnlyList<Node> Nodes)
    {
        public Node? Primary => Nodes.FirstOrDefault(n => n.Role is "master" or "primary") ?? Nodes.FirstOrDefault();
        public int SlotCount => Ranges.Sum(r => r.End - r.Start + 1);
    }

    public sealed class Reading
    {
        public string Server { get; set; } = "";
        public bool Enabled { get; set; }
        public Dictionary<string, string> Info { get; } = new(StringComparer.Ordinal);
        public List<Shard> Shards { get; } = [];
        public string Source { get; set; } = "";
        public string Myself { get; set; } = "";
        public string Note { get; set; } = "";
        public string LookupKey { get; set; } = "";
        public int Slot { get; set; } = -1;
        public long KeysInSlot { get; set; } = -1;
    }

    /// <summary>
    /// The hash slot of a key: CRC16 (XMODEM) of the key, or of its hash tag (the text inside the first {…} when that
    /// isn't empty), modulo 16,384.
    /// </summary>
    public static int KeySlot(ReadOnlySpan<byte> key)
    {
        int open = key.IndexOf((byte)'{');
        if (open >= 0)
        {
            int close = key[(open + 1)..].IndexOf((byte)'}');
            if (close > 0) key = key.Slice(open + 1, close);
        }
        ushort crc = 0;
        foreach (var b in key)
        {
            crc ^= (ushort)(b << 8);
            for (int i = 0; i < 8; i++) crc = (crc & 0x8000) != 0 ? (ushort)((crc << 1) ^ 0x1021) : (ushort)(crc << 1);
        }
        return crc % Slots;
    }

    public static int KeySlot(string key) => KeySlot(Encoding.UTF8.GetBytes(key));

    /// <summary>The hash tag a key's slot comes from, or empty.</summary>
    public static string HashTag(string key)
    {
        int open = key.IndexOf('{');
        if (open < 0) return "";
        int close = key.IndexOf('}', open + 1);
        return close > open + 1 ? key[(open + 1)..close] : "";
    }

    /// <summary>CLUSTER SHARDS (Redis 7+): each shard's slot ranges and its nodes.</summary>
    public static List<Shard> ParseShards(RedisNode reply)
    {
        var shards = new List<Shard>();
        foreach (var shard in reply.All)
        {
            var bounds = shard.Get("slots").All.Select(n => (int)n.Number).ToList();
            var ranges = new List<(int, int)>();
            for (int i = 0; i + 1 < bounds.Count; i += 2) ranges.Add((bounds[i], bounds[i + 1]));
            var nodes = shard.Get("nodes").All.Select(n =>
            {
                var host = n.Get("endpoint").Value.OrIfEmpty(n.Get("ip").Value);
                var port = n.Get("port").IsNil ? n.Get("tls-port").Value : n.Get("port").Value;
                return new Node(n.Get("id").Value, (host.Contains(':') ? $"[{host}]" : host) + ":" + port, n.Get("role").Value, n.Get("health").Value, n.Get("replication-offset").Number);
            }).ToList();
            shards.Add(new(ranges, nodes));
        }
        return shards;
    }

    /// <summary>
    /// CLUSTER NODES: one line per node (ID, address, flags, primary, pings, epoch, link, slots), grouped into shards
    /// by primary. Returns the shards and the ID of the node that answered.
    /// </summary>
    public static (List<Shard> Shards, string Myself) ParseNodes(string text)
    {
        var lines = text.Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries).Select(l => l.Split(' ')).Where(p => p.Length >= 8).ToList();
        string myself = "";
        var primaries = new List<(string Id, Node Node, List<(int, int)> Ranges)>();
        var replicas = new List<(string Of, Node Node)>();
        foreach (var p in lines)
        {
            var flags = p[2].Split(',');
            if (flags.Contains("myself")) myself = p[0];
            var address = p[1].Split('@')[0];
            var health = flags.Contains("fail") ? "failed" : flags.Contains("fail?") ? "suspected failing" : p[7] == "connected" ? "online" : p[7];
            if (flags.Contains("master"))
            {
                var ranges = new List<(int, int)>();
                foreach (var slot in p.Skip(8).Where(s => !s.StartsWith('[')))
                {
                    var bounds = slot.Split('-');
                    if (int.TryParse(bounds[0], CultureInfo.InvariantCulture, out var a))
                        ranges.Add((a, bounds.Length > 1 && int.TryParse(bounds[1], CultureInfo.InvariantCulture, out var b) ? b : a));
                }
                primaries.Add((p[0], new Node(p[0], address, "master", health, 0), ranges));
            }
            else replicas.Add((p[3], new Node(p[0], address, "replica", health, 0)));
        }
        var shards = primaries.Select(m => new Shard(m.Ranges, [m.Node, .. replicas.Where(r => r.Of == m.Id).Select(r => r.Node)])).ToList();
        return (shards, myself);
    }

    static string Ranges(IEnumerable<(int Start, int End)> ranges) =>
        string.Join(", ", ranges.OrderBy(r => r.Start).Select(r => r.Start == r.End ? r.Start.ToString(CultureInfo.InvariantCulture) : $"{r.Start}-{r.End}"));

    public static Shard? Owner(IEnumerable<Shard> shards, int slot) => shards.FirstOrDefault(s => s.Ranges.Any(r => slot >= r.Start && slot <= r.End));

    public static InsightReport Report(Reading reading)
    {
        string Info(string name) => reading.Info.TryGetValue(name, out var value) ? value : "";
        var owner = reading.Slot >= 0 ? Owner(reading.Shards, reading.Slot) : null;
        var nodes = reading.Shards.SelectMany(s => s.Nodes).ToList();
        var lookup = reading.LookupKey.Length == 0 ? "" : $"slot {reading.Slot:N0}" + (owner?.Primary is { } p ? $" · owned by {p.Endpoint}" : reading.Enabled ? " · no node owns it" : "") +
            (reading.KeysInSlot >= 0 ? $" · {reading.KeysInSlot:N0} keys in that slot on this node" : "");
        if (!reading.Enabled)
        {
            var standalone = ServerFacts.Kept(("Server", reading.Server), ("Cluster mode", "Off (cluster_enabled is 0)"),
                ("Key " + reading.LookupKey, reading.LookupKey.Length == 0 ? "" : $"would hash to slot {reading.Slot:N0} in a cluster"));
            return new(standalone, null, reading.Note.Length > 0 ? reading.Note : "This server runs standalone: one keyspace with numbered databases, no hash slots or shards. Connect to a Redis Cluster node to see its shards.", []);
        }
        var facts = ServerFacts.Kept(
            ("Server", reading.Server),
            ("Cluster state", Info("cluster_state")),
            ("Slots assigned", Info("cluster_slots_assigned").Length == 0 ? "" : $"{ServerFacts.Number(Info("cluster_slots_assigned")):N0} of {Slots:N0}"),
            ("Slots", Info("cluster_slots_ok").Length == 0 ? "" : $"{ServerFacts.Number(Info("cluster_slots_ok")):N0} ok · {Info("cluster_slots_pfail")} possibly failing · {Info("cluster_slots_fail")} failing"),
            ("Shards", reading.Shards.Count == 0 ? "" : reading.Shards.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Nodes", Info("cluster_known_nodes")),
            ("This node", nodes.FirstOrDefault(n => n.Id == reading.Myself) is { } me ? $"{me.Endpoint} ({me.Role})" : reading.Myself.Length > 8 ? reading.Myself[..8] : reading.Myself),
            ("Key " + reading.LookupKey, lookup));
        var ranges = new List<RedisFigures.SlotRange>();
        for (int i = 0; i < reading.Shards.Count; i++)
        {
            var label = reading.Shards[i].Primary?.Endpoint ?? $"Shard {i + 1}";
            foreach (var (start, end) in reading.Shards[i].Ranges) ranges.Add(new(start, end, Figures.Series(i), label, label));
        }
        if (reading.Slot >= 0) ranges.Add(new(reading.Slot, reading.Slot, "accent", $"{reading.LookupKey} (slot {reading.Slot:N0})"));
        var caption = (reading.Note.Length > 0 ? reading.Note + " " : "") +
            $"The 16,384 hash slots, coloured by the shard that owns them ({reading.Source}). Key browsing lists the keys of the node connected to; connect to another node to browse its slots.";
        var shards = ServerFacts.Table("Shard", "Slots", "Slot ranges", "Primary", "Replicas", "Health");
        for (int i = 0; i < reading.Shards.Count; i++)
        {
            var s = reading.Shards[i];
            shards.Rows.Add((i + 1).ToString(CultureInfo.InvariantCulture), s.SlotCount.ToString("N0", CultureInfo.InvariantCulture), Ranges(s.Ranges), s.Primary?.Endpoint ?? "",
                string.Join(", ", s.Nodes.Where(n => n != s.Primary).Select(n => n.Endpoint)), string.Join(", ", s.Nodes.Select(n => n.Health).Distinct()));
        }
        var table = ServerFacts.Table("Node", "Endpoint", "Role", "Health", "Replication offset", "This node");
        foreach (var n in nodes) table.Rows.Add(n.Id.Length > 12 ? n.Id[..12] : n.Id, n.Endpoint, n.Role, n.Health, n.Offset.ToString("N0", CultureInfo.InvariantCulture), n.Id == reading.Myself ? "Yes" : "");
        var slotRows = ServerFacts.Table("Key", "Hash tag", "Slot", "Owner");
        if (reading.LookupKey.Length > 0) slotRows.Rows.Add(reading.LookupKey, HashTag(reading.LookupKey), reading.Slot.ToString(CultureInfo.InvariantCulture), owner?.Primary?.Endpoint ?? "");
        return new(facts, ranges.Count == 0 ? null : RedisFigures.SlotMap(ranges, 860), caption,
        [
            new("Shards", reading.Shards.Count == 0 ? "No shard owns any slot yet." : $"From {reading.Source}.", shards),
            new("Nodes", "Every node the answering node knows, with its role and health.", table),
            new("Key slot", "Enter a key to find its hash slot with CLUSTER KEYSLOT and the node that owns it. Keys sharing a {hash tag} share a slot.", slotRows)
        ]);
    }
}
