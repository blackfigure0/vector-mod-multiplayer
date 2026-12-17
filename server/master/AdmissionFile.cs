using System.Diagnostics;
using System.Diagnostics.Metrics;
using System.Text.Json;

namespace VectorMaster;

internal static class AdmissionMetrics
{
    private static readonly Meter Meter = new("VectorMaster.Admission");
    public static readonly Histogram<double> ReadDuration = Meter.CreateHistogram<double>("policy.read.duration", "ms");
}

internal sealed class AdmissionFile<T>(string name, Func<T> read) where T : class
{
    private static readonly TimeSpan RefreshInterval = TimeSpan.FromMilliseconds(250);
    private static readonly TimeSpan MaximumAge = TimeSpan.FromSeconds(1);

    private sealed record Snapshot(T Value, long ReadStarted);

    private Snapshot? snapshot;

    public T Current() => CurrentOrNull() ?? throw new InvalidDataException("Admission file unavailable: " + name);

    public T? CurrentOrNull()
    {
        var current = Volatile.Read(ref snapshot);
        return current is not null && Stopwatch.GetElapsedTime(current.ReadStarted) < MaximumAge ? current.Value : null;
    }

    public void Refresh()
    {
        var start = Stopwatch.GetTimestamp();
        var valid = false;
        try
        {
            Volatile.Write(ref snapshot, new(read(), start));
            valid = true;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException or InvalidDataException)
        {
            Volatile.Write(ref snapshot, null);
        }
        finally
        {
            AdmissionMetrics.ReadDuration.Record(Stopwatch.GetElapsedTime(start).TotalMilliseconds,
                new KeyValuePair<string, object?>("file", name),
                new KeyValuePair<string, object?>("valid", valid));
        }
    }

    public async Task RunAsync(CancellationToken stopping)
    {
        using var timer = new PeriodicTimer(RefreshInterval);
        do
        {
            if (stopping.IsCancellationRequested) return;
            Refresh();
        } while (await timer.WaitForNextTickAsync(stopping));
    }
}