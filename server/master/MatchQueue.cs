using System.Collections.Frozen;
using System.Text.Json.Serialization;

namespace VectorMaster;

internal sealed record QueueRequest(string? Invite, int Api, int Protocol, string? Build, string? Resources,
    string? Operation, string? Mode, string? Assignment);
internal sealed record QueuePresence(string Player, bool Eligible,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] string[]? Modes = null)
{
    public bool Supports(ModeDefinition mode) => Eligible &&
        (!mode.ClientSupport || Modes?.Contains(mode.Key, StringComparer.Ordinal) == true);
}
internal sealed record SeatReport(string Id, string State);
internal sealed record SeatClaim(string Id, string Instance, string Mode, string Level, string[] Players,
    long Expires, bool Start);
internal sealed record QueueNode(string Id, string Name, string Instance, int Players, int Capacity, bool Hunter,
    QueuePresence[] Presence, SeatReport? Seat);
internal sealed record QueueOffer(string Id, string Node, string Server, string Instance, string Mode, long Deadline,
    long Expires, int Players);
internal sealed record QueueReply(string State, string? Mode, Dictionary<string, int> Waiting, QueueOffer? Offer,
    bool Accepted, string? Error, long ServerNow,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] long? RestrictedUntil = null);

internal sealed class MatchQueue(AdmissionFile<FrozenDictionary<string, long?>>? restrictionFile,
    DeparturePenalties? departurePenalties = null, ILogger? logger = null)
{
    private const int SeatLifetime = 30;
    private const int OfferLifetime = 15;
    private const int SearchLifetime = 45;
    private const int QueueLimit = 128;
    private const int QuietRosterWait = 1;
    private const int SingleCandidateWait = 3;
    private const int MaximumRosterWait = 5;
    private readonly object gate = new();
    private readonly string[] maps = MatchmakingMaps();
    private readonly Dictionary<string, Search> searches = new(StringComparer.Ordinal);
    private readonly Dictionary<string, Reservation> reservations = new(StringComparer.Ordinal);
    private readonly Dictionary<string, (QueueOffer Offer, long Expires)> completed = new(StringComparer.Ordinal);
    private readonly Dictionary<string, long> nodeCooldowns = new(StringComparer.Ordinal);
    private ulong nextPosition;

    private enum Stage { Reserving, Offer, Joining }
    private enum ReservationReason { Full, Quiet, SingleCandidate, Fallback }
    private sealed record QuietRoster(ulong[] Positions, long Since);
    private readonly record struct Restrictions(FrozenDictionary<string, long?> Manual,
        FrozenDictionary<string, long?> Automatic)
    {
        public bool Active(string player, long now, out long? until)
        {
            var manual = Manual.TryGetValue(player, out var manualEnd) && (manualEnd is null || manualEnd > now);
            var automatic = Automatic.TryGetValue(player, out var automaticEnd) && automaticEnd > now;
            until = manual && manualEnd is null ? null : Math.Max(manual ? manualEnd!.Value : 0, automatic ? automaticEnd!.Value : 0);
            return manual || automatic;
        }
    }
    private sealed class Search(string player, string mode, ulong position, long expires)
    {
        public string Player { get; } = player;
        public string Mode { get; } = mode;
        public ulong Position { get; } = position;
        public long? FirstViableAt { get; set; }
        public QuietRoster? QuietRoster { get; set; }
        public long Expires { get; set; } = expires;
        public Reservation? Reservation { get; set; }
    }
    private sealed class Reservation(QueueNode node, string mode, Search[] roster, long expires, string level)
    {
        public string Id { get; } = Guid.NewGuid().ToString("N");
        public string Node { get; } = node.Id;
        public string Server { get; } = node.Name;
        public string Instance { get; } = node.Instance;
        public string Mode { get; } = mode;
        public Search[] Roster { get; } = roster;
        public long Expires { get; } = expires;
        public long Deadline { get; set; }
        public Stage Stage { get; set; } = Stage.Reserving;
        public HashSet<string> Accepted { get; } = new(StringComparer.Ordinal);
        public QueueOffer Offer() => new(Id, Node, Server, Instance, Mode, Deadline, Expires, Roster.Length);
        public SeatClaim Claim() => new(Id, Instance, Mode, level,
            Roster.Select(entry => entry.Player).ToArray(), Expires, Stage == Stage.Joining);
    }

    internal static string[] AllowedMaps()
    {
        string? configured = Environment.GetEnvironmentVariable("VECTOR_DEBUG_LEVELS");
        if (!string.IsNullOrEmpty(configured))
        {
            string[] pool = configured.Split(',');
            foreach (string candidate in pool)
                if (!System.Text.RegularExpressions.Regex.IsMatch(candidate, @"\A(?:DOWNTOWN|CONSTRUCTION|TECHPARK)_(?:STORY_(?:0[1-9]|1[01])|BONUS_0[1-9])\z"))
                    throw new InvalidOperationException("Invalid personal debug map pool.");
            if (pool.Distinct(StringComparer.Ordinal).Count() != pool.Length)
                throw new InvalidOperationException("Duplicate map in the personal debug pool.");
            return pool;
        }
        return Enumerable.Range(0, 60).Select(index =>
        {
            var location = (index / 20) switch { 0 => "DOWNTOWN", 1 => "CONSTRUCTION", _ => "TECHPARK" };
            var track = index % 20;
            return track < 11 ? $"{location}_STORY_{track + 1:00}" : $"{location}_BONUS_{track - 10:00}";
        }).ToArray();
    }

    internal static string[] MatchmakingMaps() => AllowedMaps()
        .Where(level => level.StartsWith("DOWNTOWN_", StringComparison.Ordinal) ||
                        level.StartsWith("CONSTRUCTION_", StringComparison.Ordinal))
        .ToArray();

    public QueueReply Operate(string player, QueueRequest request, QueueNode[] nodes, long now,
        IReadOnlySet<string>? banned = null)
    {
        lock (gate)
        {
            var eligible = Eligible(nodes);
            Refresh(nodes, eligible, now);
            var restrictions = RefreshRestrictions(now);
            searches.TryGetValue(player, out var search);
            if (search is not null) search.Expires = now + SearchLifetime;
            var joining = search?.Reservation?.Stage == Stage.Joining;
            var entering = request.Operation == "enqueue" || request.Operation == "accept" && !joining;
            if (entering && (restrictions is null || maps.Length == 0))
                return View(player, "matchmaking_policy_unavailable", now);
            var checkingStatus = request.Operation == "status" && !joining && !completed.ContainsKey(player);
            if (restrictions is { } policy && (entering || checkingStatus) && policy.Active(player, now, out var until))
                return View(player, "matchmaking_restricted", now) with { RestrictedUntil = until };
            string? error = request.Operation switch
            {
                "status" => null,
                "enqueue" => Enqueue(player, request.Mode, nodes, eligible, now),
                "cancel" => Cancel(search, request.Assignment, now),
                "accept" => Accept(search, request.Assignment),
                "decline" => Decline(search, request.Assignment, now),
                _ => "invalid_queue_operation",
            };
            if (restrictions is { } current) Schedule(nodes, eligible, current, banned, now);
            return View(player, error, now);
        }
    }

    public SeatClaim? Claim(string node, QueueNode[] nodes, long now, IReadOnlySet<string>? banned = null)
    {
        lock (gate)
        {
            var eligible = Eligible(nodes);
            Refresh(nodes, eligible, now);
            if (RefreshRestrictions(now) is { } restrictions) Schedule(nodes, eligible, restrictions, banned, now);
            return reservations.TryGetValue(node, out var reservation) ? reservation.Claim() : null;
        }
    }

    public bool MayJoin(string player, string node, string instance, string assignment, long now)
    {
        lock (gate)
        {
            return reservations.TryGetValue(node, out var value) && value.Id == assignment &&
                value.Instance == instance && value.Stage == Stage.Joining && now < value.Expires &&
                value.Accepted.Contains(player);
        }
    }

    private static ILookup<string, QueuePresence> Eligible(IEnumerable<QueueNode> nodes) => nodes
        .SelectMany(node => node.Presence).Where(entry => entry.Eligible)
        .ToLookup(entry => entry.Player, StringComparer.Ordinal);

    private static bool EligibleFor(ILookup<string, QueuePresence> eligible, Search search) =>
        ModeCatalog.Find(search.Mode) is { } mode && eligible[search.Player].Any(entry => entry.Supports(mode));

    private Restrictions? RefreshRestrictions(long now)
    {
        var empty = FrozenDictionary<string, long?>.Empty;
        var manual = restrictionFile is null ? empty : restrictionFile.CurrentOrNull();
        var automatic = departurePenalties is null ? empty : departurePenalties.Current();
        if (manual is null || automatic is null) return null;
        var restrictions = new Restrictions(manual, automatic);
        if (manual.Count == 0 && automatic.Count == 0) return restrictions;
        foreach (var search in searches.Values.ToArray())
        {
            if (!restrictions.Active(search.Player, now, out _) || search.Reservation?.Stage == Stage.Joining)
                continue;
            if (search.Reservation is { } reservation) Release(reservation, now, preserveWaiting: true);
            searches.Remove(search.Player);
        }
        return restrictions;
    }

    private string? Enqueue(string player, string? mode, QueueNode[] nodes, ILookup<string, QueuePresence> eligible, long now)
    {
        if (ModeCatalog.Find(mode) is not { SupportsQueue: true } definition) return "invalid_queue_mode";
        if (searches.TryGetValue(player, out var previous) && previous.Reservation is not null)
            return "already_assigned";
        if (completed.TryGetValue(player, out var result) && !nodes.Any(node =>
            node.Id == result.Offer.Node && node.Instance == result.Offer.Instance &&
            node.Presence.Any(entry => entry.Player == player && entry.Eligible))) return "already_assigned";
        if (!eligible.Contains(player)) return "queue_requires_free_session";
        if (!eligible[player].Any(entry => entry.Supports(definition))) return "mode_requires_support";
        if (previous is not null && previous.Mode == definition.Key) return null;
        if (previous is null && searches.Count >= QueueLimit) return "queue_full";
        completed.Remove(player);
        searches[player] = new(player, definition.Key, ++nextPosition, now + SearchLifetime);
        return null;
    }

    private string? Cancel(Search? search, string? assignment, long now)
    {
        if (search is null) return null;
        if (search.Reservation is { } reservation)
        {
            if (assignment is not null && assignment != reservation.Id) return "stale_assignment";
            if (reservation.Stage == Stage.Joining) return "assignment_committed";
            Release(reservation, now, search.Player);
        }
        else if (assignment is not null) return "stale_assignment";
        searches.Remove(search.Player);
        return null;
    }

    private static string? Accept(Search? search, string? assignment)
    {
        if (search?.Reservation is not { } reservation || reservation.Id != assignment ||
            reservation.Stage == Stage.Reserving) return "stale_assignment";
        if (reservation.Accepted.Add(search.Player) && reservation.Accepted.Count == reservation.Roster.Length)
            reservation.Stage = Stage.Joining;
        return null;
    }

    private string? Decline(Search? search, string? assignment, long now)
    {
        if (search?.Reservation is not { } reservation || assignment != reservation.Id) return "stale_assignment";
        return Cancel(search, assignment, now);
    }

    private void Refresh(QueueNode[] nodes, ILookup<string, QueuePresence> eligible, long now)
    {
        foreach (var entry in completed.Where(entry => entry.Value.Expires <= now).ToArray()) completed.Remove(entry.Key);
        foreach (var entry in nodeCooldowns.Where(entry => entry.Value <= now).ToArray()) nodeCooldowns.Remove(entry.Key);
        foreach (var reservation in reservations.Values.ToArray())
        {
            var node = nodes.FirstOrDefault(value => value.Id == reservation.Node && value.Instance == reservation.Instance);
            if (node is null || now >= reservation.Expires || reservation.Stage == Stage.Offer && now >= reservation.Deadline)
            {
                Release(reservation, now);
                continue;
            }
            var report = node.Seat;
            if (report?.Id == reservation.Id && report.State == "started" && reservation.Stage == Stage.Joining)
            {
                reservations.Remove(reservation.Node);
                foreach (var search in reservation.Roster)
                {
                    searches.Remove(search.Player);
                    completed[search.Player] = (reservation.Offer(), now + OfferLifetime);
                }
                continue;
            }
            if (report?.Id == reservation.Id && report.State == "rejected")
            {
                nodeCooldowns[reservation.Node] = now + 3;
                foreach (var search in reservation.Roster) { search.FirstViableAt = null; search.QuietRoster = null; }
                Release(reservation, now);
                continue;
            }
            if (reservation.Stage != Stage.Joining &&
                reservation.Roster.Any(search => search.Expires <= now || !EligibleFor(eligible, search)))
            {
                Release(reservation, now);
                continue;
            }
            if (reservation.Stage != Stage.Reserving) continue;
            if (now + OfferLifetime >= reservation.Expires)
            {
                nodeCooldowns[reservation.Node] = now + 3;
                Release(reservation, now);
            }
            else if (report?.Id == reservation.Id && report.State == "held")
            {
                reservation.Deadline = now + OfferLifetime;
                reservation.Stage = Stage.Offer;
            }
        }
        foreach (var search in searches.Values.ToArray())
            if (search.Reservation is null && (search.Expires <= now || !EligibleFor(eligible, search)))
                searches.Remove(search.Player);
    }

    private void Release(Reservation reservation, long now, string? leaving = null, bool preserveWaiting = false)
    {
        reservations.Remove(reservation.Node);
        foreach (var search in reservation.Roster)
        {
            search.Reservation = null;
            if (search.Player == leaving || search.Expires <= now ||
                !preserveWaiting && reservation.Stage != Stage.Reserving && !reservation.Accepted.Contains(search.Player))
                searches.Remove(search.Player);
        }
    }

    private void Schedule(QueueNode[] nodes, ILookup<string, QueuePresence> eligible, Restrictions restrictions,
        IReadOnlySet<string>? banned, long now)
    {
        var available = nodes.Where(node => !reservations.ContainsKey(node.Id) && !nodeCooldowns.ContainsKey(node.Id)
            && node.Seat?.State != "held").ToList();
        var waiting = searches.Values.Where(search => search.Reservation is null && banned?.Contains(search.Player) != true)
            .OrderBy(search => search.Position)
            .GroupBy(search => search.Mode).Select(group => group.ToList()).ToList();
        var quietLeads = new HashSet<Search>();
        foreach (var queue in waiting)
        {
            var mode = ModeCatalog.Find(queue[0].Mode)!;
            while (queue.Count >= mode.MinimumSeriesPlayers && available.Count != 0)
            {
                var candidates = available.Where(node => !mode.HunterGeometry || node.Hunter)
                    .Select(node => (Node: node, Roster: Fit(node, queue, mode)))
                    .Where(candidate => candidate.Roster.Length >= mode.MinimumSeriesPlayers)
                    .OrderByDescending(candidate => candidate.Roster.Length)
                    .ThenByDescending(candidate => candidate.Roster.Count(search => candidate.Node.Presence.Any(p => p.Player == search.Player)))
                    .ThenBy(candidate => candidate.Node.Id, StringComparer.Ordinal).ToArray();
                if (candidates.Length == 0) break;
                foreach (var candidate in candidates)
                    foreach (var search in candidate.Roster)
                        search.FirstViableAt ??= now;

                var choice = candidates[0];
                var poolSize = EligiblePoolSize(choice.Node, choice.Roster, mode, eligible, restrictions, banned, now);
                var reason = ReadyToReserve(choice.Roster, mode, poolSize, now);
                if (reason is null)
                {
                    if (choice.Roster[0].QuietRoster is not null) quietLeads.Add(choice.Roster[0]);
                    choice = candidates.FirstOrDefault(candidate => now - candidate.Roster[0].FirstViableAt >= MaximumRosterWait);
                    if (choice.Node is null) break;
                    poolSize = EligiblePoolSize(choice.Node, choice.Roster, mode, eligible, restrictions, banned, now);
                    reason = ReservationReason.Fallback;
                }

                var reservation = new Reservation(choice.Node, mode.Key, choice.Roster, now + SeatLifetime,
                    maps[Random.Shared.Next(maps.Length)]);
                reservations.Add(choice.Node.Id, reservation);
                foreach (var search in choice.Roster) search.Reservation = reservation;
                var lead = choice.Roster[0];
                logger?.LogInformation(
                    "Queue reserved mode={Mode} roster={RosterSize} pool={PoolSize} reason={Reason} first_viable={FirstViable} quiet_since={QuietSince} reserved={Reserved}",
                    mode.Key, choice.Roster.Length, poolSize, reason, lead.FirstViableAt,
                    reason == ReservationReason.Quiet ? lead.QuietRoster?.Since : null, now);
                lead.QuietRoster = null;
                queue.RemoveAll(search => choice.Roster.Contains(search));
                available.Remove(choice.Node);
            }
        }
        foreach (var search in searches.Values)
            if (!quietLeads.Contains(search)) search.QuietRoster = null;
    }

    private static ReservationReason? ReadyToReserve(Search[] roster, ModeDefinition mode, int poolSize, long now)
    {
        if (roster.Length == mode.MaximumSeriesPlayers) return ReservationReason.Full;
        var lead = roster[0];
        if (now - lead.FirstViableAt >= MaximumRosterWait) return ReservationReason.Fallback;
        if (poolSize > roster.Length)
        {
            lead.QuietRoster = null;
            if (poolSize == roster.Length + 1 && now - lead.FirstViableAt >= SingleCandidateWait)
                return ReservationReason.SingleCandidate;
            return null;
        }
        var positions = roster.Select(search => search.Position).ToArray();
        if (lead.QuietRoster is not { } quiet || !quiet.Positions.SequenceEqual(positions))
            lead.QuietRoster = new(positions, now);
        return now - lead.QuietRoster.Since >= QuietRosterWait ? ReservationReason.Quiet : null;
    }

    private int EligiblePoolSize(QueueNode node, Search[] roster, ModeDefinition mode,
        ILookup<string, QueuePresence> eligible, Restrictions restrictions, IReadOnlySet<string>? banned, long now)
    {
        var residents = node.Presence.ToDictionary(entry => entry.Player, StringComparer.Ordinal);
        var remainingSeats = node.Capacity - node.Players - roster.Count(search => !residents.ContainsKey(search.Player));
        var size = roster.Length;
        foreach (var identity in eligible)
        {
            var player = identity.Key;
            if (roster.Any(search => search.Player == player) || completed.ContainsKey(player) ||
                banned?.Contains(player) == true || restrictions.Active(player, now, out _)) continue;
            if (searches.TryGetValue(player, out var search) &&
                (search.Mode != mode.Key || search.Reservation is not null)) continue;
            if (residents.TryGetValue(player, out var resident))
            {
                if (!resident.Supports(mode)) continue;
            }
            else
            {
                if (remainingSeats <= 0 || !identity.Any(entry => entry.Supports(mode))) continue;
                --remainingSeats;
            }
            ++size;
        }
        return size;
    }

    private static Search[] Fit(QueueNode node, List<Search> queue, ModeDefinition mode)
    {
        var roster = new List<Search>(node.Capacity);
        var slots = node.Capacity - node.Players;
        foreach (var search in queue)
        {
            if (roster.Count >= mode.MaximumSeriesPlayers) break;
            var present = node.Presence.FirstOrDefault(value => value.Player == search.Player);
            if (present is not null)
            {
                if (!present.Supports(mode)) continue;
            }
            else
            {
                if (slots <= 0) continue;
                --slots;
            }
            roster.Add(search);
        }
        return roster.ToArray();
    }

    private QueueReply View(string player, string? error, long now)
    {
        var counts = ModeCatalog.QueueModes.ToDictionary(mode => mode.Key, mode => searches.Values.Count(entry =>
            (entry.Reservation is null || entry.Reservation.Stage == Stage.Reserving) && entry.Mode == mode.Key), StringComparer.Ordinal);
        if (completed.TryGetValue(player, out var result)) return new("started", result.Offer.Mode, counts, result.Offer, true, error, now);
        if (!searches.TryGetValue(player, out var search)) return new("idle", null, counts, null, false, error, now);
        if (search.Reservation is not { } reservation || reservation.Stage == Stage.Reserving)
            return new("searching", search.Mode, counts, null, false, error, now);
        return new(reservation.Stage == Stage.Offer ? "offer" : "joining", search.Mode, counts,
            reservation.Offer(), reservation.Accepted.Contains(player), error, now);
    }
}