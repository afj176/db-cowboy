using System.Globalization;

namespace DbCowboy;

/// <summary>
/// Pub/Sub (README, Redis Pub/Sub): the active channels with their subscriber counts (PUBSUB CHANNELS and NUMSUB),
/// the pattern subscription count (PUBSUB NUMPAT) and shard channels, and a live view of the messages on a channel or
/// pattern, received on a connection of its own with SUBSCRIBE or PSUBSCRIBE. Subscribing only reads; the view keeps
/// the newest messages and stops when asked.
/// </summary>
internal static class RedisPubSub
{
    public const int MessagesKept = 500;
    public const int ChannelLimit = 500;
    public const string ListDenied = "Listing channels needs the PUBSUB CHANNELS, NUMSUB and NUMPAT permissions (+pubsub|channels, +pubsub|numsub, +pubsub|numpat) for this account.";
    public const string ListenDenied = "Listening needs the SUBSCRIBE and PSUBSCRIBE permissions and access to the channels (&* or allchannels) for this account.";

    public sealed record Message(DateTimeOffset At, string Channel, string Pattern, string Payload);

    public sealed class Overview
    {
        public string Server { get; set; } = "";
        public List<(string Channel, long Subscribers)> Channels { get; } = [];
        public long Patterns { get; set; } = -1;
        public List<string> ShardChannels { get; } = [];
        public string Note { get; set; } = "";
    }

    /// <summary>
    /// What a listen subscribes to: words with glob characters (*, ? or [) are patterns for PSUBSCRIBE, the rest are
    /// channels for SUBSCRIBE.
    /// </summary>
    public static (List<string> Channels, List<string> Patterns) Targets(string text)
    {
        var channels = new List<string>();
        var patterns = new List<string>();
        foreach (var word in text.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).Distinct(StringComparer.Ordinal))
            (word.IndexOfAny(['*', '?', '[']) >= 0 ? patterns : channels).Add(word);
        if (channels.Count + patterns.Count == 0) throw new ArgumentException("Enter a channel, or a pattern such as news:*.");
        if (channels.Count + patterns.Count > 20) throw new ArgumentException("Listen to at most 20 channels and patterns at once.");
        return (channels, patterns);
    }

    /// <summary>
    /// The messages a live view holds: the newest <see cref="MessagesKept"/>, with a count of all received. Safe to add
    /// from the receiving thread while the view reads.
    /// </summary>
    public sealed class Feed
    {
        readonly object gate = new();
        readonly LinkedList<Message> messages = new();
        public string Target { get; }
        public DateTimeOffset Started { get; } = DateTimeOffset.Now;
        public long Received { get; private set; }
        public bool Listening { get; set; } = true;
        public string Problem { get; set; } = "";

        public Feed(string target) => Target = target;

        public void Add(Message message)
        {
            lock (gate)
            {
                Received++;
                messages.AddFirst(message);
                while (messages.Count > MessagesKept) messages.RemoveLast();
            }
        }

        public List<Message> Newest() { lock (gate) return [.. messages]; }
    }

    public static string Clip(string payload) => payload.Length > 400 ? payload[..400] + "…" : payload;

    public static InsightReport Report(Overview overview, Feed? feed)
    {
        var messages = feed?.Newest() ?? [];
        var facts = ServerFacts.Kept(
            ("Server", overview.Server),
            ("Active channels", overview.Note.Length > 0 ? "" : overview.Channels.Count >= ChannelLimit ? $"{ChannelLimit:N0} or more" : overview.Channels.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Pattern subscriptions", overview.Patterns < 0 ? "" : overview.Patterns.ToString("N0", CultureInfo.InvariantCulture)),
            ("Shard channels", overview.ShardChannels.Count == 0 ? "" : overview.ShardChannels.Count.ToString("N0", CultureInfo.InvariantCulture)),
            ("Listening to", feed is null ? "Nothing yet" : $"{feed.Target} · {(feed.Listening ? "since" : "stopped, started")} {feed.Started.ToLocalTime():HH:mm:ss}"),
            ("Messages received", feed is null ? "" : feed.Received > messages.Count ? $"{feed.Received:N0} · newest {messages.Count:N0} kept" : feed.Received.ToString("N0", CultureInfo.InvariantCulture)));
        Figure? figure = null;
        string caption;
        if (messages.Count > 0)
        {
            var counts = messages.GroupBy(m => m.Channel).Select(g => (Channel: g.Key, Count: g.Count())).OrderByDescending(c => c.Count).ThenBy(c => c.Channel, StringComparer.Ordinal).Take(15).ToList();
            figure = Figures.Bars(counts.Select(c => new Figures.BarRow(c.Channel, [new Figures.Segment((double)c.Count / counts[0].Count, "teal", "")],
                $"{c.Count:N0} messages", c.Channel, $"{c.Channel} · {c.Count:N0} of the kept messages")).ToList(), 860, 220);
            caption = "Messages per channel among the ones kept.";
        }
        else if (overview.Channels.Count > 0)
        {
            var top = overview.Channels.OrderByDescending(c => c.Subscribers).ThenBy(c => c.Channel, StringComparer.Ordinal).Take(15).ToList();
            double most = Math.Max(1, top[0].Subscribers);
            figure = Figures.Bars(top.Select(c => new Figures.BarRow(c.Channel, [new Figures.Segment(c.Subscribers / most, "series:1", "")],
                $"{c.Subscribers:N0} subscribers", c.Channel, $"{c.Channel} · {c.Subscribers:N0} subscribers")).ToList(), 860, 220);
            caption = "Channels with the most subscribers, from PUBSUB NUMSUB. Pattern subscriptions aren't counted per channel.";
        }
        else caption = overview.Note.Length > 0 ? overview.Note : "No channel has a subscriber right now.";
        if (feed?.Problem.Length > 0) caption = feed.Problem + " " + caption;
        caption += " Listen opens a connection of its own with SUBSCRIBE (or PSUBSCRIBE for a pattern); it only receives, and keeps the newest " +
            $"{MessagesKept:N0} messages until Stop.";
        var received = ServerFacts.Table("Received", "Channel", "Pattern", "Message");
        foreach (var m in messages) received.Rows.Add(m.At.ToLocalTime().ToString("HH:mm:ss.fff", CultureInfo.InvariantCulture), m.Channel, m.Pattern, Clip(m.Payload));
        var channels = ServerFacts.Table("Channel", "Subscribers");
        foreach (var (channel, subscribers) in overview.Channels) channels.Rows.Add(channel, subscribers.ToString("N0", CultureInfo.InvariantCulture));
        foreach (var shard in overview.ShardChannels) channels.Rows.Add(shard + " (shard channel)", "");
        return new(facts, figure, caption,
        [
            new("Messages", feed is null ? "Enter a channel or pattern and choose Listen." : messages.Count == 0 ? "No messages yet." : "Newest first.", received),
            new("Channels", overview.Note.Length > 0 ? overview.Note : "Channels with at least one subscriber, from PUBSUB CHANNELS and NUMSUB.", channels)
        ]);
    }
}
