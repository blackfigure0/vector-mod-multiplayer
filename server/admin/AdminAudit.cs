using System.Text;
using System.Text.Json;

namespace VectorAdmin;

internal sealed class AdminAudit(AdminSettings settings, IReadOnlyDictionary<string, int> stateLimits)
{
    private const int AuditWindow = 65536;
    private const int JournalLimit = 65536;

    private sealed record PendingChange(AuditEvent Event, string File, string Before, string After);

    internal void Save(AuditEvent entry, string file, string before, byte[] bytes)
    {
        var limit = stateLimits[file];
        if (AdminFiles.ReadRevision(file, limit) != before)
            throw new AdminConflict("The state changed on disk. Refresh the panel and try again.");

        var change = new PendingChange(entry, file, before, AdminFiles.Digest(bytes));
        AdminFiles.Write(settings.PendingAuditFile, JsonSerializer.SerializeToUtf8Bytes(change, AdminFiles.JsonOptions),
            JournalLimit, replaceExisting: false);
        Append(entry);
        try
        {
            AdminFiles.Write(file, bytes, limit);
        }
        catch (Exception error) when (AdminStore.IsStateError(error) || error is AdminConflict)
        {
            Recover();
            throw;
        }
        try
        {
            Append(entry with { State = "saved" });
            File.Delete(settings.PendingAuditFile);
        }
        catch (Exception error) when (AdminStore.IsStateError(error))
        {
            throw new AdminConflict("The change was saved. Its action history will be reconciled before the next change or on restart.");
        }
    }

    internal void Recover()
    {
        PendingChange? change;
        try
        {
            change = AdminFiles.Read(settings.PendingAuditFile, JournalLimit)
                .Deserialize<PendingChange>(AdminFiles.JsonOptions);
        }
        catch (FileNotFoundException)
        {
            return;
        }
        if (change is not { Event.State: "requested", File: not null } || !ValidEntry(change.Event) ||
            !stateLimits.TryGetValue(change.File, out var limit) || !AdminFiles.IsHex(change.Before, 64) ||
            !AdminFiles.IsHex(change.After, 64) || change.Before == change.After)
            throw new InvalidDataException("Invalid pending action.");

        var current = AdminFiles.ReadRevision(change.File, limit);
        var state = current == change.After ? "saved" : current == change.Before ? "failed" :
            throw new InvalidDataException("The pending action's state file differs from both recorded versions.");
        var outcome = change.Event with { State = state };
        if (ReadEvents(out _).TryGetValue(change.Event.Id, out var recorded))
        {
            if (recorded == change.Event) Append(outcome);
            else if (recorded != outcome) throw new InvalidDataException("The pending action conflicts with its audit records.");
            else Flush();
        }
        else
        {
            Append(change.Event);
            Append(outcome);
        }
        File.Delete(settings.PendingAuditFile);
    }

    internal AuditEvent[] ReadHistory(List<string> problems)
    {
        var actions = ReadEvents(out var damaged);
        if (damaged) problems.Add("Some action history records could not be read.");
        return actions.Values.OrderByDescending(entry => entry.Time).Take(40).ToArray();
    }

    private void Append(AuditEvent entry)
    {
        var options = new FileStreamOptions { Mode = FileMode.OpenOrCreate, Access = FileAccess.ReadWrite, Share = FileShare.Read };
        if (!OperatingSystem.IsWindows()) options.UnixCreateMode = UnixFileMode.UserRead | UnixFileMode.UserWrite;
        using var stream = new FileStream(settings.AuditFile, options);
        if (stream.Length != 0)
        {
            stream.Seek(-1, SeekOrigin.End);
            if (stream.ReadByte() != '\n') stream.WriteByte((byte)'\n');
        }
        var line = JsonSerializer.SerializeToUtf8Bytes(entry, AdminFiles.JsonOptions);
        stream.Write(line);
        stream.WriteByte((byte)'\n');
        stream.Flush(flushToDisk: true);
    }

    private void Flush()
    {
        using var stream = new FileStream(settings.AuditFile, FileMode.Open, FileAccess.Write, FileShare.Read);
        stream.Flush(flushToDisk: true);
    }

    private Dictionary<string, AuditEvent> ReadEvents(out bool damaged)
    {
        var actions = new Dictionary<string, AuditEvent>(StringComparer.Ordinal);
        damaged = false;
        FileStream stream;
        try { stream = AdminFiles.OpenRead(settings.AuditFile); }
        catch (FileNotFoundException) { return actions; }
        using var reader = new StreamReader(stream, Encoding.UTF8);
        var start = Math.Max(0, stream.Length - AuditWindow);
        if (start != 0)
        {
            stream.Position = start - 1;
            if (stream.ReadByte() != '\n') reader.ReadLine();
        }
        while (reader.ReadLine() is { } line)
        {
            if (string.IsNullOrWhiteSpace(line)) continue;
            try
            {
                var entry = JsonSerializer.Deserialize<AuditEvent>(line, AdminFiles.JsonOptions);
                if (entry is null || !ValidEntry(entry)) throw new JsonException();
                actions[entry.Id] = entry;
            }
            catch (JsonException)
            {
                damaged = true;
            }
        }
        return actions;
    }

    private static bool ValidEntry(AuditEvent entry) => AdminFiles.IsHex(entry.Id, 32) && entry.Action is not null &&
        entry.Target is not null && entry.Reason is not null && entry.State is "requested" or "saved" or "failed";
}