using System.Collections.Frozen;
using System.Text.Json;
using VectorMaster;

internal static class MatchQueueChecks
{
    private static readonly QueuePresence A = new("player-a", true);
    private static readonly QueuePresence B = new("player-b", true);
    private static readonly QueuePresence C = new("player-c", true);

    private static readonly QueuePresence D = new("player-d", true);

    public static void Run(string folder)
    {
        var duel = new MatchQueue(null);
        QueueNode[] nodes = [Node("local", A, B, C)];
        Expect(duel.Operate(A.Player, Request("enqueue", "team"), nodes, 100).Error is not null,
            "Team must only be available in custom lobbies");
        foreach (var member in new[] { A, B, C }) Enqueue(duel, nodes, member, 100, "versus");
        Expect(Claim(duel, nodes, 100, A, B).Mode == "versus", "Versus requires exactly two players");
        QuietStartsAtViability();
        RecentArrivalCanJoin();
        LargerPoolWaitsWithChurnBound();
        CountsOnlyReachableAvailablePlayers();
        FullRosterReservesImmediately();
        UsesFreshAcceptingNodes(folder);
        PreservesSeatAndOfferLifecycle();
        ReservationsUseOnlyMatchmakingMaps();
        ConfiguredMapPoolMatchesSelectionAndRejectsInvalidEntries();
    }

    private static void ConfiguredMapPoolMatchesSelectionAndRejectsInvalidEntries()
    {
        var previous = Environment.GetEnvironmentVariable("VECTOR_DEBUG_LEVELS");
        try
        {
            Environment.SetEnvironmentVariable("VECTOR_DEBUG_LEVELS", null);
            var all = MatchQueue.AllowedMaps();
            Expect(all.Length == 60 && all.Distinct().Count() == 60 && all.Contains("TECHPARK_BONUS_09"),
                "The default public catalog must contain exactly sixty maps.");
            Environment.SetEnvironmentVariable("VECTOR_DEBUG_LEVELS", "DOWNTOWN_STORY_04,CONSTRUCTION_STORY_05");
            Expect(MatchQueue.AllowedMaps().SequenceEqual(new[] { "DOWNTOWN_STORY_04", "CONSTRUCTION_STORY_05" }),
                "Published map selection must preserve the configured pool.");
            foreach (var invalid in new[] { "DOWNTOWN_STORY_04,DOWNTOWN_STORY_04", "TECHPARK_STORY_12", "DOWNTOWN_STORY_04," })
            {
                Environment.SetEnvironmentVariable("VECTOR_DEBUG_LEVELS", invalid);
                var rejected = false;
                try { MatchQueue.AllowedMaps(); }
                catch (InvalidOperationException) { rejected = true; }
                Expect(rejected, "Malformed configured maps must not become the full catalog.");
            }
        }
        finally { Environment.SetEnvironmentVariable("VECTOR_DEBUG_LEVELS", previous); }
    }

    private static void ReservationsUseOnlyMatchmakingMaps()
    {
        var previous = Environment.GetEnvironmentVariable("VECTOR_DEBUG_LEVELS");
        try
        {
            Environment.SetEnvironmentVariable("VECTOR_DEBUG_LEVELS", null);
            var expected = MatchQueue.AllowedMaps().Where(level => !level.StartsWith("TECHPARK_")).ToArray();
            Expect(expected.Length == 40 && MatchQueue.MatchmakingMaps().SequenceEqual(expected),
                "Matchmaking must include all story and bonus maps from the first two chapters.");
            QueueNode[] nodes = [Node("local", A, B, C)];
            const string excluded = "TECHPARK_STORY_11,TECHPARK_BONUS_09";
            Environment.SetEnvironmentVariable("VECTOR_DEBUG_LEVELS", excluded);
            Expect(new MatchQueue(null).Operate(A.Player, Request("enqueue", "hunter"), nodes, 100).Error is not null,
                "A custom-only map pool must not accept matchmaking searches.");
            foreach (var level in expected)
            {
                Environment.SetEnvironmentVariable("VECTOR_DEBUG_LEVELS", excluded + "," + level);
                var queue = new MatchQueue(null);
                Enqueue(queue, nodes, A, 100);
                Enqueue(queue, nodes, B, 100);
                Enqueue(queue, nodes, C, 100);
                Expect(Claim(queue, nodes, 101, A, B, C).Level == level,
                    "Reservation selected a map outside the matchmaking pool");
            }
        }
        finally { Environment.SetEnvironmentVariable("VECTOR_DEBUG_LEVELS", previous); }
        Console.WriteLine("PASS forty matchmaking maps and custom-only Technology Park");
    }

    private static void QuietStartsAtViability()
    {
        foreach (var (mode, minimum) in new[] { ("one_life", 3), ("hunter", 3), ("infection", 4) })
        {
            var queue = new MatchQueue(null);
            var players = Players(minimum);
            QueueNode[] nodes = [Node("local", players)];
            foreach (var player in players[..^1]) Enqueue(queue, nodes, player, 100, mode);
            Expect(queue.Claim("local", nodes, 120) is null, "Undersized roster reserved seats");
            Enqueue(queue, nodes, players[^1], 121, mode);
            Expect(queue.Claim("local", nodes, 121) is null, "The oldest search bypassed the viability floor");
            Claim(queue, nodes, 122, players);
            Expect(queue.Operate(players[0].Player, Request("status"), nodes, 122) is { State: "searching" } reserving &&
                reserving.Waiting[mode] == minimum, "Reservation changed the active search counter");
        }
        Console.WriteLine("PASS minimum rosters and one-second quiet window");
    }

    private static QueuePresence[] Players(int count) => Enumerable.Range(1, count)
        .Select(index => new QueuePresence($"runner-{index}", true, ["infection"])).ToArray();

    private static void RecentArrivalCanJoin()
    {
        var queue = new MatchQueue(null);
        QueueNode[] trio = [Node("local", A, B, C)];
        QueueNode[] four = [Node("local", A, B, C, D)];
        foreach (var player in trio[0].Presence) Enqueue(queue, trio, player, 100);
        Expect(queue.Claim("local", four, 100) is null, "Discovery of a fourth player reserved seats");
        Expect(queue.Claim("local", four, 102) is null, "A new arrival had no opportunity to queue");
        Enqueue(queue, four, D, 102);
        Claim(queue, four, 102, A, B, C, D);
        Console.WriteLine("PASS recent arrival completes the group immediately");
    }

    private static void LargerPoolWaitsWithChurnBound()
    {
        var players = Players(6);
        QueueNode[] minimum = [Node("local", players[..4])];
        QueueNode[] full = [Node("local", players)];
        foreach (var churn in new[] { false, true })
        {
            var queue = new MatchQueue(null);
            foreach (var player in players[..4]) Enqueue(queue, full, player, 100, "infection");
            for (var now = 101; now < 105; ++now)
            {
                var nodes = churn && now % 2 == 0 ? minimum : full;
                Expect(queue.Claim("local", nodes, now) is null, "The expected wait was cut short");
            }
            Claim(queue, full, 105, players[..4]);
        }
        var limited = new MatchQueue(null);
        QueueNode[] oneSeat = [minimum[0] with { Capacity = 5 }, Node("remote", players[4..]) with { Seat = new("old", "held") }];
        foreach (var player in players[..4]) Enqueue(limited, oneSeat, player, 100, "infection");
        Expect(limited.Claim("local", oneSeat, 102) is null, "Available seat ignored");
        Claim(limited, oneSeat, 103, players[..4]);
        Console.WriteLine("PASS one additional slot waits three seconds and pool churn never extends five seconds");
    }

    private static void CountsOnlyReachableAvailablePlayers()
    {
        var restricted = new QueuePresence("restricted", true, ["infection"]);
        var banned = new QueuePresence("banned", true, ["infection"]);
        var policy = new AdmissionFile<FrozenDictionary<string, long?>>("test", () =>
            new Dictionary<string, long?> { [restricted.Player] = null }.ToFrozenDictionary());
        policy.Refresh();
        var queue = new MatchQueue(policy);
        var group = Players(4);
        QueueNode[] nodes =
        [
            Node("local", [.. group, C, restricted, banned, new("active", false, ["infection"]),
                new("lobby", false, ["infection"]), new("other-mode", true, ["infection"])]) with { Capacity = 10 },
            Node("remote", group[0], group[1], group[1] with { Player = "remote-only" }) with { Seat = new("old", "held") },
        ];
        var bans = new[] { banned.Player }.ToFrozenSet();
        Enqueue(queue, nodes, new("other-mode", true), 100, "one_life", bans);
        foreach (var player in group) Enqueue(queue, nodes, player, 101, "infection", bans);
        Expect(queue.Operate(C.Player, Request("enqueue", "infection"), nodes, 102, bans).Error == "mode_requires_support",
            "An unsupported player entered the Infection search");
        Expect(queue.Claim("remote", nodes, 102, bans) is null, "A busy node received a new claim");
        Claim(queue, nodes, 102, group, bans);

        var crossNode = new MatchQueue(null);
        QueueNode[] duplicate = [Node("local", A, B, C), Node("remote", C, B, A)];
        Enqueue(crossNode, duplicate, A, 100, "hunter");
        Enqueue(crossNode, duplicate, B, 100, "hunter");
        Enqueue(crossNode, duplicate, C, 100, "hunter");
        Claim(crossNode, duplicate, 101, A, B, C);
        var geometry = new MatchQueue(null);
        QueueNode[] withoutGeometry = [Node("local", A, B, C) with { Hunter = false }];
        Enqueue(geometry, withoutGeometry, A, 100, "hunter");
        Enqueue(geometry, withoutGeometry, B, 100, "hunter");
        Enqueue(geometry, withoutGeometry, C, 100, "hunter");
        Expect(geometry.Claim("local", withoutGeometry, 125) is null, "Hunter reserved a node without geometry");
        Expect(geometry.Claim("local", [Node("local", A, B, C)], 125) is null,
            "A node without geometry started the viability clock");
        Claim(geometry, [Node("local", A, B, C)], 130, A, B, C);
        Console.WriteLine("PASS pool uses eligibility, mode support, restrictions, other queues, capacity, Hunter geometry and unique identities");
    }

    private static void FullRosterReservesImmediately()
    {
        foreach (var (mode, maximum) in new[] { ("one_life", 4), ("hunter", 4), ("infection", 6), ("versus", 2) })
        {
            var queue = new MatchQueue(null);
            var roster = Players(maximum + 1);
            QueueNode[] nodes = [Node("local", roster)];
            foreach (var player in roster) Enqueue(queue, nodes, player, 100, mode);
            Claim(queue, nodes, 100, roster[..maximum]);
        }
        Console.WriteLine("PASS a full FIFO roster reserves immediately");
    }

    private static void UsesFreshAcceptingNodes(string folder)
    {
        const long now = 100;
        var config = Path.Combine(folder, "queue-master.json");
        File.WriteAllText(Path.Combine(folder, "queue-policy.json"), """{"ban":[]}""");
        var local = new Node("local", "room", "region", "127.0.0.1:12345", new string('a', 64), new string('b', 64), "Local");
        var remote = new Node("remote", "room", "region", "127.0.0.1:12346", new string('c', 64), new string('d', 64), "Remote");
        var closed = new Node("closed", "room", "region", "127.0.0.1:12347", new string('e', 64), new string('f', 64), "Closed");
        File.WriteAllText(config, JsonSerializer.Serialize(
            new Settings("unused.json", "queue-policy.json", [local, remote, closed]), Matchmaker.JsonOptions));
        using var master = new Matchmaker(config);
        var contract = Matchmaker.Contract;
        Heartbeat Report(Node node, long at, bool accepting, params QueuePresence[] presence) =>
            new(node.Id, presence.Length, 8, accepting, at, new string('a', 32), contract.Api, contract.Protocol,
                contract.Build, contract.Resources, "mixed", Presence: presence);
        Expect(master.RecordAuthenticated(Report(remote, now - 9, true, D), now - 9) is not null,
            "Could not seed a report that will expire");
        Expect(master.RecordAuthenticated(Report(remote, now, true, D) with { Protocol = contract.Protocol - 1 }, now) is null,
            "An incompatible report was accepted");
        Expect(master.RecordAuthenticated(Report(closed, now, false, new QueuePresence("closed-player", true)), now) is not null,
            "Could not seed the closed report");
        Expect(master.RecordAuthenticated(Report(local, now, true, A, B, C), now) is not null, "Could not seed the fresh roster");
        foreach (var player in new[] { A, B, C })
            Expect(master.Queue(player.Player, Request("enqueue", "one_life"), now).Error is null, "Fresh player could not queue");
        Expect(master.RecordAuthenticated(Report(local, now + 1, true, A, B, C), now + 1)?.Reservation?.Players
            .SequenceEqual([A.Player, B.Player, C.Player]) == true, "Stale, incompatible or closed presence delayed or captured the reservation");
        Console.WriteLine("PASS stale, closed and incompatible node reports are excluded");
    }

    private static void PreservesSeatAndOfferLifecycle()
    {
        var queue = new MatchQueue(null);
        QueueNode[] nodes = [Node("local", A, B, C)];
        foreach (var player in new[] { A, B, C }) Enqueue(queue, nodes, player, 100);
        var failed = Claim(queue, nodes, 105, A, B, C);
        QueueNode[] Report(SeatClaim claim, string state) => [nodes[0] with { Seat = new(claim.Id, state) }];
        QueueReply Operate(QueuePresence player, string operation, long now, SeatClaim claim, string state = "held") =>
            queue.Operate(player.Player, Request(operation, assignment: claim.Id), Report(claim, state), now);
        Expect(Operate(A, "status", 105, failed, "rejected") is { State: "searching", Offer: null },
            "A reservation failure exposed an offer");
        Expect(queue.Claim("local", nodes, 108) is null, "Retry skipped a new quiet observation");
        var declined = Claim(queue, nodes, 113, A, B, C);
        Expect(declined.Id != failed.Id && declined.Expires == 143, "Retry reused a reservation or changed its lease");
        Expect(Operate(A, "status", 114, declined).Offer is { Deadline: 129, Expires: 143 }, "Seat acknowledgement or offer deadline changed");
        Expect(Operate(B, "accept", 115, declined) is { State: "offer", Accepted: true } &&
            !queue.MayJoin(B.Player, "local", declined.Instance, declined.Id, 115), "Partial acceptance allowed travel");
        Expect(Operate(A, "decline", 116, declined).State == "idle", "Declining kept the search");
        Expect(Operate(B, "status", 116, declined).State == "searching" && Operate(C, "status", 116, declined).State == "idle",
            "Decline did not preserve the accepted peer and remove unanswered peers");

        Enqueue(queue, nodes, C, 117, "versus");
        Enqueue(queue, nodes, B, 120, "versus");
        var expiring = Claim(queue, nodes, 120, C, B);
        Expect(Operate(B, "accept", 121, expiring).Accepted, "An old accepted peer could not accept again");
        Expect(Operate(C, "accept", 136, expiring) is { State: "idle", Error: "stale_assignment" },
            "An expired confirmation could still be accepted");
        Expect(Operate(B, "status", 136, expiring).State == "searching", "Accepted peer did not retain the search on expiry");
        Enqueue(queue, nodes, C, 137, "versus");
        var committed = Claim(queue, nodes, 137, B, C);
        Expect(Operate(B, "accept", 138, committed).State == "offer" &&
            Operate(C, "accept", 138, committed).State == "joining" &&
            queue.MayJoin(C.Player, "local", committed.Instance, committed.Id, 138), "Complete acceptance did not grant travel");
        Expect(Operate(C, "cancel", 139, committed).Error == "assignment_committed" &&
            Operate(B, "status", 140, committed, "started").State == "started", "Commit did not survive through node start");
        Console.WriteLine("PASS claim rejection, retry, held-seat offer, acceptance, decline, expiry and commit lifecycle");
    }

    private static QueueNode Node(string id, params QueuePresence[] presence) =>
        new(id, id, new string('a', 32), presence.Length, 8, true, presence, null);

    private static QueueRequest Request(string operation, string? mode = null, string? assignment = null) =>
        new(null, 0, 0, null, null, operation, mode, assignment);

    private static void Enqueue(MatchQueue queue, QueueNode[] nodes, QueuePresence player, long now, string mode = "one_life",
        IReadOnlySet<string>? banned = null) =>
        Expect(queue.Operate(player.Player, Request("enqueue", mode), nodes, now, banned).Error is null, "Enqueue failed");

    private static SeatClaim Claim(MatchQueue queue, QueueNode[] nodes, long now, params QueuePresence[] roster) =>
        Claim(queue, nodes, now, roster, null);

    private static SeatClaim Claim(MatchQueue queue, QueueNode[] nodes, long now, QueuePresence[] roster, IReadOnlySet<string>? banned)
    {
        var claim = queue.Claim("local", nodes, now, banned);
        Expect(claim?.Players.SequenceEqual(roster.Select(player => player.Player)) == true,
            $"Expected a FIFO claim of {roster.Length} seats at {now}");
        return claim!;
    }

    private static void Expect(bool condition, string message)
    {
        if (!condition) throw new InvalidOperationException(message);
    }
}