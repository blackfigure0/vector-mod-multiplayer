using System.Net.Http.Headers;
using System.Text.Json;
using Microsoft.AspNetCore.Authentication;
using Microsoft.AspNetCore.Authentication.OAuth;
using Microsoft.AspNetCore.DataProtection;

namespace VectorMaster;

internal sealed class DiscordLogin(string origin, string clientId, string clientSecret, DiscordSessions sessions)
{
    private const string Scheme = "Discord";
    private const string Flow = "flow";
    private const string Callback = "/signin-discord";
    private const string Login = "/v3/discord/login";
    private const string Api = "https://discord.com/api/v10";

    public static DiscordLogin? FromEnvironment(DiscordSessions sessions, Func<string, string?> read)
    {
        var enabled = read("DISCORD_ENABLED");
        if (enabled != null)
        {
            if (!bool.TryParse(enabled, out var useDiscord))
                throw new InvalidDataException("DISCORD_ENABLED must be true or false.");
            if (!useDiscord) return null;
        }

        var url = read("VECTOR_DISCORD_ORIGIN");
        var id = read("VECTOR_DISCORD_CLIENT_ID");
        var file = read("VECTOR_DISCORD_CLIENT_SECRET_FILE");
        if (!Uri.TryCreate(url, UriKind.Absolute, out var uri) || uri.Scheme != "https" ||
            uri.UserInfo.Length != 0 || url != uri.GetLeftPart(UriPartial.Authority) ||
            id is not { Length: > 0 and <= 20 } || !id.All(char.IsAsciiDigit) || string.IsNullOrWhiteSpace(file))
            throw new InvalidDataException("Configure the Discord HTTPS origin, application ID and secret file.");
        var secret = File.ReadAllText(file).Trim();
        if (string.IsNullOrWhiteSpace(secret)) throw new InvalidDataException("Discord application secret is missing.");
        return new(url, id, secret, sessions);
    }

    public void Configure(WebApplicationBuilder builder, HttpMessageHandler? backchannel = null)
    {
        builder.Logging.AddFilter("Microsoft.AspNetCore.Hosting.Diagnostics", LogLevel.Warning);
        builder.Logging.AddFilter("Microsoft.AspNetCore.Authentication", LogLevel.None);
        builder.Services.AddDataProtection().UseEphemeralDataProtectionProvider();
        builder.Services.AddAuthentication().AddCookie("Transient").AddOAuth(Scheme, options =>
        {
            options.ClientId = clientId;
            options.ClientSecret = clientSecret;
            options.SignInScheme = "Transient";
            options.AuthorizationEndpoint = "https://discord.com/oauth2/authorize";
            options.TokenEndpoint = Api + "/oauth2/token";
            options.UserInformationEndpoint = Api + "/users/@me";
            options.CallbackPath = Callback;
            options.UsePkce = true;
            options.SaveTokens = false;
            options.Scope.Add("identify");
            options.RemoteAuthenticationTimeout = TimeSpan.FromMinutes(3);
            options.BackchannelTimeout = TimeSpan.FromSeconds(10);
            options.BackchannelHttpHandler = backchannel ?? new HttpClientHandler { AllowAutoRedirect = false };
            options.Events.OnCreatingTicket = Identify;
            options.Events.OnTicketReceived = async context =>
            {
                context.HandleResponse();
                var properties = context.Properties!.Items;
                if (sessions.Complete(properties[Flow]!, properties["subject"]!, properties["nickname"]) is not { } target)
                {
                    await Rejected(context.HttpContext);
                    return;
                }
                context.Response.StatusCode = 302;
                context.Response.Headers.Location = target;
            };
            options.Events.OnRemoteFailure = async context =>
            {
                context.HandleResponse();
                if (context.Properties?.Items.TryGetValue(Flow, out var key) == true && key != null &&
                    sessions.Abort(key) is { } target)
                {
                    context.Response.StatusCode = 302;
                    context.Response.Headers.Location = target + (context.Request.Query["error"] == "access_denied"
                        ? "?error=denied" : "?error=failed");
                    return;
                }
                await Rejected(context.HttpContext);
            };
        });
    }

    private async Task Identify(OAuthCreatingTicketContext context)
    {
        using var request = new HttpRequestMessage(HttpMethod.Get, context.Options.UserInformationEndpoint);
        request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", context.AccessToken);
        var client = context.Backchannel;
        try
        {
            using var reply = await client.SendAsync(request, context.HttpContext.RequestAborted);
            reply.EnsureSuccessStatusCode();
            using var user = await reply.Content.ReadFromJsonAsync<JsonDocument>();
            context.Properties.Items["subject"] = user?.RootElement.GetProperty("id").GetString()
                ?? throw new InvalidDataException("Missing Discord identity.");
            context.Properties.Items["nickname"] = DiscordName.Read(user.RootElement);
        }
        finally
        {
            using var body = new FormUrlEncodedContent(new Dictionary<string, string>
            {
                ["client_id"] = clientId, ["client_secret"] = clientSecret,
                ["token"] = context.AccessToken!, ["token_type_hint"] = "access_token"
            });
            using var revoked = await client.PostAsync(Api + "/oauth2/token/revoke", body);
            revoked.EnsureSuccessStatusCode();
        }
    }

    private static Task Rejected(HttpContext context)
    {
        context.Response.StatusCode = 400;
        return context.Response.WriteAsync("Discord sign-in failed, expired or was cancelled. Return to Vector and try again.");
    }

    public static string? Bearer(HttpRequest request)
    {
        var header = request.Headers.Authorization.ToString();
        return header.StartsWith("Bearer ", StringComparison.Ordinal) ? header[7..] : null;
    }

    public void Map(WebApplication app)
    {
        app.Use(async (context, next) =>
        {
            var request = context.Request;
            if (request.Path.StartsWithSegments("/v3/discord") || request.Path.Equals(Callback, StringComparison.OrdinalIgnoreCase))
            {
                if (!request.IsHttps || "https://" + request.Host.Value != origin || request.PathBase.HasValue)
                {
                    context.Response.StatusCode = 400;
                    return;
                }
                context.Response.Headers.CacheControl = "no-store";
                context.Response.Headers["Referrer-Policy"] = "no-referrer";
                context.Response.Headers.ContentSecurityPolicy = "default-src 'none'; frame-ancestors 'none'; base-uri 'none'";
            }
            await next();
        });
        app.UseAuthentication();
        app.MapPost("/v3/discord/start", (DiscordBegin request) =>
        {
            if (!Matchmaker.Compatible(request.Api, request.Protocol, request.Build, request.Resources))
                return Results.Conflict();
            if (!DiscordSessions.ValidCallback(request.Callback)) return Results.BadRequest();
            return sessions.Start(request.Callback!) is { } flow
                ? Results.Json(new { flow.Device, Url = origin + Login + "?request=" + flow.Request })
                : Results.StatusCode(429);
        });
        app.MapPost("/v3/discord/poll", (DiscordReturn request) => Results.Json(sessions.Poll(request.Device, request.Code, request.Remember)));
        app.MapPost("/v3/discord/resume", (HttpRequest request) =>
            Results.Json(sessions.Resume(Bearer(request))));
        app.MapPost("/v3/discord/forget", (HttpRequest request) =>
        {
            sessions.Forget(Bearer(request));
            return Results.Json(new { status = "forgotten" });
        });
        app.MapPost("/v3/discord/cancel", (DiscordDevice request) =>
        {
            sessions.Cancel(request.Device);
            return Results.Json(new { status = "cancelled" });
        });
        app.MapPost("/v3/discord/logout", (HttpRequest request) =>
        {
            sessions.Logout(Bearer(request));
            return Results.Json(new { status = "signed_out" });
        });
        app.MapGet(Login, async (HttpContext context) =>
        {
            var request = context.Request;
            if (request.Query.Count != 1 || sessions.Claim(request.Query["request"].ToString()) is not { } key)
            {
                context.Response.StatusCode = 400;
                await context.Response.WriteAsync("Start Discord sign-in from Vector Multiplayer, then approve access in your browser.");
                return;
            }
            var properties = new AuthenticationProperties { RedirectUri = "/" };
            properties.Items[Flow] = key;
            await context.ChallengeAsync(Scheme, properties);
        });
    }
}