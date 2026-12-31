# DALI-ESP Agent Guide

Read `current_status.md` first: what the code does now, and its *Known
Limitations*. Then read Part 2 of `todo.md`, *Develop*, for open work. Consult
the rest as needed:

- **`todo.md`, Part 1, *Verify*,** lists everything a real bus has not
  confirmed, with the procedure for each. It is long. Read it when planning a
  bus session, not to orient.
- **`CHANGELOG.md`, *Unreleased*,** says what `dev` has changed since the last
  tag.
- **`dali_capability_matrix.md`** records, per capability, whether it has run
  on a bus.
- **`project_log.md`** holds the dated evidence and past investigations. Read
  it only when you need the history.
- **`dali_commands.md`** has verb and argument detail, and **`dali_protocol.md`**
  has frames and opcodes.

## Project Aim

Two goals, in order:

1. **CLI completeness**: if it can be done using DALI commands, the CLI
   should be able to do it. The CLI is the reference tool for verifying real-bus
   behavior and for proving protocol features before they reach the controller
   layer.
2. **ESP32 DALI controller**: leverage the proven CLI/protocol stack to build a
   working DALI controller firmware for ESP32, with primary emphasis on ESPHome and
   Home Assistant integration.

## Non-Negotiable Architecture

Keep protocol logic independent of ESPHome:

```text
ESPHome / HA integration
DALI integration and entity mapping
DaliControl
DaliProtocol
DaliScheduler
DaliPhy
DALI-2 Click
DALI bus
```

`components/dali` is the reusable protocol, scheduler, discovery, dispatch, and
PHY stack, plus `dali_shell.c` — the diagnostic CLI as a session, owning every
verb, the blocking transport, and the caches a workflow accumulates.
`main/main.c` is the native ESP-IDF entry point and `main/dali_diag.c/.h` is now
only the UART0 binding for that shell. The active ESPHome component is
`esphome/components/dali`, whose `dali_shell_tcp.cpp` and `dali_shell_web.cpp`
are the second and third bindings. They share one task and one session.

A front end moves bytes and owns a session's lifetime. It must not implement,
gate, or reword a verb: that is what keeps the Home Assistant shell identical to
the serial one rather than an approximation of it. A surface that must refuse a
verb declares a `DALI_SHELL_ALLOW_*` policy instead of editing the verb table.

Do not put protocol, timing, sensor, or addressing logic into ESPHome entities.
The ESPHome layer should map configured entities to `DaliTarget` values and call
the control/protocol APIs.

### What Lives Where

| Module | Location | Reason |
|---|---|---|
| Protocol, PHY, scheduler, discovery, memory, DT6, DT8, input config | `components/dali` | Reusable, no app dependencies |
| `dali_mapping` | `components/dali` | Generic enough to stay; move to `main/` if the component is published separately |
| `dali_dispatch` | `components/dali` | Headless dispatch engine; pure C, no ESPHome dependency |
| `dali_rules` | `components/dali` | Dispatch rules as text, bytes and an ordered set, for `rule` and `export rules`; pure functions, host-tested. Its validity check mirrors `_validate_dispatch_entry()` in `__init__.py`: change both |
| `dali_lights` | `components/dali` | Lights set up on the device: names, options, the list and its stored form, for `light` and `export lights`; pure functions, host-tested |
| `dali_spare_lights` | `esphome/components/dali/light` | The `spares:` under a `light:` entry: gives stored lights to entities compiled in for them, before ESPHome looks at any. In a build only with `spares:` |
| `headless_dispatch` rules | YAML, per site, or on the device | Installation-specific dispatch table; no source file. The YAML's come through schema and codegen in `esphome/components/dali/__init__.py` and `DaliComponent::add_dispatch_entry()`. A set saved with `rule save` replaces them whole |
| `dali_shell` | `components/dali` | Every CLI verb, the blocking transport, and session caches; one implementation every front end runs |
| `dali_web` | `components/dali` | HTTP and WebSocket parsing for a browser binding; pure functions, no socket, host-tested |
| `dali_diag` | `main/` | UART0 binding for the shell; moves bytes only |
| `dali_shell_tcp` | `esphome/components/dali` | TCP binding for the shell: one session, idle timeout, policy from YAML. Refuses a peer that opens with an HTTP request. Not opened when the shell has a key. Owns the `select()` loop and the session both network bindings share |
| `dali_shell_web` | `esphome/components/dali` | Browser binding for the shell, from `shell: web:`: serves `web/shell.html` from flash, upgrades `/ws` to the session. Moves bytes; `dali_web` decides what they mean |
| `dali_shell_lock` | `esphome/components/dali` | The key on the web shell, from `shell: encryption:`: Noise over noise-c, on the shell task. Its other end is `web/lock.js`; `web/README.md` has how `noble.min.js` is made |
| `main.c` | `main/` | App entry point |

### Device Type Coverage

| DT | Standard | Status |
|---:|---|---|
| DT6 | IEC 62386-207 | Implemented (`dali_gear_dt6`) |
| DT8 | IEC 62386-209 | Implemented (`dali_gear_dt8`) |
| DT1 | IEC 62386-202 | Not implemented; add when needed following the DT6/DT8 pattern |

Input devices use instance types, not control-gear DT numbers. IEC 62386-301
push buttons are instance type 1, Part 303 occupancy sensors are instance type 3,
and Part 304 light sensors are instance type 4. Their type-specific configuration
builders are in `dali_input_config`; common Part 103 queries are in
`dali_input_device`.

## Timing And ISR Rules

- GPTIMER tick: 104 us.
- DALI bit period: about 833.3 us; half-bit period: about 416.7 us.
- **Reply attribution** is measured from the end of the forward frame's last
  data bit, which the TX ISR stamps:
  - A decoded backward frame is accepted from 3.664 ms.
  - Undecodable activity counts from 5.5 ms.
  - The window closes at 28.664 ms.

  The 5.5 ms edge is the standard's minimum, and it is a safety edge. COMPARE
  reads undecodable activity as YES, so moving that edge earlier invents gear.
- The stop bits take 1.664 ms after the stamp. TX-to-RX settle suppression is
  2 ms, counted from TX complete, after the stop bits.
- Scheduler reply wait: 25 ms after TX handoff.
- Gap before our next forward frame:
  - 22 Te after our own transmission.
  - 22 Te after a reply to our own query, plus one half-bit: about 9.6 ms
    from its last edge.
  - 13.5 ms after the stop condition of any other frame: about 15.1 ms from
    its last edge.
  - During a walk, each request waits for 23.5 ms without an edge, so that every
    other sender can go first, and for 100 ms at most.

  The scheduler arms the last two as RX observations arrive, and only ever
  extends the hold. `dali_phy_tx()` declines with `DALI_ERR_BUS_ACTIVE` while
  edges the decoder has not yet reported are younger than 15.1 ms, so a frame
  still on the wire is spaced too. No priority or collision handling exists
  yet; see `todo.md`.
- Send-twice window: 100 ms.
- GPIO16 and GPIO17 are connected to WROVER-E PSRAM and must not be used on
  that module. The pin schema does not reject them — they are ordinary pins on
  WROOM and other variants — so this is a review check, not a build error.

ISR code must remain minimal:

- No logging.
- No allocation.
- No protocol parsing.
- No ESPHome calls.
- Use counters for ISR-visible errors.
- All ISR-called functions must be `IRAM_ATTR`.
- Both PHY ISRs run while the flash is being written. Nothing they reach may be in
  flash: no function outside IRAM, no `const` table, no string.

RX must follow the buffer-first model:

```text
ISR -> fixed ring buffer -> task-context frame decoder -> scheduler/protocol
```

## Coding Guidance

- Preserve fixed-size/static allocation in PHY, scheduler, and protocol layers.
- Support both 16-bit and 24-bit DALI frames; do not assume 16-bit-only traffic.
- Use `DaliFrame`, `DaliError`, and explicit enums instead of bare integers.
- Use `uint8_t`, `uint16_t`, and `uint32_t` in protocol and PHY surfaces.
- Keep host tests in `test/` as the canonical portable test harness.
- Use Lunatone DALI USB / DALI Cockpit as the main external reference tool for
  real-bus behavior.

## Collaboration And Hardware Rules

- Documentation-only updates may be made directly.
- Suggest software-stack changes first and implement them only after explicit
  go-ahead.
- Do not commit, do not push, unless specifically asked to.
- Touch hardware/serial only after explicit go-ahead. The procedures in
  `todo.md` drive real buses, so running one needs that go-ahead too.
- Touch only the serial port named in *Local setup* below. If it is
  unavailable, stop and notify rather than scanning for another — the wrong
  port is someone else's device.

## Documentation Rules

- **`current_status.md` describes what the code does now,** as expected
  behaviour and known limitations. It carries no dates, session narratives or
  verification labels.
  - A statement with a date on it belongs in `project_log.md`.
  - What a release changed belongs in `CHANGELOG.md`.
- **`todo.md` holds everything open.**
  - Each expectation that a real bus has not confirmed is listed there, with
    the procedure that would confirm it.
  - Each defect or gap has its fix, decision or measurement there.
  - When an item is done, record the result in `project_log.md`, update the
    matrix row, and delete the item. Do not annotate it as done.
- **`project_log.md` is append-only.** Never edit an entry to reflect a later
  finding; add one that supersedes it.
- **Every operator-visible or API change** goes into `CHANGELOG.md` under
  *Unreleased* as it lands, with its verification label: hardware-verified,
  host-tested, or unverified. At tagging, re-check the labels and rename the
  heading to the version.
- **Detail lives in its own file:** verb and argument detail in
  `dali_commands.md`, frame and opcode detail in `dali_protocol.md`, and
  per-capability bus status in `dali_capability_matrix.md`.
- **Published configs describe `main`.** `dali-starter.yaml` and the README's
  YAML example follow `ref: main`, so their comments must stay true of the
  latest release. Prose docs describe `dev`. A `dev` change that makes a
  published comment wrong goes on the release checklist in `todo.md`.
- **`main` moves only to release.** Every installation built from those
  configs takes what lands on `main` at its next build, without opting in. A
  release that changes the YAML says so at the top of its `CHANGELOG.md`
  section, with the migration.

## Build And Test

The paths and port below are the maintainer's Windows workstation, which is the
only environment these have been run in; substitute your own. CI is the
portable definition of a build — see *CI* below.

**Local setup:**

- serial port `COM6`
- ESP-IDF 6.1.1, installed by EIM: the tree at `C:\esp\v6.1.1\esp-idf`, tools
  and the Python venv under `C:\Espressif\tools`
- MSYS2 UCRT64 toolchain at `C:\msys64`
- [uv](https://docs.astral.sh/uv/) 0.13.5 or newer, which supplies ESPHome; run
  it as `uv run esphome`

Run ESPHome from PowerShell. Under Git Bash the IDF configure step fails while
the compile still reports success.

Native firmware:

```powershell
. "C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1"
idf.py build
idf.py -p COM<N> flash monitor
```

- **Check that EIM's generated profile sets `IDF_PATH`, `IDF_TOOLS_PATH` and
  `IDF_PYTHON_ENV_PATH`** in its `$env_var_pairs`. Some EIM builds put the
  tools on `PATH` and leave all three out. `idf.py` then looks for a Python
  env under `~\.espressif` and stops before configuring. Add any that are
  missing: `C:\esp\v6.1.1\esp-idf`, `C:\Espressif\tools` and
  `C:\Espressif\tools\python\v6.1.1\venv`.
- **EIM reports `missing pip` when MSYS2 is on `PATH`.** It takes the first
  `python3` it finds, and MSYS2's has no pip. Start EIM from a PowerShell with
  `C:\msys64\...` and any active venv removed from `$env:Path`; it then falls
  back to a CPython that has pip. Do not install pip into MSYS2's Python
  instead: EIM would build the IDF venv on it, which ESP-IDF does not support.
- **A build directory configured on another IDF needs `idf.py fullclean`**
  first.

Host tests:

```powershell
cd test
C:\msys64\ucrt64\bin\mingw32-make.exe --directory build
C:\msys64\ucrt64\bin\mingw32-make.exe --directory build test CTEST_OUTPUT_ON_FAILURE=1
```

ESPHome:

```powershell
uv run esphome config  dali_test.yaml      # cheapest check; validates the in-repo component
uv run esphome compile dali_test.yaml      # the working tree, every platform
uv run esphome compile dali-starter.yaml   # whatever ref it pins, not the working tree
```

**The ESPHome version is pinned in the repo.**

- `pyproject.toml` pins ESPHome, `uv.lock` pins everything it depends on, and
  `.python-version` names the interpreter. `esphome-build.yml` installs from
  the same files.
- `uv run` brings `.venv` in step with them before each command. A pull that
  moves the pin needs no manual step on any machine.
- **To bump:** change the pin in `pyproject.toml`, run `uv lock`, compile
  `dali_test.yaml`, and commit both files. CI fails a pin changed without
  `uv lock`.
- **To build on another version** without touching `.venv`, for example the
  `manifest.json` floor, run `uvx --from esphome==<version> esphome compile
  dali_test.yaml`. It shares the build directory, so the next pinned compile
  rebuilds from scratch.

**Reach for `esphome config` first.** It validates the schema without touching
a build directory, so it cannot collide with a compile running in another
terminal. It does not run `to_code()`, so a codegen error still needs a compile
to surface.

**To prove that component changes build, compile `dali_test.yaml`.** It
resolves `type: local` against `esphome/components`, so it compiles the working
tree by construction. It also declares every platform and every optional block
on purpose. An option added to the schema but not to `dali_test.yaml` is an
option nothing compiles, so extend that file in the same change.

**`dali_test_locked.yaml` is the same tree with a key on the shell.** A key
closes the TCP port, so one config cannot cover both. Compile it too when a
change touches the shell bindings, the page or `lock.js`.

**`dali_test_psram.yaml` is the same tree with PSRAM on.** There ESP-IDF
compiles the ESP32 and ESP32-S3 with `-mdisable-hardware-atomics`, so
`std::atomic` is not lock-free and read-modify-writes become library calls.
Compile it too when a change touches an atomic. It covers code generation, not
options, so keep it small.

### CI

Four workflows in `.github/workflows/`:

| Workflow | Covers | Trigger |
|---|---|---|
| `host-tests.yml` | The host suites, cmake/ctest over `test/` | push main/dev, PR to main |
| `idf-build.yml` | Native firmware, `idf.py build` for esp32 on IDF 6.1.1 | push main/dev, PR to main |
| `esphome-build.yml` | Source/shim/`SRCS` agreement, config discovery, per-config schema validation, and a compile of every `type: local` config, on the ESPHome version `uv.lock` pins | push main/dev, PR to main |
| `release-packaging.yml` | `esphome compile` from a git tag in an empty directory, on the latest ESPHome; then, for a tag, the GitHub Release | tag `v*`, manual |

- **`esphome-build.yml` names no configuration.** `discover` runs `git ls-files
  'dali*.yaml'` and sorts the results by whether `external_components` says
  `type: local`.
  - Those build the tree under test, and are compiled.
  - A config pinning `type: git` at a ref is only validated. ESPHome would
    fetch and compile that ref instead of the branch, so a 20-minute build
    would report on code the pull request never touched.
- **A failure on a `type: git` config does not mean the branch is broken.**
  The tracked config has drifted out of schema with the ref it names, which
  for `dali-starter.yaml` is `main`. Either the config uses something only
  `dev` has, which the next release brings to `main`, or the config needs
  fixing before release.
- **Do not delete `dali_test.yaml`** without replacing what it covers. If no
  tracked config uses `type: local`, `compile` is skipped and the ESPHome C++
  layer gets no coverage at all. `discover` emits a warning, but the run can
  still go green.
- **`secrets.yaml` is gitignored,** so every ESPHome job writes its own dummy
  one with the values the tracked configs reference. `dali_test.yaml` uses 
  inline dummies, so it validates in a bare checkout, a fork's first CI run included.
- **`release-packaging.yml` never runs `actions/checkout` and caches nothing,**
  on purpose. Run inside a repo checkout, it would pass for the wrong reason.
  `workflow_dispatch` takes a ref, so a branch can be packaging-tested before
  it is tagged.
- **A tag's GitHub Release is published by `release-packaging.yml`,** once the
  tag has built. Its notes are the tag's own `## vX.Y.Z` section of
  `CHANGELOG.md`, so a tag whose heading was not renamed fails rather than
  publishing empty notes. A suffixed tag is a prerelease, and Latest goes only
  to the newest plain `vX.Y.Z`. A release that already exists is left alone. To
  release a tag pushed without one, run the workflow by hand with that tag as
  `ref` and `release` ticked.
- **The two ESPHome workflows run different versions, on purpose.**
  - `esphome-build.yml` builds the pin, so CI and the development machines
    build the same ESPHome. A new ESPHome release reaches it only as a commit
    that moves the pin, so a red run there is the branch, not upstream.
  - `release-packaging.yml` installs the latest, because that is what a user's
    Home Assistant builds with. A tag can pass one and fail the other.
- The two builds compile the same `components/dali` C through different build
  systems. ESPHome builds with the IDF its version recommends, through
  PlatformIO: 6.1.1 at the 2026.12.1 pin, 5.5.6 at 2026.11.0. The native
  build pins IDF 6.1.1 with `idf.py`. A user on an older ESPHome still builds
  on IDF 5.5, so the C has to compile on both.
