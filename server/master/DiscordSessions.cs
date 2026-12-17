using System.Security.Cryptography;
using System.Text;

namespace VectorMaster;

internal sealed record DiscordStart(string Device, string Request);
internal sealed record DiscordPoll(string Status, string? Session = null, string? Remembered = null);
internal sealed record DiscordDevice(string? Device);
internal sealed record DiscordReturn(string? Device, string? Code, bool Remember = false);
internal sealed record DiscordBegin(int Api, int Protocol, string? Build, string? Resources, string? Callback);

internal sealed class DiscordSessions(TimeProvider clock, RememberedDevices? devices = null)
{
    private const int PendingLimit = 512;
    private const int SessionLimit = 4096;

    private sealed class Pending(string request, string callback, DateTimeOffset expires)
    {
        public string Request { get; } = request;
        public string Callback { get; } = callback;
        public DateTimeOffset Expires { get; } = expires;
        public bool Claimed { get; set; }
        public DiscordProfile? Profile { get; set; }
        public string? ReturnHash { get; set; }
    }

    private readonly Dictionary<string, Pending> pending = new();
    private readonly Dictionary<string, (DiscordProfile Profile, DateTimeOffset Expires, string? Device)> sessions = new();
    private readonly Lock gate = new();

    private static string Secret() => Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(32));
    private static string Hash(string value) => Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(value)));

    public static bool ValidCallback(string? callback) =>
        Uri.TryCreate(callback, UriKind.Absolute, out var uri) && uri.Scheme == "http" &&
        uri.Host == "127.0.0.1" && uri.Port is >= 1024 and <= 65535 &&
        uri.UserInfo.Length == 0 && uri.Query.Length == 0 && uri.Fragment.Length == 0 &&
        uri.AbsolutePath.StartsWith("/discord/", StringComparison.Ordinal) && uri.AbsolutePath.Length == 41 &&
        uri.AbsolutePath[9..].All(c => c is >= '0' and <= '9' or >= 'a' and <= 'f') &&
        callback == $"http://127.0.0.1:{uri.Port}{uri.AbsolutePath}";

    private readonly Lock deviceWrites = new();

    private void Expire(DateTimeOffset now)
    {
        foreach (var key in pending.Where(x => x.Value.Expires <= now).Select(x => x.Key).ToArray())
            pending.Remove(key);
        foreach (var key in sessions.Where(x => x.Value.Expires <= now).Select(x => x.Key).ToArray())
            sessions.Remove(key);
    }

    public DiscordStart? Start(string callback)
    {
        if (!ValidCallback(callback)) return null;
        lock (gate)
        {
            var now = clock.GetUtcNow();
            Expire(now);
            if (pending.Count >= PendingLimit || sessions.Count + pending.Count >= SessionLimit) return null;
            var device = Secret();
            var request = Secret();
            pending.Add(Hash(device), new Pending(Hash(request), callback, now.AddMinutes(3)));
            return new(device, request);
        }
    }

    public string? Claim(string? request)
    {
        if (!Matchmaker.ValidSignature(request)) return null;
        var digest = Hash(request!);
        lock (gate)
        {
            var pair = pending.FirstOrDefault(x => x.Value.Request == digest);
            if (pair.Value is null || pair.Value.Claimed || pair.Value.Expires <= clock.GetUtcNow()) return null;
            pair.Value.Claimed = true;
            return pair.Key;
        }
    }

    public string? Complete(string key, string discordId, string? nickname = null)
    {
        if (discordId.Length is < 1 or > 20 || discordId[0] == '0' || !discordId.All(char.IsAsciiDigit)
            || !ulong.TryParse(discordId, out _)) return null;
        lock (gate)
        {
            if (!pending.TryGetValue(key, out var login) || !login.Claimed || login.Profile != null
                || login.Expires <= clock.GetUtcNow()) return null;
            login.Profile = new("discord-" + Hash("vector:discord:" + discordId)[..48], nickname);
            var code = Secret();
            login.ReturnHash = Hash(code);
            return login.Callback + "?code=" + code;
        }
    }

    public DiscordPoll Poll(string? device, string? code = null, bool remember = false)
    {
        if (!remember || devices == null) return Redeem(device, code, false);
        lock (deviceWrites) return Redeem(device, code, true);
    }

    private DiscordPoll Redeem(string? device, string? code, bool remember)
    {
        if (!Matchmaker.ValidSignature(device)) return new("expired");
        var key = Hash(device!);
        DiscordProfile player;
        lock (gate)
        {
            if (!pending.TryGetValue(key, out var login) || login.Expires <= clock.GetUtcNow()) return new("expired");
            if (login.Profile == null || !Matchmaker.ValidSignature(code) || login.ReturnHash != Hash(code!))
                return new("pending");
            player = login.Profile;
            if (!remember)
            {
                pending.Remove(key);
                return Issue(player, null);
            }
            if (devices!.Full) return new("device_store_full");
            login.ReturnHash = null;
        }
        var token = Secret();
        var digest = Hash(token);
        try
        {
            devices!.Add(digest, player);
        }
        catch
        {
            lock (gate) pending.Remove(key);
            throw;
        }
        lock (gate)
        {
            if (pending.Remove(key, out var login) && login.Expires > clock.GetUtcNow())
                return Issue(player, digest) with { Remembered = token };
        }
        devices.Remove(digest);
        return new("expired");
    }

    private DiscordPoll Issue(DiscordProfile player, string? digest)
    {
        var session = Secret();
        sessions.Add(Hash(session), (player, clock.GetUtcNow().AddHours(4), digest));
        return new("authorized", session);
    }

    public DiscordPoll Resume(string? token)
    {
        if (!Matchmaker.ValidSignature(token)) return new("expired");
        var digest = Hash(token!);
        lock (gate)
        {
            if (devices == null) return new("unavailable");
            if (devices.Profile(digest) is not { } player) return new("expired");
            var now = clock.GetUtcNow();
            Expire(now);
            if (sessions.Count + pending.Count >= SessionLimit) return new("busy");
            return Issue(player, digest);
        }
    }

    public void Forget(string? token)
    {
        if (!Matchmaker.ValidSignature(token)) return;
        var digest = Hash(token!);
        lock (deviceWrites)
        {
            if (devices == null) throw new IOException("Device storage is unavailable.");
            devices.Remove(digest);
            lock (gate)
            {
                foreach (var key in sessions.Where(x => x.Value.Device == digest).Select(x => x.Key).ToArray())
                    sessions.Remove(key);
            }
        }
    }

    public string? Player(string? session) => Profile(session)?.Player;

    public DiscordProfile? Profile(string? session)
    {
        if (!Matchmaker.ValidSignature(session)) return null;
        lock (gate)
            return sessions.TryGetValue(Hash(session!), out var entry) && entry.Expires > clock.GetUtcNow()
                ? entry.Profile : null;
    }

    public void Cancel(string? device)
    {
        if (Matchmaker.ValidSignature(device)) Abort(Hash(device!));
    }

    public string? Abort(string key)
    {
        lock (gate) return pending.Remove(key, out var login) ? login.Callback : null;
    }

    public void Logout(string? session)
    {
        if (Matchmaker.ValidSignature(session))
            lock (gate) sessions.Remove(Hash(session!));
    }
}