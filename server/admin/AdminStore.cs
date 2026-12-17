using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using VectorMaster;

namespace VectorAdmin;

public sealed record NodeStatus(string Node, string Instance, long Time, bool Accepting, int Players,
    int Capacity, string Mode, int Api, int Protocol, string Build, string Resources, double TickP95Ms, double TickP99Ms,
    double LateP99Ms, double MaxTickMs);
public sealed record OnlinePlayer(string Id, uint Session, string Name, string Level, bool Menu);
public sealed record MatchPlayer(string Nickname, string State, double Elapsed, int Passed);
public sealed record ActiveMatch(string Id, string Mode, string Phase, string Level, string Outcome, string Error,
    Dictionary<string, MatchPlayer> Players);
public sealed record NodeDetails(int Schema, string Node, string Instance, long Time, bool Running, bool PolicyOk,
    string[] LocalBans, string[] CentralBans, OnlinePlayer[] Roster, ActiveMatch? Match, string? StartLevel,
    int? MinimumPlayers, string DisconnectId, string DisconnectResult, ActiveMatch[]? Matches = null);
public sealed record DisconnectRequest(string Id, string Instance, string Player, uint Session, long Expires);
public sealed record LocalPolicy(bool Accepting, string[] Bans, string[] LegacyKicks, DisconnectRequest? Disconnect);
public sealed record Invitation(string Player, int Count, string Revision);
public sealed record AuditEvent(DateTimeOffset Time, string Id, string Action, string Target, string Reason, string State);
public sealed record NodeView(string Id, NodeStatus? Status, NodeDetails? Details, LocalPolicy? Policy, string? Problem,
    long ObservedAt)
{
    public bool Fresh => Status is not null && IsCurrent(Status.Time);
    private bool CurrentDetails => Fresh && Details is not null && IsCurrent(Details.Time) && Details.Instance == Status!.Instance;
    public bool Stopped => CurrentDetails && Details is { Running: false };
    public bool LiveDetails => CurrentDetails && Details is { Running: true };
    public bool Online => Fresh && !Stopped;
    public bool PolicyError => LiveDetails && Details is { PolicyOk: false };
    public bool DisconnectPending => DisconnectState == "awaiting server confirmation";

    public string DisconnectState => Policy?.Disconnect is not { } request ? "" :
        LiveDetails && Details!.DisconnectId == request.Id ? Details.DisconnectResult :
        Fresh && Status!.Instance != request.Instance ? "previous server instance" :
        request.Expires <= ObservedAt ? "expired without confirmation" :
        "awaiting server confirmation";

    private bool IsCurrent(long time) => time <= ObservedAt + 2 && time >= ObservedAt - 8;
}

public sealed record Dashboard(NodeView[] Nodes, string[]? GlobalBans, Invitation[]? Invitations,
    AuditEvent[] Audit, string[] Problems);

internal sealed class AdminStore : IDisposable
{
    private const int MasterFileLimit = 65536;
    private const int NodeFileLimit = 16384;
    private const int ServerCapacity = 50;
    private const int BanLimit = 128;
    private readonly object gate = new();
    private readonly FileStream writerLock;
    private readonly AdminAudit audit;

    internal AdminSettings Settings { get; }

    internal AdminStore(AdminSettings settings)
    {
        Settings = settings;
        var stateLimits = new Dictionary<string, int>(OperatingSystem.IsWindows()
            ? StringComparer.OrdinalIgnoreCase : StringComparer.Ordinal)
        {
            [settings.InviteFile] = MasterFileLimit,
            [settings.PolicyFile] = MasterFileLimit
        };
        foreach (var node in settings.Nodes) stateLimits.Add(node.AdminFile, NodeFileLimit);
        audit = new AdminAudit(settings, stateLimits);
        writerLock = new FileStream(settings.AuditFile + ".lock", FileMode.OpenOrCreate, FileAccess.Write, FileShare.None);
    }

    internal void RecoverPending() => audit.Recover();

    internal Dashboard GetDashboard()
    {
        var problems = new List<string>();
        var bans = ReadSection("Central policy", problems, () =>
            GetList(AdminFiles.Read(Settings.PolicyFile, MasterFileLimit), "ban", required: true));
        var invitations = ReadSection("Invitations", problems, () =>
            GetInvitations(AdminFiles.Read(Settings.InviteFile, MasterFileLimit))
                .GroupBy(entry => entry.Value).OrderBy(group => group.Key, StringComparer.Ordinal)
                .Select(group => new Invitation(group.Key, group.Count(), InviteRevision(group))).ToArray());
        var history = ReadSection("Action history", problems, () => audit.ReadHistory(problems)) ?? [];
        if (File.Exists(Settings.PendingAuditFile))
            problems.Add("An administrative action is awaiting audit reconciliation.");
        var observedAt = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        return new(Settings.Nodes.Select(node => ReadNode(node, observedAt)).ToArray(),
            bans, invitations, history, problems.ToArray());
    }

    internal string? Apply(string action, string? nodeId, string? player, string reason, string? instance, uint session,
        string? revision)
    {
        reason = reason.Trim();
        if (reason.Length is < 1 or > 160 || reason.Any(char.IsControl))
            throw new AdminConflict("Enter a reason of 1 to 160 characters.");
        lock (gate)
        {
            RecoverPending();
            if (action is "issue-invite" or "rotate-invite" or "revoke-invite")
                return ChangeInvitation(action, RequirePlayer(player), reason, revision);
            if (action is "global-ban" or "global-unban")
            {
                var id = RequirePlayer(player);
                var policy = AdminFiles.Read(Settings.PolicyFile, MasterFileLimit, out var before);
                ChangeList(policy, "ban", id, action == "global-ban", required: true);
                Save(action, id, reason, Settings.PolicyFile, before, policy);
                return null;
            }

            var node = Settings.Nodes.SingleOrDefault(node => node.Id == nodeId)
                ?? throw new AdminConflict("Select a configured node.");
            var document = AdminFiles.Read(node.AdminFile, NodeFileLimit, out var localRevision);
            var local = ReadLocalPolicy(document);
            string? operationId = null;
            switch (action)
            {
                case "open":
                case "close":
                    var accepting = action == "open";
                    if (local.Accepting == accepting) throw new AdminConflict("That admission setting is already saved.");
                    document["accepting"] = accepting;
                    break;
                case "local-ban":
                case "local-unban":
                    ChangeList(document, "ban", RequirePlayer(player), action == "local-ban");
                    break;
                case "clear-kick":
                    ChangeList(document, "kick", RequirePlayer(player), add: false);
                    break;
                case "disconnect":
                    if ((revision ?? "") != (local.Disconnect?.Id ?? ""))
                        throw new AdminConflict("The last disconnect changed. Refresh the node before retrying.");
                    operationId = QueueDisconnect(node, document, RequirePlayer(player), instance, session);
                    break;
                default:
                    throw new AdminConflict("Unknown administrative action.");
            }
            var target = player is null ? node.Id : $"{node.Id}/{player}";
            Save(action, target, reason, node.AdminFile, localRevision, document, operationId);
            return null;
        }
    }

    private string QueueDisconnect(AdminNode node, JsonObject document, string player, string? instance, uint session)
    {
        var view = ReadNode(node, DateTimeOffset.UtcNow.ToUnixTimeSeconds());
        if (!view.LiveDetails || view.Details!.Instance != instance ||
            !view.Details.Roster.Any(p => p.Id == player && p.Session == session))
            throw new AdminConflict("That session is no longer current. Refresh the node and select the player again.");
        if (!view.Details.PolicyOk)
            throw new AdminConflict("The node rejected its moderation policy and cannot confirm a disconnect yet.");
        if (view.DisconnectPending)
            throw new AdminConflict("A disconnect is still pending on this node.");
        var request = new DisconnectRequest(Guid.NewGuid().ToString("N"), view.Details.Instance, player, session,
            DateTimeOffset.UtcNow.AddSeconds(30).ToUnixTimeSeconds());
        document["disconnect"] = JsonSerializer.SerializeToNode(request, AdminFiles.JsonOptions);
        return request.Id;
    }

    private string? ChangeInvitation(string action, string player, string reason, string? revision)
    {
        var doc = AdminFiles.Read(Settings.InviteFile, MasterFileLimit, out var before);
        var existing = GetInvitations(doc).Where(entry => entry.Value == player).ToArray();
        if (action == "issue-invite" && existing.Length != 0)
            throw new AdminConflict("This player already has an invitation. Use Rotate to replace it.");
        if (action != "issue-invite" && existing.Length == 0)
            throw new AdminConflict("This player has no active invitation.");
        if (action != "issue-invite" && revision != InviteRevision(existing))
            throw new AdminConflict("The invitations changed. Review the current entry before trying again.");
        foreach (var entry in existing) doc.Remove(entry.Key);

        string? secret = null;
        if (action != "revoke-invite")
        {
            secret = Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(32));
            doc.Add(Convert.ToHexStringLower(Hash(secret)), JsonValue.Create(player));
        }
        Save(action, player, reason, Settings.InviteFile, before, doc);
        return secret;
    }

    private void Save(string action, string target, string reason, string file, string before, JsonObject document,
        string? operationId = null)
    {
        var entry = new AuditEvent(DateTimeOffset.UtcNow, operationId ?? Guid.NewGuid().ToString("N"), action, target, reason, "requested");
        audit.Save(entry, file, before, JsonSerializer.SerializeToUtf8Bytes(document, AdminFiles.JsonOptions));
    }

    private static bool ValidMatch(ActiveMatch? match) =>
        match is { Id: not null, Mode: not null, Phase: not null, Players.Count: <= 8 } &&
        match.Players.Values.All(player => player is not null);

    private static NodeView ReadNode(AdminNode node, long observedAt)
    {
        var problems = new List<string>();
        var status = ReadSection("Node status", problems, () =>
        {
            var value = ReadRecord<NodeStatus>(node.StatusFile, MasterFileLimit);
            if (value.Node != node.Id || !AdminFiles.IsHex(value.Instance, 32) ||
                value.Capacity is < 1 or > ServerCapacity || value.Players < 0 || value.Players > value.Capacity ||
                (value.Mode != "mixed" && ModeCatalog.Find(value.Mode) is null) ||
                value.Time is < 1 or > 253402300799L || !AdminFiles.IsHex(value.Build, 64) || !AdminFiles.IsHex(value.Resources, 64))
                throw new InvalidDataException("Invalid node status.");
            return value;
        });
        var details = node.DetailFile is null ? null : ReadSection("Private status", problems, () =>
        {
            var value = ReadRecord<NodeDetails>(node.DetailFile, MasterFileLimit);
            if (value.Schema != 1 || value.Node != node.Id || !AdminFiles.IsHex(value.Instance, 32) ||
                value.Roster is not { Length: <= ServerCapacity } || value.LocalBans is null || value.CentralBans is null ||
                value.Roster.Any(player => player is null || !AdminFiles.ValidId(player.Id) || player.Session == 0 ||
                    player.Name is null || player.Level is null) ||
                (value.Match is { } match && !ValidMatch(match)) ||
                (value.Matches is { } matches && (matches.Length > ServerCapacity || matches.Any(item => !ValidMatch(item)))) ||
                value.DisconnectId is null || value.DisconnectResult is null)
                throw new InvalidDataException("Invalid private node status.");
            return value;
        });
        var policy = ReadSection("Local policy", problems, () => ReadLocalPolicy(AdminFiles.Read(node.AdminFile, NodeFileLimit)));
        return new(node.Id, status, details, policy, problems.Count == 0 ? null : string.Join(" ", problems), observedAt);
    }

    private static T ReadRecord<T>(string path, int limit) where T : class =>
        AdminFiles.Read(path, limit).Deserialize<T>(AdminFiles.JsonOptions) ?? throw new JsonException();

    private static LocalPolicy ReadLocalPolicy(JsonObject doc)
    {
        var accepting = doc["accepting"]?.GetValue<bool>() ?? throw new InvalidDataException("Missing admission setting.");
        return new(accepting, GetList(doc, "ban"), GetList(doc, "kick"),
            doc["disconnect"]?.Deserialize<DisconnectRequest>(AdminFiles.JsonOptions));
    }

    private static string[] GetList(JsonObject doc, string field, bool required = false)
    {
        if (!doc.ContainsKey(field) && !required) return [];
        if (doc[field] is not JsonArray { Count: <= BanLimit } array)
            throw new InvalidDataException("Invalid moderation list.");
        return array.Select(entry => entry?.GetValue<string>() is { } value && AdminFiles.ValidId(value)
            ? value : throw new InvalidDataException("Invalid player in moderation list.")).ToArray();
    }

    private static void ChangeList(JsonObject document, string field, string id, bool add, bool required = false)
    {
        var entries = GetList(document, field, required).ToHashSet(StringComparer.Ordinal);
        if (add ? !entries.Add(id) : !entries.Remove(id)) throw new AdminConflict("That setting is already in effect in the saved list.");
        if (entries.Count > BanLimit) throw new AdminConflict("The moderation list is full.");
        document[field] = JsonSerializer.SerializeToNode(entries.Order(StringComparer.Ordinal), AdminFiles.JsonOptions);
    }

    private static Dictionary<string, string> GetInvitations(JsonObject document)
    {
        var entries = document.Deserialize<Dictionary<string, string>>(AdminFiles.JsonOptions) ?? throw new JsonException();
        if (entries.Any(entry => !AdminFiles.IsHex(entry.Key, 64) || !AdminFiles.ValidId(entry.Value)))
            throw new InvalidDataException("Invalid invitation state.");
        return entries;
    }

    private static string InviteRevision(IEnumerable<KeyValuePair<string, string>> entries) =>
        Convert.ToHexStringLower(Hash(string.Concat(entries.Select(entry => entry.Key).Order(StringComparer.Ordinal))));

    private static T? ReadSection<T>(string name, List<string> problems, Func<T> read) where T : class
    {
        try { return read(); }
        catch (Exception error) when (IsStateError(error))
        {
            problems.Add($"{name} unavailable.");
            return null;
        }
    }

    internal static bool IsStateError(Exception error) => error is IOException or UnauthorizedAccessException or
        JsonException or InvalidOperationException or InvalidDataException or DecoderFallbackException or FormatException;

    private static string RequirePlayer(string? player) => AdminFiles.ValidId(player) ? player! :
        throw new AdminConflict("Enter a player ID of 1 to 64 lowercase letters, digits or hyphens.");

    private static byte[] Hash(string value) => SHA256.HashData(Encoding.UTF8.GetBytes(value));

    public void Dispose() => writerLock.Dispose();
}