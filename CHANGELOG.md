# Changelog

Notable changes per release. Verification status is stated per item, using the
same three labels as the rest of this repository: **hardware-verified** (a real
bus produced the result), **host-tested** (host vectors only, no bus), and
**unverified**.

Dated evidence for every claim here is in [project_log.md](project_log.md).

## Unreleased

Everything on `dev` since `v3.2.1`. New changes are added here as they land.

At tagging:

- check each claim against the tree (`git grep <symbol> v3.2.1` settles most
  of them in seconds)
- re-check each label against `project_log.md` and `todo.md`
- rename this heading to the version

Two things an upgrade can meet:

- **ESPHome 2026.9.0 is the oldest version this builds on,** up from 2026.6.0.
- **A shell given a key has no TCP port.** Nothing changes for a shell without
  one.

### Added

- **`shell: encryption: key:` locks the web shell.** The page asks for the key,
  and the session is encrypted with it: `Noise_NNpsk0_25519_ChaChaPoly_SHA256`,
  as ESPHome's API uses. The key is 32 bytes in base64, from `openssl rand
  -base64 32`, and may not be the `api:` or `ota:` key.
  - The TCP port is not opened, because it is the same shell with no way to ask
    for a key. `tools/dali-shell` does not reach a locked shell. `port:`
    together with `encryption:` is refused, and so is `encryption:` without
    `web:`.
  - The page still arrives over plain HTTP, so this does not stop someone able
    to alter traffic on the network. `commissioning_readme.md` says what it
    does and does not cover.
  - It adds about 12 kB to the page, which only a build with a key carries.
  - **Unverified** on a device. The firmware ran in QEMU, against Edge and
    against a client that breaks each rule of the exchange. The frame rules are
    **host-tested**.

- **Lights can be set up on the device.** `spares: N` under a `light:` entry
  reserves room for them, and the shell's `light` and the web page's **Lights**
  view name them and say what they drive. The Map gains **Add to Home Assistant**
  for a gear and for a group. A saved list is used from the next start.
  - ESPHome makes its entities once, so an edit needs a restart, and no build.
    `restart` does that from the shell, and the page connects again by itself.
  - The YAML's lights are unchanged, and win over the device's where the two
    clash.
  - `export lights` prints the list as JSON, and `export config` includes the
    lights as YAML.
  - 360 B of static RAM a spare. A build without `spares:` has none of it.
  - **Host-tested:** names, options, the list and its stored form.
    **Unverified** on a bus or in Home Assistant: in QEMU, Home Assistant's
    client library saw the lights, and commands to them went to their targets.
- **Dispatch rules can be set on the device.** The shell gains `rule`, and the
  web page a **Rules** view: list, add, change, move and remove the rules that
  say what the device does when a switch, sensor or coupler speaks. An edit runs
  from the next event, with no rebuild and no restart. `rule save` keeps it.
  - **Saved rules replace `headless_dispatch:` whole,** later changes to the
    YAML included. The boot log and `rule list` say so, and `rule forget` goes
    back. Nothing changes until rules are saved.
  - `export rules` prints them as JSON, and `export config` prints the running
    rules as YAML.
  - A rule that can never run, because an earlier one matches everything it
    does, is marked.
  - `schema` lists the actions as `rule_actions`.
  - **Host-tested:** the rule text, the check against the YAML schema's, the
    stored form and the order. **Unverified** on a bus: the page, the change
    over between two events, and the storage ran in QEMU.

### Changed

- **Couplers are followed without a rule.** When a push-button coupler, or any
  other master, switches or dims a gear address, a group or everyone, the lights
  in Home Assistant follow. Until now each group needed an `observe` rule under
  `headless_dispatch:`, a light set up on the device needed one too, and any
  other rule matching the coupler's command took the `observe` rule's place.
  - An `observe` rule on the coupler's own target can go. One left in place
    does no harm, but keeps a later rule for the same command from running.
    `observe` still applies a coupler's command to a different target.
  - Any level command whose result is not known, such as RECALL MAX or a dim
    step, now reads the levels of the lights it reached, 0.6 s after the last one.
    Before, only a command that a rule matched did.
  - Following goes on during a scan, where rules do not run.
  - **Hardware-verified** on 1k for a coupler's on, dim and off to a group, with
    no rules on the node. What is followed is **host-tested**, against an
    `observe` rule over every data byte. A press during a scan is **unverified**.
- **A dim, a scene or RECALL MAX re-reads only the lights it can have moved.** It
  used to re-read every light, about 0.2 s each, and publish them all again. This
  goes for a coupler's command, a dispatch rule's, and one typed into the Home
  Assistant console.
  - The group map from the last complete scan decides. A light in a group that no
    complete scan has verified is still read.
  - The start, a scan, **Refresh State** and `poll_interval` read every light, as
    before.
  - A light that shows the wrong state is therefore no longer put right by a command
    to another one. `poll_interval: 300` does that, for about 0.2 s of bus time a
    light every 5 minutes. The default is still 0, no poll.
  - **Hardware-verified** on 1k for one group dimmed by a coupler: one light of
    seven was read. Lights that share gear are **host-tested** only.
- **ESPHome 2026.9.0 or newer is required.** An older one is refused with a
  message that says so; until now the minimum was only written in
  `manifest.json`, which ESPHome does not read. 2026.9.0 is the first release
  with the encryption library as a component of its own. `dali_test.yaml` and
  `dali_test_locked.yaml` compile on it.

### Fixed

- **Home Assistant could stop following the wall switches for half an hour at a
  time.** What arrives in the 2 ms after our own frame is ignored as its echo. Only
  a later edge ended that, and nothing answers a command, so on a quiet bus it stayed
  armed until the clock it is compared with had gone half way round. From 35.8 to
  71.6 minutes after a command, and every other 35.8 minutes from there, everything
  another master sent was dropped, and counted in `RX settle drop`. Any frame heard in
  between ended it, a lamp's answer to a query included, so a node that polls a sensor
  or has a `poll_interval` was not affected. Every version does this. Seen on 1k, where
  lights stayed on in Home Assistant after a wall switch had turned them off.
  **Host-tested:** the window, at every minute for five hours and across the clock's
  wrap. **Unverified** on a bus.
- **A command from Home Assistant to a lamp it showed wrongly did nothing.** With a
  lamp off and shown as on at 100 %, setting 100 % was held back as redundant, and only
  off and then on lit it. A new command is now always sent. What is still held back is
  the same command written again, which ESPHome does on every loop of a transition.
  **Host-tested:** the rule for what is sent. **Unverified** on a bus: that ESPHome
  tells the two apart.
- **A wall switch did next to nothing during a `discover`.** Couplers wait for a quiet
  bus, and a walk asked its next question sooner than any of them may start. Each
  request of a walk now waits until the bus has been quiet for 23.5 ms, for 100 ms at
  most. A walk takes longer for it: 55.5 s and not 49 on 1k.
  **Hardware-verified** on 1k, with 25 coupler commands during one walk.
- **A reply that came while the flash was being written could be dropped.** The write
  holds up the DALI task, and until that task ran, whatever arrived was taken for the
  echo of our own frame. The interrupt that ends the frame now ends that too. Every
  version does this. **Hardware-verified** on 1k in a diagnostic build: with a write
  four times a second, 18 replies dropped in a `discover` before, none after.
- **A frame that arrived while the flash was being written could be lost or
  garbled.** ESPHome writes its flash whenever a light's state, the group map, a
  backup, a rule or a light list is saved. A lost reply was asked for again; a wall
  switch's command was not, and Home Assistant then showed the old state. The
  receive interrupt is now an MCPWM capture channel's, which keeps running through
  a write. It can run up to 0.27 ms late then, so an edge gets the time the capture
  unit latched, not the interrupt's.
  - The config dump says `Receives during flash writes: yes`.
  - An ESP32-S2, C3 or C2 has no MCPWM and is as before.
  - What the device *sends* during a write can still go out misshapen, as in every
    version, and a lamp may then ignore it.
  - **Hardware-verified** on 1k, with a write four times a second: three `discover`
    walks with nothing malformed, and 50 of 50 commands from a coupler.
- **A `gpio` binary sensor could stay dead beside the DALI component.** The
  component installed the interrupt service all pins share, and ESPHome refuses one
  that is already there. On a chip with MCPWM it no longer does. **Unverified:** the
  fault was read from ESPHome's source, not seen.
- **The node could restart when a browser closed the shell's page or session.** The
  shell closed the connection a moment after the browser had; when the browser's last
  packet arrived in between, the connection was freed twice and the heap stopped the
  node. Seen once on 1k, after a page load. Every version with `web:` can do it.
  **Verified** in QEMU, where the fault was reproduced: 31 of 400 such closes before,
  none after. **Hardware-verified** on 1k: 160 such closes and no restart.
- **`export config` wrote `action: off` without quotes,** which YAML reads as a
  boolean and the schema refuses. An export holding a rule with that action did
  not validate. **Verified** by validating an export from QEMU.
- **Reloading the web shell could answer "the shell is busy".** The new page can
  reach the device before the close of the old one does, when that packet is
  lost and sent again. The page now asks again for about 3 s before it says so.
  **Unverified** on a device; reproduced and fixed in QEMU.
- **Leaving the web shell's page could keep the shell in use.** A browser can
  hold on to a page it has left, so that Back is instant, with its connection
  open. The shell then answered everyone else "busy" until `idle_timeout`. The
  page now gives the session up as it is left, and takes one again if it is
  brought back. **Unverified** on a device; reproduced and fixed in QEMU with
  Edge.

## v3.2.1

Builds on ESPHome 2026.12, which moves to ESP-IDF 6.1.1. `v3.2.0` does not
compile there.

Home Assistant YAML and the backup format need no change, and nothing on the
bus behaves differently. Two things an upgrade can meet:

- **A config that names `ref: v3.2.0` keeps building `v3.2.0`.** Set it to
  `v3.2.1`, or to `main`, which `dali-starter.yaml` and the README example now
  follow so that later releases need no edit.
- **C API.** The scheduler states are renamed `DALI_SCHED_IDLE`,
  `DALI_SCHED_TX`, `DALI_SCHED_WAIT_SETTLE` and `DALI_SCHED_WAIT_REPLY`. The
  old names cannot stay as aliases, because ESP-IDF 6's C library owns
  `SCHED_IDLE`.

### Changed

- **`dali-starter.yaml` and the README example follow `main`,** in place of a
  release tag. `main` moves only when a release is tagged, so an installation
  built from either picks up each release at its next build, with no edit. To
  hold a version, set `ref:` to its tag. A release that changes the YAML says
  so at the top of its section here. **Unverified:** the starter validates
  against `main` on ESPHome 2026.12.1; not compiled or flashed.
- **API: the scheduler states are `DALI_SCHED_IDLE`, `DALI_SCHED_TX`,
  `DALI_SCHED_WAIT_SETTLE` and `DALI_SCHED_WAIT_REPLY`,** the values
  `dali_sched_state()` returns. They were the same names without `DALI_`. The
  C library of ESP-IDF 6 defines `SCHED_IDLE` itself, so the old names cannot
  stay as aliases. YAML is unaffected. **Host-tested:** the scheduler and
  control suites use the new names.

### Fixed

- **The component builds on ESPHome 2026.12.** That release moves ESPHome from
  ESP-IDF 5.5.6 to 6.1.1, whose C library is picolibc, and `v3.2.0` stopped
  compiling on it, in Home Assistant and locally. Two faults:
  - picolibc's `<sys/sched.h>` defines `SCHED_IDLE`, and every C++ file of the
    component reaches it through ESPHome's own headers. The scheduler's state
    of that name became a number. The rename above fixes it.
  - `dali_light_profile.h` called `isfinite` unqualified, and picolibc's
    `<cmath>` declares only `std::isfinite`.

  **Unverified:** `dali_test.yaml` compiles without a warning on 2026.12.1
  (IDF 6.1.1) and on 2026.11.0 (IDF 5.5.6). Not flashed.

### Changed — development

- **A pushed tag publishes its own GitHub Release.** `release-packaging.yml`
  gains a second job that runs once the tag has built from an empty directory.
  Its notes are the tag's `## vX.Y.Z` section of `CHANGELOG.md`, read at the
  tag.
  - A tag without that section fails, rather than publishing empty notes.
  - A suffixed tag is a prerelease, and Latest goes only to the newest plain
    `vX.Y.Z`.
  - A release that already exists is left alone.
  - Run by hand with `release` ticked, it releases a tag that was pushed
    without one.

  **Ran once, by hand:** it built `v3.2.0` and published its Release as Latest,
  with the tag's section as the notes. A tag push has not run it yet; the
  first will be the next release, because a tag push runs the workflow as the
  tag has it. The prerelease, not-Latest and refusal branches ran only against
  a stubbed `gh`. The notes it extracts match the published bodies of
  `v2.0.0`, `v3.0.0` and `v3.1.0`, apart from trailing blank lines.
- **The native firmware builds on ESP-IDF 6.1.1.** `idf-build.yml` pins
  `v6.1.1`, up from `v6.0.1`, to match the maintainer's workstation. The
  ESPHome builds use the IDF their ESPHome version recommends, which at the
  2026.12.1 pin below is 6.1.1 as well.

  **Built locally,** both from a workstation `sdkconfig` and from
  `sdkconfig.defaults` alone, with no warning from this project's code, and
  by CI on the release commit. **Unverified** on a bus.
- **The ESPHome pin moves to 2026.12.1,** from 2026.11.0. It is the version
  Home Assistant's ESPHome Device Builder runs, and it builds on ESP-IDF
  6.1.1, as the native firmware does. 2026.12.1 has the same `cryptography`
  conflict on Intel macOS as 2026.11.0, so `uv.lock` still leaves that
  platform out. **Unverified:** `dali_test.yaml` compiles on it; not flashed.

## v3.2.0

Sharing the bus with other masters, and Home Assistant state that follows what
reached the bus:

- Our frames are spaced from other masters' frames.
- A send-twice pair that another master splits is sent again.
- Headless dispatch tells Home Assistant only once its frame has gone out.
- A light no longer sends back a level it has just read.

Home Assistant YAML, the backup format and the build need no change. Two
things an upgrade can meet:

- **`devmem write` from a network shell needs `allow_commissioning: true`.**
  Without it the verb is refused. The console and the native serial shell
  still send it.
- **C API.**
  - `dali_shell.h` drops four `DALI_SHELL_*_MAX` macros that nothing used.
  - `dali_dispatch()` returns a transmitting rule as `pending`, and moves its
    toggle only once the frame is sent.
  - `DaliShellHooks` gains a member in the middle, not at its end, so
    initialise it by name.
  - Everything else is added, as the *API* lines below list.

### Changed

- **`devmem write` needs the commissioning policy on a shell session,** as
  `special write-memory` already did. Without `allow_commissioning: true` it is
  refused with `devmem write: refused by session policy`. The control-device
  WRITE MEMORY LOCATION specials, `C120xx` and `C121xx`, join the frames `raw`
  and `raw2` refuse, so the hex spelling cannot get round the verb; the
  console's `raw` refuses them too. The console's own `devmem write` is
  unchanged. **Host-tested** for the frame classifier, with two vectors
  turned from open to gated; the shell's refusal compiles, unverified.
- **The network shell's close log names the reason:** `Shell session closed:`
  then `the client closed it`, `the client stopped reading`, `idle timeout`,
  or the errno of a failed send or receive. The idle timeout no longer logs a
  line of its own as well. **Hardware-verified** on 1k for a client that
  closes, one that stops reading, and one that reset before it was accepted.
  The idle timeout's line is not yet verified.
- **`tools/dali-shell`** gives `schema` 15 s instead of the 400 s command
  timeout, and sets TCP keepalive on its session, so a device that restarted
  is noticed in tens of seconds. A probe that met a busy shell now closes with
  a reset, so `--list` no longer fills the device's two-place backlog. A
  connect that times out names both causes: unreachable, or busy with two
  clients waiting. **Hardware-verified** from Windows against 1k for a busy
  shell: `--list` and the pick list mark it in use, and `--host` reports it
  busy after 10 s, where it read `timed out`. Keepalive after a restart is
  unverified, and the Linux keepalive branch did not run.
- `dali_shell.h` no longer defines `DALI_SHELL_CAPTURE_MAX`,
  `DALI_SHELL_SWITCH_MAPPING_MAX`, `DALI_SHELL_INPUT_CACHE_MAX` or
  `DALI_SHELL_SENSOR_CACHE_MAX`. Nothing used them, and two disagreed with
  the sizes the shell really uses.

### Changed — development

- **The ESPHome pin moves to 2026.11.0,** from 2026.10.2. ESP-IDF stays at
  5.5.6.
  - 2026.11.0's own requirements conflict on Intel macOS: it pins a
    `cryptography` there that the `aioesphomeapi` it pins rejects.
  - So `uv.lock` leaves Intel macOS out until a release fixes that. CI and
    the development machines are unaffected.
  - **Unverified:** `dali_test.yaml` compiles on it; not flashed.

### Fixed

- **A light no longer sends back a level it has just read.** When two profile
  refreshes ran back to back, the reading of the first could reach the bus as
  a command. On a group light that is a DAPC at one member's level, sent to
  every member. Seen on 2k after three walks in a row, as an OFF to lamps that
  were already off. Two faults:
  - A refresh dropped the light's deduplication cache every time, because
    the profile test read a flag that the refresh had just cleared. It now
    keeps the cache unless the curve, MIN or MAX changed.
  - A refresh forgot the pending echo of a reading. The echo now records the
    profile it was mapped under and is matched under that profile, so a
    refresh that lands before ESPHome's write leaves it recognizable.

  API: `dali_light_profile.h` gains `dali_light_profile_changed()`,
  `DaliLightEcho`, `dali_light_echo_record()` and `dali_light_echo_take()`.
  **Host-tested:** eight vectors, one of them replaying the 2k sequence
  through the write arbiter. `dali_test.yaml` compiles with no warning.
  **Hardware-verified** on 2k: in two sessions of three walks, the double
  refresh recurred after the last walk and the light sent nothing, where it
  had sent an OFF before the fix. Not run on 1k.
- **A send-twice pair split by another master's frame is sent again.** The
  halves must reach a receiver as consecutive frames. Before, a frame between
  them was routed as an event and the second half went out regardless, so the
  command reported success while the receiver had discarded the pair. Now the
  scheduler sends the whole pair once more, counted in `TX retries`, and a
  second split reports `intervened`. Send-twice commands are idempotent in
  practice, so a pair the receiver did accept costs nothing.
  **Host-tested:** five vectors. Not yet on a bus, and no device on site can
  split a pair; see *A send-twice pair split by another master's frame* in
  `todo.md`.
- **The PHY no longer polls 1.67 ms of idle before every frame.** It reads
  the RX ISR's stamp of the last edge from another master. With the line high
  and no edge for two bit periods it transmits at once, and a line low past
  the 33 ms timeout is reported stuck at once. It polls as before only when
  the stamp cannot decide. That poll ran on the core ESPHome's loop shares.
  **Host-tested:** four vectors for the verdict; the loop around it compiles.
  On 2k, `Bus idle fails` stayed 0 through event traffic. The stuck-bus
  path is not yet on a bus.
- **`dali_rb_clear()` drains from the consumer side.** It reset `head`, the
  producer's index, which raced a push from the ISR on the other core in the
  native build. **Host-tested:** one vector.
- **A sensor poll asks QUERY INPUT VALUE once more** when it fails. That
  query latches a fresh reading, so repeating it is safe; the latch reads
  after it still get no retry. **Host-tested:** the poll vectors now pin both.
- **Our forward frames are spaced from received ones.** Before, ours followed
  a reply by about 2.9 ms and an event by as little as 1.7 ms. That is under
  the 2.4 ms a DALI-2 device needs to see its own stop condition, so the device
  that had just sent an event could discard the frame. Now our next frame
  waits:
  - after a reply to our own query, 22 Te from its end: 9.6 ms from its last
    edge;
  - after any other frame, DALI-2 priority 1's 13.5 ms from its stop
    condition: 15.1 ms from its last edge.

  The PHY declines to transmit while a frame is still arriving, so a frame
  queued during an event is spaced too. `stats` counts those declines as `TX
  deferred (RX)`, once per declined pass. Each frame that follows a reply now
  takes about 6.7 ms longer, which did not measurably lengthen a 2k walk. This
  is spacing, not arbitration: no priority, randomisation or collision
  handling yet.

  API: `DaliError` gains `DALI_ERR_BUS_ACTIVE` (14), which `dali_phy_tx()`
  returns having sent nothing, and the scheduler absorbs. `dali_stats_t` gains
  `tx_deferred_rx` at its end. `dali_frame.h` gains `DALI_AFTER_REPLY_GAP_US`
  and `DALI_AFTER_FOREIGN_FRAME_GAP_US`.

  **Host-tested:** seven scheduler vectors and six PHY vectors. Both builds
  compile. **Hardware-verified** on 2k from `capture` timestamps: our frame
  followed 195 replies by at least 10.7 ms, and 3 events by at least 16.2 ms.
  Not yet measured with a logic analyzer, or on 1k.

- **Headless dispatch acts on transmission, not admission.** A rule that
  transmits used to flip its toggle and tell the light entities the new state
  as soon as its frame was queued. A frame that never reached the bus left
  Home Assistant showing it had: an OFF that failed showed the lamps off. Now
  both wait until the scheduler reports the frame sent, and a frame that fails
  or is cancelled changes nothing and is logged at WARN. A toggle decides from
  the confirmed state with presses still queued applied on top, so a quick
  second press still toggles back. `observe` rules are unchanged.

  API: new `dali_dispatch_cb()` takes a completion callback, a
  `DaliDispatchDoneCb`; `dali_dispatch()` keeps its signature and is
  `dali_dispatch_cb()` without one. `DaliDispatchResult` gains `pending`.
  New `dali_dispatch_init()` forgets every action still pending; call it after
  re-initialising the scheduler. At boot the pending slots start empty. Static
  RAM grows by 680 B for 17 pending-action slots: `dali_test.yaml` links at
  143,604 B.

  **Host-tested:** eight new vectors, and two existing ones now complete the
  frame before reading the toggle. Compiles. Not yet on a bus; see *Headless
  dispatch acts on transmission* in `todo.md`.

- **A coupler press no longer ends a scan.** A status or instance-count probe
  that meets another master's frame in its reply window, or an RX ring
  overflow, is asked once more. One intervening frame used to end a 45 s walk.
  A second such failure at the same address still ends it.
  **Host-tested:** three vectors. Not yet on a bus.

- **`restore` avoids a missing unit's address for a staging hop or a unit
  moved aside.** A free address the backup recorded belongs to a unit that is
  missing now, and one that was only unpowered comes back onto it. Such an
  address is now used only when nothing else is free. **Host-tested:** three
  vectors. Not yet on a bus.

- **`restore` no longer reads ESPHome preferences from the shell task.** That
  read raced the loop task's saves. The stored backup is loaded once in
  `setup()`, and `restore` reads that copy. **Hardware-verified** on 1k after
  a reboot: `restore plan` planned from the stored backup. A save followed at
  once by a plan is not yet verified.

- **A Home Assistant scan holds the bus against the network shell.** On the
  TCP and web bindings, a frame a verb sends without a claim of its own is
  refused with `busy` while a scan from Home Assistant runs. Before, a
  single-frame verb could interleave with the walk. A verb's own claim never
  refuses it. API: `DaliShellHooks` gains `bus_held_elsewhere`, after
  `bus_release` rather than at the end; NULL when nothing else walks the bus.
  **Unverified:** compiles. The shell is not built on the host.

- **`discover` reports an instance enumeration that failed.** It printed
  nothing, leaving a device line that claimed N instances. It now prints
  `dN: instance enumeration failed (<error>)`, and names `instances N` as the
  retry. **Unverified:** compiles.

- **ESPHome 2026.11 builds the component without warnings.** It printed a
  deprecation warning for each light, sensor and export use of
  `EntityBase::get_name()`, which ESPHome removes in 2027.5.0. All three uses
  now read the name through one helper, `entity_name()`, which switches on
  `ESPHOME_VERSION_CODE`. The `manifest.json` floor stays at 2026.6.0, which
  has none of the new accessors. `export config` prints the same names.
  **Unverified:** `dali_test.yaml` compiles without a warning on 2026.11.0 and
  on 2026.6.0; not flashed.

## v3.1.0

The diagnostic shell in a browser, and fixes to the network shell's heap use
and to `trace on`. Nothing breaks: `export inventory` moves to
`schema_version` 3 by adding keys, and keeps every existing one.

### Added

- **The shell in a browser: `shell: web:`.** Step 3a of *A browser GUI for
  the shell* in `todo.md`.

  ```yaml
  dali:
    shell:
      web:
        port: 8080                # the default; 80 and the shell's port are refused
        allowed_hosts: [dali.lan] # beyond its address, <name> and <name>.local
  ```

  - `http://<name>.local:8080/` serves a terminal page from flash, about
    4.7 kB gzipped. It loads nothing from elsewhere, so it works on the
    device's own access point.
  - The page's WebSocket is a shell session, the same one the TCP port gives,
    with the same `allow_commissioning` policy and idle timeout. There is one
    session between the two.
  - Only the device's own page can open it: `Host` and `Origin` are checked,
    and framing is forbidden. A second browser is told the shell is busy.
  - Below 16 kB of free heap the page and the session are refused with a 503.
  - The schema refuses a web port that `api`, `ota` or `web_server` uses.
  - `export config` prints the `web:` block.
  - The TCP binding now waits in a `select()` shared with the web listener,
    rather than in `accept()` and `recv()`. What a TCP client sees is
    unchanged.

  **Hardware-verified on 1k and 2k, in part,** on ESPHome 2026.10.2. A test
  client that speaks to the device as the page does passed:
  - every `Host` and `Origin` refusal, and the 404 and 426 answers;
  - the busy close, 1013, and the RFC close codes for bad frames;
  - the TCP port's HTTP refusal, after the restructure;
  - the hand-over between a web and a TCP session;
  - with bus traffic: `discover` arriving a line at a time, a page load
    waiting for a running verb and then served, and a dropped connection
    ending a walk at its next write.

  A page load costs about 13.5 kB of heap while it streams. The operator has
  used the page in a browser on both nodes. In Chrome, a second tab is told
  the shell is busy, and closing a tab mid-`discover` ends the walk. Since the
  restructure, a TCP client that stops reading is dropped in about 20 s, and
  a second TCP client waits for the first. Not yet checked on a device:
  - other browsers, and the access point;
  - the 503;
  - the TCP binding's keepalive since the restructure.

  On that build, trace lines raised during a verb were lost on both network
  bindings; see the *Fixed* item on `trace on` below.

  `dali_test.yaml` compiles on 2026.10.0 and 2026.10.2, and the schema
  refuses six bad blocks.

- **The browser page gains Help and Map.** Step 3b.
  - **Help** lists every verb from `schema`, with what the session's policy
    refuses marked, and the named tables. Each verb links to its section of
    `dali_commands.md`, which is now built into the page, so the help is the
    firmware's own.
  - **Map** draws `export inventory`: a grid for gear and one for control
    devices, shared addresses marked, a group matrix and the switches seen.
    Selecting an address shows its record, with Identify, Status or Instances.
  - The page's own `schema` and `export inventory` run quietly and stay out of
    the terminal.
  - The page is now about 47 kB in flash, most of it the reference.

  **Hardware-verified on 1k and 2k, in part.**
  - The operator found Help and Map working in a browser, at phone width too.
  - The inventory the Map draws matched both buses after a `discover`.
  - On 1k, `identify a0`, the line Identify sends, blinked a0 and switched it
    off again.

  Not checked: Help under a refusing policy. Before the device, the page was
  driven in headless Edge against a mock of the web port that serves the page
  as codegen builds it and answers with the real `schema` output: 34 checks
  pass at phone and desktop widths, with no script error. `dali_test.yaml`
  compiles.

### Changed

- **`export inventory` lists shared addresses, at `schema_version` 3.**
  `contested_gear` and `undecodable_device` are new top-level lists, and a
  listed device that answered as one unit but whose identity read collided
  carries `identity_collision: true`. Version 2 left out every address whose
  reply did not decode, so an address two units share appeared nowhere.
  Existing keys are unchanged. **Host-tested** in part: the address-list
  printer has three vectors. No vector covers the export itself; see *Host
  vectors for the unasserted shell outputs* in `todo.md`. On 1k and 2k the
  export ran at version 3 with both new lists empty, as neither bus has a
  shared address. No bus has produced a non-empty one.
- **`schema` marks the commissioning specials.** Each `special` entry carries
  `commissioning: true` or `false`, so a client can grey out exactly the nine
  names the policy refuses. **Host-tested:** one new vector checks every entry
  against `dali_cli_special_is_commissioning()`. A mutation pass over both
  changes killed 5 of 5.

- **`dali_web`, the portable half of a browser front end to the shell.** It is
  step 2 of *A browser GUI for the shell* in `todo.md`. It holds:
  - an HTTP/1.1 request-head parser;
  - routing, with the Host and Origin checks that keep other web pages out;
  - the page, handshake and refusal response heads;
  - the WebSocket frame receiver and encoder;
  - its own SHA-1 and base64.

  The `web:` binding above uses it. Out-of-tree build systems gain one more
  translation unit, `dali_web.c`.
  **Host-tested:** 59 vectors, the published FIPS 180 and RFC 4648/6455 ones
  among them. A mutation pass killed 56 of 56 mutants. On a device it runs
  under the `web:` binding above, which a test client and Chrome have
  driven.

### Changed — `dali-starter.yaml`

- **The browser shell is on,** at `http://dali-starter.local:8080/`, with the
  same session, policy and idle timeout as the TCP port. The README's example
  configuration turns it on too. **Unverified** in these files: a copy of the
  starter pointing at the working tree validates on ESPHome 2026.10.2. The
  same `web:` block runs on 1k and 2k.
- **No OTA password.** ESPHome warns that one wastes flash and RAM next to an
  API encryption key. The `ota_password` secret is no longer read.
  **Unverified:** validates and compiles on ESPHome 2026.10.0; not flashed.
  - With the `api:` key, firmware from ESPHome 2026.9.0 on offers encrypted
    OTA but does not require it. To require it, add `encryption:` under `ota:`.
    That needs ESPHome 2026.9.0 or later.
  - A device whose firmware predates ESPHome 2026.9.0 still asks for its
    password on the next OTA. Keep `password:` for that one install.

### Changed — development

- **ESPHome is pinned for development and CI.**
  - `pyproject.toml` and `uv.lock` pin ESPHome 2026.10.2, and `uv run esphome`
    builds with it.
  - `esphome-build.yml` installs from the same lock. Before, it took whatever
    `pip install esphome` resolved to on the day.
  - `release-packaging.yml` still builds on the latest ESPHome, as a user's
    machine would.
  - A user's own build is unaffected.
- **CI compiles a PSRAM build.** `dali_test_psram.yaml` builds the same tree
  with `psram:` on. That changes how atomics compile, which nothing tracked
  covered; see *Fixed*.

### Fixed

- **Opening a TCP shell session could reboot the device, and took close to
  10 s.** An interactive `tools/dali-shell` session opens with `schema`.
  - **`schema` wrote one character per write:** 6,660 writes for 15.5 kB. Under
    `TCP_NODELAY` each became a segment, and ESP-IDF's lwIP holds a full-MSS
    buffer per unacknowledged segment, about 28 kB at the peak.
  - **The session task ran at priority 4, above ESPHome's loop on the same
    core.** With lwIP core locking, each send runs the TCP/IP and Wi-Fi
    transmit path on that task.
  - **On 2k the loop then missed the 5 s task watchdog.** Three connections in
    four did this, most often soon after boot. An OTA image that crashed in
    its first minute was rolled back.

  Three changes:
  - **The session task runs at priority 1,** level with the loop, so FreeRTOS
    time-slices the two. It stays below the DALI and scan tasks.
    **Hardware-verified on 2k:** repeated interactive connections no longer
    reset it. Connections in the first minute after boot were not recorded.
  - **`schema` writes its JSON in 159-byte chunks:** 98 writes, and the same
    bytes as before. The JSON is now built by `dali_cli_print_schema()` in
    `dali_cli.c`, so every binding gains it. **Host-tested:** byte-identical to
    the old output under both policies, and four new `test_cli` vectors. A
    mutation pass killed 9 of 10 mutants; the tenth is equivalent on today's
    tables.
  - **The TCP binding gathers writes in a 512 B buffer.** It sends after the
    prompt, before each bus wait, or when the buffer is full. It also sent at
    every line end until the next item.

  **Hardware-verified on 2k, for the last two together:** opening an
  interactive session no longer dips free heap, and the prompt arrives at once.
  Connections in the first 30 s after boot were not recorded.

- **A verb that printed many lines at once still briefly took about 20 kB of
  heap,** on both network shells.
  - **Both bindings also sent at every line end.** So `help`, 116 short lines
    in 0.25 s, went out as 116 segments, each holding a full-MSS buffer until
    acknowledged. That is the `schema` mechanism above, a line at a time.
  - **Measured on 2026-11-11:** `help` lowered the min-free floor by 9.4 kB on
    2k and 4.6 kB on 1k, an estimated dip of 23 kB and 18 kB.

  Both bindings now send only before the shell waits, after the prompt, or
  when the 512 B buffer is full. The waits are each bus wait and the bus claim
  that starts a walk. A line printed before a wait still goes out at that
  wait, so what an operator sees is unchanged.

  **Hardware-verified on 1k and 2k:** `help` now goes out as 9 frames. After a
  page load it lowered the floor by at most 748 B on 2k, and not at all on 1k.
  `discover` still streams line by line.

- **`trace on` over the network showed nothing of a verb's own traffic.**
  - Trace lines wait in a 16-line ring, and the bindings emptied it only
    between verbs.
  - On 2026-11-11 a 2k `discover` under `trace on` delivered no trace line
    during the walk, then reported `[trace] 925 line(s) dropped`.

  Both bindings now also empty the ring before each bus wait, whenever their
  output stands at a line start. A verb's frames therefore arrive while it
  runs, one wait behind, and never split a line it is printing.

  **Hardware-verified:** a traced `discover` delivered 938 trace lines during
  the walk on 2k over the web, and 2,086 on 1k over TCP. Neither dropped a
  line or split one.

- **The component did not compile with `psram:` on an ESP32 or ESP32-S3.**
  A config with a DALI light or sensor failed with `static assertion failed:
  ... requires lock-free 32-bit atomics`.
  - With PSRAM, ESP-IDF builds those chips with `-mdisable-hardware-atomics`,
    because their atomic instruction does not work on PSRAM addresses. No YAML
    option turns it off.
  - Three mailbox headers asserted lock-free atomics they do not need: both
    sides of each are tasks. The assertions are gone.
  - The light-state and input-value mailboxes now publish with an exchange
    rather than a store. If one were ever placed in PSRAM, a store could land
    inside the reader's emulated exchange and be lost.
  - On `v3.0.0`, remove `psram:` to build. Nothing in this component uses
    PSRAM.

  **Unverified:** the ESP32 build compiles on ESPHome 2026.10.0, and the host
  suites pass; not flashed. The ESP32-S3 gets the same flag but was not
  compiled.

## v3.0.0

**This is a breaking release.**

| Who | What breaks |
|---|---|
| Anyone holding a backup | A backup taken by `v2.0.0` does not load: the format is now version 2 |
| C API consumers | Several changes fail to compile, and several change what a value means |
| Out-of-tree build systems | One more translation unit |
| Automation that scrapes shell or console text | Many verbs print different text. Re-check it |

Home Assistant YAML needs no change. The first ESPHome build after upgrading
is a full rebuild.

**Upgrading from `v2.0.0`:**

1. If the bus needs a restore from a backup you hold, run it **before**
   upgrading. This release cannot read that backup, whether it is in flash or
   exported to a file.
2. After flashing, run `backup save`.

**Staying on `v2.0.0`:**

- Keep `allow_commissioning` off wherever a browser is used on the same
  network. See *Security*.
- Do not use `address d<N> set`, a device-space `restore apply`, or `commission
  devices`. See *Fixed*.

### Security

- **The TCP shell no longer runs what a browser sends it.** A web page open in
  any browser on the network could POST to the shell port. 2323 is not on the
  browsers' blocked-port list, and a `text/plain` form or no-cors fetch needs no
  preflight. Every line of the request body then ran as a shell command,
  commissioning included where `allow_commissioning: true`, which
  `dali-starter.yaml` sets.
  - A connection that opens with an HTTP request line is now closed before
    anything in it runs.
  - The device logs a WARN that names the sender's address.

  Every earlier release with the TCP shell has the hole. **Host-tested**: the
  classifier `dali_cli_peer_sniff()` has 7 vectors, the attack's full shape
  among them, and 6 mutants killed. The binding is unverified on a device.

### Breaking — operator-visible

- **Backups taken before this release are lost.**
  - A backup stored in flash by an older build no longer loads, because the
    stored record changed size. It reads as no backup at all.
  - An exported version-1 file is refused by `backup import`, which says what
    it is.
  - Run `backup save` after flashing. **Host-tested.**
- **The device-space `address` arms need the device to answer QUERY CONTENT
  DTR0 (`0x36`).** A device that does not makes `address d<N> set|clear` and
  any device-space `restore apply` move refuse with `DTR0 could not be
  checked`. No device here has yet been seen to answer it.

### Breaking — C API

- **`DaliError` gains `DALI_ERR_WAIT_EXPIRED` (13), appended.** It means a
  blocking caller stopped waiting, and nothing is known about the bus. The
  shell's and the scan task's blocking transports return it where they
  returned `DALI_ERR_TIMEOUT`. Treat it as unknown, never as absent.
- **`dali_phy_tx()`:**
  - It returns `DALI_ERR_TIMING`, not `DALI_ERR_TIMEOUT`, when a frame does not
    complete in time.
  - It reports success only once the ISR has reached `DALI_PHY_TX_DONE`.
- **The TX-end reference moved 1.664 ms earlier.**
  `dali_phy_get_last_tx_end_us()` and the scheduler's `get_last_tx_end_us`
  hook now report the end of the forward frame's last data bit. The constants
  follow:

  | Constant | Before | Now |
  |---|---|---|
  | `DALI_REPLY_WINDOW_OPEN_DECODED_US` | 2000 | 3664 |
  | `DALI_REPLY_WINDOW_CLOSE_US` | 27000 | 28664 |
  | `DALI_REPLY_WINDOW_OPEN_US` | 5500 | 5500, which now opens 1.664 ms earlier |

  The first two are the same instants measured from the new reference.
  `DALI_TX_STOP_BITS_US` is new.
- **`DALI_DEVICE_INITIALISE_UNADDRESSED_PARAM` is `0x7F`**, not `0x00`. `0x00`
  selects the device at d0.
- **`DaliRestoreMove` changes layout.** `kind` moves ahead of `from` and `to`;
  `has_identification` and `identification[8]` are appended. Positional
  initializers break. There are none in-tree.
- **`DaliRestoreMoveCheck` gains `DALI_RESTORE_MOVE_UNIT_MISSING`, appended.**
  `DALI_RESTORE_MOVE_TARGET_SILENT` now also means the source still answers.
  `dali_restore_confirm_move()` sends one more query, the probe of `from`, when
  `to` is silent. A caller switching on the result must handle the new value.
- **`DaliRestoreConflictKind` gains `DALI_RESTORE_CONFLICT_CONTESTED`,
  appended.** A plan on a bus with a contested address is no longer clean, even
  when nothing wants that address.
- **The snapshot format is version 2.**
  - `DALI_SNAPSHOT_FORMAT_VERSION` is 2.
  - `DALI_SNAPSHOT_BLOB_MAX` grows by 768 bytes, to 3,208.
  - `DaliSnapshot` gains `instance_count` and `instances[]`.
  - `dali_snapshot_from_inventory()` and
    `dali_commissioning_occupancy_from_inventory()` treat an identity-collided
    gear address as contested.
- **Removed: `dali_cmd_instance_group()`.** It put the group in the address
  byte, which made it a device-group command and not an instance-group one. It
  also built that byte with the 16-group gear layout, so device group 16
  became group 0. Nothing called it. `dali_build_instance_command()` with an
  instance-group selector replaces it.
- **`DaliDispatchKey` gains `group_kind`, `match_instance_type` and
  `instance_type`, appended.** Zero values keep the old matching. A positional
  initializer that stops at `instance` now fails
  `-Wmissing-field-initializers`.
- **`DaliInputInstanceInfo`:**
  - It gains `has_event_scheme`/`event_scheme`,
    `has_event_priority`/`event_priority` and
    `has_instance_groups`/`instance_groups[3]`.
  - Its `role`, `role_source` and `usable` fields are now `uint8_t` holding the
    enum values. C callers are unaffected. C++ callers that pass them to a
    function taking the enum need a cast.
- **Struct growth.** `DaliDiscoveryDeviceInfo` gains `has_identity_collision`,
  and `DaliDiscoveryInventory` gains `identity_collision_count`. Anything that
  compiled a struct size in must be rebuilt as a unit.
- **Shell hooks:**
  - `restore apply` no longer calls `DaliShellHooks.config_applied` or
    `inventory_changed`.
  - It calls `short_address_moved` once per confirmed gear move, in plan
    order.
  - `DaliShellHooks` gains `instance_config_applied`, appended.
- **The scheduler routes unsolicited event frames to subscribers in every
  state.** `rx_event_unroutable` stays in `dali_stats_t`, but is no longer
  incremented. `dali_sched_is_quiescent()` no longer reports quiescent between
  dequeuing a transaction and transmitting it.
- **ESPHome C++:**
  - `DaliComponent::add_dispatch_entry()` takes `group_kind` and
    `instance_type`, both defaulted.
  - `on_instance_config_applied()` is new.

### Breaking — build

- **One new translation unit:** `components/dali/dali_event_source.c`. An
  out-of-tree build that lists sources by hand must add it, or fail to link.
  In-repo builds are covered: `components/dali/CMakeLists.txt` lists it,
  `esphome/components/dali/proto_dali_event_source.c` is its shim, and CI
  fails if the lists disagree.
- **The ESPHome component sets `CONFIG_GPTIMER_ISR_CACHE_SAFE` and
  `CONFIG_GPIO_CTRL_FUNC_IN_IRAM`,** so the first build after upgrading is a
  full rebuild.
- **A config with a `shell:` block needs two more lwIP sockets.**
  `CONFIG_LWIP_MAX_SOCKETS` rises by 2, unless the YAML sets it. In that case
  ESPHome warns if it is short.

### Added

- **Instance settings in the backup, and `restore instances [apply]`.**
  - `backup save` records each control device's instance settings: type,
    enabled, event scheme, priority, filter and three instance groups, up to 64
    instances.
  - It reports how many it recorded, left out over the limit, or could not
    read. That costs about eleven queries per instance.
  - `restore instances` lists each differing field as `now -> recorded`.
    `apply` writes the fields, ENABLE or DISABLE last, and reads each instance
    back.
  - `apply` needs the same policy as `restore groups apply`. Type-specific
    settings, such as Part 303 timers, are not recorded.

  **Host-tested.**
- **Sensors poll on events of every scheme.**
  - A sensor with `poll_on_event` is polled on any event that could be its own,
    not only a Device/Instance one. An inferred match logs `event poll
    requested (inferred): ...`.
  - The integration reads each sensor's source profile, five instance queries,
    after boot, after a scan, after any shell workflow, and after an `iconfig`
    to that sensor's device. It reads one at a time.
  - New log lines:
    - an instance off scheme 2: WARN when the sensor polls on events or a
      dispatch rule keys on its device, INFO otherwise
    - `event scheme changed from X to Y`
    - DEBUG when a profile read comes back incomplete

  **Host-tested** matcher; the ESPHome wiring is unverified.
- **Instance-group, instance-type and all-instances selectors.**
  - `iquery` and `iconfig` take `g<N>`, `t<N>` and `all` as the instance. A
    query through one prints `note: ... can reach more than one instance`.
  - The console usage line reads `inst 0-31|gN|tN|all`.
  - `instances` and `export inventory` show each instance's event scheme,
    event priority and instance groups. `discover` spends five more queries per
    input instance reading them.

  **Host-tested**, against TI's decoder and recall of the standard.
- **`headless_dispatch` keys on Part 103 groups and instance types.**
  - YAML accepts `address_kind: instance_group` and `device_group`, and
    `instance_type:`. `group` still matches either group space.
  - A typed rule keyed on a short address and an instance is refused, since no
    event carries all three. `export config` writes the new keys back.

  **Host-tested.**
- **Shared addresses that answer alike are detected.**
  - A gear address whose Bank 0 identity read collides twice running is marked
    contested, and stays listed.
  - `discover` and `scan` append `, contested` to it, and after `Scan complete`
    print `note: N listed address(es) hold more than one unit.`, the addresses,
    and the remedy.
  - `inventory` marks it `contested (identity collides)` and counts it.
  - The planner reserves it, `backup save` leaves it out, and the commissioning
    post-scan counts it contested rather than confirmed.
  - The ESPHome scan logs `N address(es) answer as one unit but hold more than
    one; their identification numbers collide`, then one `aN: contested,
    identity collides` line per address.

  **Host-tested.**
- **DTR0 is read back before every short-address write.**
  - Every `address` arm and every `restore apply` move loads DTR0, reads it
    back with QUERY CONTENT DTR0 (gear `0x98`, device `0x36`), and only then
    sends SET SHORT ADDRESS.
  - A wrong, silent or unreadable read-back gets one more load. If that fails
    too, nothing further is sent:
    - `DTR0 did not load: a7 read back 0x0B, not 0x05; nothing further sent`
    - `DTR0 could not be checked: ...`
  - A write that needed the second load prints `DTR0 needed a second load: a7
    first read back 0x0B`.
  - Clearing a contested address sends the pair unchecked when the read-back
    collides, and says so.

  **Host-tested**; one bus reading, a `clear` on 2k that loaded first time.
- **`restore apply` confirms every move.**
  - Each move is checked before the next is sent: the destination answers, the
    source is silent, and the identification number there is the unit's.
  - Lines read `OK` or `sent, not confirmed: <reason>`.
  - The run stops at the first move it cannot confirm. A clean run ends
    `restore apply: N move(s) applied, each confirmed on the bus`.

  **Hardware-verified**: gear and device moves on 2k, and on 1k a stop after a
  move that did not land.
- **`backup save` warns about unaddressed gear.** It sends one broadcast QUERY
  MISSING SHORT ADDRESS. When anything answers, it prints `backup: gear on the
  bus reports no short address and is NOT recorded here`, then `backup: run
  'commission unaddressed', then 'backup save' again, to include it`.
  **Hardware-verified** on 1k.
- **The TCP shell drops dead peers.**
  - A client that stops reading without closing is dropped once a write makes
    no progress for 10 s, and its workflow ends at the next step.
  - A peer that vanished while idle is reclaimed in about 45 s by TCP
    keepalive.
  - The shell's listener and client are registered with ESPHome's socket
    count.

  **Unverified** on a device.
- **New C API:**

  | Header | New |
  |---|---|
  | `dali_cli.h` | `DaliCliPeerVerdict`, `DaliCliPeerSniffer`, `DALI_CLI_HTTP_METHOD_MAX`, `dali_cli_peer_sniffer_init()`, `dali_cli_peer_sniff()`; `dali_cli_parse_instance_selector()`, `dali_cli_instance_selector_is_multi()`; `dali_cli_format_gear_version()`, `DALI_CLI_VERSION_TEXT_MAX`; `dali_cli_raw_frame_is_commissioning()` |
  | `dali_event_source.h` (new module) | `dali_event_source_match()`, `dali_event_source_scheme_differs()`, the profile read builder and parser |
  | Instance selectors | `DALI_INSTANCE_SELECTOR_MASK`, `DALI_INSTANCE_GROUP_SELECTOR`, `DALI_INSTANCE_TYPE_SELECTOR` |
  | `dali_snapshot.h` | `DALI_SNAPSHOT_MAX_INSTANCES`, `DALI_SNAPSHOT_INSTANCE_WIRE_SIZE`, `DaliSnapshotInstance`, `dali_snapshot_add_instance()` |
  | `dali_input_device.h` | `DaliInstanceSettings` |
  | `dali_restore.h`, instance settings | `dali_restore_read_instance_settings()`, `dali_restore_instance_write_mask()`, `dali_restore_locate_device()`, `dali_restore_write_instance_settings()`, `dali_restore_instance_field_name()`, the `DALI_RESTORE_INSTANCE_*` mask bits |
  | `dali_restore.h`, moves | `dali_restore_build_move_sequence()`, `dali_restore_write_short_address()`, `DaliRestoreWriteOutcome`, `DaliRestoreWriteResult`, `dali_restore_write_was_sent()`, `dali_restore_write_outcome_name()`, `dali_restore_confirm_move()`, `DaliRestoreMoveCheck`, `dali_restore_move_check_name()` |
  | Discovery | `dali_discovery_gear_address_contested()`, `dali_discovery_inventory_store_identity()` |
  | Transport | `dali_transport_transaction_timeout_ms()` |

### Changed — what verbs print

None of these renames or removes a verb.

**`address` and `restore apply`:**

- `address aN set aM` and `dN set dM` probe the source when the destination is
  silent: `... and aN still does -- the gear did not move`, or `neither aM nor
  aN answers after the write -- run 'scan' to find the gear`. An undecodable
  destination reads `whether aM answers after the write is unreadable (...)`.
- A transport error during an `address` write says whether SET SHORT ADDRESS
  had gone out, replacing `ERR <error> at sequence step N`:
  - `<error> before SET SHORT ADDRESS; nothing moved`
  - `<error> while SET SHORT ADDRESS went out; run 'scan' before sending
    anything else`

  `restore apply` makes the same distinction on the move line.
- `restore apply`'s `nothing answers at the target` now reads `nothing answers
  at the target, and the source still does`. A new reason, `nothing answers at
  the target or the source`, reports a unit that answers at neither end.

**`identify`:**

- It reads QUERY ACTUAL LEVEL before it blinks, and puts that level back
  afterwards: OFF for a lamp that was off, DAPC for any other level.
- It ends `identify: done, level N restored` or `identify: done, switched off
  again`, where it printed `identify: done` and left the lamp at min.
- A level it cannot read prints `identify: level before unreadable (<reason>);
  aN will be left at min` before the blink.
- The help text reads `blink one short-addressed lamp, then restore its
  level`.

**`discover`, `inventory` and `stats`:**

- `discover` and `inventory` print the gear version as major.minor (`v2.0`),
  where they printed the byte halved (`v4`). A byte below 2.0 prints raw, as
  `version=0x01`. `export inventory` and `smoke` still give the raw byte.
- `discover`'s event note counts every event that arrived during the walk, so
  it reads higher on the same bus. `stats`' `event unroutable` stays at 0.

**Backup and restore:**

- `backup save`'s contested block reads `N address(es) are contested and NOT
  recorded here`, where it read `answered undecodably`, and lists both kinds.
  A collided address is no longer recorded as an unanchored entry.
- `backup status` and `backup import` report the instance count, and `status`
  lists each instance under its device.
- An export is longer. A full blob is 3,208 bytes, which is 107 import lines.
- `restore plan` and `restore groups` report every contested address as a
  `contested` conflict, even with no move aimed at it.
  - The remedy line reads `free a contested address with ...`, where it read
    `free a contested target`.
  - A contested `d<N>` gets its own remedy line, `free a contested d<N> with
    'address <dN> clear', then 'commission devices', then run this again`,
    where it read `nothing here de-addresses a control device, so a contested
    d<N> target needs a hardware pass`.
- `backup save` names the same fix for a contested `d<N>`: `'address <dN>
  clear' frees the device ones for 'commission devices'`.

**Elsewhere:**

- `raw` and `raw2` of a commissioning frame need `allow_commissioning: true`
  on the TCP shell. Without it they print `raw (commissioning frame): refused
  by session policy`.
- `capture` and `trace` measure `since_tx_us` from the frame end. Add 1664 to
  compare a capture taken before this release.
- `wait expired` can appear where `timeout` did, when the shell stopped waiting
  on a busy bus.

### Changed — ESPHome

**Address changes:**

- After `restore apply`, the group map follows each confirmed gear move,
  rather than being rebuilt from the scan taken before the moves.
  - Both ends of each move drop their cached level profile, and a refresh is
    requested.
  - Each move logs `group membership followed the move` and an `aX -> aY`
    warning about YAML entities that still name the old address.
  - The per-move `short address changed ... stale until the next scan` line is
    gone.

  **Hardware-verified** on 1k: the map following each confirmed move, and its
  log line. The stale line's removal is **unverified**: it came after that run,
  which still logged it.
- After `address aN clear`, the device log reads `aN cleared: no longer polled
  for group state (gX gY); the gear keeps its groups and still follows group
  and broadcast commands`, where it read `retired from every group it was
  known in`.
  - The warning after it reads `nothing answers at aN now. Any entity
    configured with address: N targets nothing until 'commission unaddressed'
    re-addresses the unit, at an address only a scan can find`.

  **Unverified.**

**Other behaviour:**

- The Identify button restores the level the same way the shell does. It logs
  `back to level N`, `switched off again`, or `left at min` when the level was
  unreadable. It blinks the address it started on, even if Target Address
  changes mid-blink. **Unverified.**
- A shell workflow's bus claim waits up to 5 s for queued work to drain, and is
  refused if it does not, logging `queued traffic did not drain; claim
  refused`. **Unverified.**
- The **DALI Command** text entity refuses a `raw` or `raw2` commissioning
  frame with `commissioning frame; use the native CLI`. **Host-tested**
  classifier; the entity's refusal is unverified.
- `idle_timeout` now only reclaims a terminal left open and unused, and
  `idle_timeout: 0` no longer costs the shell to a dropped connection.
  **Unverified** on a device.

### Fixed

- **Both Part 103 addressing encodings.** **Hardware-verified** on 2k, all three
  writers.
  - `address d<N> set d<M>` loads device DTR0 with `M`, not `(M << 1) | 1`,
    and prints it so (`device DTR0=4` for d4). On `v2.0.0` it sent the device
    to 2M+1, or nowhere for M ≥ 32.
  - A device move in `restore apply` loads DTR0 raw too.
  - `commission devices` sends INITIALISE `0x7F`, not `0x00`. `0x00` selects
    the device at d0. On 2k it found neither of two unaddressed devices, and on
    a bus whose d0 is occupied it would have re-addressed that device.
- **The reply window was measured from after the stop bits.** That put the
  undecodable-activity edge 1.664 ms past the standard's minimum. It is now
  measured from the frame end. **Hardware-verified** for a decoded reply, in a
  1k capture. The undecodable edge is host-tested only.
- **`restore apply` did not confirm a move before the next one depended on it.**
  **Hardware-verified.**
- **A unit that missed the DTR0 load took whatever DTR0 last held.** It could
  land on top of another unit. Now prevented by the read-back under *Added*.
  **Host-tested.**
- **`restore apply` handed the integration the scan it planned from,** so group
  membership went stale after the moves. **Hardware-verified** on 1k.
- **Events that arrived while the scheduler was in `SCHED_TX` or `WAIT_SETTLE`
  were dropped,** including the inter-frame guard on an idle bus. They now
  reach their subscribers. **Host-tested.**
- **`raw` and `raw2` bypassed the commissioning policy.** **Host-tested.**
- **The TX bit clock was not cache-safe in ESPHome builds.** NVS commits could
  stall it mid-frame. Fixed by the sdkconfig options under *Breaking — build*.
  **Unverified** beyond the generated sdkconfig.
- **The TCP shell could read an occupied address as free.** Refresh and poll
  work queued ahead of a probe outlasted its fixed 200 ms wait. The expired
  wait reported `DALI_ERR_TIMEOUT`, which means silence. So `address` could
  write onto an occupied address, and a `commission` pre-scan could offer it as
  free. Three things changed:
  - A claim now drains the queue first.
  - An expired wait reports `DALI_ERR_WAIT_EXPIRED`.
  - Single-frame waits are sized from the retry budget.

  **Unverified** on a device.
- **`identify` left the lamp at min.** **Hardware-verified** from a mid level on
  1k. From max, from off, and on the ESPHome button it is unverified.
- **The gear version printed as the byte halved.** **Host-tested.**
- **The ESPHome log called a cleared lamp "retired from every group".** The
  gear keeps its groups; only the integration's polling changed.
  **Unverified.**
- **A sensor whose instance was not on event scheme 2 polled only on its
  interval.** Its events matched nothing. This is what slowed the 2k Steinel.
  **Host-tested.**
- **Two units that answered alike shared an address invisibly.** No scan
  flagged it. **Host-tested.**
- **The TCP shell had no send timeout and no keepalive.** A client that stopped
  reading could hold a workflow, and the bus, for as long as TCP took to give
  up. With `idle_timeout: 0`, a peer that vanished while idle held the shell
  until reboot. **Unverified** on a device.
- **The TCP shell's sockets were not counted** in ESPHome's lwIP socket pool.
  **Unverified** on a device; the build log counts them.
- **`backup save` and the restore planners sent a contested `d<N>` to a hardware
  pass.** They said nothing here de-addresses a control device, which has not
  been true since `address d<N> clear` arrived in `v2.0.0`. Its contested arm
  opens on the same undecodable reply that marks the address contested, so
  they now name it. **Unverified:** that arm has not yet met a bus.
- **`tools/dali-shell` left out a node whose shell was in use.**
  - The cause: its probe waited for a busy notice the device never sends.
    While a session is open, a second connection waits in the device's listen
    backlog and gets nothing.
  - What it did: `--list`, and discovery without `--host`, dropped the node,
    and connecting to it ended in `no prompt after 10s; the device may still
    be working`.
  - Now: a connection the device accepts but does not greet reads as in use.
    The node is listed and offered as in use, and connecting to it says another
    session is probably open, and how long the device takes to reclaim one.

  Tested against local stand-ins for each case; **unverified** against a
  device.

### Verification

- **Host and CI.** 34 host suites, all passing. `dali_test.yaml` compiles on
  ESPHome 2026.9.1, with and without its `shell:` block, and the native
  firmware builds on IDF 6.0.1.
- **No hardware pass at the tag.** Every bus result above came from `dev`
  during development, not from a flashed `v3.0.0` build.
- **`v2.0.0` features that have run on a bus since that tag:**
  - `commission devices`
  - `backup export` and `backup import`, in the version-1 format
  - `address <aN> clear`
  - `address <dN> set`, on the fixed encoding
  - the move-aside path in `restore plan`
- **Not yet on any bus:**
  - equal-random-address recovery
  - `restore groups`
  - the version-2 backup and `restore instances`
  - event-source matching
  - the instance selectors
  - the shared-address detection
  - DT6, DT8, memory writes, and every input-device configuration write but
    SET EVENT SCHEME
  - the TCP shell hardening

  `todo.md` has the procedure for each.

## v2.0.0

**This is a breaking release for C API consumers and for out-of-tree build
systems.** The operator-facing command surface is backward compatible — no verb
was renamed or removed — but several commands print more, or different, output
than they did in v1.3.0, so automation that scrapes shell or console text needs
re-checking. Home Assistant users upgrading from v1.3.0 have nothing to change
in YAML.

Upgrading from v1.2.0 or earlier: the console verb renames, the decoded reply
format, error names replacing error numbers, and `special randomize` →
`special randomise` all landed in **v1.3.0**, not here. Read that release's
notes as well.

### Breaking — C API

- **`dali_commissioning_verify_from_sequence()` and
  `dali_commissioning_verify_short_address()` changed signature.** Both took
  `bool *verified_out` and now take `DaliCommissioningVerifyOutcome
  *outcome_out`. VERIFY has three outcomes, not two: a unit that confirms, a
  unit that stays silent, and bus activity meaning two units answered at once.
  The bool could only report the first two, and equal-random-address detection
  depends on telling the third apart. This breaks at compile time, which is the
  intent.
- **`DaliCliCommandId` gained `DALI_CLI_CMD_ADDRESS` in the middle of the
  enum**, between `DALI_CLI_CMD_CONFIG_DTR0` and `DALI_CLI_CMD_MEMREAD`, so
  every enumerator after it takes a new numeric value and `DALI_CLI_CMD_COUNT`
  moves again. `DALI_CLI_CMD_BACKUP`, `_RESTORE` and `_DEVINFO` are appended
  before `COUNT`. Anything that persisted or transmitted a numeric CLI command
  id across this boundary will resolve it to the wrong verb; re-derive them.
- **Struct layouts grew.** `DaliCommissioningOptions` and
  `DaliDeviceCommissioningOptions` gain `quiesce_control_devices`; both result
  structs gain `quiescence_requested`, `quiescence_started`,
  `quiescence_release_attempted`, `quiescent_state_unknown` and
  `quiescence_error`. `DaliDiscoveryDeviceInfo` gains
  `has_undecodable_device_activity`, `has_device_identity` and
  `device_identity`; `DaliDiscoveryInventory` gains `undecodable_device_count`.
  `dali_stats_t` gains seven `rx_*` buckets. All are appended and inert when
  zero-initialized, so behaviour is unchanged for a caller that does not set
  them — but anything that compiled a struct size in, or that copies these
  across a boundary, must be rebuilt as a unit.
- **`DaliShellHooks` gains four optional members** — `short_address_moved`,
  `short_address_cleared`, `snapshot_save` and `snapshot_load` — appended, so
  designated initializers are unaffected and a hook left NULL is skipped.

### Breaking — build

Four new translation units. An out-of-tree build that lists sources by hand must
add all four or fail to link:

```
components/dali/dali_snapshot.c
components/dali/dali_restore.c
components/dali/dali_device_commissioning.c
components/dali/dali_commissioning_audit.c
```

In-repo builds are covered: `components/dali/CMakeLists.txt` carries them for
the native ESP-IDF route, each has its `esphome/components/dali/proto_dali_*.c`
shim for the ESPHome route, and CI fails if the two lists and the sources ever
disagree.

### Breaking — operator-visible output

No verb was renamed or removed. These change what existing verbs print:

- **Every operator-driven scan now silences control devices for the duration of
  the walk.** `scan`/`discover`, both commissioning pre-scans, the commissioning
  post-scan, `backup save`, and the scan behind `restore plan`/`apply` bracket
  themselves with broadcast `START`/`STOP QUIESCENT MODE`. On a bus with
  occupancy or lux sensors, those go quiet for the length of the walk — tens of
  seconds to minutes. The release is attempted on every exit path including
  cancellation and error; a release that fails prints a line naming
  `quiescent off all` as the fix. Two walks deliberately do **not** take the
  bracket: `find switches`, whose entire purpose is listening for events, and
  the integration's own unattended periodic scan, because silencing occupancy
  for minutes is a trade nobody is present to accept.
- **Commissioning runs the post-scan on failure.** A failed
  `commission unaddressed` now post-scans instead of returning at the error
  line, and `commission devices` gained a post-scan on both exits where it
  previously had none. Both print more than they used to. Two new report lines
  exist: `occupied, unrecorded` for an address a run wrote to and ended before
  recording, and a note that the post-scan ran read-only while the bus may still
  be in initialisation state.
- **The contested wording changed** from `contested - two gear answered as one`
  to `two units answered as one`, because the same text now serves the
  control-device space, where addresses print as `d<N>` rather than `a<N>`.
- **`special initialise`, `program-short` and `verify-short` print one or two
  extra lines** before the frame, decoding what the raw parameter resolves to
  (`special: 27 is the encoded form of a13`). The parameters themselves are
  unchanged and still raw bytes — `special` exists to put a literal frame on the
  bus — and the echo is not a gate: the frame goes out either way.
- **The scan's unattributed-RX note is now classified.** It read
  `N RX observation(s) fell outside active reply attribution` and advised
  inspecting timing; it now names each class separately, and control-device
  events are identified as expected on a bus with sensors rather than reported
  as a timing fault. `status` prints the seven-way breakdown beneath the
  aggregate.

### Added — backup and restore

New: an address backup that survives re-addressing, keyed to the physical unit
rather than to the address it currently answers on.

- `backup save` / `status` / `export` / `import` — records which physical unit,
  by its Bank 0 identification number, holds which short address. On ESPHome the
  backup persists to NVS (up to 2448 B) through the preferences API and survives
  reboots and OTA. **Hardware-verified** (`save`, `status`).
- `restore plan` / `restore apply` — turns a snapshot plus a live bus into an
  ordered move list, executed with plain addressed commands and no `INITIALISE`
  window. Breaks cycles with staging hops, and moves aside gear the backup has
  never seen rather than letting it block the plan. **Hardware-verified.**
- `restore groups` / `restore groups apply` — puts group membership back.
  Deliberately a separate verb that `restore apply` never reaches, because a
  backup predating a deliberate regrouping would silently undo it. Existing
  backups already carry the data, so no format change and no re-export.
  **Host-tested.**
- `backup import begin | <hex>… | end | abort` — reads an exported backup back
  in, which is how a backup lives on the native serial CLI, where there is no
  persistent store. **Host-tested.**
- `dali_snapshot_decode()` is now transactional: entries are validated in full
  before the first byte is written, so a corrupt entry no longer replaces a good
  snapshot with a truncated one.

`backup export`'s output format changed when `backup import` arrived: it printed
one long hex line, and now prints the `backup import` script that reproduces the
snapshot. Anything that captured the old single-line form and parsed it will not
match. No tagged release ever carried the old form — `backup` and `restore` are
both new here — so this affects only installations tracking `dev`.

Control gear only. Part 103 control devices have their own group scheme the scan
does not read, and scenes are not captured at all.

### Added — the `address` verb

`address` is a checked tier over re-addressing and group membership: every
argument is written the way a target is, and every result is read back off the
bus. It stands to `config`/`config-dtr0` as `commission` stands to the
addressing specials.

- `address <aN> set <aM>` probes the destination (refusing unless demonstrably
  empty) and the source, writes atomically, then confirms the destination
  answers and the source is silent. **Hardware-verified.**
- `address <aN> add <gN>` / `remove <gN>` send the group command and read both
  membership bytes back, because a group command is unacknowledged and a driver
  that ignored it is otherwise indistinguishable from one that took it.
  **Hardware-verified.**
- `address <aN> clear` de-addresses gear, backed by a broadcast QUERY MISSING
  SHORT ADDRESS. **Host-tested.**
- `address <dN> set <dM>` / `clear` are the Part 103 counterparts. The `d`
  prefix is mandatory — `5`, `a5` and `g5` are all refused — because the two
  address spaces are independent, and a bare number would leave `address 5 clear`
  and `address d5 clear` meaning different things with nothing on the line to
  say which. `address d5 add g3` is refused rather than sent: Part 103 device
  groups exist, but nothing in this stack reads them back, and this verb was
  built not to report success on an unacknowledged frame. `address d<N> clear`
  proves less than its gear counterpart and says so — Part 103 has no
  missing-address query here, so silence is the whole of the evidence.
  **Host-tested.**

`set` requires `allow_commissioning: true`, the same gate as the `config`
spelling; `add`/`remove` are ungated. A verified move calls the new
`short_address_moved` hook, so the integration moves its group-membership
bookkeeping with the gear and a re-address costs no rescan. An entity configured
in YAML against the old address still cannot follow, and is logged rather than
guessed at.

### Added — control-device commissioning

- `commission devices` — the Part 103 walk. It brackets its run with broadcast
  START/STOP QUIESCENT MODE. The bracket was refused when the module was
  written, on the argument that quiescence would silence the devices the walk is
  searching for. **The bus settled it**: `discover` under `quiescent on`
  enumerates control devices and their instances normally, so quiescence stops a
  device transmitting on its own initiative and does not gate replies to a query
  it was addressed with. With replies unaffected the trade runs the other way —
  a device walk asks roughly 25 COMPARE questions per device found, and one
  event landing in one COMPARE window sends the 24-bit binary search down a
  branch no device is on. **Host-tested**, no bus result.
- New module `dali_commissioning_audit.{c,h}` — the post-scan diff, lifted out
  of `dali_shell.c` so it is host-testable at all.
- Equal random addresses are detected at VERIFY, de-addressed, and left for a
  second run to place. **Host-tested**; the path has never run on a bus, because
  the units commissioned so far drew distinct randoms.

### Added — diagnostics

- **`rx_ignored_outside_reply` split into seven named buckets** —
  `rx_reply_early`, `rx_reply_late`, `rx_reply_superseded`,
  `rx_event_unroutable`, `rx_event_no_subscriber`, `rx_undecodable_ignored` and
  `rx_ignored_unclassified`. One number had been answering four unrelated
  questions, and three separate investigations read it as three different
  faults. Only the first two say anything about bus timing, and they point in
  opposite directions. The aggregate is kept, so nothing that already reads it
  breaks. Nothing about frame attribution or acceptance changed.
- `devinfo` — Part 103 device identification.
- `dali_discovery_scan_ex()` takes options and fills a result;
  `dali_discovery_scan()` is unchanged and calls it with none, so every existing
  call site keeps its behaviour exactly.

### Changed — ESPHome

- **The GPIO16/17 ban is lifted.** `tx_pin: 16` was rejected outright; the pins
  are ordinary on WROOM and the S3 puts PSRAM elsewhere, so the schema no longer
  refuses them. They remain unusable on **WROVER-E**, where they are wired to
  the PSRAM die — that is now a documented wiring caveat and your
  responsibility, not a build error.
- The pin schema validates against the target's real capabilities, so an
  input-only pin (GPIO34-39 on the classic ESP32) named as `tx_pin` is rejected
  where it previously was not. Full pin schemas (with `mode:` or `inverted:`)
  are still refused — these options take a bare pin number.
- Builds against newer ESPHome, which no longer compiles every IDF driver
  component by default: the component now requests `esp_driver_gptimer`
  explicitly, falling back cleanly on older ESPHome.

### Fixed

- `restore` treated a contested address as free, and could plan a move into an
  address two units were already answering on.
- `DALI_RESTORE_MAX_MOVES` was 132 against a true worst case of 188. It failed
  closed — a truncated plan sets `incomplete` and is refused — but the
  documented invariant that a plan is never truncated did not hold.
- A query meeting `MALFORMED` or `OVERFLOW` inside its reply window re-sends
  once if it holds a retry budget, instead of failing on the first blip.
  Retry-safe commands only, so nothing repeats that could not already repeat on
  a timeout — but a noisy bus will show more `tx_retries` and fewer aborted
  sequences than before.
- `since_tx_us` underflow.
- The ESPHome component resolves its vendored C sources from a single known path
  rather than guessing between candidates, so a packaging layout change fails
  loudly instead of silently shipping a partial protocol stack.

### Verification

31 host suites, all passing. CI builds the ESPHome component, the native ESP-IDF
firmware, and — on every `v*` tag — a clean-room consumer project that fetches
the tag over HTTPS with no checkout around it.

**Implemented does not mean verified on hardware.** A real bus cleared gear
commissioning, the backup/restore core, the `address` gear arms, and the
contested classification, including a genuine physical two-unit collision. Not
yet on any bus: `commission devices`, `backup import`/`export`, `restore
groups`, equal-random-address recovery, DT6/DT8, memory writes, and input-device
configuration. [dali_capability_matrix.md](dali_capability_matrix.md) carries
the per-capability breakdown. This is not a conformance claim, and the project
is not DALI Alliance certified.
