# Development

## Repository layout

- `client/mod.cpp` starts the Windows mod. Menu and HUD code live in `client/ui/`.
  The other client directories group gameplay, presentation, worker IPC (`network`) and debug controls.
- `client/worker/` handles the network worker, master requests and browser return.
- `shared/` groups protocol definitions, network transport, gameplay rules, replication and simulation bindings.
- `server/game/` contains the dedicated game server, admission, rooms and sessions.
- `server/master/` and `server/admin/` contain the admission service and its administration UI.
- `simulation/` groups animation, assets, authority, movement, world logic and labs.
  See the [source and game data notice](../simulation/NOTICE.md).
- `resources/`: mod text and packaged resources.
- `tests/` groups client, server, shared and simulation tests. Managed service tests live in `tests/online-service/`.
- `tools/` contains the build, preparation and deployment entry points.
  Internal scripts live in `packaging/` and `resources/`. The release step
  places resource scripts together in the installed `prepare/tools/` directory.
  Additional service tools live in `tools/deployment/` and native probes in `tools/labs/`.
- `third_party/`: pinned dependencies and their notices.

Client and server remain in one repository so wire formats, mode rules and
simulation contracts have one source. Their build targets and packages are
independent. `MULTIPLAYER_BUILD_CLIENT` selects the Windows DLL and worker;
`MULTIPLAYER_BUILD_SERVER` selects the dedicated executable. The 64-bit QUIC
transport requires `MULTIPLAYER_ONLINE=ON`. Use `BUILD_TESTING=OFF` to exclude
test programs from a production build.

## Prepared resources

Use Python 3.11+ with a supported Windows Vector installation. The input folder
must contain original copies of `level_xml.dz`, `animations.dz`, `common_xml.dz`
and `Moves_new.xml`. For a private build fixture run

```powershell
python -B tools/prepare_local_content.py --game $gameFolder --output $assets
python -B tools/prepare_local_content.py --verify --output $assets
```

Add `--no-simulation` to both commands for a standard build. Add `--server` for
a dedicated fixture with Hunter files at its root. Only the builder uses these
fixtures. Packages carry preparation tools and checksums. The Windows launcher
prepares data for each installation, including model geometry, wardrobe weights,
motion and optional simulation content. For a manually installed client package
run `prepare/runtime/python.exe -B prepare/tools/prepare_local_content.py
--game GAME_DIRECTORY --output .` from its `resources` directory.
The host supplies its own inputs independently. Run the same preparation
command with `--server` and a separate output directory. It also generates
`series_sites.json` from static objects in the host's levels and movement rules.
The server verifies the catalog before sharing it across rooms. Never
redistribute private output.

For private companion tests configure Platform, Controls and Multiplayer
with `-DVECTOR_PERSONAL_DEBUG=ON` in dedicated build directories. Standard
package builds disable this option.

Hunter geometry accepts the original four-coordinate rectangles and convex
`{"vertices":[[x,y],...]}` solids with three to eight strictly convex vertices
in counterclockwise coordinate order. Regenerate it from extracted, unmodified
`level_xml.dz` XML with `python tools/prepare_hunter_geometry.py --level-xml PATH
--output hunter_geometry.json --manifest geometry-manifest.json`. Use
`--verify-rectangles PREVIOUS_GEOMETRY` to verify that existing rectangles are
preserved when adding authored trapezoids. A trapezoid's left and right vertical
heights share the bottom at `Y + Height`; its right top is
`Y + Height - Height1`. Parallax objects are excluded. This static bake retains
the existing reference expansion and translations; it does not simulate scripts,
dynamic objects or arbitrary object transforms. Update the shared Online resource
digests and rebuild matching clients and servers when the resource changes.


## Tests and packages

Set the HTTPS master origin with `-MasterUrl` when packaging or
`-DMULTIPLAYER_MASTER_URL=https://master.example.org` in a Win32 CMake build.
The module contacts this origin when Multiplayer opens. A development build
with no origin can run offline tests but cannot enter multiplayer.

Build scripts run their CTest suites before packaging. Pass `-TestServer` to
the client builder with an extracted matching dedicated executable to include
standalone worker transport checks. Validate the two trusted archives together:

```powershell
python tests/check_packages.py $clientVmod $serverZip --game $gameFolder --inventory inventory.json
```

For concurrent scene-client integration checks, choose a distinct pair of UDP
ports with `-DMULTIPLAYER_SCENE_TEST_PORT=41261` (base and base + 1).
The [server guide](../server/README.md) covers managed service and QUIC checks.

## Optional test sessions

Test launchers may opt in to distinct invitation-file startup, read-only state traces
and UI-driven following. `VECTOR_DEBUG_LEVELS` restricts the configured private
test pool on matching clients, game servers and masters; unset deployments retain
the normal catalog. These options do not bypass admission or server validation.


## Complete client bundle

Place `vector-mod-platform`, `vector-mod-appearance`, `vector-mod-controls` and `vector-mod-tweaks` alongside
this repository, then run:

```powershell
./tools/Build-Release.ps1 -Workspace .. -Game $gameExe -Assets $assets -MasterUrl $origin
```

This bundle includes the launcher and client mods. Build the dedicated server
separately. The optional Windows installer is maintained in the vector-mod-distribution repository.

## Client packaging without game data

Use `tools/Build-Online.ps1 -Sdk <sdk> -MasterUrl <https-origin> -UseClientInventory` for CI.
The build checks the simulation inventory against `simulation/package.json` and packages
only checksums and preparation tools. Installation still requires a supported game copy.
When updating the simulation pin, copy the generated manifest to `simulation/inventory.json`
with LF line endings and no trailing newline. Use `-Assets` instead for local resource
verification and worker integration tests with `-TestServer`.