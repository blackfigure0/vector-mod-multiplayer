namespace VectorMaster;

internal static class PlayerEndpoints
{
    public static void Map(WebApplication app, Matchmaker matchmaker, DiscordSessions? sessions)
    {
        app.MapPost("/v3/directory", (DirectoryRequest request, HttpRequest http) =>
        {
            if (!Matchmaker.Compatible(request.Api, request.Protocol, request.Build, request.Resources))
                return Results.Conflict(new { message = "Update Vector Multiplayer to connect." });
            if (AdmissionFailure(http, request.Invite, out _, out _) is { } denial) return denial;
            return Results.Json(new { nodes = matchmaker.Directory(UnixTime()) }, Matchmaker.JsonOptions);
        });

        app.MapPost("/v3/join", (JoinRequest request, HttpRequest http) =>
        {
            if (!Matchmaker.Compatible(request.Api, request.Protocol, request.Build, request.Resources))
                return Results.Conflict(new { message = "Update Vector Multiplayer to connect." });
            if (!Matchmaker.ValidId(request.Node)) return Results.BadRequest();
            if (AdmissionFailure(http, request.Invite, out var player, out var nickname) is { } denial) return denial;
            var reply = matchmaker.Choose(player, request.Node!, request.Instance, request.Assignment, UnixTime(), out var failure, nickname);
            if (reply is not null) return Results.Json(reply, Matchmaker.JsonOptions);
            var (status, code) = failure switch
            {
                JoinFailure.Banned => (403, "online_banned"),
                JoinFailure.UnknownNode => (404, "node_not_found"),
                JoinFailure.Full => (503, "room_full"),
                JoinFailure.Closed => (503, "room_closed"),
                _ => (503, "node_unavailable")
            };
            return Results.Json(new { code }, statusCode: status);
        });

        app.MapPost("/v3/lobbies", (LobbyDirectoryRequest request, HttpRequest http) =>
        {
            if (!Matchmaker.Compatible(request.Api, request.Protocol, request.Build, request.Resources))
                return Results.Conflict(new { message = "Update Vector Multiplayer to connect." });
            if (AdmissionFailure(http, request.Invite, out _, out _) is { } denial) return denial;
            return Results.Json(matchmaker.Lobbies(request.Page, UnixTime()), Matchmaker.JsonOptions);
        });

        app.MapPost("/v3/lobby/resolve", (LobbyCodeRequest request, HttpRequest http) =>
        {
            if (!Matchmaker.Compatible(request.Api, request.Protocol, request.Build, request.Resources))
                return Results.Conflict(new { message = "Update Vector Multiplayer to connect." });
            if (AdmissionFailure(http, request.Invite, out var player, out _) is { } denial) return denial;
            var now = UnixTime();
            if (!matchmaker.MayResolveLobbyCode(player, now)) return Results.StatusCode(429);
            var lobby = matchmaker.ResolveLobbyCode(request.Code, now);
            if (lobby is null) return Results.NotFound(new { code = "lobby_code_not_found" });
            return Results.Json(lobby, Matchmaker.JsonOptions);
        });

        app.MapPost("/v3/queue", (QueueRequest request, HttpRequest http) =>
        {
            if (!Matchmaker.Compatible(request.Api, request.Protocol, request.Build, request.Resources))
                return Results.Conflict(new { message = "Update Vector Multiplayer to connect." });
            if (AdmissionFailure(http, request.Invite, out var player, out _) is { } denial) return denial;
            return Results.Json(matchmaker.Queue(player, request, UnixTime()), Matchmaker.JsonOptions);
        });

        static long UnixTime() => DateTimeOffset.UtcNow.ToUnixTimeSeconds();

        IResult? AdmissionFailure(HttpRequest http, string? invite, out string player, out string? nickname)
        {
            nickname = null;
            if (http.Headers.ContainsKey("Authorization") || sessions != null)
            {
                var profile = sessions?.Profile(DiscordLogin.Bearer(http));
                player = profile?.Player ?? "";
                nickname = profile?.Nickname;
                if (player.Length == 0 || invite != null)
                    return Results.Json(new { code = "session_expired" }, statusCode: 401);
                return matchmaker.IsBanned(player) ? Results.Json(new { code = "online_banned" }, statusCode: 403) : null;
            }
            return matchmaker.Admit(invite, out player) switch
            {
                InvitationAdmission.Accepted => null,
                InvitationAdmission.Banned => Results.Json(new { code = "online_banned" }, statusCode: 403),
                _ => Results.StatusCode(403)
            };
        }
    }
}