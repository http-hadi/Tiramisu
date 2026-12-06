# Xbox crash triage, December 5, 2026

Baseline is main at `35c2c75`, with manifest version `0.2.27.0`. The read-only feed returned 450 JSON Lines records received December 2–5 UTC. The records include 110 guest or host fault outcomes, 249 entry or load returns, 88 guest exits, one running report, and two crash records without an outcome. One of the latter reports was explicitly marked as a fixture. At least 26 guest faults appear as both a launch record and a stack-bearing crash record, matched on build, report identity, title, launch sequence, code, and timestamp. The fault total counts records. Only 53 of those records have a fault signature. A follow-up read returned the same 450 rows. A guest exit or returned entry point alone establishes neither a crash nor playable gameplay.

## Changes

| Evidence | Shared change | Verification scope |
| --- | --- | --- |
| Six 0.2.27.0 records (three launch records and three crash records) recorded live calls to seven unresolved VC10 CRT exports. | Register a bounded `MSVCR100.dll` bridge for the Win64 heap family, string functions, PID, initializer table and legacy `_vsnprintf`. Prefer a game-supplied provider through the guest loader. Keep the fallback's allocator and callback state together. The layout-dependent CRT surface remains unresolved. The PE32 allocator and initializer paths operate on guest memory. Other new PE64 exports are kept out of PE32 host dispatch. | Exercise heap round-trip, return pointers, zero padding, initializer order, failure propagation, exact-fit formatting, truncation and unknown exports. |
| Thirty-two 0.2.27.0 GameMaker records list a missing static import of `DwmEnableMMCSS`. Sixteen have the same executable-relative AV signature. | Bind the compositor scheduling request to an explicit unsupported HRESULT on Xbox and provide its one-argument x86 ABI. | Test both BOOL values and argument count. The import list supplies no evidence that this call caused the AV. |
| Eight fault records list `SHGetDiskFreeSpaceExW` as an unresolved import. The existing kernel32 function reports fixed fabricated capacity. | Bind the shell export to the existing kernel32 entry point and query the VFS-resolved directory's real filesystem. A bad path fails without writing output parameters. The PE32 call passes actual guest output buffers. | Compare total capacity and output invariants to `statvfs`; test absent paths, current-directory lookup, and shell/kernel routing. Mounted disc-image capacity remains unsupported. |
| Stack reports lacked the launch stage, and caught host SEH in mapping and PE32 execution supplied a code without a module and offset. | Carry the current launch stage into the existing crash record. Add a resolved host module and relative offset to the existing launch record where the wrapper supplies a fault PC. Leave unclassified addresses without an absolute pointer. | Verify stage, leaf-only module and offset serialization under the existing opt-in policy. |
| The older Qt reports enter the native UCRT handle path. The VFS-to-CRT bridges also borrowed a `FILE*` beyond the VFS lock and could register it as owned if descriptor creation failed. | Duplicate local descriptors under the VFS lock, install only a valid owned stream, and release it through the CRT descriptor table. Invalid and retired VFS file handles return errors. Extensionless UCRT forwards reach the existing wrapper, and the native Windows call translates only `STATUS_INVALID_HANDLE` to `EBADF`. | Cover independent descriptor lifetime, mode failure, double close, and static forwarder routing in the offline gate. The strict-handle exception filter requires a Windows or Xbox run. |
| All eight Brawlhalla fault records report a missing Shell32 `SHGetSettings` import. | Return the requested `SHELLFLAGSTATE` bits from guest Explorer options. Use guest defaults for unset options and legacy presentation modes. Leave unrequested bits untouched. | Verify the defaults, registry changes, inverted `HideFileExt` settings, and PE32 output buffer and calling convention. The records do not establish that the import caused the Adobe AIR faults. |
| The offline WebXfer test stopped linking after its new update endpoints began calling the shared update checker. | Link the update checker into the regular and cached WebXfer test builds. | Rebuild the endpoint test and run the dedicated update checker suite. The UWP host build already links this dependency. |
| The legacy CRT assigned a host `FILE` during `_open_osfhandle`. `_fdopen` could then attach a second stream to the same host descriptor in a second guest slot. `freopen_s` retained the old slot when host `freopen` closed its stream during a failed reopen. | Keep adopted descriptors on their own until a stream attaches. Preserve the guest descriptor number on `_fdopen`, give it one stream owner, and retire the table entry when close or a failed reopen consumes the stream. Check requested write access against the virtual file before adoption. | Exercise close with and without a stream, incompatible mode, repeat association, descriptor identity, and reopen failure. These are shared file-lifetime fixes found during source review. |
| An IOCP registration could outlive its virtual file and send completions for an unrelated open that reused the file slot. Rebinding could silently change the destination and key. | Store the association with the live file and capture it under the file lock when starting the transfer. Retain the port generation in each captured association. Reject closed files and repeated associations. Keep a port active while a duplicate remains open. Reserve the low two bits on synchronization handles so the `OVERLAPPED.hEvent` low bit can suppress the packet and still signal its event. | Cover closed files, new opens, rebind rejection, original key delivery, duplicate closes and tagged events through the regular file and synchronization entry points. |
| `GetOverlappedResultEx` could return success on a failed event wait, a pending eventless transfer, or a completed transfer with an error status. It reported incomplete I/O for a timed-out wait. | Distinguish pending polls, finite timeouts, failed waits and APC interruptions. Wait on the operation status for eventless transfers and publish the completed byte count before publishing its status. Translate terminal NT errors through the shared NT-to-Win32 mapper. Validate the completion routine and prepare the data range in `ReadFileEx` and `WriteFileEx`. | Test polling, tagged event timeouts, invalid events, an eventless completion, APC interruption, cancellation, EOF agreement between the result and callback, and a missing callback. |
| The PE32 launcher imported `CreateProcessA/W` through generic pointer widening. Win64 `PROCESS_INFORMATION` is 24 bytes and PE32 allocates 16, so both normal denial and modeled child creation could overwrite the next guest fields. The heuristic could also reinterpret the resulting opaque process handle as a guest address when a caller waited on or closed it. | Validate guest startup, output, and text buffers before dispatch. Use a separate Win64 result and write back the four PE32 fields. Propagate the native bridge's failure code to the x86 last-error slot, and preserve handle arguments for waits and closes. Include the most recent PE32 bridge import in the local log for caught execution faults. | Exercise both launcher entry points, process denial, the existing modeled child hook, adjacent data preservation, wait and close. The Gothic launcher records do not name `CreateProcess` or establish this bug as their cause. |

## Follow-up feed

The read-only feed grew to 466 records. All 16 additions came from public build `0.2.27.0`, before the telemetry fixes entered master. They include ten normal returns, three guest exits, and three stack-bearing guest faults. Two Breeders v0.28 records and one Spirit Valley Demo record show the same host `0xc0000008` signature. They add UnityPlayer frames to the existing invalid-handle group and report no new missing import, DLL load failure, or graphics error. The final read added one return and reached 467 records with 113 fault outcomes and two crash records without an outcome. Device Portal responded on the Series S and listed Tiramisu LocalState. The visible game directories did not include the affected titles, so this follow-up has no matched-game hardware reproduction.

Among the fault records, the reached missing-API field lists the seven VC10 names covered by the first patch and two unqualified probe names. The failed-load field lists the two Brawlhalla modules and one `nvapi64.dll` probe. The runtime already has an NVAPI bridge, and the single record provides no failed NVAPI call to test. Static import lists and failed-load names are tracked separately from calls reached at runtime.

A subsequent read reached 472 records. Four new records are selftest returns. Fantasy General II accounts for the fifth, an early guest exit with code 53 and a failed `steamclient64.dll` load. All five used public build `0.2.27.0`. The Fantasy General II record has no fault stack, unresolved import, or reached missing API. Establish the required Steam client path with a fresh trace from an authorized installation before changing that dependency's routing.

The next read reached 485 records, adding four selftest returns, two guest exits and seven fault records from `0.2.27.0`. Six faults are three launch/crash pairs for Barro GT, all anchored to `SC Jogos Launcher.exe+0x101810d`. The records list UxTheme ordinals, `wine_get_version` and a failed `wintab32.dll` load, with no reached missing API or evidence of which call caused the access violation. The other fault is Billies Wheelie with the same `ntdll.dll+0x1642aa` and `kernel32legacy.dll` frames as the earlier Unity invalid-handle reports. The IOCP fix addresses a separate defect reproduced in the offline file bridge.

A subsequent read reached 489 records. The four additions are selftest returns from `0.2.27.0`. The overlapped-result fixes address defects found in the shared runtime, with no new title crash attributed to those defects.

The next read reached 514 records. The 25 additions all came from `0.2.27.0`. Eleven are selftest returns. Gothic II Gold Classic accounts for four `GothicStarter.exe` host access violations during PE32 execution on Series X, nine `Gothic2.exe` execution returns with code 19 (`TRT_ERR_PE32_EXECUTION`), and one starter mapping return with code 8 (`TRT_ERR_ALLOC`). The four crash records have no fault module, stack, or missing API details. The visible Series S Dev Mode library and the local test corpus do not contain a matching installation. Fresh title traces are needed to establish the exact failure and determine what stops `Gothic2.exe`.

The next read reached 520 records. Of the six additions, two are selftest returns, two are Blameless execution returns, and two are 1v1.LOL reports. All six used `0.2.27.0`. Blameless returned `TRT_ERR_PE32_EXECUTION` with nine missing static OpenGL imports and no reached API or stack. 1v1.LOL recorded an early exit with code 127 and another stack-bearing invalid-handle fault.

The final read reached 523 records. Build `0.2.27.0` contributed two more selftest returns and one exit from 1v1.LOL's `ZFGameBrowser.exe`. Its static import list includes eight Bluetooth GATT functions and three Network Diagnostics Framework functions. It recorded no reached missing API, failed module load, or fault address. A browser startup trace is needed to determine which dependency affects execution. The feed now contains 92 guest fault records, 33 host fault records, 96 guest exits, 299 returns, one running report, and two records without a recorded outcome.

## Open signatures

- **Sonic Triple Trouble 16-bit.** Sixteen stack records and sixteen launch records point to a secondary host access violation at `tiramisu.exe+0x34912` in 0.2.27.0. Both published images matched archived linker maps. The offset lands in the exception filter’s attempt to dump fault-site instruction bytes. The filter now snapshots the exception and captures only a bounded best-effort unwind. Reporting occurs after the handler takes control, and the PC is handled as an address label. The static DWM import is a separate gap. The original guest exception is still unknown and needs a new run.
- **Unity and native invalid handles.** Thirty-four stack records share host `ntdll.dll+0x1642aa` with `0xc0000008`. Thirty-two include `kernel32legacy.dll` and UnityPlayer frames. Two include kernelbase, UCRT and Qt frames. Static and dynamic kernel32legacy lookups now use the guarded kernel32 export table. The CRT descriptor changes cover a concrete ownership defect and the Qt call path. The exact API that supplied the invalid handle in the Unity stacks still needs identification with a fresh trace.
- **Mapping and interpreter host faults.** The 12 mapping faults cover Undertale (6), Tomb Raider Anniversary (5), and Dragon Ball Xenoverse (1). The 20 x86 host faults cover Sonic (9), Half-Life (5), Gothic II Gold Classic (4), RetroArch (1), and Chip's Challenge (1). OpenSpindrift has the remaining native-entry host fault. These rows lack the fault location needed to distinguish crashes inside the loader, ABI dispatch, graphics, or resource code. Current builds can record the host fault signature and log the most recent PE32 bridge import.
- **Other fault signatures.** One older stack report places a breakpoint exception in a guest executable. Its launch record cannot show whether it came from a debugger check, an assertion, or an explicit break. One Qt6Gui stack row lacks an outcome, and a TestDll row is marked as a fixture. The PE32 host faults include one C++ exception in addition to fifteen access violations. Two older guest-fault launches carry only code 5. These need a phase, exact module or call site before a fix can be isolated.
- **Managed DLL probes.** Three 0.2.26.0 guest exits report multiple doubled DLL suffixes. The shared loader already checks for an existing extension in its name probes. The records do not identify which caller supplied those names or confirm the probes were fatal.
- **Brawlhalla and Adobe AIR.** The eight fault records contain four stack-bearing faults at two offsets in `Adobe AIR.dll`. Three additional launches recorded exit code 3. The DDE bridge validates identifiers, isolates an instance's string handles, releases its objects on shutdown, and fails cleanly when a conversation transport is unavailable. Shell disk-space queries use the VFS, and `SHGetSettings` uses guest Explorer preferences. New traces need to identify any used RPC or ATL exports, the MSI ordinal calls, and the input that fails in Adobe AIR.
- **Slay the Spire and Java.** Three stack records and three launch records report a JVM access violation at `jvm.dll+0x27b1da`. The first patch implements the seven reached VC10 calls. The follow-up adds observed math, integer conversion, errno and lock operations. `strtoul` now uses the Windows 32-bit `unsigned long` contract even on LP64 hosts. Retesting requires the authorized matching JVM and game. CRT data exports and version-dependent FILE, C++ exception and object layouts require their own validation.
- **Icy Tower.** Two records show the x86 path returned. The feed contains no fault outcome for these launches and no rendering or playability evidence.
- **Remaining graphics and middleware signals.** Two GDI+ exports in older rows have implementations in the current tree. Isolated shader-failure counters and an early device error do not identify a rejected operation. Correlate them with launched build, renderer and the first failing call before changing a GPU contract.
- **Blameless and fixed-function OpenGL.** The texture query now reads minification and magnification filters, wrap modes, and comparison mode from the bridge's texture state. The lighting, material, texture-generation and texture-environment imports require additional rendering behavior. A patched title trace is needed to establish whether those calls are reached and which stage stops PE32 execution.
- **Overlapped file offsets.** The stdio transfer path proceeds after an unchecked seek and can use the stream's current position when the requested seek fails. The next file I/O regression should cover rejected offsets, file position on synchronous and overlapped handles, and the all-ones append offset for writes.

For follow-up, compare the deployed package version and executable hash, reproduce through the normal Play path, and use the first bad return or fault location to drive a synthetic regression. Track the actual rendered menu, input response, and gameplay separately from load results.

## Test results

- Baseline `test_telemetry_fixes` reported four failures covering VC10 binding, the DWM contract and ABI, and the shell disk-space export. The patched suite passed all 111 checks.
- `test_telemetry` passed all 63 checks, including the new launch stage and host fault signature assertions.
- `test_conformance` reported zero PE32 ABI gaps. The initial broad run caught an unintended shfolder alias for the new Shell32 export. The final registry exposes it only through Shell32 and kernel32's existing entry point.
- The corpus smoke test loaded all 123 PE files from the existing Mineplex corpus and exited successfully. This was load-only verification.
- The UWP host compiled and linked with the final runtime sources. The resulting executable passed the build script's subsystem and export checks.
- The broad offline rerun exposed a timing race in the FNA mouse probe under build load. The test now feeds a raw delta after the managed probe enables relative mode, then verifies the delta and its consumption. Both the config-selected and environment-selected backends passed. This change is limited to the test harness.

The complete offline gate passed across two runs. The first completed through the pre-FNA checks. The second resumed at the corrected FNA probe and passed through the final telemetry regression suite.


## GitHub preparation

The first verified batch landed on master as `b20a6a3`. Both batches keep the existing package version. The release gate for the affected titles is a fresh Xbox run that preserves the original fault under the repaired reporter, then verifies a rendered menu and gameplay where an authorized install is available. Startup and load-only checks support the API changes but do not establish those title milestones.

The follow-up regression tests failed in six places on the first patch batch. They passed after the DDE, VC10 and dynamic kernel32legacy changes, with 117 focused checks and zero PE32 ABI gaps. The linked UWP host and 123 load-only corpus checks passed again.

The complete offline gate exited successfully on the follow-up runtime. Both managed FNA backend-selection modes passed in that run.

The current descriptor and Shell32 batch passed 136 focused checks, with zero PE32 ABI gaps. The UWP build linked and passed its subsystem and export checks. The offline gate ran through its final stage across three invocations. It resumed at WebXfer after the link fix and resumed at the final telemetry test after clearing generated test binaries to recover disk space. The separate corpus load test passed for all 123 PE files. Optional corpus DLL entry-point execution was outside this run. The affected titles need fresh game runs and the Windows exception path needs a strict-handle reproduction.

The stream lifecycle follow-up passed 143 focused checks, the NT and asynchronous I/O suites, and the PE32 ABI check with zero gaps. Both sections of the offline gate passed. The split allowed generated test executables to be cleared between sections on the build server. The rebuilt UWP host passed link and export verification. All 123 binaries in the existing corpus passed the separate load-only check.

The IOCP regressions for rebinding, original key delivery, closed handles and stale associations failed against the prior build. The updated async I/O suite passed all 61 checks. Both sections of the offline gate passed, including the synchronization suites and PE32 ABI verification with zero gaps. The UWP host linked and verified its exports. All 123 corpus binaries loaded. The two new title signatures still need fresh runs on a patched Xbox build.

The prior build failed eight of the new overlapped-result checks. All 71 async I/O checks and both sections of the offline suite passed after the fix, including the NT and synchronization regressions. PE32 conformance found zero ABI gaps. The UWP host linked and passed its export checks, and the separate corpus run loaded all 123 binaries. Verification was offline and covered the shared runtime behavior.

## PE32 launcher soak

Run `tests/out/test_telemetry_fixes --pe32-launcher-soak 300` after building the offline tests. The loop uses the PE32 import dispatcher in a single guest address space. Each cycle checks denied process creation through a process-threads API set, guest last error, a successful launch through the existing modeled-child test hook, exact result width, and handle waits and closes through their API sets. The mode stops on its first failed cycle and reports the number of cycles and elapsed time. The modeled child produces deterministic test results without starting a game.

The prior runtime terminated on the initial launcher fixture. An intermediate build fixed the output width but still failed three forwarded-call assertions. The final focused suite passed all 150 checks.
The final build completed 8,467,912 launcher cycles over 300 seconds without a failed check. Twenty independent PE32 load and execution fixture runs passed during the same window. The soak worker held 25,652 KiB of RSS across all 19 steady-state samples. Those figures measure the offline launcher fixture. Both sections of the offline gate passed, the ABI scan found zero gaps, the UWP host linked and verified its exports, and the load-only corpus passed all 123 binaries. The Gothic II fault still needs a trace on a patched console build.

## OpenGL query regression

The prior bridge failed the static export lookup for `glGetTexParameteriv`. The new query shares the fields used by `glTexParameteri`, follows the active texture unit, and uses context-local defaults for each target. Invalid enum queries preserve the output and set the GL error. The PE32 bridge dispatches three stdcall arguments and checks the range of the single 32-bit output. These changes cover the scalar sampler state that the bridge tracks. Other texture properties and the bridge's shared 1D/2D named-texture binding remain compatibility gaps.

The final runtime passed 42 OpenGL checks per run across 2,068 runs in 60.01 seconds. The suite covers the registered PE32 call, adjacent guest memory, and the existing PE64 OpenGL fixture. The ABI scan found zero gaps across the registered built-ins, all 150 telemetry regression checks passed, and the UWP host linked and verified its exports. The load-only run passed all 124 PE files found in the corpus, including both OpenTTD executable paths. No affected title was exercised in gameplay on the patched Xbox runtime.

## Console follow-up

| Title or signature | First evidence to capture on a patched Xbox build |
| --- | --- |
| Gothic II Gold Classic | Start both `GothicStarter.exe` and `Gothic2.exe`. Record the stage, module and offset, last PE32 bridge import and exit result for each. |
| 1v1.LOL and the Unity invalid-handle group | Capture the call that first rejects a handle, the handle's origin and lifetime, and the browser helper's separate exit result. |
| Blameless | Record which fixed-function OpenGL calls are reached and the first execution or rendering failure after texture-query resolution. |
| Sonic Triple Trouble 16-bit | Capture the original guest exception now that crash reporting avoids the secondary host fault. |

For any title that reaches gameplay, record the console model, build, time in gameplay, presented frames, peak process memory, and any interruption. Verify controls, audio, and save or reload where the title supports them.

## Detection completeness (0.2.31.0)

Records now also carry: progress (ordered milestones reached: device11,
device9, first_frame, steam), last_events (the last 10 notable things the
guest did: milestones, first stub/import/load failures, survived
exceptions), exc_seen (exceptions the guest raised and survived, with
counts - the road to the fatal one), peak_mem_mb (session peak, not just
the value at death), presents (frames actually shown), and call counts
on missing_apis entries ("name xN"). The receiver whitelist accepts all
of it. A guest_exit code 127 record now shows how far the game got, what
it touched last, and what it survived on the way - the next blocker is
readable from the record instead of guessed.

## Detection completeness v4 (0.2.32.0)

Second completeness round, from the full 725-record gap audit
(~/workspace/telemetry-crash-log-gap-audit.md: 208 of 293 bad outcomes
carried no fault code/module/offset; all 43 host faults were
detail-free; no record had a thread id, exception address, last API,
exit caller, or loaded-module list). Records now also carry:

- fault_addr + thread_id + fault_thread (guest/worker/host) on crash
  AND launch records, filled on every host path that knows them:
  guest SEH conclusion, map/run SEH, the host unhandled filter, and
  the worker-thread fault reporter (whose callback now also receives
  the exception address + thread id).
- last_api: the newest entry of the bridge gap-trace ring (the last
  traced bridge call before the record was written).
- guard_hit: the last defensive handle validation that rejected a
  guest handle (validator + handle value). This is the channel meant
  to finally name the API behind the shared 0xC0000008 cluster.
- exit_caller: for guest_exit records, the resolved return address of
  the ExitProcess call (e.g. "[GUEST] GameAssembly.dll+0x1234"), so a
  silent exit 127 now says WHO asked to exit. fault_module/offset on
  a guest_exit record carry the same resolution.
- loaded_modules: the guest images mapped at record time (<=48), so
  offsets can be resolved against what was actually loaded.
- prev-session host faults: a faulting thread now also writes a
  launch-fault-detail.bin (code/addr/tid, atomic tmp+rename). If the
  host dies outright, the next launch finds the checkpoint still
  "running" and emits the host_fault record itself, with the detail
  attached, exactly once. Game/exe are empty on those records (the
  session never began) -- the anon id + phase + fault detail carry it.

Still open after v4: last_api only covers gap-traced calls (not every
bridge entry); the x86 lane fault paths do not yet write the detail
file; registers stay in the local crash bundle by design.
