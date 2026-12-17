# Shared simulation

The optional simulation runs matching worlds on the client and dedicated server.
It supports all 60 catalog maps, including Technology Park Story and Bonus tracks.
It remains experimental; native presentation and complete gameplay equivalence
require further qualification. See the [notice and license](../simulation/NOTICE.md).

## Build and compatibility

Windows packaging enables simulation when the prepared resource directory contains
the pinned `simulation/manifest.json` and every declared asset. Use Platform SDK
0.1.40 or later to build the client. Linux builds select the same path with `--simulation-content`.
The CMake option is `MULTIPLAYER_SIMULATION=ON`; the simulation can also be built
directly from its directory.

Use the same generated `online-contract.json` for clients, servers and the master.
The build and content digests are pinned in `simulation/package.json`. A matching
protocol number alone does not establish compatibility. Standard builds leave
this option disabled.

## Authority and presentation

Survival, Versus, Team, Hunter and Infection use server-authoritative results. Free Roam
uses independent worlds and pause/restart lifetimes. Clients predict movement,
render native models and apply checkpoint repair. Platform supplies actor, runner,
effect and animated-model projection through its SDK.

Hunter requests carry a world generation, monotonic sequence and predicted input
tick. The server bounds input lead, orders and deduplicates requests, and checks
combat state at the scheduled tick. Sprint controls enter the world journal
before the next physics step. Cosmetic epoch changes preserve pending requests;
world replacement clears them.

A shot knocks an airborne or level-ground runner back until a real surface,
trigger or boundary resolves the fall. On a supported slope it slows the runner
for at most 2.4 seconds without stacking. The slowdown ends early when neither a
floor nor a wall supports the runner.

At zero, the match clock prevents another map from starting. Players can finish
the current or already-loading map without a first-finisher cutoff; scoring
continues for up to another three minutes by default. Two consecutive automatic
wall retries without input trigger the exhaustion animation and a lost attempt. Infection reveals roles and counts
down on the first map only. Later maps retain staggered release times.
Infection scales ordinary running from 90% to 120%. Action playback, including
tricks and sprint entry, follows the running rate within 95–110%. Full sprint
keeps its original speed. When a running clip ends partway through a tick,
the remaining time contributes horizontal travel. The next cycle uses
unscaled incoming velocity so its playback rate applies once. See the [server rules](../server/operations.md).

Pickups, birds, breakable debris and authored prop animations use local
presentation clocks. Confirmation awards items and supplies missed events
without replaying one-shot visuals. Broken primitives retain their initial
impact state on the server; debris physics stays local. Authored trick bounds
are preserved. Coin spawning uses the original map budget and shuffled groups;
the server also applies its configured spawn chance. See the
[server reference](../server/operations.md#shared-simulation) for that setting.