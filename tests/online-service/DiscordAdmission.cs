using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Text.Json;
using VectorMaster;

internal sealed class DiscordAdmission(string directory) : IDisposable
{
    private readonly string? server = Environment.GetEnvironmentVariable("VECTOR_TEST_GAME_SERVER");
    private readonly string? probe = Environment.GetEnvironmentVariable("VECTOR_TEST_QUIC_CLIENT");
    private readonly string certificatePath = Path.Combine(directory, "test.pem");
    private Process? game;

    public static Node Node()
    {
        using var udp = new UdpClient(new IPEndPoint(IPAddress.Loopback, 0));
        return new("test", "room", "test", udp.Client.LocalEndPoint!.ToString()!,
            RandomNumberGenerator.GetHexString(64, true), RandomNumberGenerator.GetHexString(64, true), "Test node");
    }

    public async Task<Heartbeat> Start(Node node, X509Certificate2 certificate, RSA key)
    {
        var contract = Matchmaker.Contract;
        if (server == null && probe == null)
            return new Heartbeat(node.Id, 0, 8, true, DateTimeOffset.UtcNow.ToUnixTimeSeconds(), new string('a', 32),
                contract.Api, contract.Protocol, contract.Build, contract.Resources, "mixed");
        if (server == null || probe == null)
            throw new InvalidOperationException("Set both VECTOR_TEST_GAME_SERVER and VECTOR_TEST_QUIC_CLIENT.");
        var config = Path.Combine(directory, "server.json");
        var status = Path.Combine(directory, "status.json");
        File.WriteAllText(certificatePath, certificate.ExportCertificatePem());
        File.WriteAllText(Path.Combine(directory, "key.pem"), key.ExportPkcs8PrivateKeyPem());
        File.WriteAllText(Path.Combine(directory, "admin.json"), """{"accepting":true,"ban":[],"kick":[]}""");
        File.WriteAllText(config, JsonSerializer.Serialize(new
        {
            node = node.Id, room = node.Room, region = node.Region, listen = node.Endpoint, node_key = node.Key,
            capacity = 8, certificate = "test.pem", private_key = "key.pem", admin = "admin.json", status = "status.json"
        }));
        game = Process.Start(new ProcessStartInfo(server)
        {
            ArgumentList = { config }, UseShellExecute = false, CreateNoWindow = true
        }) ?? throw new InvalidOperationException("Failed to start QUIC server.");
        var started = Stopwatch.StartNew();
        while (!game.HasExited && started.Elapsed < TimeSpan.FromSeconds(15))
        {
            if (File.Exists(status))
                return JsonSerializer.Deserialize<Heartbeat>(File.ReadAllText(status), Matchmaker.JsonOptions)!;
            await Task.Delay(50);
        }
        throw new InvalidOperationException("No QUIC server status.");
    }

    public async Task Verify(JoinReply ticket)
    {
        if (probe == null) return;
        var path = Path.Combine(directory, "ticket");
        File.WriteAllText(path, ticket.Endpoint + "\n" + ticket.Ticket + "\n");
        using var client = Process.Start(new ProcessStartInfo(probe)
        {
            ArgumentList = { "--probe", certificatePath, path }, UseShellExecute = false, CreateNoWindow = true
        }) ?? throw new InvalidOperationException("Failed to start QUIC probe.");
        try
        {
            await client.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(12));
            if (client.ExitCode != 0) throw new InvalidOperationException("Discord ticket failed QUIC admission.");
        }
        finally
        {
            if (!client.HasExited) { client.Kill(); await client.WaitForExitAsync(); }
            File.Delete(path);
        }
        Console.WriteLine("PASS Discord ticket entered a real dedicated QUIC server");
    }

    public void Dispose()
    {
        if (game == null) return;
        if (!game.HasExited) { game.Kill(); game.WaitForExit(); }
        game.Dispose();
    }
}