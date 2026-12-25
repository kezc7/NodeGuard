# NodeGuard v1.0.0

**Lossless, self-verifying, zero-trampoline `NiNode::GetObjectByName` scene-graph lookup accelerator for Skyrim SE / AE / VR.**

- **License:** `GPL-3.0-or-later` (see [`LICENSE`](LICENSE))
- **Plugin format:** Pure SKSE64 DLL — **no `.esp`/`.esl`/`.esm` plugin**, **0 trampoline bytes**
- **Runtimes:** Skyrim SE (`1.5.97`), Skyrim AE (`1.6.x`), Skyrim VR (`1.4.15`) via CommonLibSSE-NG Address Library

## What It Optimizes

Skyrim's `NiNode::GetObjectByName(const BSFixedString&)` performs a recursive depth-first traversal (`O(N)`) across every child node and bone in a subtree on every call. In heavily modded load orders combining XPMSE skeletons (200–350+ bones per actor), FSMP/CBPC/Settle hair and cloth physics (often 100–300+ dynamic bones per wig or outfit), Precision, TrueHUD, TDM, IED, SimpleDualSheath, SmoothCam, ImprovedCameraSE, and animation frameworks, the same bone and node lookups repeat constantly across every frame.

**NodeGuard** replaces repeated traversals with a **lock-free, single-cache-line (64-byte) `thread_local` 2-way set-associative lookup (`O(1)`)** backed by:

- **1,024-bucket atomic epoch invalidation** along the ancestor chain (4 KB, L1-resident) so mutating one actor's subtree never evicts unrelated actors.
- **Per-vtable templated thunks** covering 12 core `NiNode` classes plus 10 runtime-verified extended subclasses — preventing cross-wiring between shared or overridden vtable slots.
- **Automatic VR vtable shift (`+1`)** for `GetObjectByName` (`0x2A` SE/AE, `0x2B` VR) and mutator slots (`0x35–0x3C` SE/AE, `0x36–0x3D` VR).
- **Recursion-depth bypass** so internal recursive DFS steps on a cache miss never thrash the cache.
- **Seqlock insert validation** (`epochBefore == epochAfter`) so concurrent mutations never leave torn entries cached.
- **ABA protection** for both positive entries (name check + optional parent-chain verification back to `root`) and negative entries (case-insensitive 64-bit FNV-1a hash tag defending against `BSStringPool` pointer reuse).
- **Destructor & lifecycle invalidation** (`ScalarDeletingDtor` slot `0x00`, `TESObjectLoadedEvent`, `TESCellAttachDetachEvent`, `TESFormDeleteEvent`, `TESResetEvent`, `TESSwitchRaceCompleteEvent`, `MenuOpenCloseEvent` for RaceSex/Loading/Main Menu, and `kPreLoadGame`/`kPostLoadGame`/`kNewGame`).
- **Live self-verification & auto-disable circuit breaker** (`uVerifyEveryN`, `uMaxMismatchesBeforeDisable`) with zero hot-path disk I/O (mismatch logs are queued via bounded `SKSE::GetTaskInterface()->AddTask`).

## Installation (Mod Organizer 2 / Manual)

Install `NodeGuard-1.0.0.zip` directly in MO2 or extract its contents into your Skyrim `Data\` folder:

- `SKSE\Plugins\NodeGuard.dll`
- `SKSE\Plugins\NodeGuard.pdb`
- `SKSE\Plugins\NodeGuard.ini`
- `README.md`
- `LICENSE`

Logs are written to your SKSE log directory as `NodeGuard.log`.

## Configuration (`SKSE\Plugins\NodeGuard.ini`)

| Section | Key | Default | Description |
| --- | --- | --- | --- |
| `[General]` | `bEnabled` | `true` | Master enable switch (no hooks installed when `false`). |
| `[General]` | `bCacheNegativeLookups` | `true` | Cache missing-node lookups using a case-insensitive 64-bit FNV-1a tag. |
| `[General]` | `bHookDestructors` | `true` | Hook scalar deleting destructors (slot `0x00`) to invalidate ancestor chains immediately. |
| `[General]` | `bHookExtendedSubclasses` | `true` | Patch 10 extended `NiNode` subclasses after runtime mutator-slot verification. |
| `[Safety]` | `bVerifyParentChain` | `true` | Verify cached positive hits still descend from the queried `root` (up to 64 hops). |
| `[Safety]` | `uPositiveMaxFrameAge` | `120` | Max frame lifetime for positive hits (`0` = same-frame only, max `3600`). |
| `[Safety]` | `uNegativeMaxFrameAge` | `15` | Max frame lifetime for negative hits (`0` = same-frame only, max `600`). |
| `[Safety]` | `uVerifyEveryN` | `2048` | Run live vanilla verification every N hits (`0` = disabled, max `1000000`). |
| `[Safety]` | `uMaxMismatchesBeforeDisable` | `32` | Auto-disable for the session after N verification mismatches (`0` = never, max `10000`). |
| `[Diagnostics]` | `uStatsLogIntervalSeconds` | `60` | Minimum interval between periodic menu-triggered stats logs (`0` = load/save only). |
| `[Diagnostics]` | `uLogLevel` | `2` | `0`=trace, `1`=debug, `2`=info, `3`=warn, `4`=error. |

## Verification Status

- **Offline verified:** Clean-room C++23 Release build (MSVC x64 + Ninja + CommonLibSSE-NG), Catch2 unit tests, ABA/seqlock/8-thread concurrency stress tests, realistic 650-node skeleton+wig micro-benchmark, `dumpbin /EXPORTS` triad verification (`SKSEPlugin_Load`, `SKSEPlugin_Query`, `SKSEPlugin_Version`), and `dumpbin /DEPENDENTS` release-CRT verification.
- **Not yet verified in-game:** Live Skyrim SE / AE / VR runtime loading, frame-time impact in populated modded scenes, and compatibility with other scene-graph/physics DLLs must be confirmed by launching the game and inspecting `NodeGuard.log`.

## Building from Source

```powershell
.\tools\build.ps1
.\tools\package-release.ps1
```

## License

NodeGuard is free software licensed under the **GNU General Public License v3.0 or later** (`GPL-3.0-or-later`). Every source file is clean-room original code written without copying from any non-GPLv3 mod source.
