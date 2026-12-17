using System.Text.Json;

namespace VectorMaster;

internal sealed class RememberedDevices
{
    private const int Limit = 65536;
    private readonly string path;
    private volatile Dictionary<string, DiscordProfile> players;
    private readonly Action? beforeFlush;
    public bool Full => players.Count >= Limit;

    public RememberedDevices(string path, Action? beforeFlush = null)
    {
        if (!Path.IsPathFullyQualified(path)) throw new InvalidDataException("Use an absolute device store path.");
        this.path = path;
        this.beforeFlush = beforeFlush;
        try
        {
            using var input = File.OpenRead(path);
            using var records = JsonDocument.Parse(input);
            players = new();
            foreach (var row in records.RootElement.EnumerateObject())
            {
                var profile = row.Value.ValueKind == JsonValueKind.String
                    ? new DiscordProfile(row.Value.GetString()!)
                    : row.Value.Deserialize<DiscordProfile>();
                if (players.Count >= Limit || !Matchmaker.ValidSignature(row.Name) || profile == null ||
                    !Matchmaker.ValidId(profile.Player) || !profile.Player.StartsWith("discord-", StringComparison.Ordinal) ||
                    DiscordName.Normalize(profile.Nickname) != profile.Nickname || !players.TryAdd(row.Name, profile))
                    throw new InvalidDataException("Invalid device record.");
            }
        }
        catch (FileNotFoundException)
        {
            players = new();
            Commit(players);
        }
    }

    public DiscordProfile? Profile(string digest) => players.GetValueOrDefault(digest);
    public string? Player(string digest) => Profile(digest)?.Player;

    public void Add(string digest, DiscordProfile player)
    {
        if (players.Count >= Limit) throw new IOException("Device storage is full.");
        var next = new Dictionary<string, DiscordProfile>(players);
        next.Add(digest, player);
        Commit(next);
    }

    public void Remove(string digest)
    {
        if (!players.ContainsKey(digest)) return;
        var next = new Dictionary<string, DiscordProfile>(players);
        next.Remove(digest);
        Commit(next);
    }

    private void Commit(Dictionary<string, DiscordProfile> next)
    {
        var temporary = path + ".tmp";
        using (var file = new FileStream(temporary, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            JsonSerializer.Serialize(file, next);
            beforeFlush?.Invoke();
            file.Flush(flushToDisk: true);
        }
        File.Move(temporary, path, overwrite: true);
        players = next;
    }
}