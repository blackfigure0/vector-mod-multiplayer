using System.Net.Http.Json;
using System.Text.Json;

namespace VectorAdmin;

internal sealed class MasterHealth(IHttpClientFactory clients, Uri endpoint)
{
    private static readonly TimeSpan RefreshInterval = TimeSpan.FromSeconds(5);
    private readonly object gate = new();
    private Task<string?>? check;
    private long nextCheck;

    internal Task<string?> GetVersionAsync(bool refresh)
    {
        lock (gate)
        {
            var now = Environment.TickCount64;
            if (check is null || (check.IsCompleted && (refresh || now >= nextCheck)))
            {
                nextCheck = now + (long)RefreshInterval.TotalMilliseconds;
                check = ProbeAsync();
            }
            return check;
        }
    }

    private async Task<string?> ProbeAsync()
    {
        try
        {
            using var client = clients.CreateClient("master");
            client.MaxResponseContentBufferSize = 4096;
            using var response = await client.GetAsync(endpoint);
            if (response.IsSuccessStatusCode)
            {
                var contract = await response.Content.ReadFromJsonAsync<MasterContract>(AdminFiles.JsonOptions);
                if (contract is { Api: > 0, Protocol: > 0 } && AdminFiles.IsHex(contract.Build, 64))
                    return $"API {contract.Api} / protocol {contract.Protocol} / build {contract.Build[..12]}";
            }
        }
        catch (Exception error) when (error is HttpRequestException or OperationCanceledException or JsonException)
        {
            return null;
        }
        return null;
    }

    private sealed record MasterContract(int Api, int Protocol, string Build);
}