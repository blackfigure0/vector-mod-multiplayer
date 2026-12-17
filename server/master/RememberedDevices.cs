using System.Text.Json;

namespace VectorMaster;

internal sealed class RememberedDevices
{
    private const int Limit = 65536;
    private readonly string path;
    private volatile Dictionary<string, string> players;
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
            players = JsonSerializer.Deserialize<Dictionary<string, string>>(input)
                ?? throw new InvalidDataException("Missing device records.");
            if (players.Count > Limit || players.Any(row => !Matchmaker.ValidSignature(row.Key) ||
                !Matchmaker.ValidId(row.Value) || !row.Value.StartsWith("discord-", StringComparison.Ordinal)))
                throw new InvalidDataException("Invalid device records.");
        }
        catch (FileNotFoundException)
        {
            players = new();
            Commit(players);
        }
    }

    public string? Player(string digest) => players.GetValueOrDefault(digest);

    public void Add(string digest, string player)
    {
        if (players.Count >= Limit) throw new IOException("Device storage is full.");
        var next = new Dictionary<string, string>(players);
        next.Add(digest, player);
        Commit(next);
    }

    public void Remove(string digest)
    {
        if (!players.ContainsKey(digest)) return;
        var next = new Dictionary<string, string>(players);
        next.Remove(digest);
        Commit(next);
    }

    private void Commit(Dictionary<string, string> next)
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