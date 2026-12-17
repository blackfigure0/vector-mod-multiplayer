# Online server operation

Version 0.4.1 uses online API 3, QUIC ALPN `vector-online-v3`, gameplay
protocol 34 and a default limit of 50 players per node. A server session
is independent of gameplay membership; menu players count toward node admission
but do not occupy a gameplay room. The same server also runs locally with open
admission; see [Standalone servers](#standalone-servers).
`online-contract.json` identifies the matched build, resources
and capacity; equal gameplay protocol numbers alone do not permit online joins.

## License and source

The dedicated game server, master and admin service are licensed under
`AGPL-3.0-only`. Shared code, including the simulation, remains under
`GPL-3.0-only`. The source tree lists the server files in `server/LICENSE`.
Server bundles include `licenses/VectorServer.LICENSE` and
`licenses/VectorMultiplayer.LICENSE`. Get `vector-mod-multiplayer-source.zip` from
the same release as the server for the corresponding source and build scripts.

When running a modified server, prominently offer every remote user a free
network download of the corresponding source of the running version, including
the incorporated GPLv3 code. Make that offer visible to players and service
users, for example on the connection screen and in the web interface. Keep
the source up to date with deployments. Exclude credentials, player data and
private game files.

## Standalone test servers

On Windows extract the dedicated server archive. Set the environment variable
`VECTOR_GAME` to a directory with your own original `level_xml.dz`, `animations.dz`,
`common_xml.dz` and `Moves_new.xml`. Run `Start-Server.cmd` to generate and verify
private resources before starting. Later starts reuse valid local data.
Its `server.json` selects `"admission": "open"`, capacity 50 (up to eight per match) and UDP
`0.0.0.0:27897`. Use `127.0.0.1:27897` to restrict the listener to this PC.
No master, heartbeat, Discord app, node credentials, running game or client
profile is needed. No discovery service runs. This configuration is for transport tests.
The game client only connects to nodes admitted by its built-in master.

Windows generates `local-certificate.pem` and `local-private-key.pem` on first
use if no certificate paths are set. Keep the key private. On Linux supply
`certificate` and `private_key` explicitly. Direct connections encrypt traffic
without verifying the server identity. Use them on trusted networks only.
Each player sends a random identity with a server-side `local-` prefix.
Capacity, budgets and optional local `admin` bans apply. Use the locally generated
geometry and immunity data for Hunter. Configure `simulation_directory` with
matching prepared content for the shared simulation build.

## Online build

Use Ubuntu x86_64, C++20, CMake 3.24+, OpenSSL development libraries, the pinned
`libmsquic` 2.6.5 runtime, Python 3.11+ and the .NET 10 SDK. The source includes the
required pinned Linux headers. From a complete checkout:

```sh
python3 tools/Build-OnlineServer.py --assets /path/to/prepared/worker --output /path/to/new-release
python3 -B /path/to/new-release/prepare/tools/prepare_local_content.py --game /path/to/your-files --output /path/to/private-data --server
python3 tools/Test-Online.py --openssl /usr/bin/openssl --server /path/to/new-release/bin/vector-game-server --clients out/linux-online/multiplayer-online-tests --master /path/to/new-release/master/VectorMaster.dll --contract /path/to/new-release/online-contract.json
```

Set `series_sites` to the generated `series_sites.json` to score cubes and tricks
in native matches. Shared simulation reads the counts from the level. The supplied Windows configuration sets this automatically.
When upgrading a custom configuration, regenerate private data with `--server`
and add this path. If omitted, the server also checks beside the Hunter geometry
file. Without a catalog, native collectible points are disabled and the server
logs a warning. Set `hunter_geometry` and `hunter_immunity` to the two
generated Hunter files. For shared simulation set `simulation_directory` to
the generated simulation directory. Keep these private files outside distributable
archives. The output directory must be new. The build verifies header/resource hashes,
runs CTest, publishes the master, includes notices and records source/artifact
hashes and build tools in `release.json`. No Vector executable or Platform SDK
is needed by the Linux server. Hunter needs the declared geometry/immunity data.
For the experimental shared-authority server, add
`--simulation-content /path/to/prepared/simulation`. This selects the simulation
build, verifies the private build fixture and embeds the same generated
compatibility contract in the master and native server. The default build keeps
the standard contract. A separately published master can select this generated
file with `-p:OnlineContractFile=/absolute/path/to/build/online-contract.json`.
The integration test creates disposable TLS credentials, invitations, two
loopback nodes and a master. It covers rejection, routing, capacity, replay,
moderation, restart and continued QUIC relay while the master is unavailable.

## Online configuration

Run the game as `vector-game-server /path/to/game.json`, the master as
`dotnet VectorMaster.dll /path/to/master.json`, and the heartbeat worker as
`dotnet VectorMaster.dll heartbeat /path/to/heartbeat.json`. Use independent
service identities and root-owned configuration readable only by the intended
service group. Game/master TLS must validate the advertised host or IP.

The game configuration contains `node`, `region`, `room`, `capacity`, `listen`,
`node_key`, `certificate`, `private_key`, `admin` and `status`. The retained `room`
field is the admission realm shared with the master's ticket configuration; it
does not identify a player lobby or match. Configure `mode` as `mixed` (the
legacy `free_roam` value is also accepted). Competitive modes and routes belong to individual gameplay sessions.
Providing both `hunter_geometry` and `hunter_immunity` enables verified Hunter
resources independently of the server mode. Without them, Hunter match creation
is rejected. Omitting `capacity` allows 50 connections. Set it to a value from 1 to 50
for a smaller server. A lobby or match can have at most eight players.
The shared mode catalog defines additional matchmaking and lobby limits. Infection uses standard contact telemetry and requires run-speed support
from each client. Infection lobbies select the first map of a timed playlist.
The old process-wide `level` and `minimum_players` no longer schedule
automatic games on server connection. Match completion waits for a new explicit
start instead of loading uninvolved players into another round.
Relative paths resolve beside the configuration. Each process generates a new
instance ID; prior-instance tickets are rejected after restart.
Set `require_fresh_central_policy` to `true` for nodes managed by a master.
The deployment tool enables it and waits for the node and heartbeat worker to
synchronize. Standalone test nodes can omit the setting.

## Discord sign-in

Set `DISCORD_ENABLED` in the master service environment and restart
the master to apply changes. Use `false` for private invitation-only access.
This disables the OAuth routes and ignores saved Discord credentials. Set
`invite_file` in the master configuration and provision a separate invitation
for each private profile. Signed tickets, bans and compatibility checks still
apply. This setting does not enable anonymous access.

The master requires Discord by default and ignores invitations. An unset
switch is equivalent to DISCORD_ENABLED=true. Missing OAuth credentials or
an invalid switch value prevent startup. Only an explicit false value
selects invitation-only access.

To enable Discord, register a confidential OAuth application with the exact redirect
`https://<master-host>/signin-discord`. Configure Kestrel to serve that HTTPS
origin directly with a trusted certificate. Configure the master process with
all three settings below. Keep the secret outside the source, client, server
distribution and logs.

| Environment variable | Value |
| --- | --- |
| `VECTOR_DISCORD_ORIGIN` | Exact public HTTPS origin, including a nondefault port, no trailing slash |
| `VECTOR_DISCORD_CLIENT_ID` | Discord application ID |
| `VECTOR_DISCORD_CLIENT_SECRET_FILE` | Absolute path to a secret file readable only by the service account |

The sign-in button opens a single-use `/v3/discord/login` URL, which immediately
redirects to Discord. Approval returns automatically to the client's loopback
listener; players enter no code. ASP.NET Core handles correlation, OAuth
state and the authorization code exchange with S256 PKCE. The only scope is
`identify`. The master reads the user ID from Discord, revokes the provider
grant and derives a stable `discord-` project ID from the ID string. An
unverified username, email or game nickname cannot establish identity.

The master selects the Discord global display name, then the username. It
normalizes the name to NFC and limits it to 24 code points and 72 UTF-8 bytes.
A named ticket includes the hex-encoded UTF-8 nickname between the nonce and
signature. The game server verifies the ticket and enforces the name on each
state update. Deploy the game server before enabling named tickets on the
master. Invitations and older saved logins without a name retain the client
fallback. Sign out and sign in with Discord to refresh the saved name.
Disable query-string, cookie, request-body and authorization-header logging
at every intermediary. Never put credentials in command lines.

`POST /v3/discord/start` checks compatibility and the native callback, returning
a browser URL plus a separate secret device handle. Callbacks are restricted to
`http://127.0.0.1`, an ephemeral port and an unpredictable callback path; they
are never arbitrary remote redirects. After provider authentication, a
single-use return proof goes only to that loopback listener. The worker redeems
it with its secret device handle at `/v3/discord/poll`; the device handle alone
cannot claim a completed login. Pending requests expire after three minutes.
A successful redemption issues a four-hour bearer session. The worker keeps
this session in memory and sends it only over verified HTTPS. Cancel uses
`/v3/discord/cancel`. Ending the session uses `/v3/discord/logout`.

To enable remembered devices, set `VECTOR_DISCORD_DEVICES_FILE` to an absolute
JSON file path in a private, persistent directory writable only by the master
account. Use one writer and preserve the directory across deployments.
The master stores up to 65,536 device digests and their opaque project player
IDs and selected nicknames. It reads legacy ID-only records and writes
profile objects on the next change. Before rolling back to an older master,
stop it and convert each profile object to its Player value, retaining the
current device digests and removals. The device key is returned only on successful native redemption with
`remember: true`. Windows Credential Manager retains it for that Windows user
and master origin. There is no inactivity timeout for the device key.
`POST /v3/discord/resume` exchanges it for a new temporary session without
browser interaction. `POST /v3/discord/forget` revokes the key and its sessions.
Both operations take the device key as an HTTPS bearer. An offline sign-out
cannot guarantee remote revocation. Protect backups, since restoring an old
store can restore revoked keys. Without this setting, only temporary sessions
are issued.
The temporary listener closes after success, cancellation or worker shutdown.
No custom URI scheme or installer registration is required.
A forced termination or failed logout can leave the session valid until
expiry. Master restarts invalidate pending requests and temporary sessions but keep saved devices.
Expiry and revocation block new master operations. Already issued tickets
retain their original 60-second lifetime. Use a ban or exact-session disconnect
to remove an already admitted player immediately.

Run the service suite with `dotnet run --project tests/online-service -c Release`.
For a simulation build also pass `-p:OnlineContractFile=ABSOLUTE_GENERATED_CONTRACT`.
Set `VECTOR_TEST_GAME_SERVER` and `VECTOR_TEST_QUIC_CLIENT` to the matching
`vector-game-server` and `multiplayer-online-tests` binaries for real QUIC
admission. The test uses an isolated HTTPS master and a simulated provider.
Real browser consent requires a registered Discord app.


## Operator reference

The [server reference](operations.md) describes sessions and policy files,
matchmaking restrictions and departure penalties, API lifecycle, browser
administration, systemd deployment and rollback, map configuration and optional
shared simulation.