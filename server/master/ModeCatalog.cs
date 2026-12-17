using System.Text.Json;

namespace VectorMaster;

internal sealed record ModeDefinition(string Key, int MinimumPlayers, int MinimumRoundPlayers, int MinimumSeriesPlayers,
    int MaximumSeriesPlayers, bool SingleMap, bool HunterGeometry, bool ClientSupport)
{
    public bool SupportsLobby => MinimumRoundPlayers > 0 && Key != "versus";
    public bool SupportsQueue => MaximumSeriesPlayers > 0;
}

internal static class ModeCatalog
{
    private static readonly Dictionary<string, ModeDefinition> Modes = Read();
    public static IEnumerable<ModeDefinition> QueueModes => Modes.Values.Where(mode => mode.SupportsQueue);

    public static ModeDefinition? Find(string? key) => key is null ? null : Modes.GetValueOrDefault(key);

    public static bool ValidLobby(string? key, string? route, int capacity) =>
        Find(key) is { SupportsLobby: true } mode && capacity <= 8 && capacity >= mode.MinimumPlayers &&
        (route == "single" || !mode.SingleMap && route is "location" or "game");

    private static Dictionary<string, ModeDefinition> Read()
    {
        using var stream = typeof(ModeCatalog).Assembly.GetManifestResourceStream("modes.json")
            ?? throw new InvalidDataException("Missing game mode catalog");
        var modes = JsonSerializer.Deserialize<ModeDefinition[]>(stream, new JsonSerializerOptions { PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower })
            ?? throw new InvalidDataException("Empty game mode catalog");
        return modes.ToDictionary(mode => mode.Key, StringComparer.Ordinal);
    }
}