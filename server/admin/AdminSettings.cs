using System.Text.Json;
using System.Text.Json.Nodes;

namespace VectorAdmin;

internal sealed record AdminNode(string Id, string AdminFile, string StatusFile, string? DetailFile);

internal sealed record AdminSettings(int Port, string PasswordFile, string InviteFile, string PolicyFile,
    string AuditFile, Uri MasterHealth, AdminNode[] Nodes)
{
    internal string PendingAuditFile => AuditFile + ".pending";

    internal static AdminSettings Load(string file)
    {
        var directory = Path.GetDirectoryName(Path.GetFullPath(file))!;
        string Resolve(string path) => Path.GetFullPath(path, directory);
        var config = AdminFiles.Read(file, 65536).Deserialize<StoredSettings>(AdminFiles.JsonOptions)
            ?? throw new InvalidDataException("Expected an admin configuration object.");
        if (config.Port is < 0 or > 65535 || config.Nodes is not { Length: >= 1 and <= 16 })
            throw new InvalidDataException("Invalid port or node count.");
        if (!Uri.TryCreate(config.MasterHealth, UriKind.Absolute, out var master) ||
            !string.IsNullOrEmpty(master.UserInfo + master.Query + master.Fragment) ||
            master.AbsolutePath != "/healthz" ||
            !(master.Scheme == "https" || (master.Scheme == "http" && master.IsLoopback)))
            throw new InvalidDataException("Set master_health to the master's /healthz URL. HTTP requires loopback.");

        var nodes = config.Nodes.Select(node => new AdminNode(node.Id, Resolve(node.AdminFile),
            Resolve(node.StatusFile), node.DetailFile is null ? null : Resolve(node.DetailFile))).ToArray();
        if (nodes.Any(node => !AdminFiles.ValidId(node.Id)) ||
            nodes.Select(node => node.Id).Distinct(StringComparer.Ordinal).Count() != nodes.Length)
            throw new InvalidDataException("Node identifiers must be valid and unique.");
        var paths = new HashSet<string>(OperatingSystem.IsWindows() ? StringComparer.OrdinalIgnoreCase : StringComparer.Ordinal);
        void AddPath(string path)
        {
            if (!paths.Add(path)) throw new InvalidDataException("Admin configuration file paths must be distinct.");
        }
        foreach (var path in new[] { Path.GetFullPath(file),
            Resolve(config.PasswordFile), Resolve(config.InviteFile), Resolve(config.PolicyFile),
            Resolve(config.AuditFile), Resolve(config.AuditFile) + ".lock", Resolve(config.AuditFile) + ".pending" })
            AddPath(path);
        foreach (var node in nodes)
        {
            AddPath(node.AdminFile);
            AddPath(node.AdminFile + ".master");
            AddPath(node.StatusFile);
            if (node.DetailFile is not null) AddPath(node.DetailFile);
        }
        return new(config.Port, Resolve(config.PasswordFile), Resolve(config.InviteFile),
            Resolve(config.PolicyFile), Resolve(config.AuditFile), master, nodes);
    }

    private sealed record StoredSettings(int Port, string PasswordFile, string InviteFile, string PolicyFile,
        string AuditFile, string MasterHealth, AdminNode[] Nodes);
}

internal static class AdminFiles
{
    internal static readonly JsonSerializerOptions JsonOptions = new(JsonSerializerDefaults.Web)
    {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower,
        MaxDepth = 12
    };

    internal static bool ValidId(string? value) => value is { Length: >= 1 and <= 64 } &&
        value.All(c => c is >= 'a' and <= 'z' or >= '0' and <= '9' or '-');

    internal static bool IsHex(string? value, int length) => value?.Length == length &&
        value.All(c => c is >= 'a' and <= 'f' or >= '0' and <= '9');

    internal static FileStream OpenRead(string path) =>
        new(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);

    internal static JsonObject Read(string path, int maximumBytes)
        => Parse(ReadBytes(path, maximumBytes));

    internal static JsonObject Read(string path, int maximumBytes, out string revision)
    {
        var bytes = ReadBytes(path, maximumBytes);
        revision = Digest(bytes);
        return Parse(bytes);
    }

    internal static string ReadRevision(string path, int maximumBytes) => Digest(ReadBytes(path, maximumBytes));

    internal static string Digest(byte[] bytes) =>
        Convert.ToHexStringLower(System.Security.Cryptography.SHA256.HashData(bytes));

    private static byte[] ReadBytes(string path, int maximumBytes)
    {
        using var stream = OpenRead(path);
        if (stream.Length is 0 || stream.Length > maximumBytes)
            throw new InvalidDataException("An administrative state file has an invalid size.");
        var bytes = new byte[(int)stream.Length];
        stream.ReadExactly(bytes);
        return bytes;
    }

    private static JsonObject Parse(byte[] bytes) =>
        JsonNode.Parse(bytes, documentOptions: new() { MaxDepth = JsonOptions.MaxDepth }) as JsonObject
            ?? throw new InvalidDataException("Expected an administrative state object.");

    internal static void Write(string path, byte[] bytes, int maximumBytes, bool replaceExisting = true)
    {
        if (bytes.Length > maximumBytes) throw new AdminConflict("The server's state file limit would be exceeded.");
        var temporary = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        var options = new FileStreamOptions { Mode = FileMode.CreateNew, Access = FileAccess.Write };
        if (!OperatingSystem.IsWindows()) options.UnixCreateMode = UnixFileMode.UserRead | UnixFileMode.UserWrite;
        try
        {
            using (var stream = new FileStream(temporary, options))
            {
                stream.Write(bytes);
                stream.Flush(flushToDisk: true);
            }
            if (!OperatingSystem.IsWindows() && replaceExisting)
                File.SetUnixFileMode(temporary, File.GetUnixFileMode(path));
            File.Move(temporary, path, overwrite: replaceExisting);
        }
        finally
        {
            File.Delete(temporary);
        }
    }
}

internal sealed class AdminConflict(string message) : Exception(message);