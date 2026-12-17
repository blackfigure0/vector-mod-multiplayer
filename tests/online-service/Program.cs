using System.Collections.Frozen;
using System.Diagnostics;
using System.Diagnostics.Metrics;
using System.Net;
using System.Net.Http.Json;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using VectorMaster;

var fixture = Directory.CreateTempSubdirectory("vector-service-check-");
try
{
    await DiscordChecks.Run(fixture.FullName);
    await VerifyAdmissionExpiry(fixture.FullName);
    VerifyMatchmakingRestrictionExpiry();
    MatchQueueChecks.Run(fixture.FullName);
    VerifyDeparturePenalties(fixture.FullName);
    VerifyDepartureStorageRecovery(fixture.FullName);
    await VerifyRejectedHeartbeatDoesNotRecordDepartures(fixture.FullName);
    VerifyLobbyPublicationAcrossNodeRestart(fixture.FullName);
    VerifyServerCapacity(fixture.FullName);
    await VerifyHeartbeat(fixture.FullName);
}
finally { fixture.Delete(recursive: true); }

static async Task VerifyAdmissionExpiry(string folder)
{
    var path = Path.Combine(folder, "policy.json");
    File.WriteAllText(path, """{"ban":["player-a"]}""");
    var readEntered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
    using var resumeRead = new ManualResetEventSlim(false);
    var block = false;
    var samples = new List<double>();
    using var diagnostics = new MeterListener();
    diagnostics.InstrumentPublished = (instrument, listener) =>
    {
        if (instrument.Meter.Name == "VectorMaster.Admission") listener.EnableMeasurementEvents(instrument);
    };
    diagnostics.SetMeasurementEventCallback<double>((_, value, _, _) => samples.Add(value));
    diagnostics.Start();
    var file = new AdmissionFile<Policy>("test", () =>
    {
        if (block)
        {
            readEntered.SetResult();
            resumeRead.Wait();
        }
        return Matchmaker.ReadFile<Policy>(path);
    });
    file.Refresh();
    Require(file.Current().Ban.SequenceEqual(["player-a"]), "Initial policy was not usable");
    block = true;
    var stalled = Task.Run(file.Refresh);
    try
    {
        await readEntered.Task.WaitAsync(TimeSpan.FromSeconds(3));
        await Task.Delay(TimeSpan.FromMilliseconds(1100));
        RequireUnavailable(file);
    }
    finally { resumeRead.Set(); }
    await stalled.WaitAsync(TimeSpan.FromSeconds(3));
    RequireUnavailable(file);
    block = false;
    File.WriteAllText(path, "broken");
    file.Refresh();
    RequireUnavailable(file);
    File.WriteAllText(path, """{"ban":["player-b"]}""");
    file.Refresh();
    Require(file.Current().Ban.SequenceEqual(["player-b"]), "Valid replacement failed to recover admission");
    Require(samples.Count == 4 && samples[1] >= 1000, "Policy metrics missed a read or its delay");
    Console.WriteLine(FormattableString.Invariant(
        $"PASS policy expiry and recovery (warm-up {samples[0]:F3} ms, stalled {samples[1]:F3} ms, corrupt {samples[2]:F3} ms, valid {samples[3]:F3} ms)"));
}

static void RequireUnavailable(AdmissionFile<Policy> file)
{
    try { _ = file.Current(); }
    catch (InvalidDataException) { return; }
    throw new InvalidOperationException("An unavailable or expired policy was used");
}

static void VerifyMatchmakingRestrictionExpiry()
{
    const long expiry = 123;
    var file = new AdmissionFile<FrozenDictionary<string, long?>>("matchmaking", () =>
        new Dictionary<string, long?> { ["player-a"] = expiry }.ToFrozenDictionary(StringComparer.Ordinal));
    file.Refresh();
    var queue = new MatchQueue(file);
    QueueNode[] nodes = [new("node", "Local node", new string('a', 32), 1, 8, true, [new("player-a", true)], null)];
    var request = new QueueRequest(null, 0, 0, null, null, "enqueue", "one_life", null);
    var denied = queue.Operate("player-a", request, nodes, expiry - 1);
    Require(denied is { State: "idle", Error: "matchmaking_restricted", RestrictedUntil: expiry },
        "A timed restriction allowed matchmaking before expiry");
    var allowed = queue.Operate("player-a", request, nodes, expiry);
    Require(allowed is { State: "searching", Error: null, RestrictedUntil: null },
        "A timed restriction blocked the player at expiry");
    Console.WriteLine("PASS matchmaking restriction expires at its configured server time");
}

static void VerifyDeparturePenalties(string folder)
{
    var path = Path.Combine(folder, "departure-penalties.json");
    const long day = 2_000_000_000 / 86400 * 86400;
    const string player = "departing-player";
    var reports = Enumerable.Range(1, 7).Select(id => new MatchDeparture(id.ToString("x32"), player, day + id)).ToArray();
    var stages = new[] { 300L, 600L, 1200L, 2400L, 3600L, 3600L };
    using (var penalties = new DeparturePenalties(path))
    {
        Require(penalties.Record([reports[0]], day + 1).SequenceEqual([reports[0].Id]), "First departure was not acknowledged");
        Require(!penalties.Current()!.ContainsKey(player), "The first departure restricted matchmaking");
        Require(penalties.Warnings([new(player, true)], day + 1).Single().Id == reports[0].Id, "First warning was lost");
        Require(penalties.Record([reports[0]], day + 2).SequenceEqual([reports[0].Id]) &&
            !penalties.Current()!.ContainsKey(player), "Retry advanced the warning to a restriction");
        for (var index = 0; index < stages.Length; ++index)
        {
            var receivedAt = day + index * 180 + 5;
            penalties.Record([reports[index + 1]], receivedAt);
            Require(penalties.Current()![player] == receivedAt + stages[index], "Incorrect escalating restriction duration");
        }

        var beforeMidnight = new MatchDeparture(Guid.NewGuid().ToString("N"), player, day + 86399);
        penalties.Record([beforeMidnight], beforeMidnight.OccurredAt);
    }

    using var restored = new DeparturePenalties(path);
    var midnight = day + 86400;
    var blockedUntil = midnight + 3599;
    Require(restored.Current()![player] == blockedUntil, "Restart lost the restriction");
    Require(restored.Warnings([new(player, true)], midnight).Length == 0, "An old warning crossed the UTC boundary");
    var nextDay = new MatchDeparture(Guid.NewGuid().ToString("N"), player, midnight);
    restored.Record([nextDay, reports[6]], midnight);
    Require(restored.Warnings([new(player, true)], midnight).Single().Id == nextDay.Id,
        "First departure after the UTC boundary did not reset to a warning");
    Require(restored.Current()![player] == blockedUntil, "Midnight shortened a running restriction");

    var manual = new AdmissionFile<FrozenDictionary<string, long?>>("manual", () =>
        new Dictionary<string, long?> { ["permanent-player"] = null, [player] = blockedUntil - 10 }
            .ToFrozenDictionary(StringComparer.Ordinal));
    manual.Refresh();
    var queue = new MatchQueue(manual, restored);
    var request = new QueueRequest(null, 0, 0, null, null, "enqueue", "one_life", null);
    QueueNode[] nodes = [new("node", "Local", new string('a', 32), 1, 8, false, [new(player, true)], null)];
    Require(queue.Operate(player, request, nodes, blockedUntil - 1).RestrictedUntil == blockedUntil,
        "Queue did not enforce the longest live restriction");
    Require(queue.Operate(player, request, nodes, blockedUntil).State == "searching",
        "An expired departure restriction still blocked the queue");
    Require(queue.Operate("permanent-player", request, nodes, blockedUntil) is
        { Error: "matchmaking_restricted", RestrictedUntil: null }, "Operator restrictions were bypassed");

    var stale = new MatchDeparture(Guid.NewGuid().ToString("N"), "stale-player", day);
    var future = new MatchDeparture(Guid.NewGuid().ToString("N"), "future-player", midnight + 60);
    Require(restored.Record([stale, future], midnight).SequenceEqual([stale.Id, future.Id]) &&
        restored.Warnings([new(stale.Player, true), new(future.Player, true)], midnight).Length == 0,
        "A stale or invalid future report generated a new warning");
    Console.WriteLine("PASS departure escalation, retry deduplication, restart, UTC boundary and queue enforcement");
}

static void VerifyDepartureStorageRecovery(string folder)
{
    var path = Path.Combine(folder, "failure-penalties.json");
    const long now = 2_000_000_000;
    var departure = new MatchDeparture(new string('a', 32), "test-player", now);
    using var penalties = new DeparturePenalties(path);
    var obstruction = Directory.CreateDirectory(path + ".tmp");
    Require(penalties.Record([departure], now).Length == 0 && penalties.Current() is null,
        "Unwritten departure was acknowledged or left the queue open");
    obstruction.Delete();
    Require(penalties.Record([departure], now + 1).SequenceEqual([departure.Id]) && penalties.Current() is not null,
        "Retry failed to recover the ledger");
    Require(penalties.Warnings([new(departure.Player, true)], now + 1).Single().Id == departure.Id,
        "Recovered departure was not a first warning");
    Console.WriteLine("PASS failed departure write stays unacknowledged and a retry recovers matchmaking");
}

static async Task VerifyRejectedHeartbeatDoesNotRecordDepartures(string folder)
{
    var configuration = Path.Combine(folder, "departure-master.json");
    var ledger = Path.Combine(folder, "heartbeat-departures.json");
    var node = new Node("node", "room", "local", "127.0.0.1:12345", new string('a', 64),
        new string('b', 64), "Local");
    File.WriteAllText(configuration, JsonSerializer.Serialize(
        new Settings("invites.json", "policy.json", [node], MatchmakingPenaltiesFile: ledger), Matchmaker.JsonOptions));
    const long now = 2_000_000_000;
    const string player = "test-player";
    var contract = Matchmaker.Contract;
    var departure = new MatchDeparture(new string('a', 32), player, now);
    var status = new Heartbeat(node.Id, 1, 8, true, now, new string('b', 32),
        contract.Api, contract.Protocol, contract.Build, contract.Resources, "mixed",
        Presence: [new(player, true)], Departures: [departure]);
    using (var matchmaker = new Matchmaker(configuration))
    {
        await Task.Delay(TimeSpan.FromMilliseconds(1100));
        try
        {
            matchmaker.RecordAuthenticated(status, now);
            throw new InvalidOperationException("An expired admission policy accepted a heartbeat");
        }
        catch (InvalidDataException) { }
        Require(!File.Exists(ledger), "A rejected heartbeat wrote to the departure ledger");
    }

    using var recovered = new Matchmaker(configuration);
    Require(recovered.RecordAuthenticated(status, now) is { DepartureWarnings: [var warning] } && warning.Id == departure.Id,
        "The accepted retry did not produce the first warning");
    var stale = status with { Time = now - 1, Departures = [departure with { Id = new string('c', 32) }] };
    Require(recovered.RecordAuthenticated(stale, now) is null, "A stale heartbeat was accepted");
    Require(recovered.Queue(player, new(null, 0, 0, null, null, "enqueue", "one_life", null), now).State == "searching",
        "A rejected heartbeat restricted matchmaking");
    Console.WriteLine("PASS only an accepted heartbeat advances the departure ledger");
}

static void VerifyServerCapacity(string folder)
{
    const long now = 2_000_000_000;
    var configuration = Path.Combine(folder, "capacity-master.json");
    var node = new Node("node", "room", "local", "127.0.0.1:12345", new string('a', 64),
        new string('b', 64), "Local");
    File.WriteAllText(configuration, JsonSerializer.Serialize(
        new Settings("invites.json", "policy.json", [node]), Matchmaker.JsonOptions));
    using var master = new Matchmaker(configuration);
    var contract = Matchmaker.Contract;
    Require(contract.Capacity == 50, "Unexpected server capacity");
    var full = new Heartbeat(node.Id, 50, contract.Capacity, true, now, new string('a', 32),
        contract.Api, contract.Protocol, contract.Build, contract.Resources, "mixed",
        Lobbies: Enumerable.Range(1, 50).Select(id => new LobbySummary((uint)id, "Public lobby", "team",
            "single", "DOWNTOWN_STORY_01", 8, false, 1, false, 1)).ToArray());
    Require(master.RecordAuthenticated(full with { Capacity = 51 }, now) is null, "Oversized node accepted");
    Require(master.RecordAuthenticated(full, now) is not null, "Full node rejected its heartbeat");
    Require(master.Choose("newcomer", node.Id, null, null, now, out var failure) is null &&
        failure == JoinFailure.Full, "A full node issued a ticket");
    var available = full with { Time = now + 1, Players = 49, Lobbies = full.Lobbies![..49] };
    Require(master.RecordAuthenticated(available, now + 1) is not null &&
        master.Choose("newcomer", node.Id, null, null, now + 1, out _) is not null, "Released slot unavailable");
    Console.WriteLine("PASS server capacity and readmission");
}

static void VerifyLobbyPublicationAcrossNodeRestart(string folder)
{
    const long now = 2_000_000_000;
    const string firstCode = "ABCDEFGH";
    const string secondCode = "JKLMNPQR";
    var configuration = Path.Combine(folder, "lobby-master.json");
    var node = new Node("node", "room", "local", "127.0.0.1:12345", new string('a', 64),
        new string('b', 64), "Local");
    File.WriteAllText(configuration, JsonSerializer.Serialize(
        new Settings("invites.json", "policy.json", [node]), Matchmaker.JsonOptions));
    using var matchmaker = new Matchmaker(configuration);
    var contract = Matchmaker.Contract;
    var first = new Heartbeat(node.Id, 1, 8, true, now, new string('a', 32),
        contract.Api, contract.Protocol, contract.Build, contract.Resources, "mixed",
        Lobbies: [new(1, "Public lobby", "team", "single", "DOWNTOWN_STORY_01", 8, false, 1, false, 2)],
        LobbyCodes: [new(1, CodeHash(firstCode))]);
    Require(matchmaker.RecordAuthenticated(first, now) is not null, "Initial lobby publication rejected");
    Require(matchmaker.ResolveLobbyCode(firstCode, now)?.Instance == first.Instance &&
        matchmaker.ResolveLobbyCode(secondCode, now) is null, "Master did not resolve only the published code");
    var rotated = first with { Time = now + 1, LobbyCodes = [new(1, CodeHash(secondCode))] };
    Require(matchmaker.RecordAuthenticated(rotated, now + 1) is not null, "Rotation publication rejected");
    Require(matchmaker.RecordAuthenticated(first, now + 1) is null &&
        matchmaker.ResolveLobbyCode(firstCode, now + 1) is null &&
        matchmaker.ResolveLobbyCode(secondCode, now + 1)?.Instance == first.Instance,
        "An old heartbeat restored a revoked invitation");
    var previousRow = matchmaker.Lobbies(0, now + 1).Lobbies.Single();
    var restarted = rotated with { Time = now + 2, Instance = new string('c', 32), Lobbies = [], LobbyCodes = [], Players = 0 };
    Require(matchmaker.RecordAuthenticated(restarted, now + 2) is not null, "Replacement instance rejected");
    Require(matchmaker.Lobbies(0, now + 2).Lobbies.Length == 0 &&
        matchmaker.ResolveLobbyCode(secondCode, now + 2) is null, "Replacement instance retained the old directory or code");
    Require(matchmaker.Choose("visitor", node.Id, previousRow.Instance, null, now + 2, out var failure) is null &&
        failure == JoinFailure.Unavailable, "Admission accepted a public row from the old node instance");
    Console.WriteLine("PASS lobby code rotation, late heartbeat rejection and instance-scoped directory admission");

    static string CodeHash(string code) =>
        Convert.ToHexString(SHA256.HashData(Encoding.ASCII.GetBytes(code))).ToLowerInvariant();
}

static async Task VerifyHeartbeat(string folder)
{
    var endpoint = new Uri("https://localhost/v3/node/heartbeat");
    var key = new byte[32];
    var contract = Matchmaker.Contract;
    var assignment = new string('b', 32);
    var status = new Heartbeat("node", 1, 8, true, 123, new string('a', 32),
        contract.Api, contract.Protocol, contract.Build, contract.Resources, "mixed",
        Lobbies: [new(1, "Public lobby", "team", "single", "DOWNTOWN_STORY_01", 8, false, 1, false, 2)],
        LobbyCodes: [new(1, new string('c', 64))], Presence: [new("player-b", true)], Hunter: true,
        Seat: new(assignment, "held"));
    var statusFile = Path.Combine(folder, "status.json");
    var localPolicy = Path.Combine(folder, "admin.json");
    var centralPolicy = localPolicy + ".master";
    var expectedStatus = JsonSerializer.Serialize(status, Matchmaker.JsonOptions);
    File.WriteAllText(statusFile, expectedStatus);
    File.WriteAllText(localPolicy, """{"accepting":false}""");
    var reservation = new SeatClaim(assignment, status.Instance, "versus", "DOWNTOWN_STORY_01", ["player-b", "player-c"], 150, true);
    var reply = new PolicyReply(status.Instance, status.Time, ["player-a"], reservation);
    var handler = new HeartbeatHandler(async (request, stopping) =>
    {
        Require(request.RequestUri == endpoint && request.Method == HttpMethod.Post, "Incorrect heartbeat route");
        Require(await request.Content!.ReadAsStringAsync(stopping) == expectedStatus, "Heartbeat fields changed");
        Require(request.Headers.GetValues("X-Vector-Heartbeat").Single() ==
            Matchmaker.Sign(key, Matchmaker.HeartbeatMessage(status)), "Heartbeat signature changed");
        return new HttpResponseMessage(HttpStatusCode.OK) { Content = JsonContent.Create(reply, options: Matchmaker.JsonOptions) };
    });
    using var http = new HttpClient(handler);
    var agent = new HeartbeatAgent(endpoint, key, statusFile, centralPolicy, http);
    await agent.SendOnceAsync(default);
    var published = File.ReadAllText(centralPolicy);
    using var cached = JsonDocument.Parse(published);
    Require(cached.RootElement.GetProperty("master_ban")[0].GetString() == "player-a" &&
        cached.RootElement.GetProperty("instance").GetString() == status.Instance &&
        cached.RootElement.GetProperty("time").GetInt64() == status.Time &&
        cached.RootElement.GetProperty("reservation").GetRawText() == JsonSerializer.Serialize(reservation, Matchmaker.JsonOptions),
        "Wrong policy cache or reservation");

    handler.Respond = (_, _) => throw new HttpRequestException("Test transport failure");
    try
    {
        await agent.SendOnceAsync(default);
        throw new InvalidOperationException("Expected a one-shot transport failure");
    }
    catch (HttpRequestException) { }
    handler.Respond = (_, _) => Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK)
    {
        Content = JsonContent.Create(reply with { Time = status.Time + 1 })
    });
    try
    {
        await agent.SendOnceAsync(default);
        throw new InvalidOperationException("Expected a mismatched policy to fail");
    }
    catch (InvalidDataException) { }
    Require(File.ReadAllText(centralPolicy) == published, "A failed heartbeat replaced the good cache");

    var requestEntered = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
    handler.Respond = async (_, stopping) =>
    {
        requestEntered.SetResult();
        await Task.Delay(Timeout.InfiniteTimeSpan, stopping);
        throw new InvalidOperationException("An in-flight heartbeat continued after cancellation");
    };
    using var cancellation = new CancellationTokenSource();
    var loop = agent.RunAsync(cancellation.Token);
    await requestEntered.Task.WaitAsync(TimeSpan.FromSeconds(3));
    var started = Stopwatch.GetTimestamp();
    await cancellation.CancelAsync();
    await loop.WaitAsync(TimeSpan.FromSeconds(1));
    Require(File.ReadAllText(centralPolicy) == published, "Cancellation changed the central cache");
    Require(File.ReadAllText(localPolicy) == """{"accepting":false}""", "The heartbeat edited local policy");
    Console.WriteLine(FormattableString.Invariant(
        $"PASS heartbeat success, one-shot failures, and in-flight cancellation ({Stopwatch.GetElapsedTime(started).TotalMilliseconds:F1} ms)"));
}
static void Require(bool condition, string message)
{
    if (!condition) throw new InvalidOperationException(message);
}

sealed class HeartbeatHandler(Func<HttpRequestMessage, CancellationToken, Task<HttpResponseMessage>> respond)
    : HttpMessageHandler
{
    public Func<HttpRequestMessage, CancellationToken, Task<HttpResponseMessage>> Respond { get; set; } = respond;

    protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken stopping) =>
        Respond(request, stopping);
}