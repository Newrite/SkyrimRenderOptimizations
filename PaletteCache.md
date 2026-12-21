# Bone palette cache and dynamic geometry buffers

Detailed measurements are available in the [diagnostic build](README.md) with SRO_DIAGNOSTICS enabled.

## Compare modes

The outer `Main::Draw` call determines cache lifetime. If its code is unrecognized, the plugin installs no hooks. Other checks are independent, with two main dependencies. Pose calculation requires the palette upload hook. Dynamic geometry reuse requires the stock allocator.

Startup selects `constants`, or `update` when `SRO_CROWD_CPU` is set. With `SRO_CROWD_JOBS=ON` and a compatible BSJobs table, startup selects `jobs`. The preset groups the available optimizations. `Render hooks PID` in `SkyrimRenderOptimizations.log` shows the result for each site. The CSV `mode` column reports the selected preset. Check the relevant counters and log before concluding that a particular optimization ran.

For example, with SCO 1.0.1 optimizations active and `poseCandidate=false mesh=false shaderLookup=false reservedForSCO=true`, the `verify`, `simd`, `mesh`, `audit` and `lookup` commands are unavailable. The `draw` and `constants` presets can remain available. Reservation alone means SRO skipped those calls. Check the SCO log for actual cache activation. To check all commands, build diagnostics and restart the game without SCO. Manual selection stays in effect until the next mode change or game exit.

Load the scene. From the repository root in an ordinary PowerShell session, request one mode before each run. Specify `-GamePid` when multiple processes are present.

```powershell
.\tools\Set-PaletteCache.ps1 off
.\tools\Set-PaletteCache.ps1 draw
.\tools\Set-PaletteCache.ps1 reuse
.\tools\Set-PaletteCache.ps1 verify
.\tools\Set-PaletteCache.ps1 simd
.\tools\Set-PaletteCache.ps1 pool
.\tools\Set-PaletteCache.ps1 mesh
.\tools\Set-PaletteCache.ps1 audit
.\tools\Set-PaletteCache.ps1 lookup
.\tools\Set-PaletteCache.ps1 material
.\tools\Set-PaletteCache.ps1 lighting
.\tools\Set-PaletteCache.ps1 utility
.\tools\Set-PaletteCache.ps1 hints
.\tools\Set-PaletteCache.ps1 hot
.\tools\Set-PaletteCache.ps1 constants
.\tools\Set-PaletteCache.ps1 crowd
.\tools\Set-PaletteCache.ps1 update
.\tools\Set-PaletteCache.ps1 jobs
```

The change takes effect at the start of the next main `Main::Draw`. Enable `verify` for a few seconds in the scene and check animation, equipment changes and cell transitions. To measure matrix calculation cost, compare `draw` and `simd` within the same build. Both use the same upload and byte comparison paths. Let the game warm up for several seconds. Capture separate ETLs with matching settings, camera and crowd composition. Repeat with stationary and running bots. Reverse the order of the modes in the next series.

For a quick CSV check, alternate modes automatically without switching windows during the measurement. Return to the game within five seconds of starting. The series lasts 40 seconds and leaves the mode on `draw`.

```powershell
Start-Sleep -Seconds 5
foreach ($mode in 'verify','draw','simd','draw') {
    .\tools\Set-PaletteCache.ps1 $mode
    Start-Sleep -Seconds 10
}
```

| Mode | Behavior |
|---|---|
| `off` | Stock upload of both palettes. Hooks and counters stay in place for comparison. |
| `draw` | First upload of a pair uses one Map. Matching ranges are rebound within the current Draw. |
| `reuse` | Allows matches across Draw calls. If the previous palette matches the last current palette, only the new current palette uploads. |
| `verify` | Stock calculation and the `draw` upload path. Compares SIMD, motion history and frame number on each eligible update. Running both calculations makes this a verification-only mode. |
| `simd` | The `draw` upload path. Computes 3×4 rows directly from world transforms and `skinToBone` with SSE. |
| `pool` | The `simd` calculation and upload plus an adaptive dynamic geometry reserve. |
| `mesh` | The `simd` calculation. If dynamic vertices are already in the current buffer, the game reuses their offset. The reserve pool is disabled. |
| `audit` | `mesh` with shader selection checked against the CommonLib tables. For verification only. |
| `lookup` | `mesh` with faster vertex and pixel shader lookup. |
| `material` | `lookup` plus reuse of BSLightingShader material parameters (VS and PS, slot 1). |
| `lighting` | Alias for `material` for measurement-script compatibility. The geometry constant cache has been disabled since 1.0.1. |
| `utility` | Extends `material` to vertex shader slot 1 for BSUtilityShader materials. |
| `hints` | Adds CPU cache prefetching for geometry, material, light and the next group entry to `utility`. Pass order and all render calls are preserved. |
| `hot` | Adds palette cache entry prefetching to `hints`. The CPU also prefetches world matrices under the skin lock. The pose formula, update cadence and byte-for-byte palette check stay in place. |
| `constants` | The `hot` path with a dynamic geometry reserve. Changed lighting constants are written in full to `D3D11_USAGE_DEFAULT` via `UpdateSubresource`. Buffers are recreated when switching upload methods. |
| `crowd` | `hot` with a geometry reserve and a soft processor preference for the main thread under heavy load. Requires explicit build-time configuration. |
| `update` | The `constants` path with the adaptive processor selection from `crowd`. Requires `SRO_CROWD_CPU`. |
| `jobs` | `update` with CPU Sets selection for the six active BSJobs threads as well. Requires `SRO_CROWD_JOBS`. |

`SRO_CROWD_JOBS` defaults to off. To reproduce the test on the measured 8-core system, set both `-DSRO_CROWD_CPU=8 -DSRO_CROWD_JOBS=ON`. The `jobs` mode becomes available if the base optimizations are available and the BSJobs signatures match. The plugin checks the thread count, that the handles belong to the game, and processor availability. This configuration assumes the original 16 BSJobs threads, of which the first six do most of the work here, and SMT pair numbering 0/1, 2/3 and so on. The active workers use LP 2, 4, 6, 10, 12, 14. Leave this option disabled on another PC or after changing `iJobThreads`.

Switching from `jobs` to `update` clears the worker preference. Switching to `constants` also clears the main thread preference. Outside a heavy scene or when the game loses focus, the plugin clears its preferences on the next Draw. The CSV `preferred_jobs` is 6 while the preference is active, 0 without it and −1 on denial. If another program changes the settings, the plugin leaves that program's choice in place. After an error, including Windows rejecting a request to clear a preference, it makes no further attempts until the game restarts.

## Processor selection under load

`SRO_CROWD_CPU` defaults to empty. To try it on the tested Ryzen 7 7840HS, add `-DSRO_CROWD_CPU=8` to the CMake configuration and rebuild the plugin. The number denotes a Windows logical processor in the only group. On another PC, measure the effect separately. To disable it at build time, set `-DSRO_CROWD_CPU=`. With the game running, switch from `crowd` to `hot` or from `update` to `constants` to clear the preference while keeping the lighting upload method.

In `crowd` and `update`, only the main Draw thread selects a CPU Set through the Windows 10 API, and only while it owns the game's foreground window. The hard affinity mask, ideal processor and priorities stay as they are. Admission thresholds were based on scenes with 25 and 50 bots. Eight consecutive Draw calls with at least 900 palette submissions enable the preference. It clears at the end of Draw when submissions fall below 750, when changing to a mode without CPU selection, or when the window loses focus. The count covers palette submissions across all passes. Player count is separate.

If a process or thread already has restrictions, or the API or processor is unavailable, the mode leaves scheduling to Windows. If another program changes the preference, the plugin stops writing CPU Sets for that session. In the CSV, `crowd_cpu` is the selected processor number, `-1` when there is no request, or `-2` if unavailable or on error. If Windows rejects clearing the preference, it may persist until the game exits. Test an empty scene separately. A permanent LP8 preference made P99 worse there.

To verify shader lookup, enable `audit`. `selections` should be positive and `shader_mismatches` should stay zero for the entire interval. On a mismatch, the plugin reverts to stock lookup until the game restarts. In `lookup` and `audit`, `vs_hits` and `ps_hits` count successful hints. Some passes require no pixel shader.

For lighting, effects and Utility passes, the plugin stores the slot index in the table. On each selection it rereads the current table and checks the bounds, occupancy and full ID. On a miss it uses ordinary lookup. It retains no object addresses between calls. Both native shader setter calls stay in place. Changes to the game code or conflict with other hooks make both modes unavailable. Alternate `mesh` and `lookup` to compare frame times.

The installer checks pose calculation code before changing rendering. With `poseCandidate=true`, `simd` and presets that include it check the eligible updates in the first Draw with any such updates. Rendering uses the stock result until verification succeeds. A mismatch blocks direct calculation until restart while the upload cache keeps working. `off` leaves the hooks in place for diagnostics.

## Verify lighting buffers

Compare `utility` with `lighting` when both commands are available. If BSUtilityShader code is incompatible, other verified paths, including prefetch, remain available. Inspect lighting, shadows and transparency in motion. For a comparison without hooks, disable the mod in MO2 and restart the game.

In `BSLightingShader` and `BSUtilityShader`, the game owns geometry constants in slot 2 at every stage. Replacing those buffers under ENB changed lighting even when write and bind counters matched. To check, freeze time in a scene with grass and rocks, capture frames in `off`, `lighting`, `utility`, `constants`, and then `off` again. Repeat with Complex Grass and additional shadows. Compare the same stationary regions away from the HUD. Specify a pixel rectangle (X, Y, width, height) and a brightness tolerance on a 0–255 scale that accounts for variation between control frames. This example compares a foreground rock in a 1366×768 frame at Whiterun.

```powershell
.\tests\CompareLighting.ps1 -Reference off.png -Candidate constants.png -Region 721,563,156,103 -MaxDelta 2
```

For a full comparison, alternate `lookup`, `material` and `utility` without SCO. With SCO active, `draw` can serve as the control, accounting for removal of the later modes. The lighting material setup accepts stock code or the verified combination of two associated changes with the recognized branch body and data addresses. It skips mixed variants. Slot 2 geometry constants are excluded from the hooks.

The game computes parameters for every pass. SRO compares the whole block with the last block for the same stage in slot 1 and reuses its own D3D11 buffer within one main Draw. A change to any byte requires a new upload. Each step retains the bind. Other buffer sizes and types follow the native path.

The verified path assumes sequential render-thread use of one immediate context, compatible resources on the same device, and a single Map/Unmap pair before the corresponding bind. If the upload fails or a prepared block remains without the expected bind, SRO tries to restore the data to the original buffer. An error disables only the affected stream until restart (lighting VS, lighting PS, or Utility VS). Additional readers of the original buffer, concurrent context changes and nested Map require separate verification.

In the CSV, `lighting_writes` should equal `lighting_binds`. `lighting_hits` counts skipped uploads. `lighting_skips` counts incompatible resource descriptions. `lighting_error` and `lighting_recovery_error` contain the HRESULTs of the upload and recovery attempt. Both are zero when no error occurs.

## Verify vertex reuse

Compare `simd` and `mesh` with the camera fixed. In `mesh` mode, `dynamic_requests` and `dynamic_bytes` count only actual uploads. Add `mesh_hits` and `mesh_reused_bytes` to those fields to get the full request workload. Measure frame time separately from the hit rate. Different faces and equipment can reduce matches.

The plugin keeps a 4 MiB system memory copy of the current page. Before reuse, it compares every byte under the native shape lock. Matches are possible only within the same main Draw while the stock allocator is appending to the same buffer with `WRITE_NO_OVERWRITE`. Moving to the next page through `End` invalidates all offsets. A mismatch uses the normal upload path. The game still owns skinning, body-part selection and draw commands. Check facial animation, equipment changes and model visibility in motion. Switching back to `simd` disables reuse.

On processors with AVX2, the equality check processes 128 bytes at a time. A separate translation unit builds with `/arch:AVX2`. The rest of the code retains its original CPU requirements. If Windows reports no AVX2 support, the check uses `memcmp`. `PaletteCacheTests` covers mismatches at every position in the block and its tail, different alignments, buffer changes, and reading the matched range via D3D11.

## Verify GPU waits

Compare `simd` and `pool` in the same process when both modes are available. With `NiTransformMulSSE` active, `simd` may be unavailable. To isolate the comparison in that case, compare two `constants` runs on versions 1.0.2 and 1.0.3 with the same SCO settings. Load the scene and wait for every bot to appear. Capture one pair of runs with stationary bots and another with running bots. Switch mode and let the scene warm up for several seconds before each capture. Switching back to `simd` disables replacement and releases spare resources. Bots can keep running across render-mode changes.

In `pool`, `constants`, `crowd`, `update` and `jobs`, SRO checks whether the next page is ready after the native `End`. If the `D3D11_QUERY_EVENT` is already complete, the page stays in the ring. If the GPU is still busy, SRO can replace the whole next pair. The evicted page returns to rotation only after `GetData(DONOTFLUSH) == S_OK` confirms it is ready.

If no pair is free, the game waits under the stock rules. At the start of the next Draw, SRO allocates one more pair until there are five (up to 20 MiB). The game keeps three slots and manages offsets, writes and binding. When the mode is turned off, it retains three valid pairs. Their addresses can differ from the original ones.

If the `pool` event is unavailable, check `geometry_available` in a diagnostic build and the dynamic buffer owner's log. A changed allocator causes both geometry optimizations to be skipped. If only the vertex upload code changed, `mesh` may be unavailable while `pool` works. Incompatible resources or a D3D11 error stop pool swaps until the mode is next enabled or the context changes.

## Counters and validation

`skyengine-palette-<PID>-<QPC>.csv` is created next to the SKSE logs. Each row represents an outer Draw on the main thread. The file buffer flushes every 60 Draw calls. Draw time in ms is `1000 * (end_qpc - start_qpc) / qpcFrequencyHz`. SkyTrace's `run.json` gives the frequency. Use Present intervals for full frame time.

With `available=1`, the five counters below sum to `calls`. With `off` or an unavailable context, `available=0` and all calls follow the native path.

| Counter | Meaning |
|---|---|
| `uploads` | Uploads of both palettes in a single Map |
| `reused_previous` | Uploads of the current palette only in a single Map |
| `draw_hits` | Pair rebinds within the current Draw without Map |
| `cross_draw_hits` | Pair rebinds from an earlier Draw without Map |
| `fallbacks` | Calls forwarded to the stock uploader |

Calculation and upload are counted separately. `simd_updates + verified + native_prepares + same_frame` equals `calls`. In `simd` after warmup, a scene with characters should show `simd_updates > 0`, with both `mismatches` and `simd_blocked` at zero.

| Counter | Meaning |
|---|---|
| `simd_updates`, `simd_bones` | Palettes updated by SIMD and the sum of their sizes in bones, including empty slots |
| `verified`, `mismatches` | Comparisons with the game and discrepancies |
| `native_prepares` | Stock calls without verification, including allocation and resizing |
| `same_frame` | Repeated request with an already processed frame number in `verify` or `simd` |
| `simd_blocked` | 1 when calculation replacement is blocked for the rest of the session |

For geometry comparisons, confirm `geometry_available=1` in both modes, `pool_status=0` in `pool` and comparable load by `dynamic_wraps`. Compare average wait time per Draw, including zeros, and P50/P95/P99 Present intervals. Substitution count alone cannot show the gain. Resource creation can add cost before the first swap. Compare the onset of load as well.

| Counter | Meaning |
|---|---|
| `dynamic_requests`, `dynamic_bytes` | Actual dynamic mesh requests and byte volume on the stock upload path. With `DynamicVBFrameCache` active, the request hook is absent and both counters are zero. |
| `dynamic_wraps`, `reserve_pages` | Ring wraps across all paths within Draw and the current reserve size in 4 MiB pages |
| `pool_rotations`, `pool_exhausted` | Next-slot substitutions and fallbacks to stock waiting due to a lack of a free pair |
| `pool_status` | Pool HRESULT. 0 means active, 1 means disabled or no context, and a negative value means an error |
| `buffer_sleeps`, `buffer_sleep_qpc` | Count and total duration of Sleep calls in the shared geometry allocator per main Draw, including its other paths. Time in ms is `1000 * buffer_sleep_qpc / qpcFrequencyHz` |

Palette counters include all skinned meshes that reach this setter. If the CSV is missing, check the build flag and the `Render hooks PID`, `No compatible render paths` and `Renderer disabled` messages. If the diagnostic file fails to open, the plugin closes the events and skips hook installation. If only palette uploading changed, other compatible paths can work with `calls` at zero.

Skyrim owns animation and memory for both palettes. SIMD updates already allocated buffers under the skin lock, moves the current palette to previous once when the game frameID changes, and retains old values for missing bones. The optimization applies to all eligible meshes regardless of actor movement.

The skin address is used only for lookup. Before binding, the plugin compares the actual bytes, size and page generation. A miss copies data directly to the page snapshot, while a hit skips the copy. All D3D calls occur after releasing the lock. The cache is limited to 64 GPU pages of 64 KiB each with matching CPU copies. New ranges append via WRITE_NO_OVERWRITE. Page reuse through WRITE_DISCARD invalidates earlier references to the page. Requires the immediate context, D3D11.1 ConstantBufferOffsetting and MapNoOverwriteOnDynamicConstantBuffer.
