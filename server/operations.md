# Server reference

## Sessions and policy

Each admitted player has a server session and a current gameplay activity.
Public free roam and independent match rooms have separate rosters, movement,
rounds, loads and results, including when their map names match. Reliable controls
carry `activity_generation`; binary gameplay packets use a 12-byte VSG1 generation
envelope within the 1200-byte packet limit. Old activity generations are discarded
on both sides. Match identifiers are distinct from admission realms and activity
generation counters.

The master configuration contains `policy_file` and `nodes`, plus `invite_file` for private testing.
Each approved node has `id`, `name`, `region`, `room`, `endpoint`, `key` and
`heartbeat_key`. Generate an independent random 32-byte hexadecimal key for each
node and purpose. `key` matches the game's `node_key`. The maximum directory
size is 16 nodes.
Neither key belongs in a client package. The invitation file maps SHA-256 of
64-character invitation strings to stable player IDs. Keep bearer invitations
in protected credential files. The Windows `tools/deployment/New-AlphaInvite.ps1` requires a
separate credential output file, restricts that file to the current user, and
does not print the credential.

The central policy file contains a `ban` array of player IDs. The heartbeat
configuration contains an HTTPS `endpoint` ending in `/v3/node/heartbeat`, its
independent `key`, `status_file` and writable `admin_file`. The worker replaces
the separate `admin_file + ".master"` document with the `master_ban` list, game
instance ID, authenticated status timestamp and current matchmaking reservation.
The game refreshes moderation on a background thread and applies complete
snapshots before handling network events. The worker leaves local `accepting`,
`ban` and `kick` fields untouched.
The state directory must have a shared service group and setgid, with group-write
permission. Files created by the worker must remain readable by the game.

Managed nodes begin accepting players after receiving a policy for the current
instance. A missing, invalid or older-than-eight-seconds policy closes new
admissions and retains the last applied central bans. Connected players stay in
their matches unless a moderation action applies to them. A fresh policy
restores admission when the operator has enabled it.

The master refreshes invitation and ban snapshots independently every 250 ms
under ordinary storage conditions. The node waits 250 ms between moderation
reads. Both services stop using a snapshot for new admissions one second after
its read began if no replacement arrives. An observed read failure closes
admission immediately, and a fresh read restores it. The master returns HTTP
503 when an otherwise eligible request needs an unavailable snapshot. After
refresh, a revoked invitation or banned identity receives HTTP 403.

Private installations may explicitly configure `server_certificate_sha256` in
the heartbeat settings: 64 hexadecimal characters identifying the exact server
certificate. That mode still verifies the endpoint hostname and certificate
validity interval and rejects another certificate. Without a pin, normal system
certificate validation applies. This does not install a system trust root;
certificate rotation requires updating the configured pin. The disposable
integration test uses its own generated certificate and explicit pin.

## Matchmaking restrictions

Set the optional `matchmaking_restrictions_file` in the master configuration
to a JSON file path. Relative paths resolve from that configuration's directory.
The file maps stable project player IDs to UTC Unix expiry
times in seconds. Use `null` for a restriction with no automatic expiry.

```json
{
  "player-a": null,
  "player-b": 1893456000
}
```

Replace the file atomically to add or remove an entry. Use `{}` to clear all
restrictions. The master reads up to 128 entries and reloads the file with the
same cadence and freshness limit as the central admission files. A configured
file that is missing, invalid or stale stops new searches and prevents
uncommitted offers from being accepted until a valid snapshot arrives. General
Online admission, custom lobbies, Free roam and already committed assignments
remain available. An applied restriction removes a waiting player and releases
any uncommitted offer that includes them. Other players can keep searching.

`POST /v3/queue` reports `matchmaking_restricted` in `error`, with an optional
`restricted_until` for timed entries. When the configured file is unavailable,
new search and acceptance requests report `matchmaking_policy_unavailable`.
The master applies this policy across every public queue and node.

Versus matchmaking reserves exactly two seats. Survival and Hunter match
three to four players. Infection matches four to six. Team is exclusive to
custom lobbies. Custom lobby capacity can still be set to two.
Free roam remains available to a single player.

## Match rules

The game server accepts this optional object in its JSON settings. Restart the
game server after changes. Values below are the defaults.

```json
{
  "match_rules": {
    "last_map_seconds": 180,
    "first_map_speed": 1.1,
    "later_map_speed": 1.2,
    "ramp_progress": 0.7,
    "fallback_ramp_seconds": 30,
    "recovery_speed": 0.9,
    "survivor_speed": 1.2,
    "recovery_seconds": 3.5,
    "gap_players": 3,
    "rear_reach_players": 3,
    "pursuit_distance": 900,
    "pursuit_spacing": 150,
    "pursuit_max_speed": 1.2,
    "player_width": 150
  }
}
```

The hidden last-map limit starts at clock expiry. Unfinished runs gain no
finish credit. Versus uses a shared final map and individual release times.
The five-minute clock starts on the second release of the first map.
Versus ranks by completed maps, fewer deaths, points and finally lower total
time on completed maps measured from each personal release to the millisecond.

Hunter ignores the lobby duration. Each connected participant gets one turn
in shuffled order. The match ends after that rotation or when fewer than two
remain. Tab shows the current turn and total instead of a match clock.

Infection starts every map at normal speed. The shared infected pace
increases with the leading infected runner's furthest horizontal progress
from the player spawn to the final win trigger. At 70% of the track it
reaches 110% on the first map or 120% on later maps. The first confirmed
catch cancels that increase for the rest of the map. After recovery,
ordinary running returns to 100%. The next map starts a new ramp.

Set first_map_speed and later_map_speed between 1.0 and 1.2, and
ramp_progress between 0.1 and 1.0. Without track geometry, the server uses
fallback_ramp_seconds (1 to 600) from the first infected release. These
settings replace growth_per_second and maximum_growth.

During recovery nearby infected players run at 90% and survivors
at 120%. The server accepts recovery_speed from 0.9 to 1.0 and
survivor_speed and pursuit_max_speed from 1.0 to 1.2. Catching stays disabled until every active pair is separated
horizontally by the configured gap in player widths or the timeout expires.
A new contact must then be established. One width defaults to 150 world units.
Rear reach extends only the horizontal distance behind the infected.
Forward reach and the vertical limit stay unchanged.

Catch-up is independent of the shared pace. The server sorts active
infected players by current horizontal position. A player at least 900 units
behind the rearmost active survivor runs at 120% if the next infected player
ahead is more than 150 units away or nobody is ahead. This also lets a distant
player catch up during recovery. The server checks both gaps again each tick.
At 150 units or less the extra boost stops. Missing positions suspend catch-up.
A staggered release can already put a runner beyond the pursuit threshold.
The opening gap alone does not grant catch-up. The exemption ends once
the gap drops below the threshold, increases by one player width, or a
catch is confirmed. The distance and spacing are adjustable in world units.

The authoritative simulation scales ordinary running and its animation together.
Actions, tricks and sprint entry follow the current running rate clamped to
95–110%. Sustained sprint always uses its original speed.

## Automatic departure penalties

Set `matchmaking_penalties_file` in the master configuration to a writable
ledger path. Relative paths resolve from the configuration directory. Assign
one master process to the ledger and preserve the file across deployments.
Enable the feature with the matching game nodes and heartbeat workers. An
omitted setting leaves the operator-managed restrictions available.

After a public series has actually started, returning to the menu, leaving
the activity, closing the connection or losing transport counts as a
departure. A player still eligible for a later round remains in the series
after dying or finishing a map. Queue cancellation, initial loading and
countdown, completed matches, server cancellations, bans and kicks do not
count. The first departure gives a warning. The next ones restrict public
matchmaking for 5, 10, 20, 40 and 60 minutes. The maximum stays at 60 minutes.
The master resets the escalation at midnight UTC. A timed restriction already
issued expires at its original time. Custom lobbies and Free roam stay
available. The strictest active operator or automatic restriction applies.

Nodes report departures through authenticated heartbeats. Each departure has a
stable ID. The master acknowledges it after recording the updated ledger on
disk and recognizes retries across restarts. The node retains pending reports
in its local status snapshots and blocks a pending player's new matchmaking
participation on that node until acknowledgement. The master applies the
global restriction when it receives the report. A node crash before the
pending snapshot is published can lose that report. During a ledger write
failure, new public queue operations stop until the report can be committed.
Existing matches and direct Online admission remain available.

The first warning uses the existing server notification when the player is
connected again or stays online after leaving. The client suppresses duplicate
warning IDs during its process lifetime.

## Client notifications

The master responds with `online_banned` and HTTP 403 to a banned player's valid
session or private invitation. The game node distinguishes ban from kick in the Online disconnect
reason. The client shows both as notifications with an OK button. It also
shows a matchmaking restriction when a search is rejected or withdrawn.

An operator can send a one-shot departure warning by atomically adding
`match_departure_warning` to the node's existing `admin` JSON. The node must
have private `admin_status` enabled. Supply the same fields as an exact-session
`disconnect` request. The `player`, `session` and `instance` must match the
private report. Use a new 32-character request ID and an `expires` UTC Unix
timestamp no more than 60 seconds in the future. The private report exposes
`warning_id` and `warning_result`. A `sent` result means the reliable message
was queued for delivery. OK dismisses the window locally.

## API and lifecycle

`GET /healthz` returns the compatibility contract. `POST /v3/directory` takes
`api`, `protocol`, `build` and `resources` with an Authorization bearer header
(or a private test `invite` in the body) and returns approved fresh
accepting nodes, including full nodes. `POST /v3/join` additionally takes the
selected `node`; the master checks identity, policy, compatibility and reported
capacity before issuing a 60-second player/node/room/instance-bound ticket.
The game enforces actual capacity, ticket signature/expiry/replay, duplicate
identity and effective local and central bans. Issued tickets do not reserve
seats. `/v1/join` is explicitly retired with HTTP 410. A stale heartbeat expires
after eight seconds.

An invalid or expired session returns HTTP 401. HTTP 403 means authorization failed, 409 means
the bundle is incompatible, 404 with `code: node_not_found` means the selected
node no longer exists, and 503 distinguishes `room_full`, `node_unavailable` and
`room_closed`. A heartbeat can temporarily report old occupancy after a player
leaves. Clients retry transient admission failures at most five times with
1/2/4/8-second backoff and stop scheduling retries after thirty seconds. Each
retry requests a fresh ticket. Authorization/version failures stop immediately;
Cancel stops the worker. A duplicate identity still connected at the game node
has a separate transient QUIC rejection and does not replace the original peer.
Existing disconnect code values are preserved; duplicate/closed codes are appended.

Master and heartbeat request sizes, timeouts and rate limits are bounded.
QUIC keeps reliable control separate from replaceable motion datagrams and
separates pending-handshake quotas from admitted player capacity. Server status
includes occupancy, compatibility, instance and per-interval tick p50/p95/p99,
maximum work, and scheduling delay. These measurements do not prove playability.
Graceful SIGTERM stops the server and publishes a non-accepting status.

## Browser administration

The optional VectorAdmin process uses the same invitation and moderation files
as the master and the game server. Build it with the server release script or
publish `server/admin/VectorAdmin.csproj` with the .NET 10 SDK. Run
`dotnet VectorAdmin.dll /path/to/panel.json`. Bind the browser listener on the
server's loopback interface and use a local SSH forward for remote access,
for example `ssh -N -L 27880:127.0.0.1:27880 operator@server`. Open
`http://127.0.0.1:27880/` locally. Use one randomly generated password of at
least 24 characters in a dedicated, private UTF-8 file. Restart VectorAdmin to
reload that password. Only the latest unlock remains active. Locking the panel
revokes that session on the server, and restarting the panel revokes it as well.

```json
{
  "port": 27880,
  "password_file": "panel-password.txt",
  "master_health": "https://vector.example.org/healthz",
  "invite_file": "/var/lib/vector/master/invites.json",
  "policy_file": "/var/lib/vector/master/policy.json",
  "audit_file": "/var/lib/vector/admin/actions.jsonl",
  "nodes": [
    {
      "id": "eu-01",
      "admin_file": "/var/lib/vector/game/admin.json",
      "status_file": "/var/lib/vector/game/status.json",
      "detail_file": "/var/lib/vector/game/admin-status.json"
    }
  ]
}
```

Use the exact paths already configured as the master's `invite_file` and
`policy_file` and each game's `admin` and `status`. The optional
`detail_file` must match the new game's `admin_status` setting. Add this
setting to the game configuration and restart the game server to enable the
private player roster, match details, policy confirmations and per-session
disconnect. With older nodes, omit `detail_file`. The dashboard, invitations,
bans and admission settings work with the existing formats.

Run one panel writer per set of state files. Give it read and atomic replace
access to invitation, central policy and local admin files, and read access
to status files. Use dedicated state directories and a shared setgid group
for files accessed by more than one service. Keep keys, service configuration
and certificate private keys in separate protected directories. The game
creates the private report in a directory with restricted permissions. The
panel does not need access to master or node keys, certificate private keys,
or the heartbeat's `admin_file + ".master"` document. Use the panel or a
manual maintenance window for writes to the same policy files. Back up the
operational files and keep the action history per your retention policy.

The first release supports the master health check, each configured node's
reported capacity, mode, match and tick timings, opening and closing admission,
global and local bans, clearing a legacy persistent kick, creating, rotating
and revoking invitations, and disconnecting a specific online session. Ban lists
remain in force until removed. Invite rotation and revocation affect new ticket
requests. Issued tickets and connected players keep their existing lifetimes
unless separately banned or disconnected.

Administrative changes are saved atomically. The action history distinguishes a
request from a saved or failed write. The game report supplies confirmation of
applied ban sets and the latest disconnect. A disconnect expires after 30
seconds and is bound to the reported server instance, player ID and session.

The panel keeps a private `<audit_file>.pending` journal beside its action
history. It records one operation ID, the target file and fingerprints of its
contents before and after replacement. The panel reconciles the journal on
startup and before the next action. If the file contains the replacement,
the audit records the operation as saved. If the original contents are still
present, the audit records a failed write. Recovery only completes the audit
and never writes the policy or repeats a disconnect. If the file is unreadable
or differs from both versions, the dashboard reports the pending action and
new changes are blocked. Stop the panel and compare the journal, current file,
and operational backup before restoring a verified version and restarting.
Keep the journal with the action history during maintenance. If a saved
invitation was never displayed because the panel stopped, rotate it to issue
a new secret.

The visible dashboard requests changed sections about every 2.5 seconds. Open
controls and unsaved values keep their section in place while the other
sections update. The panel shares the master health result for up to five
seconds. Refresh status requests a new check. Player actions offer a one-time
disconnect and a local ban.
The action history includes the latest matching disconnect confirmation. Use
the service manager for process restart, application updates and mode
configuration.

## Systemd deployment and rollback

`tools/Deploy-Online.py` supports an existing `vector-alpha` systemd layout.
The service names, configuration root and backup root are deployment conventions
of this tool. Other layouts can run the binaries directly as described above.
Pass `--master-url https://YOUR_MASTER_HOST` for health checks and heartbeat
configuration. HTTPS credentials, paths, query strings and fragments are rejected.
The tool preserves configured node names and existing heartbeat keys for other
nodes. It reads capacity from the release contract.
Run it as root through the deployment account. `replace --release PATH --data PRIVATE_DIRECTORY --id ID
--backup /var/backups/vector-alpha/NAME --master-url https://YOUR_MASTER_HOST` verifies an immutable release, stops
the old services, archives the old installation/configuration/state/unit files and drop-ins
and renewal helper with ownership, modes, ACLs and xattrs, extracts a protected
restoration check and compares files/permissions, then switches the existing
game/master units and adds the heartbeat unit. Failure restores the verified
backup. The script prints artifact hashes and paths, never configuration secrets.

`rollback --backup PATH --master-url https://YOUR_MASTER_HOST` stops the new services, restores the recorded old
files and units, and checks the old binary hashes and verified HTTPS health.
`reapply --release PATH --data PRIVATE_DIRECTORY --id ID --backup PATH --master-url https://YOUR_MASTER_HOST` reapplies the new release.
Replace and reapply verify the host's private data before stopping services.
Reapply and rollback check the backup archive digest before stopping services.
Replace requires a new backup directory and never restores an older backup on a name collision.
Use the release preparation tool with `--server` as described in the
[server guide](README.md). Grant the game service read access to that directory.
Keep it outside the release. Use separate directories for incompatible versions.
Rollback restores invitation/policy/data state to the backup point; preserve
later state separately before an operational rollback. Retain the protected
archive after removing obsolete `/opt/vector-alpha` binaries. TLS files and
the existing renewal timer remain under the original configuration paths.
Use `journalctl -u vector-alpha-master -u vector-alpha-game -u vector-alpha-heartbeat`
for logs. The service units limit log bursts and restart on failure.

Native outcome reports require the matched client bundle: a current round and
player epoch, plausible occurrence/elapsed times and recent Hunter contact
telemetry. The server computes score time from its release schedule. This is a
validated client-report policy, not independent engine simulation or anti-cheat.
Catch rules are fixed by the server for official and local sessions alike.
Authenticated heartbeat traffic has a per-node budget independent of public
request budgets. The master permits at most 16 concurrent heartbeat body reads,
each with a two-second deadline and a 2 KiB request limit. A report is parsed
once, and only authenticated reports can use a node budget. Reliable control
send failure closes the affected connection. Datagrams leave 32 send slots
reserved for control traffic.

## Configured map catalog

Public matchmaking draws the opening map and every subsequent map from the
40 story and bonus tracks in Downtown and Construction, including Infection.
The server shuffles the remaining tracks without repeats for each new match.
Technology Park remains available in custom lobbies. The maps endpoint lists
the full lobby catalog. A debug pool can narrow matchmaking further. If it
contains only Technology Park maps, the master refuses new searches.

`VECTOR_DEBUG_LEVELS` is a comma-separated list of canonical map names shared
by game and master processes. It restricts custom lobbies, route stages and
matchmaking selection. Unset or empty values retain the full catalog. Duplicate
or invalid configured master entries are rejected. `GET /v3/maps` publishes
`build` and the effective `levels` array, without player credentials. Companion
launchers can retrieve this list before starting so their UI uses the same pool.
## Shared simulation

With shared simulation enabled, `coin_spawn_chance` is a server JSON number from
0 to 1, default 1. The original level `Coins Value` budget and random group
selection run first. The chance then thins those selected coins: 1 preserves
vanilla spawning, 0 disables coins. It does not populate every authored point.
For example, Downtown Story 02 has 13 candidates and a budget of 30, selecting
three ordinary 10-value coins by default. Bonus cubes are independent.

Build the matching simulation client with Platform SDK 0.1.40 or later. The dedicated
server runs the shared 60 Hz world, including movement, collisions, inputs,
triggers, interactive objects, NPC pursuit, pickup/trick eligibility and outcomes.
It also owns mode rules, combat/contact validation, role/release schedules,
scoring, lobbies, matches and their results. Local decorative animation follows
predicted or confirmed events; its render frames do not participate in authority.
Broken primitives retain initial impact state while debris integrates locally.

Full groups reserve immediately. Once a group can play, the master allows
one stable second with no additional eligible players, three seconds with
one possible addition and five seconds with more. Only available slots
count for arrivals from other nodes. A change in the group cannot extend
the five-second deadline. Active queue polling and signed
node heartbeat run at 500 ms. Seat reservations, explicit per-player acceptance,
leases, expiry, cancellation and admission checks remain required. Reserving
players remain included in the search counter until the offer is available.

## Retiring remembered devices

Remembered devices remain valid until sign-out or explicit retirement.
The store accepts 65,536 entries. At capacity, new remembered logins return
`device_store_full`. Existing keys and session-only logins still work.

Stop the master and back up the protected JSON file. Select only a digest
whose owner has confirmed the device is retired. The file maps SHA-256
digests to player IDs and contains no reliable last-use information.
Run `dotnet VectorMaster.dll retire-device ABSOLUTE_STORE_PATH DIGEST`
as the service user, then restart the master. Use the same path configured
for the service. Exit code 3 means the digest was absent. The sidecar lock
prevents concurrent maintenance while the current master owns the file.
Keep the directory writable by the service account and private. Never
restore a backup over newer revocations.

## Client shutdown and cancelled requests

The client gives a live worker up to 500 ms to leave normally. It then
stops the worker job, cancels pending pipe I/O and waits up to 250 ms for
the I/O thread. These are wait budgets, not a real-time guarantee. If
Windows credential access is still pending, the thread retains its own
session and module reference until it returns. A new launch on that link
waits for the old session to finish. No game callbacks run on this thread.

Each directory, lobby, queue or grant request has a 15 second overall
deadline. Probe batches have a 1.5 second limit each. The same deadline
covers all three lobby retry delays. Cancellation abandons local results,
including a grant arriving after a cancelled transfer. An already committed
server operation can still require an explicit queue cancellation.