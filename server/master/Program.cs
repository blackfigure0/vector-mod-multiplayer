using Microsoft.AspNetCore.Http.Features;
using System.Net;
using System.Text.Json;
using System.Threading.RateLimiting;
using VectorMaster;

const int maximumHeartbeatBytes = 65536;

if (args is ["heartbeat", var heartbeatFile])
{
    await HeartbeatAgent.RunAsync(heartbeatFile);
    return 0;
}

if (args is ["retire-device", var storePath, var digest])
{
    if (!Path.IsPathFullyQualified(storePath) || !File.Exists(storePath) || !Matchmaker.ValidSignature(digest))
        return 2;
    using var lease = File.Open(storePath + ".lock", FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
    var store = new RememberedDevices(storePath);
    if (store.Player(digest) == null) return 3;
    store.Remove(digest);
    return 0;
}

if (args is not [var configPath])
{
    Console.Error.WriteLine("Usage: VectorMaster CONFIG.json | heartbeat CONFIG.json | retire-device STORE DIGEST");
    return 2;
}

var builder = WebApplication.CreateBuilder();
var devicesPath = Environment.GetEnvironmentVariable("VECTOR_DISCORD_DEVICES_FILE");
var remember = !string.IsNullOrEmpty(devicesPath) && !string.Equals(
    Environment.GetEnvironmentVariable("DISCORD_ENABLED"), "false", StringComparison.OrdinalIgnoreCase);
using var storeLease = remember
    ? File.Open(devicesPath + ".lock", FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None) : null;
var sessions = new DiscordSessions(TimeProvider.System, remember ? new RememberedDevices(devicesPath!) : null);
var discord = DiscordLogin.FromEnvironment(sessions, Environment.GetEnvironmentVariable);
discord?.Configure(builder);
builder.Services.ConfigureHttpJsonOptions(options =>
{
    options.SerializerOptions.PropertyNamingPolicy = Matchmaker.JsonOptions.PropertyNamingPolicy;
    options.SerializerOptions.MaxDepth = Matchmaker.JsonOptions.MaxDepth;
});
builder.WebHost.ConfigureKestrel(options =>
{
    options.AddServerHeader = false;
    options.Limits.MaxConcurrentConnections = 128;
    options.Limits.MaxRequestBodySize = 8192;
    options.Limits.MaxRequestHeadersTotalSize = 4096;
    options.Limits.RequestHeadersTimeout = TimeSpan.FromSeconds(5);
    options.Limits.KeepAliveTimeout = TimeSpan.FromSeconds(15);
});
builder.Services.AddRateLimiter(options =>
{
    options.RejectionStatusCode = StatusCodes.Status429TooManyRequests;
    options.GlobalLimiter = PartitionedRateLimiter.CreateChained(
        PartitionedRateLimiter.Create<HttpContext, int>(context =>
            context.Items.ContainsKey(typeof(Heartbeat)) ? RateLimitPartition.GetNoLimiter(-1) : CreateLimiter(0, 80, 40)),
        PartitionedRateLimiter.Create<HttpContext, string>(context =>
        {
            if (context.Items[typeof(Heartbeat)] is Heartbeat heartbeat) return CreateLimiter("node:" + heartbeat.Node, 8, 2);
            var ip = context.Connection.RemoteIpAddress;
            var bucket = (ip?.MapToIPv6().GetHashCode() ?? 0) & 63;
            return CreateLimiter("public:" + bucket, 24, 8);
        }));
});
var app = builder.Build();
using var matchmaker = new Matchmaker(configPath, app.Services.GetRequiredService<ILogger<MatchQueue>>(), privateInvitations: discord == null);
using var heartbeatReaders = new SemaphoreSlim(16);
app.Use(async (context, next) =>
{
    context.Response.Headers.CacheControl = "no-store";
    var remote = context.Connection.RemoteIpAddress;
    if (remote?.IsIPv4MappedToIPv6 == true) remote = remote.MapToIPv4();
    if (!context.Request.IsHttps && (remote is null || !IPAddress.IsLoopback(remote)))
    {
        context.Response.StatusCode = StatusCodes.Status403Forbidden;
        return;
    }
    try { await next(); }
    catch (BadHttpRequestException error) when (!context.Response.HasStarted)
    {
        context.Response.StatusCode = error.StatusCode;
    }
    catch (Exception error) when (!context.Response.HasStarted &&
        error is IOException or UnauthorizedAccessException or JsonException or InvalidDataException)
    {
        context.Response.StatusCode = StatusCodes.Status503ServiceUnavailable;
    }
});
app.Use(async (context, next) =>
{
    if (HttpMethods.IsPost(context.Request.Method) &&
        (context.Request.Path.Equals("/v3/node/heartbeat", StringComparison.OrdinalIgnoreCase) ||
         context.Request.Path.Equals("/v3/node/heartbeat/", StringComparison.OrdinalIgnoreCase)))
    {
        context.Items["HeartbeatError"] = await ReadHeartbeat(context, matchmaker, heartbeatReaders);
    }
    await next();
});
app.UseRateLimiter();
discord?.Map(app);

app.MapGet("/healthz", () => Results.Json(Matchmaker.Contract, Matchmaker.JsonOptions));
app.MapGet("/v3/maps", () => Results.Json(new { Matchmaker.Contract.Build, Levels = MatchQueue.AllowedMaps() }, Matchmaker.JsonOptions));
app.MapPost("/v1/join", () => Results.Json(new { message = "Online API v1 is retired. Update the matched client bundle." }, statusCode: 410));
app.MapPost("/v2/{**path}", () => Results.Json(new { message = "Online API v2 is retired. Update the matched client bundle." }, statusCode: 410));
PlayerEndpoints.Map(app, matchmaker, discord == null ? null : sessions);

app.MapPost("/v3/node/heartbeat", (HttpContext context) =>
{
    if (context.Items[typeof(Heartbeat)] is not Heartbeat heartbeat)
        return Results.StatusCode(context.Items["HeartbeatError"] is int status ? status : StatusCodes.Status403Forbidden);
    var reply = matchmaker.RecordAuthenticated(heartbeat, UnixTime());
    return reply is null ? Results.StatusCode(403) : Results.Json(reply, Matchmaker.JsonOptions);
});

using var refreshStop = CancellationTokenSource.CreateLinkedTokenSource(app.Lifetime.ApplicationStopping);
var refresh = matchmaker.RefreshAdmissionFilesAsync(refreshStop.Token);
try
{
    await app.RunAsync();
}
finally
{
    await refreshStop.CancelAsync();
    try { await refresh; }
    catch (OperationCanceledException) when (refreshStop.IsCancellationRequested) { }
}

return 0;

static RateLimitPartition<TKey> CreateLimiter<TKey>(TKey key, int burst, int rate) where TKey : notnull =>
    RateLimitPartition.GetTokenBucketLimiter(key, _ => new()
    {
        TokenLimit = burst, TokensPerPeriod = rate, ReplenishmentPeriod = TimeSpan.FromSeconds(1),
        AutoReplenishment = true, QueueLimit = 0
    });

static long UnixTime() => DateTimeOffset.UtcNow.ToUnixTimeSeconds();

static async Task<int> ReadHeartbeat(HttpContext context, Matchmaker matchmaker, SemaphoreSlim readers)
{
    var request = context.Request;
    var signature = request.Headers["X-Vector-Heartbeat"];
    if (signature.Count != 1 || !Matchmaker.ValidSignature(signature[0])) return StatusCodes.Status403Forbidden;
    if (!request.HasJsonContentType()) return StatusCodes.Status415UnsupportedMediaType;
    if (request.ContentLength > maximumHeartbeatBytes) return StatusCodes.Status413PayloadTooLarge;
    if (context.Features.Get<IHttpMaxRequestBodySizeFeature>() is { IsReadOnly: false } limit)
        limit.MaxRequestBodySize = maximumHeartbeatBytes;
    if (!readers.Wait(0)) return StatusCodes.Status429TooManyRequests;
    try
    {
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(request.HttpContext.RequestAborted);
        deadline.CancelAfter(TimeSpan.FromSeconds(2));
        var state = await JsonSerializer.DeserializeAsync<Heartbeat>(request.BodyReader, Matchmaker.JsonOptions, deadline.Token);
        if (state is null || !matchmaker.AuthenticateHeartbeat(state, signature[0]!, UnixTime()))
            return StatusCodes.Status403Forbidden;
        context.Items[typeof(Heartbeat)] = state;
        return StatusCodes.Status200OK;
    }
    catch (BadHttpRequestException error) { return error.StatusCode; }
    catch (JsonException) { return StatusCodes.Status400BadRequest; }
    catch (OperationCanceledException) { return StatusCodes.Status408RequestTimeout; }
    finally { readers.Release(); }
}