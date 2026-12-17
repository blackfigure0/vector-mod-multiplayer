using System.Collections.Concurrent;
using System.Collections.Frozen;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace VectorMaster;

internal sealed record Compatibility(int Api, int Protocol, int Capacity, string Build, string Resources);
internal sealed record DirectoryRequest(string? Invite, int Api, int Protocol, string? Build, string? Resources);
internal sealed record LobbyDirectoryRequest(string? Invite, int Api, int Protocol, string? Build, string? Resources, int Page);
internal sealed record LobbyCodeRequest(string? Invite, int Api, int Protocol, string? Build, string? Resources, string? Code);
internal sealed record JoinRequest(string? Invite, int Api, int Protocol, string? Build, string? Resources, string? Node,
    string? Instance, string? Assignment);
internal enum JoinFailure { None, Banned, UnknownNode, Unavailable, Closed, Full }
internal enum InvitationAdmission { Accepted, Rejected, Banned }
internal sealed record JoinReply(string Node, string Endpoint, string Region, string Ticket);
internal sealed record Heartbeat(string Node, int Players, int Capacity, bool Accepting, long Time, string Instance,
    int Api, int Protocol, string Build, string Resources, string Mode, LobbySummary[]? Lobbies = null,
    LobbyCodeSummary[]? LobbyCodes = null, QueuePresence[]? Presence = null, bool Hunter = false, SeatReport? Seat = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] MatchDeparture[]? Departures = null);
internal sealed record LobbySummary(uint Id, string Name, string Mode, string Route, string Level, int Capacity,
    bool InviteOnly, int Players, bool Playing, uint SettingsRevision);
internal sealed record ListedLobby(string Node, string Server, string Instance, LobbySummary Lobby);
internal sealed record LobbyDirectory(int Page, int Pages, ListedLobby[] Lobbies);
internal sealed record LobbyCodeSummary(uint Id, string Hash);
internal sealed record ResolvedLobby(string Node, string Server, string Instance, uint Lobby);
internal sealed record Node(string Id, string Room, string Region, string Endpoint, string Key, string HeartbeatKey, string Name);
internal sealed record Settings(string? InviteFile, string PolicyFile, Node[] Nodes, string? MatchmakingRestrictionsFile = null,
    string? MatchmakingPenaltiesFile = null);
internal sealed record Policy(string[] Ban);
internal sealed record PolicyReply(string Instance, long Time, string[] Ban, SeatClaim? Reservation = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] string[]? DepartureReceipts = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] DepartureWarning[]? DepartureWarnings = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingDefault)] bool DeparturePenaltiesEnabled = false);
internal sealed record HeartbeatSettings(string Endpoint, string Key, string StatusFile, string AdminFile,
    string? ServerCertificateSha256 = null);
internal sealed record DirectoryNode(string Id, string Name, string Region, string Endpoint, string Room, string Mode,
    int Players, int Capacity, long Updated, int Api, int Protocol, string Build, string Resources);

internal sealed class Matchmaker : IDisposable
{
    public const int TicketLifetime = 60;
    public static readonly JsonSerializerOptions JsonOptions = new(JsonSerializerDefaults.Web)
    {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower,
        UnmappedMemberHandling = JsonUnmappedMemberHandling.Skip,
        MaxDepth = 8,
    };
    public static readonly Compatibility Contract = ReadContract();
    private readonly Dictionary<string, (Node Node, byte[] TicketKey, byte[] HeartbeatKey)> nodes;
    private readonly AdmissionFile<FrozenDictionary<string, string>>? invitations;
    private readonly AdmissionFile<FrozenSet<string>> bans;
    private readonly ConcurrentDictionary<string, Heartbeat> heartbeats = new(StringComparer.Ordinal);
    private readonly object heartbeatLock = new();
    private readonly AdmissionFile<FrozenDictionary<string, long?>>? matchmakingRestrictions;
    private readonly DeparturePenalties? departurePenalties;
    private readonly MatchQueue matchQueue;
    private readonly Dictionary<string, (long Expires, int Attempts)> lobbyCodeAttempts = new(StringComparer.Ordinal);

    public Matchmaker(string file, ILogger? queueLogger = null, bool privateInvitations = true)
    {
        var settings = ReadFile<Settings>(file);
        var directory = Path.GetDirectoryName(Path.GetFullPath(file))!;
        if (settings.Nodes is not { Length: > 0 and <= 16 }) throw new InvalidDataException("Invalid node count");
        nodes = new(StringComparer.Ordinal);
        var keys = new HashSet<string>(StringComparer.Ordinal);
        foreach (var node in settings.Nodes)
        {
            if (node is null || !ValidId(node.Id) || !ValidId(node.Room) || !ValidId(node.Region) ||
                string.IsNullOrWhiteSpace(node.Name) || node.Name.Length > 80 || node.Name.Any(char.IsControl) ||
                !Uri.TryCreate("https://" + node.Endpoint, UriKind.Absolute, out var uri) ||
                uri.PathAndQuery != "/" || uri.UserInfo.Length != 0 || uri.Fragment.Length != 0 ||
                !node.Endpoint.EndsWith(":" + uri.Port, StringComparison.Ordinal) ||
                Uri.CheckHostName(uri.Host) == UriHostNameType.Unknown)
                throw new InvalidDataException("Invalid node identity or endpoint");
            var ticketKey = Key(node.Key);
            var heartbeatKey = Key(node.HeartbeatKey);
            if (!keys.Add(node.Key) || !keys.Add(node.HeartbeatKey))
                throw new InvalidDataException("Each node and purpose requires a distinct signing key");
            if (!nodes.TryAdd(node.Id, (node, ticketKey, heartbeatKey)))
                throw new InvalidDataException("Duplicate node identifier");
        }
        var policyFile = Path.GetFullPath(settings.PolicyFile, directory);
        bans = new("bans", () => ReadBans(policyFile));
        if (privateInvitations)
        {
            var inviteFile = Path.GetFullPath(settings.InviteFile ?? throw new InvalidDataException(
                "Configure Discord sign-in or supply a private invitation file."), directory);
            invitations = new("invitations", () =>
                ReadFile<Dictionary<string, string>>(inviteFile).ToFrozenDictionary(StringComparer.Ordinal));
        }
        if (settings.MatchmakingRestrictionsFile is { } configuredPath)
        {
            var restrictionsFile = Path.GetFullPath(configuredPath, directory);
            matchmakingRestrictions = new("matchmaking_restrictions", () => ReadMatchmakingRestrictions(restrictionsFile));
        }
        bans.Refresh();
        _ = bans.Current();
        if (settings.MatchmakingPenaltiesFile is { } penaltyPath)
            departurePenalties = new(Path.GetFullPath(penaltyPath, directory));
        matchQueue = new(matchmakingRestrictions, departurePenalties, queueLogger);
    }

    public void Dispose() => departurePenalties?.Dispose();

    public Task RefreshAdmissionFilesAsync(CancellationToken stopping) => Task.WhenAll(
        invitations == null ? Task.CompletedTask : Task.Run(() => invitations.RunAsync(stopping), stopping),
        Task.Run(() => bans.RunAsync(stopping), stopping),
        matchmakingRestrictions is null ? Task.CompletedTask : Task.Run(() => matchmakingRestrictions.RunAsync(stopping), stopping));

    public static bool Compatible(int api, int protocol, string? build, string? resources) =>
        api == Contract.Api && protocol == Contract.Protocol && build == Contract.Build && resources == Contract.Resources;

    public bool IsBanned(string player) => bans.Current().Contains(player);

    public InvitationAdmission Admit(string? invite, out string player)
    {
        player = "";
        if (invitations == null || invite is not { Length: 64 } || !invite.All(IsHex)) return InvitationAdmission.Rejected;
        var digest = Convert.ToHexString(SHA256.HashData(Encoding.ASCII.GetBytes(invite))).ToLowerInvariant();
        var invites = invitations.Current();
        if (!invites.TryGetValue(digest, out player!) || !ValidId(player)) return InvitationAdmission.Rejected;
        return bans.Current().Contains(player) ? InvitationAdmission.Banned : InvitationAdmission.Accepted;
    }

    public DirectoryNode[] Directory(long now) => nodes.Values
        .Select(value => (value.Node, Status: Status(value.Node, now)))
        .Where(value => value.Status is { Accepting: true })
        .OrderBy(value => value.Node.Id, StringComparer.Ordinal)
        .Select(value => new DirectoryNode(value.Node.Id, value.Node.Name, value.Node.Region, value.Node.Endpoint,
            value.Node.Room, value.Status!.Mode, value.Status.Players, value.Status.Capacity, value.Status.Time,
            Contract.Api, Contract.Protocol, Contract.Build, Contract.Resources)).ToArray();

    public LobbyDirectory Lobbies(int requestedPage, long now)
    {
        const int pageSize = 16;
        var available = nodes.Values.OrderBy(value => value.Node.Id, StringComparer.Ordinal)
            .Select(value => (value.Node, Status: Status(value.Node, now)))
            .Where(value => value.Status is { Accepting: true })
            .SelectMany(value => (value.Status!.Lobbies ?? []).OrderBy(lobby => lobby.Id)
                .Select(lobby => new ListedLobby(value.Node.Id, value.Node.Name, value.Status!.Instance, lobby))).ToArray();
        var pages = Math.Max(1, (available.Length + pageSize - 1) / pageSize);
        var page = Math.Clamp(requestedPage, 0, pages - 1);
        return new(page, pages, available.Skip(page * pageSize).Take(pageSize).ToArray());
    }

    public bool MayResolveLobbyCode(string player, long now)
    {
        lock (lobbyCodeAttempts)
        {
            foreach (var entry in lobbyCodeAttempts.Where(entry => entry.Value.Expires <= now).ToArray())
                lobbyCodeAttempts.Remove(entry.Key);
            if (lobbyCodeAttempts.TryGetValue(player, out var current))
            {
                if (current.Attempts >= 6) return false;
                lobbyCodeAttempts[player] = (current.Expires, current.Attempts + 1);
                return true;
            }
            if (lobbyCodeAttempts.Count >= 2048) return false;
            lobbyCodeAttempts.Add(player, (now + 30, 1));
            return true;
        }
    }

    public ResolvedLobby? ResolveLobbyCode(string? code, long now)
    {
        const string alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        if (code is not { Length: 8 } || !code.All(alphabet.Contains)) return null;
        var hash = Convert.ToHexString(SHA256.HashData(Encoding.ASCII.GetBytes(code))).ToLowerInvariant();
        ResolvedLobby? result = null;
        foreach (var (node, _, _) in nodes.Values)
        {
            if (Status(node, now) is not { Accepting: true, LobbyCodes: { } codes } status) continue;
            foreach (var entry in codes)
            {
                if (entry.Hash != hash) continue;
                if (result is not null) return null;
                result = new(node.Id, node.Name, status.Instance, entry.Id);
            }
        }
        return result;
    }

    public QueueReply Queue(string player, QueueRequest request, long now)
    {
        lock (heartbeatLock)
            return matchQueue.Operate(player, request, QueueNodes(now), now, bans.Current());
    }

    private QueueNode[] QueueNodes(long now) => nodes.Values
        .Select(value => (value.Node, Status: Status(value.Node, now)))
        .Where(value => value.Status is { Accepting: true, Presence: not null })
        .Select(value => new QueueNode(value.Node.Id, value.Node.Name, value.Status!.Instance, value.Status.Players,
            value.Status.Capacity, value.Status.Hunter, value.Status.Presence!, value.Status.Seat)).ToArray();

    public JoinReply? Choose(string player, string selected, string? instance, string? assignment, long now, out JoinFailure failure, string? nickname = null)
    {
        failure = JoinFailure.Banned;
        if (bans.Current().Contains(player)) return null;
        failure = JoinFailure.UnknownNode;
        if (!nodes.TryGetValue(selected, out var node)) return null;
        var status = Status(node.Node, now);
        failure = JoinFailure.Unavailable;
        if (status is null || (instance is not null && status.Instance != instance)) return null;
        if (assignment is not null && !matchQueue.MayJoin(player, selected, status.Instance, assignment, now)) return null;
        failure = JoinFailure.Closed;
        if (!status.Accepting) return null;
        failure = JoinFailure.Full;
        if (status.Players >= status.Capacity) return null;
        failure = JoinFailure.None;
        var nonce = Convert.ToHexString(RandomNumberGenerator.GetBytes(16)).ToLowerInvariant();
        var message = FormattableString.Invariant(
            $"v3.{node.Node.Id}.{node.Node.Room}.{Contract.Protocol}.{Contract.Build}.{Contract.Resources}.{player}.{now + TicketLifetime}.{status.Instance}.{nonce}");
        if (nickname != null) message += "." + Convert.ToHexStringLower(Encoding.UTF8.GetBytes(nickname));
        return new(node.Node.Id, node.Node.Endpoint, node.Node.Region, message + "." + Sign(node.TicketKey, message));
    }

    public bool AuthenticateHeartbeat(Heartbeat state, string signature, long now)
    {
        if (!ValidId(state.Node) || !nodes.TryGetValue(state.Node, out var node) || !ValidStatus(state, now)) return false;
        var expected = Sign(node.HeartbeatKey, HeartbeatMessage(state));
        return CryptographicOperations.FixedTimeEquals(Encoding.ASCII.GetBytes(expected), Encoding.ASCII.GetBytes(signature));
    }

    public PolicyReply? RecordAuthenticated(Heartbeat state, long now)
    {
        if (!ValidStatus(state, now)) return null;
        lock (heartbeatLock)
        {
            if (heartbeats.TryGetValue(state.Node, out var prior) && state.Time <= prior.Time) return null;
            var currentBans = bans.Current();
            var receipts = departurePenalties is null
                ? state.Departures?.Select(value => value.Id).ToArray()
                : departurePenalties.Record(state.Departures, now);
            var warnings = departurePenalties?.Warnings(state.Presence, now);
            heartbeats[state.Node] = state;
            return new(state.Instance, state.Time, currentBans.Order(StringComparer.Ordinal).ToArray(),
                matchQueue.Claim(state.Node, QueueNodes(now), now, currentBans),
                receipts is { Length: > 0 } ? receipts : null, warnings is { Length: > 0 } ? warnings : null,
                departurePenalties is not null);
        }
    }

    private static FrozenSet<string> ReadBans(string file)
    {
        var policy = ReadFile<Policy>(file);
        if (policy.Ban is not { Length: <= 128 } || policy.Ban.Any(player => !ValidId(player)))
            throw new InvalidDataException("Invalid central ban policy");
        return policy.Ban.ToFrozenSet(StringComparer.Ordinal);
    }

    private static FrozenDictionary<string, long?> ReadMatchmakingRestrictions(string file)
    {
        var restrictions = ReadFile<Dictionary<string, long?>>(file);
        var latestExpiry = DateTimeOffset.MaxValue.ToUnixTimeSeconds();
        if (restrictions.Count > 128 || restrictions.Any(entry =>
            !ValidId(entry.Key) || entry.Value is <= 0 || entry.Value > latestExpiry))
            throw new InvalidDataException("Invalid matchmaking restriction policy");
        return restrictions.ToFrozenDictionary(StringComparer.Ordinal);
    }

    private Heartbeat? Status(Node node, long now) =>
        heartbeats.TryGetValue(node.Id, out var state) && ValidStatus(state, now) ? state : null;

    private static bool ValidStatus(Heartbeat state, long now) =>
        state.Time >= now - 8 && state.Time <= now + 2 &&
        state.Instance is { Length: 32 } && state.Instance.All(IsHex) &&
        state.Capacity > 0 && state.Capacity <= Contract.Capacity && state.Players >= 0 && state.Players <= state.Capacity &&
        Compatible(state.Api, state.Protocol, state.Build, state.Resources) &&
        (state.Mode == "mixed" || ModeCatalog.Find(state.Mode) is not null) &&
        ValidLobbies(state) && ValidLobbyCodes(state) && ValidQueueState(state) &&
        (state.Departures is null || state.Departures.Length <= DeparturePenalties.BatchLimit &&
            state.Departures.All(value => value is not null && DeparturePenalties.ValidEventId(value.Id)
                && ValidId(value.Player) && value.OccurredAt > 0) &&
            state.Departures.Select(value => value.Id).Distinct(StringComparer.Ordinal).Count() == state.Departures.Length);

    private static bool ValidQueueState(Heartbeat state) =>
        (state.Presence is null || (state.Presence.Length == state.Players &&
            state.Presence.All(entry => entry is not null && ValidId(entry.Player) &&
                (entry.Modes is null || entry.Modes.Length <= 8 &&
                    entry.Modes.Distinct(StringComparer.Ordinal).Count() == entry.Modes.Length &&
                    entry.Modes.All(key => ModeCatalog.Find(key) is { ClientSupport: true, SupportsQueue: true }))) &&
            state.Presence.Select(entry => entry.Player).Distinct(StringComparer.Ordinal).Count() == state.Presence.Length)) &&
        (state.Seat is null || (state.Presence is not null && state.Seat.Id is { Length: 32 } &&
            state.Seat.Id.All(IsHex) && state.Seat.State is "held" or "rejected" or "started"));

    private static bool ValidLobbyCodes(Heartbeat state) =>
        state.LobbyCodes is null || (state.LobbyCodes.Length <= state.Capacity &&
            state.LobbyCodes.All(entry => entry is not null && entry.Id > 0 && entry.Hash is { Length: 64 } && entry.Hash.All(IsHex)) &&
            state.LobbyCodes.Select(entry => entry.Id).Distinct().Count() == state.LobbyCodes.Length &&
            state.LobbyCodes.Select(entry => entry.Hash).Distinct().Count() == state.LobbyCodes.Length);

    private static bool ValidLobbies(Heartbeat state)
    {
        if (state.Lobbies is null) return true;
        return state.Lobbies.Length <= state.Capacity &&
            state.Lobbies.All(lobby => lobby is not null && lobby.Id > 0 && lobby.SettingsRevision > 0 &&
                !lobby.InviteOnly && lobby.Name is { Length: > 0 and <= 48 } && !lobby.Name.Any(char.IsControl) &&
                ModeCatalog.ValidLobby(lobby.Mode, lobby.Route, lobby.Capacity) &&
                lobby.Level is { Length: > 0 and <= 32 } &&
                lobby.Level.All(c => c is >= 'A' and <= 'Z' or >= '0' and <= '9' or '_') &&
                lobby.Players > 0 && lobby.Players <= lobby.Capacity && lobby.Capacity <= state.Capacity) &&
            state.Lobbies.Select(lobby => lobby.Id).Distinct().Count() == state.Lobbies.Length;
    }

    public static bool ValidId(string? value) => value is { Length: > 0 and <= 64 } &&
        value.All(c => c is >= 'a' and <= 'z' or >= '0' and <= '9' or '-');

    private static bool IsHex(char c) => c is >= '0' and <= '9' or >= 'a' and <= 'f';

    public static bool ValidSignature(string? value) => value is { Length: 64 } && value.All(IsHex);

    public static byte[] Key(string? value)
    {
        if (!ValidSignature(value)) throw new InvalidDataException("Invalid node key");
        return Convert.FromHexString(value!);
    }

    public static string Sign(byte[] key, string text) =>
        Convert.ToHexString(HMACSHA256.HashData(key, Encoding.ASCII.GetBytes(text))).ToLowerInvariant();

    public static string HeartbeatMessage(Heartbeat state)
    {
        var message = FormattableString.Invariant(
            $"heartbeat-v3.{state.Node}.{state.Players}.{state.Capacity}.{(state.Accepting ? 1 : 0)}.{state.Time}.{state.Instance}.{state.Api}.{state.Protocol}.{state.Build}.{state.Resources}.{state.Mode}");
        if (state.Lobbies is not null)
            message += "." + Convert.ToBase64String(JsonSerializer.SerializeToUtf8Bytes(state.Lobbies, JsonOptions));
        if (state.LobbyCodes is not null)
            message += ".codes." + Convert.ToBase64String(JsonSerializer.SerializeToUtf8Bytes(state.LobbyCodes, JsonOptions));
        if (state.Presence is not null)
        {
            message += ".queue." + (state.Hunter ? "1." : "0.") +
                Convert.ToBase64String(JsonSerializer.SerializeToUtf8Bytes(state.Presence, JsonOptions)) + "." +
                Convert.ToBase64String(JsonSerializer.SerializeToUtf8Bytes(state.Seat, JsonOptions));
        }
        if (state.Departures is not null)
            message += ".departures." + Convert.ToBase64String(JsonSerializer.SerializeToUtf8Bytes(state.Departures, JsonOptions));
        return message;
    }

    public static T ReadFile<T>(string path)
    {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        var length = stream.Length;
        if (length is <= 0 or > 65536) throw new InvalidDataException("Invalid configuration size");
        var bytes = new byte[(int)length];
        stream.ReadExactly(bytes);
        if (stream.ReadByte() != -1) throw new InvalidDataException("Configuration size changed during read");
        ReadOnlySpan<byte> json = bytes;
        if (json.StartsWith("\uFEFF"u8)) json = json[3..];
        return JsonSerializer.Deserialize<T>(json, JsonOptions) ?? throw new InvalidDataException("Missing configuration");
    }

    private static Compatibility ReadContract()
    {
        using var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("online-contract.json")!;
        return JsonSerializer.Deserialize<Compatibility>(stream, JsonOptions)!;
    }
}