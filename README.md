# SkyrimRenderOptimizations

A standalone SKSE plugin for Skyrim Special Edition **1.5.97 x64** on Windows. Requires SKSE64, Address Library for 1.5.97 and D3D11. It runs without SkyEngine, a network server or SkyTrace.

The plugin accelerates bone palette updates and uploads, reuses matching dynamic mesh data and lighting constants, caches shader positions in game tables, and prefetches data for subsequent passes. NPC shadow visibility rules, HUD and network actors stay in SkyEngine.

## Installation

1. If moving from a SkyEngine build with the experiment built in, update the client and disable NpcRenderProbe. These modules can hook the same code regions.
2. Install the package's `SKSE` directory in the root of a separate MO2 mod. The resulting path inside Data is `SKSE\Plugins\SkyrimRenderOptimizations.dll`. The `symbols` directory with PDBs is only needed for profiling and debugging.
3. After DataLoaded, find `Render hooks PID … preset …` in `SkyrimRenderOptimizations.log`. It reports the preset and the installed hooks. To disable the plugin completely, exit the game and disable the MO2 mod.

## Compatibility in 1.0.3

Installation requires the recognized `Main::Draw` call from Skyrim SE 1.5.97 and room in the trampoline. The plugin checks the code after mods have loaded. An unknown signature causes it to skip the affected path and any dependent operations.

| SRO log field | What to check |
|---|---|
| `palettes` | Matrix upload path. Reuse requires the immediate context and D3D11.1 constant buffer range support. |
| `poseCandidate` | Admission to compare SIMD against the game. A separate `Palette SIMD enabled after … verified poses` line confirms success. A mismatch retains the original calculation. |
| `mesh` | Dynamic vertex reuse requires the original allocator and a recognized upload sequence. |
| `geometryReserve` | Wraparound hook for the dynamic vertex and index rings. Supports the stock upload and the recognized SCO 1.0.1 handler. Spare-page use depends on runtime demand. |
| `shaderLookup`, `reservedForSCO` | Local lookup or reservation for Skyrim CPU Optimizations. Check the other cache's own log to establish whether it is active. |
| `lightingMaterial`, `utilityMaterial`, `passHints` | The lighting material, Utility pass material and prefetch paths are checked independently. |

With **Skyrim CPU Optimizations 1.0.1**, keep the standard `SkyrimCPUOptimizations.dll` filename and original settings. When that module is present, SRO defers shader lookup to SCO regardless of load order, even with `ShaderLookupCache` disabled. In that case the game uses stock lookup. With `DynamicVBFrameCache` and `NiTransformMulSSE` active, SRO skips its own vertex reuse and pose calculation replacement. Palette uploads, materials, geometry reserve and prefetch remain available. Fully restart Skyrim after changing the INI or set of DLLs.

Starting in 1.0.3, the reserve expands when the GPU is still using the next page. At a frame boundary, the plugin can add one buffer/query pair up to five pairs total (20 MiB of data). Pages are retained until the context changes or the mode is turned off. On a D3D11 error or third-party replacement of a page, SRO stops swapping buffers and the game continues on its three slots. See the [mode descriptions](PaletteCache.md) for details and counters.

Test separately before combining it with Crowd Engine 2.3.1 or a local CrowdEngine-SkyRP build. They affect the same bone-matrix and palette upload path. MO2 mod order alone cannot establish compatibility.

Starting in 1.0.1, the game updates and binds the geometry buffers for `BSLightingShader` and `BSUtilityShader` (slot 2). This fixes the darkening of grass, ground and rocks with ENB. Replace the DLL and restart the game. The ENB settings and grass cache can stay as they are.

## Build

Requires Visual Studio 18 with the C++ x64 tools and Windows SDK, CMake 3.25+, Git and vcpkg. Run the commands in PowerShell from the project root.

```powershell
$env:VCPKG_ROOT = 'C:\Programs\vcpkg'
cmake --preset vs18 -DSRO_DIAGNOSTICS=OFF -DSRO_CROWD_CPU:STRING= -DSRO_CROWD_JOBS=OFF
cmake --build build/vs18 --config Release --parallel 5
ctest --test-dir build/vs18 -C Release --output-on-failure --no-tests=error
cmake --install build/vs18 --config Release --prefix build/package-vs18
```

The preset uses `x64-windows-static` and installs dependencies in `build/vcpkg_installed`. CMake first looks for a CommonLibSSE package, including in `build/deps/CommonLibSSE`. If none is present, it downloads the pinned CommonLibVR NG 15.6.0 revision. A prebuilt SDK needs the same SE+AE configuration with VR disabled, Xbyak and the static CRT. The plugin supports only 1.5.97 even when the library includes AE support.

The normal build uses the `constants` preset and activates its available paths. It contains no CSV output, named events, shader lookup audit, Sleep hook or reserve counters. Windows chooses the processors. Check the stored CMake values when reusing a build directory.

## Compare modes

To check hook installation, enable `-DSRO_INSTALL_DIAGNOSTICS=ON`
with the `vs18` preset. This option prints a one-time report at `DataLoaded`,
including checks that the normal installer would skip after an early
rejection. It keeps the standard `constants` mode without per-frame CSV
and leaves installation conditions intact. The log shows FNV-1a hashes, the first differing bytes
when the on-disk file matches the reference range, and known branch
destinations. A DLL name at a target identifies the destination module.
For an anonymous trampoline, the report marks the origin unknown if it cannot
read the outgoing branch. Disable the option for final measurements.

`-DSRO_BONE_LIMIT_EXTENDER=ON` enables experimental compatibility with
Bone Limit Extender 1.0.0.3. It requires the known DLL SHA-256, exact matches
for the live handler and both branches, matching handler pointers to
the original globals, and stock instructions in the other verified Skyrim
regions. It also checks native ring creation and release.
SRO checks the two current slots and updates the index under
a brief lock without calling COM object methods. The first call to the
setter from another thread disables this optimization for the process.
Palettes with more than 80 bones use Bone Limit Extender.
Combining this option with `SRO_DIAGNOSTICS` adds four columns to the per-frame CSV.
`bone_limit_optimized` counts successful buffer pair substitutions.
`bone_limit_over_stock` counts calls forwarded to the extender
because of palette size. `bone_limit_ring_fallbacks` counts calls forwarded because
of incompatible ring state. `bone_limit_max_bones` records the maximum bone count
read by the input check during the frame. The general `fallbacks` field covers
other reasons for falling back. To check a large palette in the game, confirm
nonzero `bone_limit_over_stock` for the intended model.

`-DSRO_PASS_HINTS=OFF` excludes pass prefetch installation entirely.
Other paths keep their ordinary hook selection.

The `diagnostics` preset enables `SRO_DIAGNOSTICS`. To compare caches, keep the same processor settings as the normal build.

```powershell
cmake --preset diagnostics -DSRO_CROWD_CPU:STRING= -DSRO_CROWD_JOBS=OFF
cmake --build build/diagnostics --config Release --parallel 5
ctest --test-dir build/diagnostics -C Release --output-on-failure --no-tests=error
cmake --install build/diagnostics --config Release --prefix build/package-diagnostics
```

Install only one build. The event names `Local\SkyEngine-Palette-...` and CSV names `skyengine-palette-...` are retained for consistency with earlier measurements. `.\tools\Set-PaletteCache.ps1 off` switches to the native path with hooks installed. To compare against a clean run without hooks, restart the game with the mod disabled.

[Modes, validation and CSV field definitions](PaletteCache.md).
