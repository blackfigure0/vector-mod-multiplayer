using System.Net.Http.Json;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace VectorMaster;

internal sealed class HeartbeatAgent(Uri endpoint, byte[] key, string statusFile, string policyFile, HttpClient http)
{
    private const int PolicySizeLimit = 16384;

    public static async Task RunAsync(string file)
    {
        var config = Matchmaker.ReadFile<HeartbeatSettings>(file);
        if (!Uri.TryCreate(config.Endpoint, UriKind.Absolute, out var endpoint) || endpoint.Scheme != "https" ||
            endpoint.UserInfo.Length != 0 || endpoint.Query.Length != 0 || endpoint.Fragment.Length != 0 ||
            endpoint.AbsolutePath != "/v3/node/heartbeat")
            throw new InvalidDataException("Expected an HTTPS heartbeat URL");

        var directory = Path.GetDirectoryName(Path.GetFullPath(file))!;
        using var handler = new HttpClientHandler { AllowAutoRedirect = false };
        if (config.ServerCertificateSha256 is not null)
        {
            if (config.ServerCertificateSha256.Length != 64 || !config.ServerCertificateSha256.All(Uri.IsHexDigit))
                throw new InvalidDataException("Invalid heartbeat server certificate SHA-256 pin");
            var expectedCertificate = Convert.FromHexString(config.ServerCertificateSha256);
            handler.ServerCertificateCustomValidationCallback = (_, certificate, _, errors) =>
                HeartbeatTrust.Matches(certificate, errors, expectedCertificate, DateTime.UtcNow);
        }
        using var http = new HttpClient(handler, disposeHandler: false)
        {
            Timeout = TimeSpan.FromSeconds(3),
            MaxResponseContentBufferSize = PolicySizeLimit
        };
        var agent = new HeartbeatAgent(endpoint, Matchmaker.Key(config.Key),
            Path.GetFullPath(config.StatusFile, directory), Path.GetFullPath(config.AdminFile, directory) + ".master", http);

        using var stopping = new CancellationTokenSource();
        void Stop(PosixSignalContext signal)
        {
            signal.Cancel = true;
            stopping.Cancel();
        }
        using var interrupt = PosixSignalRegistration.Create(PosixSignal.SIGINT, Stop);
        using var quit = PosixSignalRegistration.Create(PosixSignal.SIGQUIT, Stop);
        using var terminate = PosixSignalRegistration.Create(PosixSignal.SIGTERM, Stop);
        await agent.RunAsync(stopping.Token);
    }

    internal async Task RunAsync(CancellationToken stopping)
    {
        using var period = new PeriodicTimer(TimeSpan.FromMilliseconds(500));
        try
        {
            do
            {
                stopping.ThrowIfCancellationRequested();
                try { await SendOnceAsync(stopping); }
                catch (Exception error) when (error is IOException or HttpRequestException or OperationCanceledException
                    or JsonException or InvalidDataException or UnauthorizedAccessException)
                {
                    if (stopping.IsCancellationRequested) return;
                    Console.Error.WriteLine("Heartbeat unavailable");
                }
            } while (await period.WaitForNextTickAsync(stopping));
        }
        catch (OperationCanceledException) when (stopping.IsCancellationRequested) { }
    }

    internal async Task SendOnceAsync(CancellationToken stopping)
    {
        var status = Matchmaker.ReadFile<Heartbeat>(statusFile);
        if (status.Departures is { Length: > DeparturePenalties.BatchLimit })
            status = status with { Departures = status.Departures[..DeparturePenalties.BatchLimit] };
        using var request = new HttpRequestMessage(HttpMethod.Post, endpoint);
        request.Headers.Add("X-Vector-Heartbeat", Matchmaker.Sign(key, Matchmaker.HeartbeatMessage(status)));
        request.Content = JsonContent.Create(status, options: Matchmaker.JsonOptions);
        using var response = await http.SendAsync(request, stopping);
        if (!response.IsSuccessStatusCode)
        {
            Console.Error.WriteLine("Heartbeat rejected with status {0}", (int)response.StatusCode);
            return;
        }

        var bytes = await response.Content.ReadAsByteArrayAsync(stopping);
        if (bytes.Length > PolicySizeLimit) throw new InvalidDataException("Oversized policy response");
        var policy = JsonSerializer.Deserialize<PolicyReply>(bytes, Matchmaker.JsonOptions);
        if (policy is null || policy.Instance != status.Instance || policy.Time != status.Time ||
            policy.Ban is not { Length: <= 128 } || policy.Ban.Any(player => !Matchmaker.ValidId(player)) ||
            (policy.DepartureReceipts is { } receipts && (receipts.Length > DeparturePenalties.BatchLimit ||
                receipts.Any(id => !DeparturePenalties.ValidEventId(id) || status.Departures?.Any(value => value.Id == id) != true))) ||
            (policy.DepartureWarnings is { } warnings && (warnings.Length > status.Players ||
                warnings.Any(value => value is null || !DeparturePenalties.ValidEventId(value.Id) ||
                    !Matchmaker.ValidId(value.Player) || status.Presence?.Any(player => player.Player == value.Player) != true))))
            throw new InvalidDataException("Invalid policy response");

        var central = new Dictionary<string, object?>
        {
            ["master_ban"] = policy.Ban, ["instance"] = policy.Instance, ["time"] = policy.Time,
            ["reservation"] = policy.Reservation
        };
        if (policy.DepartureReceipts is { Length: > 0 }) central["departure_receipts"] = policy.DepartureReceipts;
        if (policy.DepartureWarnings is { Length: > 0 }) central["departure_warnings"] = policy.DepartureWarnings;
        if (policy.DeparturePenaltiesEnabled) central["departure_penalties_enabled"] = true;
        var temporary = policyFile + ".tmp";
        await File.WriteAllTextAsync(temporary, JsonSerializer.Serialize(central, Matchmaker.JsonOptions), stopping);
        stopping.ThrowIfCancellationRequested();
        File.Move(temporary, policyFile, true);
    }
}