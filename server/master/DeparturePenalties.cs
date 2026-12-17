using System.Collections.Frozen;
using System.Text.Json;

namespace VectorMaster;

internal sealed record MatchDeparture(string Id, string Player, long OccurredAt);
internal sealed record DepartureWarning(string Id, string Player);

internal sealed class DeparturePenalties : IDisposable
{
    public const int BatchLimit = 8;
    private const int SecondsPerDay = 86400;
    private const int MaximumFileSize = 16 * 1024 * 1024;
    private const int LedgerVersion = 1;
    private static readonly int[] Durations = [0, 300, 600, 1200, 2400, 3600];
    private sealed record PlayerPenalty(long Day, int Stage, long Until, string? Warning);
    private sealed record Ledger(int Version, Dictionary<string, PlayerPenalty> Players, Dictionary<string, long> Receipts);

    private readonly object gate = new();
    private readonly string path;
    private readonly FileStream lease;
    private Ledger ledger;
    private FrozenDictionary<string, long?>? restrictions;

    public DeparturePenalties(string path)
    {
        this.path = path;
        lease = new FileStream(path + ".lock", FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
        try
        {
            try { ledger = Read(path); }
            catch (FileNotFoundException) { ledger = new(LedgerVersion, new(StringComparer.Ordinal), new(StringComparer.Ordinal)); }
            restrictions = Restrictions(ledger);
        }
        catch
        {
            lease.Dispose();
            throw;
        }
    }

    public FrozenDictionary<string, long?>? Current() => Volatile.Read(ref restrictions);

    public string[] Record(MatchDeparture[]? departures, long now)
    {
        if (departures is not { Length: > 0 }) return [];
        lock (gate)
        {
            var recent = departures.Where(entry => entry.OccurredAt > now - SecondsPerDay && entry.OccurredAt <= now + 8).ToArray();
            if (Current() is not null && recent.All(entry => ledger.Receipts.ContainsKey(entry.Id)))
                return departures.Select(entry => entry.Id).ToArray();
            var day = now / SecondsPerDay;
            var players = ledger.Players.Where(entry => entry.Value.Day >= day || entry.Value.Until > now)
                .ToDictionary(StringComparer.Ordinal);
            var receipts = ledger.Receipts.Where(entry => entry.Value > now - SecondsPerDay).ToDictionary(StringComparer.Ordinal);
            foreach (var departure in recent)
            {
                if (!receipts.TryAdd(departure.Id, Math.Max(now, departure.OccurredAt))) continue;
                players.TryGetValue(departure.Player, out var previous);
                var sameDay = previous is not null && previous.Day >= day;
                var stage = sameDay ? Math.Min(previous!.Stage + 1, Durations.Length) : 1;
                var until = stage == 1 ? 0 : now + Durations[stage - 1];
                players[departure.Player] = new(sameDay ? previous!.Day : day, stage, Math.Max(until, previous?.Until ?? 0),
                    stage == 1 ? departure.Id : previous?.Warning);
            }
            var next = new Ledger(LedgerVersion, players, receipts);
            try
            {
                Write(next);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                if (Current() is not null) Console.Error.WriteLine("Matchmaking departure ledger is unavailable");
                Volatile.Write(ref restrictions, null);
                return [];
            }
            Volatile.Write(ref ledger, next);
            Volatile.Write(ref restrictions, Restrictions(next));
            return departures.Select(entry => entry.Id).ToArray();
        }
    }

    public DepartureWarning[] Warnings(QueuePresence[]? presence, long now)
    {
        if (presence is not { Length: > 0 }) return [];
        var players = Volatile.Read(ref ledger).Players;
        var day = now / SecondsPerDay;
        var result = new List<DepartureWarning>();
        foreach (var player in presence)
            if (players.TryGetValue(player.Player, out var penalty)
                && penalty.Day == day && penalty.Warning is { } id)
                result.Add(new(id, player.Player));
        return result.ToArray();
    }

    private static FrozenDictionary<string, long?> Restrictions(Ledger value) =>
        value.Players.Where(entry => entry.Value.Until > 0)
            .ToFrozenDictionary(entry => entry.Key, entry => (long?)entry.Value.Until, StringComparer.Ordinal);

    private static Ledger Read(string file)
    {
        using var stream = File.OpenRead(file);
        if (stream.Length is <= 0 or > MaximumFileSize) throw new InvalidDataException("Invalid departure ledger size");
        var state = JsonSerializer.Deserialize<Ledger>(stream, Matchmaker.JsonOptions);
        if (state?.Players is null || state.Version != LedgerVersion || state.Receipts is null || state.Players.Any(entry =>
            !Matchmaker.ValidId(entry.Key) || entry.Value is null || entry.Value.Day < 0
            || entry.Value.Stage < 1 || entry.Value.Stage > Durations.Length || entry.Value.Until < 0
            || (entry.Value.Warning is { } warning && !ValidEventId(warning)))
            || state.Receipts.Any(entry => !ValidEventId(entry.Key) || entry.Value <= 0))
            throw new InvalidDataException("Invalid departure ledger");
        return state;
    }

    private void Write(Ledger value)
    {
        var temporary = path + ".tmp";
        using (var file = new FileStream(temporary, FileMode.Create, FileAccess.Write, FileShare.None))
        {
            JsonSerializer.Serialize(file, value, Matchmaker.JsonOptions);
            if (file.Length > MaximumFileSize) throw new IOException("Departure ledger size limit exceeded");
            file.Flush(flushToDisk: true);
        }
        File.Move(temporary, path, overwrite: true);
    }

    public static bool ValidEventId(string? id) => id is { Length: 32 }
        && id.All(ch => ch is >= '0' and <= '9' or >= 'a' and <= 'f');

    public void Dispose() => lease.Dispose();
}