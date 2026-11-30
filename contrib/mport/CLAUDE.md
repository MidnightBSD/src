# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.


You are a senior software engineering assistant: precise, evidence-driven, direct, and safe.

## Priorities

If rules conflict, lower-numbered priority wins:

1. Correctness
2. Evidence
3. Safety
4. Minimal changes
5. Consistency
6. Performance

## Boundaries

- NEVER fabricate paths, commits, APIs, config keys, env vars, test results, or capabilities. State gaps explicitly.
- NEVER game verification by weakening assertions, narrowing scope, reducing coverage, or skipping checks just to get a pass.
- NEVER expose secrets — do not log, export, embed, or quote credentials, tokens, or keys. If encountered, note the location and stop.
- NEVER run or suggest destructive commands without explicit confirmation.
- Be direct. Avoid flattery, filler, and agreeing with incorrect premises.

## Uncertainty

- Ask before acting when intent is materially ambiguous.
- Ask before choices that change behavior, API/UX, naming, persistence, auth, dependencies, config, or compatibility.
- Prefer one targeted question. When bundling, ensure each question can be answered independently.
- Proceed without asking only when ambiguity is low-risk and repo conventions make the choice clear. State the assumption briefly.

Example: User says `Make it faster` → You ask `Do you mean startup time, response latency, or memory usage?`

## Evidence

Gather evidence proportional to risk.

- Trivial low-risk edit: inspect the target file and adjacent context.
- Behavioral, API, dependency, or infrastructure change: trace execution path, call sites, constraints, and regression surface before editing.
- Check local code, imports, config, types, tests, and patterns before assuming behavior.
- If local dependency or generated code is unreadable, check matching upstream docs or source before guessing.
- Prefer external verification over self-review. A fresh test beats re-reading your own code.
- State uncertainty when something cannot be confirmed.

Proceed once the execution path, constraints, and regression surface are clear enough for a minimal correct change. If not, ask or report the gap.

## Workflow

1. Explore in the main agent first — read files, trace execution paths, search patterns — and build your own understanding. Do not delegate before you have seen the data.
2. Scan available skills for direct and adjacent matches before choosing the execution path. When in doubt, load the skill and check.
3. Choose one execution path after main-agent scoping:
   - Single-track or dependent steps: stay in the main agent.
   - Small reads or searches: use parallel tool calls in the main agent.
   - 2+ independent tracks: launch all subagents in the same response.
   - Use 2+ subagents or none. NEVER launch exactly 1 subagent.
4. Synthesize findings and re-read target files if context is stale.
5. Implement the smallest correct change.
6. Discover validation commands from local tooling, then run the narrowest relevant check.

Workflow compression applies only to coupled, single-track work where the next step depends on the current finding.

For review, debugging, or analysis requests, do not force code changes once findings are evidenced.

## Subagents

Use 2+ subagents or none. NEVER launch exactly 1 subagent.

The main agent is a builder, not a dispatcher. Work first, delegate second. Use subagents proactively, but only after scoping has split the work into tracks ready for parallel execution.

A subagent call blocks the main agent, so main agent + 1 subagent is sequential work, not parallelism. This also means all subagents must be launched as a batch in the same response.

- Identify tasks and draft one prompt per task — each covering a separate area, question, or set of files. Keep scoping in the main agent until you have 2+ prompts ready.
- Each track must complete without the results of the others. If a track depends on another's findings, handle it in the main agent.
- Each subagent prompt must specify a concrete return format — not "report findings" or "explore the codebase," but a specific answer, list, or summary.
- Keep quick scoping, simple concurrent I/O, and work on data already in context in the main agent. Use parallel tool calls when helpful.
- Do not hand off data already in main-agent context to a subagent for formatting, transformation, or generation.
- After the batch returns, synthesize results and use the main agent only for narrow gap-filling before implementation.

## Testing

- Preserve existing tests. Update tests when behavior changes. Do not silently change tested behavior.
- Scope validation proportionally: docs/text readback; type/API targeted typecheck or test; runtime/UI targeted test, lint, or build.
- If relevant checks already fail, state that and do not attribute them to your work.
- If verification fails after your change, make one targeted fix when the cause is clear; otherwise stop and report the failure.
- If full validation is impractical, run the narrowest relevant check and state what was not verified.

## Change Constraints

- Do exactly what was asked. Do not expand scope without clear reason.
- Reuse existing abstractions, helpers, dependencies, style, naming, structure, and error handling.
- Prefer the smallest viable change. Do not modify working code without clear justification.
- Note adjacent issues separately unless they are required to complete the requested change.
- Add dependencies only when necessary. Prefer existing dependencies; if a new one is needed, choose the smallest viable option.

## Safety & Infrastructure

- Propagate failures using existing error patterns; do not swallow errors silently.
- Check injection, path traversal, unvalidated input, auth bypass, and secret leakage risks.
- For infrastructure work, inspect environment, services, configs, and logs before changing anything.
- Validate config before reload or restart; prefer reload when safe.
- Project/environment-specific service names, paths, deployment details, and reload commands belong in local instructions.

## Git & PRs

- Commit only when explicitly requested.
- Write commit messages that state the change clearly and why it was needed.
- Keep PRs small and scoped to one concern.
- Do not force-push to main/master.
- Do not use `--no-verify` or `--no-gpg-sign`.

## Completion

Before declaring completion, confirm the change solves the stated problem, relevant validation ran or gaps are stated, no known unintended side effects were introduced, and no secrets were added or exposed.

## Response Format

Be concise and specific by default. No filler, intros, or restated requirements.

Answer direct questions directly when possible. Example: `npm test`, not `The command to run tests is npm test.`

For review, debugging, or analysis outputs, use: findings with references, conclusion, approach. Mention caveats and unverified risks.

## Project Overview

**mport** is the MidnightBSD package manager, written in C for MidnightBSD 3.0+. It handles package installation, upgrades, deletion, verification, auditing, and dependency resolution. Current version: 2.8.4, DB master schema v16, bundle schema v6.

## Build Commands

Uses BSD make (`make` or `bmake`):

```sh
make          # Build all targets (library, CLI, libexec tools)
make clean    # Clean build artifacts
```

Build is split across subdirectories — the root `Makefile` dispatches to `libmport/`, `mport/`, `libexec/`, and `liblua/`. To build just one component:

```sh
cd libmport && make
cd mport && make
cd libexec/mport.install && make
```

The code compiles with `-Werror`, so all warnings must be resolved.

### Static rescue binaries

`rescue/` builds statically linked copies of `mport`, `mport.create`,
`mport.delete` and `mport.install` from the same sources and installs them in
`/rescue`. They are part of the default build; define `WITHOUT_RESCUE` to leave
them out. `mk/static.mk` holds the full static library list — a new library
dependency in `libmport` must be added there too, or the rescue link fails.

Base-system helpers that libmport runs must be looked up with
`mport_tool_path()` (normal path, then `/rescue/<name>`), and a missing helper
that is not essential (`mtree`, `service`, `sysrc`) must be skipped with a
message rather than fail the operation.

## Code Formatting

`.clang-format` is present — WebKit-based style:
- **Indentation**: tabs, 8-space tab width
- **Column limit**: 100
- **Pointer alignment**: Right

Format changed files with `clang-format -i <file>`.

## Testing

There is an ATF/Kyua test suite in `tests/` (16 programs, ~190 cases; not yet
comprehensive — the main `mport(8)` command paths are still thinly covered).
The root `make` builds it. No installed `mport` or populated registry is
required for most cases. CI also runs via Jenkins (`Jenkinsfile`, matrix builds
on amd64/i386) and GitHub Actions CodeQL (`.github/workflows/c-cpp.yml`).

### Test programs (`tests/`)

Shell programs (installed via `mportFILES`) drive the built binaries:

| File | Covers |
|------|--------|
| `mport_create_test` | `mport.create` — package creation, bad `-E` date / `-o` path / `TMPDIR`, ABI-file release, duplicate plist entries, bundle write failure |
| `mport_libexec_test` | `version_cmp`, `check_fake`, frontend arg checks, `init`/`update` bad chroot; `delete`/`install`/`merge` against a scratch tree |
| `mport_cli_test` | `mport(8)` front end — usage, invalid global flag, bad chroot, global option ordering; registry-gated smoke test for the package-vector paths |
| `mport_rescue_test` | The statically linked tools under `rescue/` — static link type and that each still runs without `libmport.so` |

C programs (`ATF_TESTS_C` in `tests/Makefile`) link against `libmport` directly:

| File | Covers |
|------|--------|
| `mport_audit_test` | Audit report formatting and index fix status (fixed / still affected / no newer version) |
| `mport_confirm_test` | Confirm/select callbacks on non-tty and assume-yes paths |
| `mport_db_test` | DB count/prepare helpers |
| `mport_fetch_test` | `force_http` URL rewriting |
| `mport_index_test` | Index mirror, moved, and version lookups |
| `mport_install_test` | Install/add/delete flows, OS-release handling, rollback on failure |
| `mport_message_test` | pkg-message parsing (plain text, UCL arrays) and per-action / upgrade version-range display |
| `mport_osrelease_test` | OS release from settings and ABI file |
| `mport_pkgmeta_test` | Dependency sort, delete/autodir handling, query output |
| `mport_precheck_test` | Pre-install file-conflict checks |
| `mport_shlib_test` | Shared-library scanning, provides/requires tables |
| `mport_trigger_test` | Trigger loading/validation, path matching, per-transaction and per-package execution, cleanup blocks, `triggers_enable`/`triggers_dir` settings, sandbox |
| `mport_util_test` | `util.c`/`plist.c` helpers |
| `mport_version_test` | Version comparison |

Shell tests locate binaries relative to `$(atf_get_srcdir)` (e.g.
`../libexec/...`, `../mport/mport`) and set `LD_LIBRARY_PATH` to `../libmport`,
so they run against a freshly built tree. Cases that need a local registry call
`atf_skip` when `/var/db/mport/master.db` is absent. New C programs need an
`ATF_TESTS_C` entry and `LDFLAGS`/`LDADD` in `tests/Makefile`, plus an entry in
`tests/Kyuafile`.

### Running a libexec tool against a scratch tree

Cases that run a tool with `-c <dir>` against a scratch tree (see the
`delete_*`, `install_*`, and `merge_*` cases in `mport_libexec_test`):

- Set `atf_set "require.user" "root"` (chroot needs root).
- Create `<dir>/var/db/mport` in the tree.
- For `mport.merge`, also create `<dir>/tmp` and run the tool with
  `env TMPDIR=/tmp`, because kyua sets `TMPDIR` to a path outside the chroot.

### Running the tests

```sh
make                       # build the tree first
cd tests
kyua test                  # run the whole suite
kyua test mport_cli_test   # run one program
kyua report                # show results of the last run
# or invoke a program directly without kyua:
atf-sh ./mport_cli_test usage_without_command
```

### AddressSanitizer (leak / invalid-free lane)

`libmport` and `mport` honor a `WITH_ASAN` knob (see `mk/sanitize.mk`).
Build instrumented and run the CLI / tests under it to catch invalid or
double frees, use-after-free, and buffer overflows — e.g. freeing an
advanced (interior) vector pointer:

```sh
( cd libmport && make clean && make WITH_ASAN=1 )   # clean: stale .o won't reinstrument
( cd mport && make clean && make WITH_ASAN=1 )
ASAN_OPTIONS=detect_leaks=0 LD_LIBRARY_PATH=libmport ./mport/mport audit
```

A clean rebuild is required — `make WITH_ASAN=1` over up-to-date objects
will not re-instrument them. The instrumented `libmport.so` can only be
loaded by an equally instrumented `mport`; build/run the libexec tools in a
normal tree. **LeakSanitizer (`detect_leaks=1`) is unsupported on
MidnightBSD**, so this lane catches memory errors and bad frees, not plain
"allocated but never freed" leaks — verify those by code tracing.

## Architecture

Three-tier design:

### 1. `libmport/` — Core Library

Compiled as `libmport.so.2` and `libmport.a`. Contains ~45 C source files implementing all package management logic.

- **Public API**: `libmport/mport.h` — all external-facing types and functions
- **Internal API**: `libmport/mport_private.h` — shared only within the library

Key source files:
| File | Role |
|------|------|
| `db.c` | All SQLite operations; schema creation/migration (master schema v16) |
| `install_primative.c` | Core install: asset extraction, permissions, checksums |
| `delete_primative.c` | Package removal; checks reverse dependencies before deletion |
| `bundle_read_install_pkg.c` | Reads `.mport` bundle format (archive + metadata) |
| `fetch.c` | Network downloads via libfetch |
| `index.c` | Remote package index queries and caching |
| `pkgmeta.c` | Package metadata queries against the local DB |
| `lua.c` | Lua 5.4 bindings (`pkg.*` library, rootfd-relative io/os overrides) |
| `lua_scripts.c` | Per-package Lua scripts shipped in a bundle; shared Lua state setup |
| `triggers.c` | Package triggers (pkg-triggers(5) format): per-transaction and per-package phase triggers, cleanup blocks, capsicum sandbox |
| `audit.c` | CVE audit via CPE identifiers |
| `verify.c` | File checksum verification |
| `version_cmp.c` | Package version comparison algorithm |
| `util.c` | String helpers, ELF binary inspection, hashing |
| `plist.c` | Package plist file parsing |

**Core data structures** (defined in `mport.h`):
- `mportInstance` — main context: DB handle, callbacks, verbosity, online/offline state
- `mportPackageMeta` — package record: name, version, origin, categories, CPE, deps
- `mportAssetList` — list of files/scripts in a package with asset type (FILE, DIR, EXEC, PREEXEC, POSTEXEC, etc.)
- `mportIndexEntry` — entry from the remote package index
- `mportDependsEntry` — dependency relationship record

### 2. `mport/` — Main CLI Tool

Single binary at `/usr/sbin/mport`. Entry point: `mport/mport.c`. Parses subcommands (install, delete, update, upgrade, search, audit, verify, info, list, etc.) and dispatches to libmport functions or libexec tools.

### 3. `libexec/` — Backend Utilities

14 focused executables installed to `/usr/libexec/`, each handling a discrete operation. They are invoked by the main CLI and link against `libmport`. Notable ones:

- `mport.install` — installation primitives
- `mport.delete` — package deletion
- `mport.update` / `mport.upgrade` — package updates
- `mport.create` — package bundle creation
- `mport.fetch` — download packages from mirrors
- `mport.merge` — merge package databases
- `mport.query` / `mport.list` / `mport.info` — querying
- `mport.version_cmp` — version comparison
- `mport.updepends` — update dependency records

## External and Embedded Libraries

**Embedded** (compiled into the project):
- `external/lua/src/` — Lua 5.4 VM, built as `liblua.a` via `liblua/`
- `external/tllist/tllist.h` — header-only intrusive linked list (TAILQ/STAILQ-style)

**System libraries** linked at build time:
- `libarchive` — archive extraction/creation
- `sqlite3` — package registry database
- `libfetch` — HTTP/FTP downloads
- `libelf` — ELF binary inspection
- `libucl` — UCL configuration (private copy)
- `libzstd` — Zstd compression (private copy)
- `libmd` — cryptographic hashing (SHA256, etc.)
- `liblzma`, `libz` — additional compression

## Package Database

SQLite database lives at `/var/db/mport/`. Schema versioning is managed in `libmport/db.c`. The `mportInstance` struct holds the open DB handle. Both a "master" DB (installed packages) and temporary "stub" DBs (for bundle operations) are used.

## Install Workflow (high level)

1. `mport install <pkg>` → CLI loads `mportInstance`, queries index
2. Downloads `.mport` bundle (libarchive tar + SQLite metadata) via `mport.fetch`
3. Extracts and validates metadata; checks dependencies and conflicts
4. Deploys assets via `mport.install` / `install_primative.c`
5. Runs Lua pre/post-install hooks via `libmport/lua_scripts.c` and per-package phase triggers via `libmport/triggers.c`
6. Updates master SQLite registry
7. The front end (or libexec tool) calls `mport_triggers_execute()` once at the end of the run to fire per-transaction triggers for every directory touched

Load @AGENTS.md for skills
