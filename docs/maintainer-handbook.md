# Tiramisu Maintainer Handbook

The operational truth for keeping this project alive. Architecture is in
`docs/00-architecture.md`; launch composition is in
`docs/launch-composition.md`. This file is about the *workflow*: how a change
goes from an idea to a console, what breaks, and what the automation does
when nobody is watching.

## The release pipeline (the only path to a console)

```
code change (isolated worktree)
  -> targeted suites
  -> FULL gate: tools/build-test.sh (RC=0, 76 RESULT lines)
  -> manifest version bump (package/AppxManifest.xml, FIRST)
  -> commit + push to master (fetch + rebase, never force-push)
  -> tools/release.sh (SKIP_GATE=1 TRT_JOBS=2) — builds host once,
     packs BOTH flavors into out/release/
  -> deploy.sh install main, then Edge (portal, DP_PASS in-shell only)
  -> portal-verify BOTH packages at the new version
     ("INSTALL OK" alone is a false positive — verify via the packages endpoint)
  -> gh release create vX.Y.Z.0 with exactly 4 assets:
     Tiramisu.msix, Tiramisu-EdgeSpoof.msix, dev.cer, edge-dev.cer
```

`tools/build-test-cached.sh` is STALE — never use it. `tools/build-test.sh`
is the only valid gate.

### Version identity (read this before you ship anything)

- **Same-version-different-content installs are REFUSED.** Every content
  change needs a version bump.
- Bump the manifest FIRST, then build. The bump commit's tree is the
  release tree.
- **The release tag must point at the release commit, never HEAD by
  default.** A release created from HEAD after a later bump landed ships
  the wrong build under the wrong label (this happened to v0.2.38.0:
  its tag pointed at the 0.2.39.0 bump commit). Before `gh release
  create`, assert: the manifest version at the tag commit equals the
  tag. `tools/ship-check.sh <gate-log> <gated-commit>` enforces the
  gate side of this: push only if HEAD equals the gated tree, or differs
  from it by the manifest bump only — otherwise re-gate.
- A version with no GitHub release is not "shipped" — it is
  fixed-in-master. The ledger distinguishes: `fixed-in-master` →
  `released` → `deployed`. `ledger-sync.py` (goal hidden_files) owns
  those fields; humans do not hand-edit them.

### Deploy rules (Xbox)

- Never reboot, power off, force-kill, or uninstall anything on the
  console. Never uninstall the main package. One deploy at a time.
- Before EVERY deploy: `/api/stop` the guest, then stop the app.
  The deploy's package install terminates the app as part of the upgrade
  — that is the sanctioned path.
- A graceful stop can 400 E_ILLEGAL_STATE_CHANGE while no guest runs.
  Benign.
- Portal: https://10.0.0.23:11443, Basic auth. A POST/DELETE in a FRESH
  process 403s unless an authenticated GET first sets the CSRF cookie —
  send X-CSRF-Token after that. `/api/os/info` is NO-AUTH.
- The app server (:9127) can go silent while the app itself is alive
  (suspended, or the listener thread died). Check the app log tail for
  "lifecycle: suspending" before calling it crashed. If :9127 is down,
  HOLD the deploy — a manual quit + relaunch of Tiramisu from the TV
  is the fix, and only Ben can do it.
- App start needs `package` AND `appid`, each base64; appid is the FULL
  PackageRelativeId (main `Xan.Tiramisu_x81jywntpvgne!App`).

## Worktrees and the two-driver rule

Two drivers share the mineplex workspace (the main chat and the parallel
stream). Rules:

- NEVER work in the dirty `~/tiramisu` checkout. Work in isolated
  worktrees off `origin/master`. Remove a worktree when its work is
  merged; verify per-file against main before deleting anything that
  holds uncommitted diffs.
- Before creating a wave dir or spawning builders for a phase: check
  `~/workspace/.driver-claims/` for a claim marker AND inspect existing
  wave dirs for foreign work (RESULT.md files, uncommitted diffs not made
  by your agents). Touch `~/workspace/.driver-claims/<phase>-mainchat`
  when the main chat drives a phase.
- **ONE BUILD PER WORKTREE.** Never run standalone compiles/test builds
  in a worktree while `tools/build-test.sh` is running there (or vice
  versa). The gate `rm -rf`s `tests/out/trt_objs` and parallel-renames
  objects; overlapping builds delete each other's temp objects and the
  gate dies silently with a 1-line log. Sequence: standalone iterations
  first, then ONE clean gate, hands off until it reports.

## Environment hazards (all proven, all bitten before)

- **Skye client retries.** The bridge client RETRIES commands on
  connection drops — side-effect commands run TWICE. All splice scripts
  must check a marker and exit if already applied. Treat "already
  exists / nothing to commit / up-to-date" outputs as the retry echo of
  a successful first pass — VERIFY STATE instead of re-running.
- **Heredocs through Skye break** on quotes/backticks AND on `\n` inside
  python string literals. Write scripts locally, base64 them over, then
  run.
- **Remote shell is zsh.** `${PIPESTATUS[0]}` is bash syntax and silently
  wrong there — judge compile success by printed errors / subsequent
  suite runs, not RC echoes. Bracket globs like `[p]lex` fail with
  "no matches found" (nomatch); quote echo markers. `pgrep -f` patterns
  self-match the probing command — always bracket-trick the pattern
  (`"[v]itest"`, `"[c]oder -z"`) and confirm with log mtime + .done,
  never pgrep alone.
- **nice-guard.** Mineplex runs a 1-min cron guard that KILLS any process
  whose comm starts with `test_*` over ~900MB RSS (and >95% CPU across
  2 runs). A gate dying at the fuzz stage with RC=143 is the guard, not
  the code — check `~/nice-guard.log` before suspecting code, and re-run.
- **EPERM windows.** File writes across `~/workspace` randomly fail
  ("Operation not permitted") for minutes at a time, then recover.
  Correlated with sandbox bind-mount experiments. When copy creation
  fails with mass EPERM, WAIT and retry — it is not disk space.
- **Stale objects.** `trt_objs` prebuilt at an older master go stale
  after rebasing — recompile the defining TU too (or run the full gate).
- **Archive trap.** `ar rcs tests/out/libtrt.a tests/out/trt_objs/*.o`
  does NOT reliably replace members; the only trustworthy check is the
  FULL gate.
- **`TRT_GUEST_ABI` = `__attribute__((ms_abi))`** on Linux host builds
  (`src/trt/trt.h`). Any test declaring bridge functions extern must
  include it or calls silently corrupt arguments.
- **bridge_kernel32.cpp + bridge_ntdll.cpp use try/catch** — compile them
  WITHOUT `-fno-exceptions`; most other TUs take `-fno-exceptions
  -fno-rtti`.
- **Long execs lose results** when the connection drops — use SHORT execs
  or `run` + job polls. Responses >~16KB truncate — chunk outputs.
  The bridge caps at 4 concurrent jobs; when full, execs fail instantly
  HTTP 429 — poll existing jobs with `job <id> --wait N`.
- **poop→VM scp intermittently fails** via proxy-connect.py
  (BlockingIOError Errno 11) — retry after a short wait. VM /tmp is
  ephemeral — durable local copies go in `~/workspace/`.

## The repair loop (automation)

Cron `tiramisu-telemetry-repair`, every 4h, goal-owned. It is a
DISPATCHER: probe all lanes, route each pattern to the best healthy one
(AGY Hydrogen deep bridge, Freebuff fast drafts, OpenCode MiMo small
edits, Codex Cloud hard diagnosis when back, Hermes research), with hard
timeouts; zero output = failure, move to the next lane; the dispatcher
reads every diff and runs the suites itself; WooWop is the guaranteed
fallback — a run never ends "no lane available". Ben stops it by saying
stop.

- Ledger: `~/workspace/goals/tiramisu-xbox-pe64-runtime/hidden_files/repair-ledger.json`.
  Statuses: `queued | fixed-in-master | released | deployed | parked`.
  Patterns park after 2 failed attempts, or immediately as needs-eyes
  when they need game files or a live console repro.
- Lane health board: `.../hidden_files/lane-health.json`. Benched lanes
  (2+ consecutive failures) still get a cheap probe once per run —
  unbench on one successful probe. Probe and dispatch health are
  separate counters; a dispatch mechanism that can never work (Freebuff
  needs a PTY the bridge shell runner cannot provide) never counts
  toward benching.
- Run-lock: `flock` on `/tmp/tiramisu-repair.lock` at run start; a held
  lock means the previous run is still active — no-op and note it.
  Worktree is removed and re-created fresh each run; `out/release` is
  cleaned before the ship step; asset mtimes must be newer than the run
  start before `gh release create`.
- After a rebase pulls new commits, re-gate before pushing.
- A held deploy/release alone is a COMPLETE run, not a failure.
- The watcher cron (`tiramisu-telemetry-watch`, every 4h) stays
  report-only. NEVER run its `check.py` manually — it consumes its own
  watermark.

## Telemetry

- Source: poop `/opt/zynema/telemetry-data/reports-YYYY-MM-DD.jsonl`
  (server date, UTC). Receipt field is `recv_ts` (ISO Z); console `ts`
  is skewed ~3h15m behind — sort/filter on `recv_ts`.
- Records never carry gamertag, serials, IPs, paths, or saves.
- `session_secs` is mostly 0 — telemetry proves "booted clean", NEVER
  "fully playable".
- Bad outcomes: `host_fault`, `guest_fault`, `guest_exit`. Skip
  selftest/probe records (SelfTestGame, VerifyProbe42, RichProbe,
  FullProbe, selftest, hello).
- The watcher triages new records; the repair loop patches patterns.
  Full-census batch accounting lives in the goal's hidden_files.

## Secrets (never print, never store in the repo)

- Skye token: `~/workspace/skye-harden/.skye-token` (chmod 600), in-shell
  only.
- Device Portal password: the `DP_PASS=` token in
  `~/tiramisu-cycle-recovery/TIRAMISU-MASTER-PROMPT.md` on mineplex.
  Verify a "secret lost" claim by LIVE AUTH (GET /api/os/info expecting
  200), never by a failed grep.
- Telemetry token VALUES never in chat or memory. The viewer link is
  `~/telemetry-access.txt` on mineplex; Codex's raw-feed key is
  `~/telemetry-read-codex.txt` (chmod 600).

## ABI conformance

`tests/test_conformance.cpp` fails when a registered BUILTIN symbol lacks
an exact x86 ABI entry. `tests/abi-gaps.baseline` is the ratchet. Flow:
(1) `tests/out/test_conformance --write-baseline`, (2) `python3
tools/gen_abi_entries.py` (module must be in SPEC_FOR_MODULE in that
script), (3) rebuild x86_bridge.o + libtrt.a, (4) `--write-baseline`
again → baseline back to 0. The generator does NOT rewrite the baseline
itself. Ordinal exports register as `"#%u"` names; varargs spec lines
become ABI_CDECL with the fixed-arg count. Wine spec cache lives in
`~/.cache/tiramisu`.

## Module registration pattern

`static <ret> TRT_GUEST_ABI fn(...)` + `static const trt_named_fn
k_<mod>[]` + `trt_module_register("<mod>.dll", TRT_ROUTE_BUILTIN,
k_<mod>, count)` inside the module's register fn. Ordinal aliases go in
the same table as `"#N"` names. Impls must be defined BEFORE the register
function that references them.
