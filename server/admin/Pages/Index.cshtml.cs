using System.Text.Json;
using Microsoft.AspNetCore.Authentication;
using Microsoft.AspNetCore.Mvc;
using Microsoft.AspNetCore.Mvc.RazorPages;

namespace VectorAdmin.Pages;

public sealed class IndexModel(ILogger<IndexModel> logger) : PageModel
{
    private AdminStore Store => HttpContext.RequestServices.GetRequiredService<AdminStore>();
    private MasterHealth Health => HttpContext.RequestServices.GetRequiredService<MasterHealth>();

    public Dashboard Data { get; private set; } = null!;
    public NodeView SelectedNode { get; private set; } = null!;
    public string? IssuedSecret { get; private set; }
    public string? Error { get; private set; }
    public string? MasterVersion { get; private set; }
    public bool Saved { get; private set; }
    public IReadOnlyList<LiveSection> ChangedSections { get; private set; } = [];

    private Dictionary<string, LiveSection> sections = [];

    public int ReportingNodes => Data.Nodes.Count(node => node.Online);
    public int ConfirmedCentralPolicies { get; private set; }
    public bool LocalBansConfirmed => SelectedNode.Policy is { } policy && SelectedNode.LiveDetails &&
        SameBans(policy.Bans, SelectedNode.Details!.LocalBans);
    public ActiveMatch[] CurrentMatches => SelectedNode.Details?.Matches ??
        (SelectedNode.Details?.Match is { } legacyMatch ? [legacyMatch] : []);

    public string LiveRevision(string section) => sections[section].Revision;

    public string ActionState(AuditEvent entry)
    {
        var node = Data.Nodes.FirstOrDefault(item => item.Policy?.Disconnect?.Id == entry.Id);
        return entry.State == "saved" && node is not null ? node.DisconnectState.Replace('_', ' ') : entry.State;
    }

    public async Task OnGetAsync(string? node, bool saved, bool probe) => await LoadAsync(node, saved, probe);

    public async Task<IActionResult> OnGetLiveAsync(string? node)
    {
        await LoadAsync(node, saved: false);
        ChangedSections = sections.Values.Where(section => Request.Query[section.Id] != section.Revision).ToArray();
        return ChangedSections.Count == 0
            ? StatusCode(StatusCodes.Status204NoContent)
            : Partial("_Live", this);
    }

    public async Task<IActionResult> OnPostActionAsync(string? operation, string? node, string? player, string? reason,
        string? instance, uint session, string? revision, string? selected, string? section)
    {
        try
        {
            if (!ModelState.IsValid || operation is null)
                throw new AdminConflict("Invalid action or session. Refresh the panel and try again.");
            IssuedSecret = Store.Apply(operation, node, player, reason ?? "", instance, session, revision);
            if (IssuedSecret is null)
            {
                var anchor = section is "invites" or "bans" or "node" ? section : "node";
                return RedirectToPage("/Index", null, new { node = selected, saved = true }, anchor);
            }
        }
        catch (AdminConflict error)
        {
            Error = error.Message;
            Response.StatusCode = StatusCodes.Status409Conflict;
        }
        catch (Exception error) when (AdminStore.IsStateError(error))
        {
            logger.LogWarning("Administrative state operation failed ({ErrorType}).", error.GetType().Name);
            Error = "The state change could not be confirmed. Check the action history and refresh before retrying.";
            Response.StatusCode = StatusCodes.Status503ServiceUnavailable;
        }
        await LoadAsync(selected, IssuedSecret is not null);
        return Page();
    }

    public async Task<IActionResult> OnPostLockAsync()
    {
        HttpContext.RequestServices.GetRequiredService<AdminAccess>().Lock(User);
        await HttpContext.SignOutAsync();
        return RedirectToPage("/Access");
    }

    private async Task LoadAsync(string? node, bool saved, bool probe = false)
    {
        Data = Store.GetDashboard();
        SelectedNode = Data.Nodes.FirstOrDefault(item => item.Id == node) ?? Data.Nodes[0];
        Saved = saved;
        MasterVersion = await Health.GetVersionAsync(probe);
        if (Data.GlobalBans is { } centralBans)
        {
            var expected = centralBans.ToHashSet(StringComparer.Ordinal);
            ConfirmedCentralPolicies = Data.Nodes.Count(node => node.LiveDetails && node.Details!.PolicyOk &&
                expected.SetEquals(node.Details.CentralBans));
        }
        BuildLiveSections();
    }

    private void BuildLiveSections()
    {
        var node = SelectedNode;
        var policy = node.Policy;
        var details = node.LiveDetails ? node.Details : null;
        AddSection("status-notices", "_StatusNotices", Data.Problems);
        AddSection("server-summary", "_ServerSummary", new { MasterVersion, ReportingNodes, node.Id });
        AddSection("node-status", "_NodeStatus", new { node.Id, node.Status, node.Fresh, node.Stopped, node.PolicyError, node.Problem });
        AddSection("admission-controls", "_AdmissionControls", new
        {
            node.Id, Saved = policy?.Accepting, node.Online, node.PolicyError, Observed = node.Status?.Accepting
        });
        AddSection("current-match", "_CurrentMatch", new
        {
            node.LiveDetails, Start = details?.StartLevel, Minimum = details?.MinimumPlayers,
            Matches = details is null ? null : CurrentMatches.Select(match => new
            {
                match.Id, match.Mode, match.Phase, match.Level, match.Outcome, match.Error,
                Players = match.Players.Values.Select(player => new { player.Nickname, player.State, player.Passed })
            })
        });
        AddSection("connected-players", "_ConnectedPlayers", new
        {
            node.Id, Instance = details?.Instance, Roster = details?.Roster, node.PolicyError, Bans = policy?.Bans,
            Disconnect = policy?.Disconnect?.Id, node.DisconnectPending
        });
        AddSection("disconnect-status", "_DisconnectStatus", new { Player = policy?.Disconnect?.Player, node.DisconnectState });
        AddSection("bans", "_Bans", new
        {
            node.Id, Data.GlobalBans, ConfirmedCentralPolicies, LocalBans = policy?.Bans, LegacyKicks = policy?.LegacyKicks,
            node.LiveDetails, node.PolicyError, LocalBansConfirmed
        });
        AddSection("invites", "_Invites", new { node.Id, Data.Invitations });
        AddSection("action-history", "_ActionHistory", Data.Audit.Select(entry => new { entry, State = ActionState(entry) }));
    }

    private void AddSection<T>(string id, string partial, T content)
    {
        var revision = AdminFiles.Digest(JsonSerializer.SerializeToUtf8Bytes(content, AdminFiles.JsonOptions));
        sections.Add(id, new(id, partial, revision));
    }

    private static bool SameBans(string[] saved, string[] observed) =>
        saved.ToHashSet(StringComparer.Ordinal).SetEquals(observed);

    public sealed record LiveSection(string Id, string Partial, string Revision);
}