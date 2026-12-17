using System.Net;
using System.Net.Http.Headers;
using System.Net.Http.Json;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Text.Json;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.WebUtilities;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Logging;
using VectorMaster;

internal static class DiscordChecks
{
    private static void Check(bool success, string message)
    {
        if (!success) throw new InvalidOperationException(message);
    }

    private sealed class Clock : TimeProvider
    {
        public DateTimeOffset Now { get; set; } = DateTimeOffset.UtcNow;
        public override DateTimeOffset GetUtcNow() => Now;
    }

    private sealed class Provider(string secret) : HttpMessageHandler
    {
        public string Challenge { get; set; } = "";
        public int Revocations { get; private set; }
        private readonly string token = RandomNumberGenerator.GetHexString(64);

        protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken tokenSource)
        {
            Check(request.RequestUri!.Host == "discord.com", "Unexpected OAuth host");
            if (request.RequestUri.AbsolutePath == "/api/v10/users/@me")
            {
                Check(request.Headers.Authorization?.Parameter == token, "Missing Discord authorization");
                return new(HttpStatusCode.OK) { Content = JsonContent.Create(new { id = "123456789012345678", global_name = "  Runner.One  ", username = "runner" }) };
            }
            var form = QueryHelpers.ParseQuery(await request.Content!.ReadAsStringAsync(tokenSource));
            Check(form["client_secret"] == secret && form["client_id"] == "123456", "Client authentication failed");
            if (request.RequestUri.AbsolutePath == "/api/v10/oauth2/token/revoke")
            {
                Check(form["token"] == token, "Unexpected revoked token");
                ++Revocations;
                return new(HttpStatusCode.OK);
            }
            Check(request.RequestUri.AbsolutePath == "/api/v10/oauth2/token" && form["code"] == "response"
                && form["grant_type"] == "authorization_code", "Invalid token exchange");
            var verifier = Encoding.ASCII.GetBytes(form["code_verifier"].ToString());
            Check(WebEncoders.Base64UrlEncode(SHA256.HashData(verifier)) == Challenge, "PKCE did not bind the exchange");
            return new(HttpStatusCode.OK)
            {
                Content = JsonContent.Create(new { access_token = token, token_type = "Bearer", expires_in = 3600 })
            };
        }
    }

    private static void CheckConfiguration(string directory)
    {
        string? ReadName(string? display, string? username) =>
            DiscordName.Read(JsonSerializer.SerializeToElement(new { global_name = display, username }));
        Check(ReadName("  e\u0301cho  ", "user") == "\u00e9cho" && ReadName(null, "user") == "user"
            && ReadName("bad\u202ename", "safe") == "safe" && ReadName("  ", null) == null
            && ReadName(new string('a', 25), null) == new string('a', 24), "Discord nickname selection failed");
        var sessions = new DiscordSessions(TimeProvider.System);
        var values = new Dictionary<string, string>();
        DiscordLogin? Read() => DiscordLogin.FromEnvironment(sessions, key => values.GetValueOrDefault(key));
        void ExpectFailure()
        {
            try { Read(); }
            catch (InvalidDataException) { return; }
            throw new InvalidOperationException("Invalid Discord configuration was accepted.");
        }

        const string enabled = "DISCORD_ENABLED";
        ExpectFailure();
        values[enabled] = "true";
        ExpectFailure();
        values.Remove(enabled);
        values["VECTOR_DISCORD_ORIGIN"] = "https://example.test";
        ExpectFailure();
        values["VECTOR_DISCORD_CLIENT_ID"] = "123456";
        var file = Path.Combine(directory, "oauth-secret");
        values["VECTOR_DISCORD_CLIENT_SECRET_FILE"] = file;
        values[enabled] = "false";
        Check(Read() == null, "Disabled OAuth tried to load credentials.");
        File.WriteAllText(file, RandomNumberGenerator.GetHexString(64));
        Check(Read() == null, "Disabled OAuth used saved credentials.");
        values[enabled] = "invalid";
        ExpectFailure();
        values[enabled] = "true";
        Check(Read() != null, "Explicit OAuth enablement failed.");
        values.Remove(enabled);
        Check(Read() != null, "Existing OAuth configuration was ignored.");
        Console.WriteLine("PASS Discord switch, retained credentials, OAuth by default and invalid settings");
    }

    private static void CheckSessionCapacity(string callback)
    {
        var clock = new Clock();
        var sessions = new DiscordSessions(clock);
        var reserved = sessions.Start(callback)!;
        string? active = null;
        for (var index = 0; index < 4095; ++index)
        {
            var login = sessions.Start(callback) ?? throw new InvalidOperationException("Session capacity exhausted early.");
            var key = sessions.Claim(login.Request)!;
            var target = sessions.Complete(key, "1234")!;
            var code = QueryHelpers.ParseQuery(new Uri(target).Query)["code"].ToString();
            active = sessions.Poll(login.Device, code).Session;
            Check(active != null, "A reserved session could not be activated.");
        }
        Check(sessions.Start(callback) == null, "Pending login did not reserve the last session.");
        sessions.Cancel(reserved.Device);
        Check(sessions.Start(callback) != null && sessions.Start(callback) == null, "Cancel did not release one slot.");
        sessions.Logout(active);
        Check(sessions.Start(callback) != null, "Logout did not release a slot.");
        clock.Now += TimeSpan.FromMinutes(3);
        Check(sessions.Start(callback) != null, "Expired reservations still occupy session slots.");
        Console.WriteLine("PASS session reservations, cancellation, logout and expiry");
    }

    private static async Task CheckPersistence(string directory, string callback)
    {
        static string Hash(string token) => Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(token)));
        var clock = new Clock();
        var path = Path.Combine(directory, "delayed.json");
        using var blocked = new ManualResetEventSlim();
        using var release = new ManualResetEventSlim(true);
        var store = new RememberedDevices(path, () =>
        {
            if (release.IsSet) return;
            blocked.Set();
            if (!release.Wait(TimeSpan.FromSeconds(10))) throw new TimeoutException();
        });
        var token = new string('b', 64);
        const string player = "discord-123456";
        store.Add(Hash(token), new DiscordProfile(player));
        var service = new DiscordSessions(clock, store);
        for (var i = 0; i < 3584; ++i) Check(service.Resume(token).Status == "authorized", "Early limit");
        for (var i = 0; i < 512; ++i) Check(service.Start(callback) != null, "Pending limit");
        Check(service.Resume(token).Status == "busy", "Pending capacity ignored");
        clock.Now = clock.Now.AddMinutes(3);
        var active = service.Resume(token).Session;
        Check(active != null, "Expired reservations still block resume");

        static (string Device, string Code) Begin(DiscordSessions service, string callback)
        {
            var start = service.Start(callback)!;
            var target = service.Complete(service.Claim(start.Request)!, "1234")!;
            return (start.Device, QueryHelpers.ParseQuery(new Uri(target).Query)["code"].ToString());
        }

        var login = Begin(service, callback);
        release.Reset();
        var writing = Task.Run(() => service.Poll(login.Device, login.Code, true));
        Check(blocked.Wait(TimeSpan.FromSeconds(5)), "Write never started");
        var forgetting = Task.Run(() => service.Forget(token));
        try
        {
            var watch = System.Diagnostics.Stopwatch.StartNew();
            Check(await Task.Run(() => service.Player(active)).WaitAsync(TimeSpan.FromSeconds(2)) == player,
                "Unrelated session unavailable");
            Console.WriteLine($"PASS Session lookup during blocked flush in {watch.ElapsedMilliseconds} ms");
            Check(!writing.IsCompleted && service.Poll(login.Device, login.Code).Session == null, "Early publish");
        }
        finally { release.Set(); }
        var result = await writing;
        await forgetting;
        var restarted = new DiscordSessions(clock, new RememberedDevices(path));
        Check(service.Player(active) == null && restarted.Resume(token).Status == "expired"
            && restarted.Resume(result.Remembered).Status == "authorized", "Concurrent changes lost");

        path = Path.Combine(directory, "full.json");
        File.WriteAllText(path, JsonSerializer.Serialize(Enumerable.Range(0, 65536).ToDictionary(i => i.ToString("x64"), _ => player)));
        store = new RememberedDevices(path);
        service = new DiscordSessions(clock, store);
        login = Begin(service, callback);
        Check(service.Poll(login.Device, login.Code, true).Status == "device_store_full", "Full store undiagnosed");
        store.Remove(0.ToString("x64"));
        result = service.Poll(login.Device, login.Code, true);
        store = new RememberedDevices(path);
        Check(store.Full && store.Player(0.ToString("x64")) == null && store.Player(1.ToString("x64")) == player
            && store.Player(Hash(result.Remembered!)) != null, "Retirement lost unrelated devices");
    }

    public static async Task Run(string directory)
    {
        CheckConfiguration(directory);
        var clock = new Clock();
        var path = Path.Combine(directory, "remembered.json");
        var sessions = new DiscordSessions(clock, new RememberedDevices(path));
        var nativeReturn = "http://127.0.0.1:49153/discord/" + new string('a', 32);
        foreach (var invalid in new[] { "https://example.com/callback", "http://localhost:49153/discord/" + new string('a', 32),
            nativeReturn + "?extra=1", nativeReturn + "#fragment", "http://127.0.0.2:49153/discord/" + new string('a', 32),
            "http://127.0.0.1:80/discord/" + new string('a', 32), "http://user@127.0.0.1:49153/discord/" + new string('a', 32) })
            Check(!DiscordSessions.ValidCallback(invalid) && sessions.Start(invalid) == null, "Unsafe browser return accepted");
        static string ReturnCode(string target) => QueryHelpers.ParseQuery(new Uri(target).Query)["code"].ToString();
        CheckSessionCapacity(nativeReturn);
        await CheckPersistence(directory, nativeReturn);
        var expired = sessions.Start(nativeReturn)!;
        clock.Now += TimeSpan.FromMinutes(4);
        Check(sessions.Claim(expired.Request) == null && sessions.Poll(expired.Device).Status == "expired", "Stale login accepted");
        var cancelled = sessions.Start(nativeReturn)!;
        var key = sessions.Claim(cancelled.Request)!;
        sessions.Cancel(cancelled.Device);
        Check(sessions.Complete(key, "1234") == null, "Cancelled login completed");
        var pair = sessions.Start(nativeReturn)!;
        key = sessions.Claim(pair.Request)!;
        Check(sessions.Complete(key, "nickname") == null, "Invalid subject accepted");
        var returned = sessions.Complete(key, "123456789012345678")!;
        Check(sessions.Complete(key, "2") == null && sessions.Poll(pair.Device).Status == "pending" &&
            sessions.Poll(pair.Device, new string('b', 64)).Status == "pending", "Browser return proof was not required");
        var old = sessions.Poll(pair.Device, ReturnCode(returned)).Session!;
        var stable = sessions.Player(old);
        Check(stable != null && Matchmaker.ValidId(stable), "No project identity");
        clock.Now += TimeSpan.FromHours(5);
        Check(sessions.Player(old) == null, "Expired session accepted");

        using var keyPair = RSA.Create(2048);
        var csr = new CertificateRequest("CN=localhost", keyPair, HashAlgorithmName.SHA256, RSASignaturePadding.Pkcs1);
        var names = new SubjectAlternativeNameBuilder();
        names.AddIpAddress(IPAddress.Loopback);
        csr.CertificateExtensions.Add(names.Build());
        using var generated = csr.CreateSelfSigned(DateTimeOffset.UtcNow.AddMinutes(-1), DateTimeOffset.UtcNow.AddHours(1));
        using var certificate = X509CertificateLoader.LoadPkcs12(generated.Export(X509ContentType.Pfx), null);
        using var reservation = new TcpListener(IPAddress.Loopback, 0);
        reservation.Start();
        var port = ((IPEndPoint)reservation.LocalEndpoint).Port;
        var origin = $"https://127.0.0.1:{port}";
        var secret = RandomNumberGenerator.GetHexString(64);
        using var provider = new Provider(secret);
        var login = new DiscordLogin(origin, "123456", secret, sessions);
        var builder = WebApplication.CreateBuilder();
        builder.Logging.ClearProviders();
        builder.WebHost.ConfigureKestrel(options => options.Listen(IPAddress.Loopback, port, listener => listener.UseHttps(certificate)));
        builder.Services.ConfigureHttpJsonOptions(options => options.SerializerOptions.PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower);
        login.Configure(builder, provider);
        await using var app = builder.Build();
        using var admission = new DiscordAdmission(directory);
        var node = DiscordAdmission.Node();
        var config = Path.Combine(directory, "discord.json");
        File.WriteAllText(Path.Combine(directory, "discord-policy.json"), """{"ban":[]}""");
        File.WriteAllText(config, JsonSerializer.Serialize(new Settings(null, "discord-policy.json", [node]), Matchmaker.JsonOptions));
        using var master = new Matchmaker(config, privateInvitations: false);
        using var stop = new CancellationTokenSource();
        var refresh = master.RefreshAdmissionFilesAsync(stop.Token);
        login.Map(app);
        PlayerEndpoints.Map(app, master, sessions);
        reservation.Stop();
        await app.StartAsync();
        using var http = new HttpClient(new SocketsHttpHandler
        {
            AllowAutoRedirect = false,
            SslOptions = { CertificateChainPolicy = new X509ChainPolicy
            {
                TrustMode = X509ChainTrustMode.CustomRootTrust, CustomTrustStore = { certificate },
                RevocationMode = X509RevocationMode.NoCheck
            }}
        }) { BaseAddress = new Uri(origin) };
        var contract = Matchmaker.Contract;
        async Task<(string Device, string Url)> Start()
        {
            var result = await http.PostAsJsonAsync("/v3/discord/start", new {
                contract.Api, contract.Protocol, contract.Build, contract.Resources, callback = nativeReturn });
            var value = (await result.Content.ReadFromJsonAsync<JsonElement>());
            return (value.GetProperty("device").GetString()!, value.GetProperty("url").GetString()!);
        }
        async Task<DiscordPoll> Poll((string Device, string Url) device, string? code = null)
        {
            var result = await http.PostAsJsonAsync("/v3/discord/poll", new { device.Device, code });
            return (await result.Content.ReadFromJsonAsync<DiscordPoll>())!;
        }
        async Task<string> Challenge((string Device, string Url) device)
        {
            var reply = await http.GetAsync(device.Url);
            Check(reply.StatusCode == HttpStatusCode.Redirect, "No OAuth challenge");
            Check(reply.Headers.GetValues("Referrer-Policy").Single() == "no-referrer", "Browser request could leak its login URL");
            var redirect = reply.Headers.Location!;
            var query = QueryHelpers.ParseQuery(redirect.Query);
            Check(redirect.GetLeftPart(UriPartial.Path) == "https://discord.com/oauth2/authorize" &&
                query["scope"] == "identify" && query["redirect_uri"] == origin + "/signin-discord" &&
                query["code_challenge_method"] == "S256", "Invalid Discord challenge");
            provider.Challenge = query["code_challenge"].ToString();
            return "/signin-discord?state=" + Uri.EscapeDataString(query["state"].ToString());
        }

        var denied = await Start();
        var denial = await Challenge(denied);
        var deniedReturn = await http.GetAsync(denial + "&error=access_denied");
        Check(deniedReturn.StatusCode == HttpStatusCode.Redirect && deniedReturn.Headers.Location == new Uri(nativeReturn + "?error=denied") &&
            (await Poll(denied)).Status == "expired", "User denial did not cancel pairing");
        var abandoned = await Start();
        var pendingCallback = await Challenge(abandoned);
        Check((await http.PostAsJsonAsync("/v3/discord/cancel", new { abandoned.Device })).IsSuccessStatusCode &&
            (await Poll(abandoned)).Status == "expired", "Device cancellation ignored");
        Check(!(await http.GetAsync(pendingCallback + "&code=response")).IsSuccessStatusCode,
            "Cancelled browser callback signed in");
        var current = await Start();
        var callback = await Challenge(current) + "&code=response";
        Check((await http.GetAsync("/signin-discord?state=bad&code=response")).StatusCode == HttpStatusCode.BadRequest,
            "Forged state accepted");
        Check((await Poll(current)).Status == "pending", "Unexpected approval");
        var approval = await http.GetAsync(callback);
        Check(approval.StatusCode == HttpStatusCode.Redirect && provider.Revocations == 2, "OAuth callback or revocation failed");
        var target = approval.Headers.Location!;
        Check(target.GetLeftPart(UriPartial.Path) == nativeReturn &&
            (await Poll(current)).Status == "pending" && (await Poll(current, new string('c', 64))).Status == "pending",
            "Remote polling bypassed the native browser return");
        var redemption = await http.PostAsJsonAsync("/v3/discord/poll",
            new { current.Device, code = ReturnCode(target.ToString()), remember = true });
        var result = (await redemption.Content.ReadFromJsonAsync<DiscordPoll>())!;
        var session = result.Session;
        var token = result.Remembered!;
        Check(token != null && sessions.Player(token) == null && sessions.Resume(session).Status == "expired",
            "Device and game sessions were interchangeable");
        Check(!File.ReadAllText(path).Contains(token!) && !File.ReadAllText(path).Contains(session!),
            "Stored plaintext credentials");
        var restarted = new DiscordSessions(clock, new RememberedDevices(path));
        Check(restarted.Player(session) == null, "Restart restored a transient bearer");
        var restored = restarted.Resume(token);
        Check(restarted.Profile(restored.Session)?.Nickname == "Runner.One", "Restart lost the Discord name");
        Check(restarted.Player(restored.Session) == stable, "Restart lost the remembered device");
        restarted.Logout(restored.Session);
        clock.Now += TimeSpan.FromDays(90);
        Check(restarted.Player(restarted.Resume(token).Session) == stable, "Inactivity lost the device");
        http.DefaultRequestHeaders.Authorization = new AuthenticationHeaderValue("Bearer", token);
        var resumed = await http.PostAsJsonAsync("/v3/discord/resume", new {});
        session = (await resumed.Content.ReadFromJsonAsync<DiscordPoll>())!.Session;
        http.DefaultRequestHeaders.Authorization = null;
        Check(sessions.Player(session) == stable, "Discord login changed player identity");
        Check((await Poll(current)).Status == "expired" && !(await http.GetAsync(callback)).IsSuccessStatusCode,
            "Callback or device replay accepted");
        var heartbeat = await admission.Start(node, certificate, keyPair);
        var now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        Check(master.RecordAuthenticated(heartbeat, now) != null, "Test heartbeat rejected");
        var body = new { contract.Api, contract.Build, contract.Protocol, contract.Resources, node = node.Id };
        Check((await http.PostAsJsonAsync("/v3/join", body)).StatusCode == HttpStatusCode.Unauthorized, "Anonymous join");
        http.DefaultRequestHeaders.Authorization = new AuthenticationHeaderValue("Bearer", session);
        Check((await http.PostAsJsonAsync("/v3/directory", body)).IsSuccessStatusCode, "Directory failed");
        var ticket = await (await http.PostAsJsonAsync("/v3/join", body)).Content.ReadFromJsonAsync<JoinReply>();
        Check(ticket?.Ticket.Split('.')[6] == stable, "Wrong ticket subject");
        Check(ticket!.Ticket.Split('.')[10] == Convert.ToHexStringLower("Runner.One"u8), "Wrong signed name");
        await admission.Verify(ticket!);
        File.WriteAllText(Path.Combine(directory, "discord-policy.json"), JsonSerializer.Serialize(new { ban = new[] { stable } }));
        await Task.Delay(500);
        Check((await http.PostAsJsonAsync("/v3/join", body)).StatusCode == HttpStatusCode.Forbidden, "Ban ignored");
        Check((await http.PostAsJsonAsync("/v3/discord/logout", new {})).IsSuccessStatusCode &&
            (await http.PostAsJsonAsync("/v3/join", body)).StatusCode == HttpStatusCode.Unauthorized, "Logout failed");
        var other = sessions.Resume(token);
        Check(sessions.Player(other.Session) == stable, "Disconnect forgot the device");
        http.DefaultRequestHeaders.Authorization = new AuthenticationHeaderValue("Bearer", token);
        Check((await http.PostAsJsonAsync("/v3/discord/forget", new {})).IsSuccessStatusCode &&
            sessions.Player(other.Session) == null && sessions.Resume(token).Status == "expired" &&
            new DiscordSessions(clock, new RememberedDevices(path)).Resume(token).Status == "expired",
            "Sign-out did not persist across restart");
        Console.WriteLine("PASS remembered device, restart, 90 days offline, separate bearers and durable sign-out");
        await app.StopAsync();
        await stop.CancelAsync();
        try { await refresh; } catch (OperationCanceledException) when (stop.IsCancellationRequested) { }
        Console.WriteLine("PASS Discord direct browser OAuth, S256, loopback-only return, return proof, identity, replay, expiry, cancellation and ticket admission");
    }
}