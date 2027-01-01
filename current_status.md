# DALI-ESP Current Status

What `dev` does, described as expected behaviour. This is an annex to
`AGENTS.md`, which holds the architecture, the layer rules, the ISR and timing
constraints, the documentation rules, and the build, test and CI notes.

**Nothing here is a verification claim.** Other files hold that:

| File | What it holds |
|---|---|
| `todo.md` | Every expectation below that a real bus has not yet confirmed, each with the procedure that would confirm it; also the development backlog |
| `dali_capability_matrix.md` | Per capability, whether it has run on a bus |
| `project_log.md` | The dated evidence |
| `CHANGELOG.md` | Per-release changes, including what is unreleased on `dev` |
| `dali_commands.md` | Verb and argument detail |
| `dali_protocol.md` | Frames and opcodes |

## Release State

| | |
|---|---|
| Latest tag | `v3.2.1`. `main` is the tag |
| Next release | Not planned. What `dev` changes after the tag collects in `CHANGELOG.md` under *Unreleased* |
| `dev` vs `main` | `dev` carries everything since the tag |

Two defects in `v2.0.0`, fixed in `v3.0.0`, matter to anyone still running it:

- **Both Part 103 addressing encodings are wrong.**
  - `address d<N> set d<M>` sends the device to 2M+1, and a device-space
    `restore apply` does the same.
  - `commission devices` finds no unaddressed device.
  - Do not use them on `v2.0.0`. Gear addressing is unaffected.
- **The TCP shell runs whatever a browser POSTs to its port.** That includes
  commissioning where `allow_commissioning: true`, which `dali-starter.yaml`
  sets. On `v2.0.0`, keep it off wherever a browser is used on that network.

`CHANGELOG.md`, *v3.0.0*, lists the rest under *Fixed*.

**`v3.2.0` does not compile on ESPHome 2026.12,** which builds on ESP-IDF
6.1.1. An installation whose config names `ref: v3.2.0` fails its next build
once Home Assistant's ESPHome builder is on 2026.12; `v3.2.1` fixes it.
`CHANGELOG.md`, *v3.2.1*, *Fixed*, has the cause.

`dali-starter.yaml` and the README example follow `main`, which moves only
when a release is tagged. An installation built from them gets released code,
and picks up each release at its next build. Pointing an installation at
`dev` is a deliberate move: compile and test that build first.

**What is deployed is not recorded here.** The site configurations live in
Home Assistant. Nothing in this repository is evidence of what a device runs,
or of which ref it was built from.

The project is not DALI Alliance certified, and nothing here claims
conformance.

## Where The Aims Stand

| Aim | State |
|---|---|
| CLI completeness | Every shared capability has a typed verb. That includes memory, DT6, DT8, input-device query and configuration, vendor helpers and control-device memory. It also covers gear and control-device commissioning and re-addressing, backup and restore of addresses, groups and instance settings, CONTINUOUS UP/DOWN, arc power MASK, and send-twice `raw2`. Which of these has met a bus is the matrix's job |
| ESP32 / ESPHome controller | Runs two installations: brightness control, coupler observation, sensor polling, diagnostics and discovery. It is not yet a general, fully state-correct controller; see *Known Limitations* |
| Protocol separation | The C stack in `components/dali` has no ESPHome dependency. Every frame the ESPHome layer sends is built by a shared builder. Only the wiring is ESPHome-bound, and host tests cannot reach it: console dispatch, the refresh pump, and the entity registries |
| Standards | Selected workflows behave as the standard requires on real buses. That is not conformance. Some tests repeat implementation constants rather than independent vectors derived from the standard |

Protocol and state correctness come before broad new device support.

## Hardware

- **Board:** ESP32-DevKitC-VE (ESP32-WROVER-E) with a MikroE DALI 2 Click. TX
  is on GPIO18 and RX on GPIO19.
- **GPIO16/17:** the WROVER-E's PSRAM uses them. The pin schema does not
  reject them, because they are ordinary pins on WROOM and other variants.
- **Installations:** two run the ESPHome controller, called 1k and 2k
  throughout. Their bus layouts are at the top of `todo.md`.
- **Couplers:** existing DALI-1 push-button couplers in direct-control mode
  drive the lamps themselves. The controller follows their frames to keep
  Home Assistant in step. It cannot stop or change what such a coupler does,
  and a frame does not say which coupler sent it.

## What The Code Does

### Bus layer

- **PHY.**
  - A 104 µs GPTIMER tick clocks TX.
  - RX is buffer-first: the edge ISR writes a fixed ring buffer, and a
    task-context decoder turns it into frames.
  - Allocation is static throughout. `dali_phy_init()` checks every
    acquisition and releases what earlier steps took before it returns an
    error.
  - Core affinity is not hardcoded.
  - 16- and 24-bit frames are both first-class.
- **Frame end.** The TX ISR stamps the end of the forward frame's last data
  bit. `dali_phy_tx()` reports success only once the ISR reaches
  `DALI_PHY_TX_DONE`, and returns `DALI_ERR_TIMING` when a frame does not
  complete in time.
- **Reply attribution** runs from that stamp, with two opening edges:

  | Observation | Accepted from | Constant |
  |---|---|---|
  | Decoded backward frame | 3.664 ms | `DALI_REPLY_WINDOW_OPEN_DECODED_US`, derived from `DALI_SETTLE_MS` |
  | Undecodable activity | 5.5 ms, the standard's minimum | `DALI_REPLY_WINDOW_OPEN_US` |

  The window closes at 28.664 ms. The asymmetry is the safety: undecodable
  activity must not read as a reply, because COMPARE maps it to YES and would
  invent gear that is not there.
- **Undecodable activity.** Frame-like activity inside the window is
  `DALI_ERR_RX_ACTIVITY`. COMPARE alone reads it as YES; every other query
  keeps it as an error.
- **Sequences.** Scheduler sequences run contiguously and report a
  `DaliSequenceResult`: the overall error, the failing step, the steps
  attempted, and one backward frame per reply-bearing step. Every multi-frame
  workflow is built on them:
  - memory reads, and the control-device memory write
  - discovery's ENABLE DEVICE TYPE pairs, and the group query
  - commissioning's search/COMPARE probe and its PROGRAM/VERIFY pair
  - DT6/DT8 command grouping
  - Part 103 DTR loads

  Only genuine single-frame queries use `transact` directly.
- **Retries.**
  - A retry-safe command is re-sent once on a timeout, after
    `DALI_REPLY_TIMEOUT_BACKOFF_US`.
  - It is also re-sent on a MALFORMED or OVERFLOW observation inside its reply
    window.
  - Nothing that could not already repeat is repeated.
- **Spacing.** Our next forward frame waits, whichever ends last:

  | After | Gap | From the frame's last edge |
  |---|---|---|
  | Our own frame | 22 Te, from TX complete | n/a |
  | A reply to our own query, decoded or claimed as activity | 22 Te from its end | 9.6 ms |
  | Anything else: an event, another master's command, a reply to someone else, unclaimed activity | 13.5 ms from its stop condition, DALI-2 priority 1 as TI implements it | 15.1 ms |

  - A received frame only ever extends the hold.
  - A frame the RX decoder has not finished is the PHY's to catch.
    `dali_phy_tx()` sends nothing and returns `DALI_ERR_BUS_ACTIVE` while
    undecoded edges are younger than 15.1 ms. The scheduler keeps the step,
    spends no retry, and spaces it once the decoder reports the frame. `stats`
    counts each declined pass as `TX deferred (RX)`, so a frame held through a
    whole event can add several.
  - 9.6 ms after a reply is shorter than any DALI-2 device's wait, so a run of
    queries back to back holds other senders off until it ends.
  - **A walk yields.** While `dali_discovery_scan_ex()` walks, each transaction or
    sequence first waits until the bus has been quiet for 23.5 ms, longer than the
    lowest DALI-2 priority may take, so a coupler or a sensor goes first. On a bus
    that is never quiet it waits 100 ms at most. The steps of a sequence, the halves
    of a send-twice pair and retries keep the spacing above. `commission`'s own
    search does not yield.
  - This is spacing, not arbitration: no priority, no randomisation, no
    collision detection.
- **The idle check before each frame** reads the RX ISR's stamp of the last
  edge from another master. High now and no edge for two bit periods
  transmits at once. Low for longer than any frame allows reports a stuck bus
  at once. Only a recent edge, a bus low since before boot, or a stamp too old
  to compare (35 quiet minutes) falls back to polling, up to 33 ms. The DALI
  task shares core 1 with ESPHome's loop, so that poll used to cost the loop
  1.67 ms per frame.
- **A send-twice pair split by another master's frame is sent again.** The
  halves must reach a receiver as consecutive frames. A decoded forward frame,
  or undecodable activity, between our halves has the scheduler send the whole
  pair once more, counted in `TX retries`. A second split ends the step with
  `intervened`. A backward frame between them is not counted, and neither is
  a frame that ended before the pair began.
- **Events.** Unsolicited event frames reach their subscribers in every
  scheduler state. An event that lands inside a reply window aborts that
  transaction with `DALI_ERR_INTERVENED`.
- **Waiting.** A blocking caller that stops waiting gets
  `DALI_ERR_WAIT_EXPIRED`, never the `DALI_ERR_TIMEOUT` that means silence. The
  wait is sized from the transport's retry budget.
- **Admission is observable.** `dali_sched_queue_stats()` reports depth,
  capacity, high-water and admitted count. Rejections are split into
  queue-full and reset-barrier. A rejection is dropped work; the scheduler
  never retries a refused submission.
- **Transport.** `dali_transport` is the single bus abstraction the higher
  modules share. Only its whole-sequence entry point is atomic, and that entry
  point is optional, so a caller that needs atomicity asks
  `dali_transport_supports_atomic_sequence()`.

### Protocol and device support

- **Part 102 control gear:**
  - DAPC and arc power MASK
  - every level command, CONTINUOUS UP/DOWN and GO TO SCENE included
  - 34 named queries
  - 19 configuration commands, with each DTR0-consuming one sent as a single
    sequence
  - 18 special commands
  - send-twice
- **DT6 (IEC 62386-207):** 5 configuration commands and 19 queries. Each goes
  out with its ENABLE DEVICE TYPE 6, and its DTR0 load if it has one, as one
  sequence.
- **DT8 (IEC 62386-209):** temporary set, step, activate, store and query
  commands, and the four-step 16-bit colour read. It is reachable from the
  shell only.
- **DT1 and the other device types are not implemented.**
- **Part 103 instance commands** take the whole instance byte:

  | Byte | Selects |
  |---|---|
  | `0`–`31` | one instance by number |
  | `0x80\|G` | instance group G |
  | `0xC0\|T` | every instance of type T |
  | `0xFF` | every instance |

- **Input-device configuration.** Builders for the Part 103 generic instance
  configuration and for Parts 301 (type 1), 303 (type 3) and 304 (type 4) have
  an independently audited opcode surface.
- **Event decoding.** Part 103 events decode into canonical source fields for
  all five normal schemes. Command and reserved frames are rejected, and all
  ten event-information bits are kept.
- **Event source matching.** `dali_event_source` answers one question: could
  this event have come from the instance at (address, instance)?
  - Device/Instance events match exactly.
  - Other schemes match on the fields they carry, narrowed by a profile read
    from the instance: its type, scheme and three instance groups.
  - An unknown fact never excludes a match, and the profile's scheme is never
    used to exclude one.
- **Memory.**
  - The Part 102 helper reads a gear's Bank 0 identity block.
  - The Part 103 form reads a control device's own Bank 0 over 24-bit framing.
  - Block reads go out as one sequence.
  - `devmem write` sends its unlock and write as one queue entry.
- **Quiescent mode.** Part 103 START/STOP QUIESCENT MODE can be sent per device
  or by broadcast.
- **Vendor helpers.** Lunatone sensor scaling queries, and the Steinel HF 360 II
  instance profile and value conversions.
- **The two address spaces are independent.** A unit that is both gear and a
  control device answers each from a separate Bank 0. On 2k the two spaces of
  one unit report different GTINs, so nothing may infer that gear address N
  and device address N are the same unit.

### Discovery

- **The walk.** `scan` and `discover` walk both address spaces.
  - Each present gear has its groups, device type, version, actual level and
    level profile read, along with QUERY NUMBER OF INSTANCES.
  - Each control device has its instances enumerated: type, resolution,
    status, event scheme, event priority and three instance groups. An
    enumeration that fails is printed as such, with the error, and the device
    line keeps the instance count it gave.
  - Bank 0 identity is read in each space independently.
  - A status or instance-count probe that fails for a reason that says
    nothing about the address, another master's frame in the reply window or
    an RX ring overflow, is asked once more. A second such failure at the same
    address ends the walk.
- **Contested addresses.** Two kinds of address are contested:

  | How it shows | What happens to it |
  |---|---|
  | The status reply is undecodable activity | Reserved, not listed, and held out of every free pool |
  | The Bank 0 identity read collides twice running: units of one product that answer every status probe in step | Listed, but marked and named |

  `dali_discovery_gear_address_contested()` is the one test, and the planner,
  the snapshot, the commissioning audit and `backup save` all use it.
- **Quiescence.** Every operator-driven walk brackets itself with broadcast
  START/STOP QUIESCENT MODE, and releases on every exit path:
  - `scan` and `discover`
  - both commissioning pre-scans and the post-scan
  - `backup save`
  - the `restore` scans

  Two walks deliberately do not take the bracket. `find switches` exists to
  hear events. The integration's periodic scan runs unattended, and silencing
  occupancy for minutes is a trade nobody is present to accept. A release
  that fails prints a line naming `quiescent off all` as the fix.
- **The event note.** A walk names the events that arrived during it as
  expected traffic on a bus with sensors, not as a timing fault.
- **Duration.** Walk length depends on what is on the bus: on 1k an empty
  address costs about 0.22 s and a gear 2.8 s. 1k, with 16 gear, takes about
  55.5 s. 2k, with 5 gear and one 4-instance control device, took about 28.5 s
  before a walk yielded the bus, which adds up to 14 ms to each request that
  follows a reply.

### Commissioning

- **`commission unaddressed [first] [max]`** runs the Part 102 walk:
  1. a pre-scan for occupied and contested addresses
  2. INITIALISE for unaddressed gear, then RANDOMISE
  3. a binary search by COMPARE
  4. PROGRAM SHORT ADDRESS, VERIFY and WITHDRAW for each unit found

  It assigns the lowest free addresses, and never touches addressed gear.
- **Brackets.** The walk is bracketed by broadcast START/STOP QUIESCENT MODE
  and by Part 103 TERMINATE, sent before INITIALISE, again right after it, and
  in the unwind. Quiescence stops control devices transmitting into a COMPARE
  window. TERMINATE stops one answering COMPARE from its own addressing state.
- **Equal random addresses** are detected at VERIFY. The pair is de-addressed
  with PROGRAM SHORT ADDRESS `0xFF`, dropped from the search, and left for a
  second run to place.
- **Cleanup.** Every exit after the opening sequence converges on one Part 102
  TERMINATE. It goes through a cleanup transport that ignores a disconnected
  front end, so closing the terminal does not cancel the safety unwind.
- **The post-scan audit** runs on every exit that could have written an
  address. It sorts the run's addresses into confirmed, contested and silent.
  It also names two classes the run did not claim:
  - an address occupied now that was free before and was never recorded
  - an address newly contested that the run never assigned
- **`commission devices`** is the same walk in the Part 103 space:
  - INITIALISE `0x7F` selects unaddressed devices.
  - It is bracketed by quiescence and a Part 102 TERMINATE.
  - Its post-scan names addresses as `d<N>`.
- **Policy.** Both walks need `DALI_SHELL_ALLOW_COMMISSION`. Over TCP that means
  `allow_commissioning: true`.

### Addressing, backup and restore

- **`address`** is the checked tier over re-addressing.
  - `<aN>` reaches gear. `<dN>` reaches control devices, and the `d` is
    mandatory.
  - `set` and `clear` exist in both spaces. `add` and `remove` exist for gear
    only, because nothing reads Part 103 device groups back.
  - Every arm proves its result by reading it back.
  - `set` and `clear` need the commissioning policy. `add` and `remove` are
    ungated.
- **The checked write.** Every `address` arm and every `restore apply` move
  writes through `dali_restore_write_short_address()`:
  1. It loads DTR0 and reads it back with QUERY CONTENT DTR0: gear `0x98`,
     device `0x36`.
  2. It sends the SET SHORT ADDRESS pair only once the unit holds the value.
  3. A wrong, silent or unreadable read-back gets one more load. If that fails
     too, nothing more is sent.

  Three cases report specially:
  - Clearing a contested address sends the pair unchecked when the read-back
    collides, and says so.
  - When the destination is silent afterwards, the source is probed too, so a
    unit that stayed is told apart from one that answers nowhere.
  - A transport error says whether SET SHORT ADDRESS had already gone out.
- **`backup save`** records which physical unit holds which short address in
  both spaces, keyed by the unit's Bank 0 identification number. It also
  records:
  - each gear's group mask
  - each control device's instance settings: type, enabled, event scheme,
    priority, filter and three instance groups, up to 64 instances

  It leaves contested addresses out and says so, flags entries it cannot
  anchor, and warns when a broadcast QUERY MISSING SHORT ADDRESS shows
  unaddressed gear.
- **The format is version 2.** A full blob is 3,208 bytes, and a version-1
  blob is refused. `dali_snapshot_decode()` validates a blob in full before it
  writes anything.
  - On ESPHome the backup persists to NVS as a 3,216-byte record, written by
    the main loop.
  - The native build has no store. `backup export` prints the `backup import`
    script that reproduces the backup.
- **`restore plan` and `restore apply`** turn a backup plus a live bus into an
  ordered list of plain addressed moves. There is no INITIALISE window, so a
  restore is interruptible at any point and converges on re-run.
  - Cycles are broken by staging through a spare address.
  - A unit the backup never saw is moved aside.
  - A spare for staging or moving aside is free on the bus, wanted by no
    move, and if at all possible not an address the backup recorded. Such an
    address belongs to a unit missing now, which would come back onto it if
    it was only unpowered. One is borrowed only when nothing else is free.
  - Contested addresses are reserved, and reported as `contested` or `target
    contested`.
  - `apply` confirms each move before sending the next: the destination
    answers, the source is silent, and the identification number there is the
    unit's. It stops at the first move that fails.
  - Confirmed gear moves carry the integration's group map with them.
- **`restore groups [apply]`** is a separate planner, and `restore apply` never
  reaches it.
  - It diffs each gear's recorded group mask against the bus, matched by
    identification number, and writes the ADD/REMOVE bits wherever the gear
    answers now.
  - It skips gear whose groups the backup never read, or that will not read
    back.
  - It reads every gear back afterwards, and flags `MISMATCH`.
- **`restore instances [apply]`** finds each control device by identification
  number. It writes each recorded instance field that differs, ENABLE or
  DISABLE last, and reads it back.
  - It records "disabled" only when QUERY INSTANCE STATUS agrees with a silent
    QUERY INSTANCE ENABLED.
  - Type-specific settings, such as Part 303 timers, are not recorded.
- **Scenes are not captured.**

### Diagnostic shell

- **One implementation, three bindings.**
  - `components/dali/dali_shell.c` is the shell: one session owning every
    verb, the blocking transport, and the caches a workflow builds up.
  - `components/dali/dali_cli.c` is its portable core: tokenizing, the verb
    tables, argument validation and reply formatting. It has no ESP-IDF,
    FreeRTOS or bus dependency.
  - The bindings are `main/dali_diag.c` (UART0),
    `esphome/components/dali/dali_shell_tcp.cpp` (TCP) and
    `esphome/components/dali/dali_shell_web.cpp` (a browser, through
    `shell: web:`). The last two share one task and one session.
  - `components/dali/dali_rules.c` is the dispatch rules as an operator writes
    them: the text, the check, the order, and the stored blob. The integration
    runs them and owns the flash, through three hooks.
  - A binding moves bytes and owns a session's lifetime. A surface that must
    refuse a verb declares a `DALI_SHELL_ALLOW_*` policy.
- **Dispatch is one table.** `dali_cli_resolve()` checks the argument count
  before any handler runs, so trailing tokens are refused. `help`, `list` and
  `schema` are generated from the same tables.
- **`raw` and `raw2`** send one arbitrary 16- or 24-bit frame, once or as a
  send-twice pair. A frame that is itself a commissioning command needs the
  commissioning policy, as the named verbs do. `dali_cli_raw_frame_is_commissioning()`
  decides which frames those are; the control-device memory writes are among
  them.
- **`devmem write`** needs the commissioning policy on a shell session, as the
  Part 102 memory writes do. The console still sends it.
- **Bus claim.** A multi-frame workflow claims the bus through
  `try_claim_bus()`. That raises the scan gate, then waits up to 5 s for queued
  work to drain. A claim that cannot drain is refused.
- **A scan from Home Assistant holds the bus against the shell.** On the TCP
  and web bindings, a frame the session sends without a claim of its own is
  refused with `busy` while that gate is raised. Both blocking primitives ask,
  so this covers every verb, single-frame or not. A verb's own claim never
  refuses it. The native build has nothing else that walks the bus.
- **The TCP binding:**

  | Behaviour | How |
  |---|---|
  | One session at a time | A second client waits in the listen backlog until the first ends. While any session is open, TCP or web, the TCP listener is not watched. The backlog holds two, and a waiting client that closes politely keeps its place until the session ends, so after two such a further connect times out unanswered. `tools/dali-shell`'s probes close that way |
  | Browser requests are refused | A connection that opens with an HTTP request line is closed before any of its lines is dispatched. The device logs the sender's address at WARN. `dali_cli_peer_sniff()` decides, within the first line |
  | A client that stops reading is dropped | A send that makes no progress for 10 s (`SO_SNDTIMEO`) marks the peer lost, which ends a running workflow at its next step. A send that moved part of its bytes before timing out is retried, so a client that stops reading is dropped 10–20 s later. The log then reads `Shell session closed: the client stopped reading` |
  | The close log names the reason | `Shell session closed:` then `the client closed it`, `the client stopped reading`, `the client reset the connection`, `a send failed` or `a receive failed` with the errno, `idle timeout`, `it opened with an HTTP request`, or `WebSocket protocol error` |
  | A vanished client is reclaimed | TCP keepalive (30 s idle, then 3 probes 5 s apart) frees it in about 45 s |
  | An unused terminal is closed | after `idle_timeout` |
  | Sockets are counted | The listener and its one client are registered with ESPHome's socket count, adding two lwIP sockets |
  | Output goes out when the shell waits | Writes gather in a 512 B buffer, sent before each bus wait, before the bus claim that starts a walk, after the prompt, or when full; never merely at a line end. Under `TCP_NODELAY`, ESP-IDF's lwIP holds a full-MSS buffer per unacknowledged segment, however short, so a verb that prints a hundred lines at once goes out in a few full segments |
  | Trace arrives during a verb | `trace on` lines raised on the DALI task wait in a 16-line ring. It is emptied between verbs, and before each bus wait while the output stands at a line start, so a verb's own traffic interleaves with its output, one wait behind. Lines that overflow the ring are reported as `[trace] N line(s) dropped`. Lines pumped after the prompt follow it: over TCP on the prompt's own line, as `> [BUS] TX ...`, while the web binding sends the prompt in a frame of its own. These are lines raised between commands, and those of the frames that close a walk |
  | The session shares the loop's core and priority | The task runs at priority 1 on core 1 beside ESPHome's loop, so FreeRTOS time-slices the two. Bus timing stays with the DALI task (10) |

  `schema` writes its JSON in 159-byte chunks, about a hundred writes on
  every binding.
- **Structured output a client can grey out and map from.**
  - `schema` reports the session policy, and flags each `special` entry
    `commissioning: true|false` by `dali_cli_special_is_commissioning()`.
  - `export inventory` is `schema_version` 3. It lists shared addresses, which
    `devices` leaves out: `contested_gear` by
    `dali_discovery_gear_address_contested()`, `undecodable_device`, and
    `identity_collision` on a listed entry. See `dali_commands.md`.
- **The web binding,** present when `shell:` has a `web:` block. It runs on
  the TCP binding's task, from the same `select()`:

  | Behaviour | How |
  |---|---|
  | `GET /` serves the page | `web/shell.html`, with `dali_commands.md` built in, gzipped into flash at codegen: about 47 kB. Nothing on it loads from elsewhere. Five views, and the command line under all of them |
  | Terminal | A line in, the output streamed back, command history, trace lines set apart |
  | Help | Every verb from `schema`, with its arguments, summary and subcommands, and the named tables. What the session policy refuses is marked: `commission`, `reset`, and the specials `schema` flags as commissioning. **Use** puts a verb or name on the command line without running it. **Reference** opens the verb's section of `dali_commands.md` |
  | Map | From `export inventory`: a 64-cell grid for gear and one for control devices, shared addresses marked, a group matrix, and the switches seen. Selecting an address shows its record. Gear offers **Identify** and **Status**, a control device **Instances**. **Discover** runs `discover`. The map is this session's inventory, so a new session starts empty |
  | The page's own lines | `schema` and `export inventory` run as quiet lines: their output fills the views, not the terminal. They take their turn like any other line. Neither touches the bus |
  | Lights | The device's own lights from `export lights`, and the YAML's beside them, with buttons to add, change and remove, and to save, undo and restart. Each is a `light` line. On the Map, a gear and a group have **Add to Home Assistant** |
  | Restart | After `restart`, typed or pressed, the page keeps trying to connect for 90 s |
  | Rules | The dispatch rules from `export rules`, with buttons to add, change, move and remove, and to save, undo, or go back to the YAML's. Each is a `rule` line, and the device's refusal is shown as it gives it. A control device's instances on the Map have **Add a rule** |
  | `GET /ws` is the session | Each client text frame is one line, fed to the shell as typed. Output goes out as text frames, gathered as on TCP. The prompt is a frame of its own, `> `, which tells the page a command has finished. A byte above 0x7F in output is sent as `?`, so every frame is valid UTF-8 |
  | Only this device's own page connects | `Host` must be the address the connection reached, `<name>`, `<name>.local` or an `allowed_hosts` entry, on the web port. An upgrade's `Origin` must be `http://` plus that `Host`. Refusals name the sender at WARN. `dali_web_route()` decides |
  | Framing is refused | The page head forbids it (`X-Frame-Options`, `frame-ancestors`) |
  | One session, shared with TCP | A second upgrade gets the handshake, then a close frame with 1013 and the reason. A page request is still served while a session is open |
  | Unanswered connections cannot hold the task | Up to two web connections wait in slots, read without blocking. A request head must arrive within 10 s. A third connection evicts the oldest |
  | An answered connection closes cleanly | After the answer, the device shuts its side and reads until the browser closes, up to 2 s, so the close does not reset what was sent. When the browser had closed its side first, the device closes at once and does not read: lwIP can free such a connection under a socket that has been read to its end |
  | Low heap refuses | Below 16 kB of free internal 8-bit heap, the page and the upgrade get a 503 |
  | A key locks it | `shell: encryption: key:` closes the TCP port, and every session is then `Noise_NNpsk0_25519_ChaChaPoly_SHA256` inside the WebSocket, over noise-c. An upgraded connection waits in its slot, for at most 10 s, until the browser has proved the key, so one that cannot does not hold the session. A wrong key is closed with 4001. Text frames are refused with 1003, and a decrypted message must still be one line. `dali_shell_lock.cpp` is the device's end and `web/lock.js` the page's |
  | The page keeps the key | For the tab, or for the browser when **Remember** is ticked. **Lock** forgets it and disconnects |
  | A busy shell is asked again | The page retries for about 3 s before it says the shell is in use, because a reload can overtake the close of the page it replaced |
  | Same policy, same timeouts | `allow_commissioning`, `idle_timeout`, the 10 s send timeout and keepalive all apply as on TCP. Idle timeout closes with 1001 |
  | Sockets are counted | The web listener and the two slots add three lwIP sockets. A locked shell has no TCP listener, one fewer |
  | `export config` prints it | The `web:` sub-block, with `allowed_hosts`. `encryption:` as a `!secret` reference, never the key |

### ESPHome integration

- **Lights.**
  - They expose brightness only. DT8 is not mapped to colour traits.
  - Brightness maps through each gear's own MIN/MAX LEVEL window and DT6
    dimming curve. These are read at boot, on every refresh, after a scan, and
    after any command that moves them.
  - A group or broadcast entity uses the union of its known members' windows.
  - YAML `min_level`, `max_level` and `dimming_curve` override what was read.
- **Lights set up on the device.**
  - `spares: N` under a `light:` entry compiles in N lights that belong to
    nothing and are never announced. At each start, before ESPHome has looked at
    any entity, the lights stored on the device are given to them. From then on
    such a light is no different from the YAML's.
  - The shell's `light` edits a list. `light save` stores it, and `restart` puts
    it to use. `restart` refuses while lights or rules are unsaved.
  - A light with the name or target of one of the YAML's is refused, and one that
    comes to clash later is not announced, with an ERROR at boot. Names that
    differ only in case or punctuation count as the same.
  - The lights in the YAML and the spares are at most 32 together, which the YAML
    is held to.
  - Nothing is ever sent for a spare that is not in use.
- **Group lights.**
  - A group entity polls one member, picked from membership read off the bus.
    No `query_address` is needed.
  - Only a complete group discovery replaces the membership, which persists to
    flash. A failed query keeps the previous map and withholds the generated
    YAML.
  - `group forget` retires a departed member.
  - A re-address confirmed by `address` or `restore apply` moves the member.
  - A clear retires the integration's entry. The gear keeps its groups and
    still follows group and broadcast commands.
- **Writes.**
  - A new command is always sent, whatever state the light is believed to be in. Only
    the same command written again is suppressed, which ESPHome does on every loop of
    a transition, and only once a scheduler completion has confirmed it, never on an
    enqueue. ESPHome's remote-values listener tells the two apart.
  - A rejected enqueue keeps the target and retries. A failed transmission
    invalidates the cache and re-arms one bounded retry.
  - One command per light is in flight at a time. "Confirmed" means
    transmitted, not acknowledged by the device.
  - ESPHome's restore write is told apart by being the first `write_state()`
    after `setup()`. A bus reading pushed back is told apart by matching the
    exact `(is_on, level)` pair sent, under the profile it was mapped with, so
    a profile refresh that lands first does not turn it into a command. There
    is no startup time window.
  - A profile refresh keeps the light's cache unless the curve, MIN or MAX
    came back different.
- **Cross-task state.** Light state and sensor values cross from the DALI task
  in one packed mailbox each. Pending observations coalesce to the latest.
- **Sensors.**
  - Polling is authoritative, and each reading is one sequence. Its first
    query, QUERY INPUT VALUE, which latches a fresh reading, is retried once;
    the latch reads after it are not, because each moves to the next byte.
  - An event that could be the sensor's own requests an immediate poll.
    Device/Instance events match exactly; other schemes match by inference
    through `dali_event_source`, logged as `event poll requested (inferred)`.
  - The source profile is read after boot, after a scan, after a shell
    workflow, and after an `iconfig` to the sensor's device. It is read again,
    at most every five minutes, when an event arrives in a scheme it did not
    expect.
  - A sensor whose instance is off scheme 2 is logged once. That is a WARN
    when it polls on events or a dispatch rule keys on its device.
  - Event information is never published as a sensor value.
- **Following other masters.** Every 16-bit level command another master sends
  is applied to the lights it names, with no rule: off, a level, a dim step,
  RECALL MAX or MIN, a scene. Nothing is transmitted for it.
  - A light follows its own target, a broadcast, and, for a light on one address,
    the groups in its `member_groups`.
  - Off and a direct level are taken from the frame. For the rest, the levels
    are read back, as below.
  - It runs after the rules, so a `toggle` on the coupler's own target decides
    from the state before the press.
  - It goes on during a scan. The read-back waits for the scan to end.
- **Reading back what moved.** After a level command whose result is not known,
  followed, sent by a rule or typed into the console, the lights it can have
  reached are read 0.6 s after the last such command.
  - Those are the lights that may share a gear with its target: the same target,
    a broadcast on either side, an address in the group, or a group with a member
    in common.
  - The group map decides. Where a group has not been verified by a complete scan,
    its lights are read too. A light's `member_groups` counts as well.
  - Commands to different targets inside that time share one pass.
- **Headless dispatch.** Rules act on observed frames: legacy 16-bit
  coupler commands, and Part 103 events keyed by short address, instance,
  instance group, device group or instance type. An `observe` rule applies a
  coupler's command to a target other than the one it names.
  - The rules are the YAML's `headless_dispatch:` until a set is saved on the
    device with `rule save`. That set then runs in the YAML's place, whole, and
    a WARN at boot says so when the YAML has rules too. A stored set that does
    not decode is an ERROR, and the YAML's run.
  - `rule` edits run from the next event. The DALI task takes the new set between
    two events, so none meets half of one. They last until a restart unless
    saved, and `rule save` answers once the flash has them.
  - Every other rule transmits, and acts on transmission. Its toggle state
    changes, and the light entities hear of it, only once the scheduler
    reports the frame sent. A frame that fails or is cancelled changes
    nothing, and is logged at WARN as `not sent`.
  - A toggle decides from the state the bus has confirmed, with the presses
    still queued for that target applied on top. A second press before the
    first one's frame goes out still toggles back.
- **The scan gate.** Every component-owned producer observes it:
  - Refresh and due sensor polls stay pending.
  - Identify pauses.
  - Console and diagnostic actions are refused.
  - The TCP and web shell's frames are refused, unless the shell raised the
    gate itself.
  - Home Assistant light writes keep their target and retry.

  The local-only `queue` verb is the exception. Headless events are drained so
  their queue cannot overflow, but rules do not run during a scan, and their
  actions are not replayed.
- **`bus_fault`** separates current availability from history. A frame that
  clocks out in full turns `Bus stuck (N total)` back into `OK (N past
  faults)`.
- **The console** (`text:` platform) runs the shell's verb set, minus anything
  that needs a terminal or a blocking transport: no `backup`, `restore`,
  `commission`, `address` or `dt8`. It also refuses the commissioning
  spellings of `special`, `config`, `raw` and `raw2`.
  - `OK` means queued.
  - An asynchronous command publishes `pending`, then its result.
  - Replies are decoded by the same function the shell prints through.
  - A level a console verb sets reaches the light entity on the next refresh;
    `dt6 select-curve` starts that refresh itself.
- **The Identify button** blinks the target address for 10 s, then restores
  its level. The log reads `back to level N`, `switched off again`, or `left
  at min` when the level could not be read.
- **Pins.**
  - The GPIO schema is board-aware and refuses TX equal to RX.
  - It declares the modes `dali_phy_init()` requests, so an input-only pin
    named as TX is refused.
  - No pin number is hardcoded.
  - A failure to create the DALI task fails the component.
- **sdkconfig.** The component sets `CONFIG_GPTIMER_ISR_CACHE_SAFE`,
  `CONFIG_GPIO_CTRL_FUNC_IN_IRAM` and `CONFIG_MCPWM_ISR_CACHE_SAFE`, as the native
  `sdkconfig.defaults` does, so the TX bit clock and the RX edge interrupt keep
  running through flash writes.
- **RX edges** come from an MCPWM capture channel, group 0, both edges.
  - The time of an edge is the capture unit's, so an interrupt that runs late does
    no harm. Its counter is matched to `esp_timer` by the smallest difference seen
    between the two.
  - The level after an edge is read from the pin in the interrupt. The capture unit's
    own direction is not reliable.
  - A chip without MCPWM uses the shared GPIO interrupt instead, and so does one whose
    capture timer is taken. The config dump says which: `Receives during flash writes:
    yes` or `no`.
- **Our own echo** is ignored until the TX interrupt has ended the frame, and for 2 ms
  after that. Neither waits for the DALI task, which a flash write can hold for 24 ms.
  The 2 ms end by the clock, whether or not anything is heard after them.

## Known Limitations

Facts about the code as it stands. Each has its fix, decision or measurement in
`todo.md` under the heading named.

**Bus timing and arbitration**

- **No collision arbitration.** The controller has no proven collision
  detection or arbitration strategy. Our frames are spaced from received ones,
  but always at the shortest DALI-2 gap: no priority of our own, no
  randomisation within the range, no backoff. Direct-control couplers transmit
  too, so simultaneous traffic remains a risk. *Priority, collisions and the
  send-twice pair*.
- **A frame sent during a flash write can go out misshapen.** The interrupt that times
  each half-bit can run 0.25 ms late then. A lamp mostly ignores such a frame. A query
  is asked again; a command is not. *Sending while the flash is written*.
- **An ESP32-S2, C3 or C2 can lose a frame that arrives during a flash write**
  (light state, the group map, a backup). *RX on a chip without MCPWM*.

**Scheduling and scans**

- **A scan holds the bus by a gate, not a reservation.** The shell and every
  component producer check the gate before they queue, so a frame queued in
  the moment before a scan raises it still goes out, before the scan's first
  query. *Reserve the scheduler for a scan*.
- **Two clients still act on admission:** the console's `OK` means queued, and
  the refresh pump moves to the next light once its level query is queued, so
  a read that then fails waits for the next pass. Neither publishes a state it
  has not read. *The console and the refresh cursor act on admission*.
- **Two failures in a row at one address end a scan.** One intervening frame
  or RX overflow costs one more query; a second at the same address stops the
  walk, because nothing records an address as unreadable. Any other error but
  TIMEOUT, MALFORMED or RX_ACTIVITY stops it at once. *Record an address a
  walk cannot read*.

**Shared addresses**

- **Some shared addresses stay invisible.** Two units that answer alike are
  found only through a colliding identity read. Gear with an empty Bank 0, or a
  collision that reads as silence or as a malformed reply, stays listed as one
  unit.
- **A shared control-device address can read as silence.** Then `address d<N>
  clear` answers `does not answer`. The by-hand clear is device DTR0 `0xFF`
  (`raw C130FF len=24`), then `raw2 <addr>FE14 len=24`. *Clearing a shared
  device address*.

**Backup and restore**

- **Part 103 device groups are decode-only.** Discovery does not read them, the
  backup does not record them, and `address <dN> add` is refused. A replaced
  control device gets its address back, but not its device groups. *Part 103
  device groups*.
- **Backups do not hold scenes or type-specific instance settings,** such as
  Part 303 hold and report timers.
- **The Bank 0 identity read assumes the 2014 layout.** It reads
  `0x03`–`0x14` on every unit. Gear built to IEC 62386-102:2009 ends Bank 0 at
  `0x0E`. If it stays silent past that, it gets no identity, and no backup
  anchor. *Bank 0 identity on 2009-edition gear*.

**Writes and read-back**

- **No memory or configuration write reads itself back.** `iconfig`, `devmem
  write` and `config` report transmitted, not applied. Read the value back.
- **Quiescent state cannot be read back.** QUERY QUIESCENT MODE is not
  implemented. A device left quiescent with `quiescent on` stays silent until
  `quiescent off`, or until its own timeout: 15 minutes in TI's firmware, and
  unknown for the Steinel. That looks the same as a dead sensor.

**Home Assistant**

- **A light holds its last state when a wall switch's command is missed,** until
  something reads it: a command that reaches it and leaves its level unknown, a scan,
  **Refresh State**, or `poll_interval`, which is 0 unless set. *Whether lights are
  polled by default*.
- **An input sensor holds its last value** when its device stops answering.
  Nothing marks it stale. *What an input sensor shows when its device stops
  answering*.
- **No addressing fault reaches Home Assistant.** `bus_fault` reports PHY
  liveness only, and contested addresses appear only in logs. A group light
  entity is not told when its membership changes. *Addressing faults and
  membership changes reach Home Assistant*.
- **Entity limits drop silently.** The 33rd light, 17th sensor and 33rd
  dispatch rule are dropped with a boot-time log line. *Entity limits fail
  silently*.
- **Light entities are brightness-only,** and DT8 is reachable from the shell
  alone.
- **Brightness maps linearly onto light output,** and bypasses ESPHome's
  `gamma_correct`. *The brightness mapping*.

**ESPHome internals**

- **On an ESP32-S2, C3 or C2 the DALI PHY can disable ESPHome pin interrupts that
  attach after it.** The workaround is `use_interrupt: false` on a `gpio` binary
  sensor. *RX on a chip without MCPWM*.

**Web shell**

- **Nothing on the web port is answered while a verb runs.** The shell holds
  its task for the whole verb, so a page load or a second browser waits until
  it ends: tens of seconds for a `discover`. *A browser GUI for the shell*,
  *Transport*.
- **A running verb cannot be stopped,** from the page or over TCP. A dropped
  connection is noticed at the verb's next write. A WebSocket close frame is
  not read until the verb ends, so a browser that closes a tab politely and
  waits leaves the verb running. *A browser GUI for the shell*, *Transport*.
- **Plain HTTP, and no authentication without a key.** Without
  `shell: encryption:`, anyone who can reach the port on the LAN can use the
  shell, as with the TCP port and OTA. With it, the session is encrypted and
  needs the key, but the page still arrives over plain HTTP: someone able to
  alter traffic can alter the page and take the key typed into it. An HTTPS
  dashboard cannot embed the page either way.
- **`tools/dali-shell` cannot reach a locked shell.** It has no encryption, and
  the port it uses is closed. *The web interface as the main configuration*.
- **IPv4 only.** The listener is `AF_INET`.

**Tools**

- **Native `trace on` can block the DALI task** once the UART TX buffer fills.
- **Find Couplers prints one summary,** truncated with a count.

## Operational Constraints

- Do not imply DALI Alliance certification or complete IEC 62386 coverage.
- Treat every input-device configuration write and memory write as transmitted
  until a read-back confirms it.
- Build every new multi-frame workflow on `DaliSequence`.
  - Issuing dependent frames as separate transactions brings back the class of
    bug the migration removed.
  - The tell is a query whose answer depends on a register, or an enumeration
    pointer, that the same query or the frame just before it modifies.
- Do not use GPIO16 or GPIO17 on the WROVER-E. Nothing enforces this.
- **Static DRAM: `dali_test.yaml` links at 143,604 B of the 176.5 KiB static
  window.** The diagnostic shell is the largest single item in it.
  - Headless dispatch holds 17 slots for actions waiting on their frame,
    680 B, on every board whether or not it has rules: one per scheduler
    queue entry, plus the frame on the wire.
  - `dali_shell.c` is compiled unconditionally through the
    `proto_dali_shell.c` shim. Nothing outside the shell's own front ends,
    `dali_shell_tcp.cpp` and `dali_shell_web.cpp`, references it, so
    `--gc-sections` drops all of it when a config has no `shell:` block.
  - The web binding's code is compiled whenever `shell:` is. The page bytes
    reach flash only with a `web:` block.
  - Every file-scope buffer added to the shell is paid for on each board that
    runs it.
  - The shell caches 16 devices of 32 instance records, so one byte per record
    costs 512 B.
  - The version-2 backup holds its 768-byte instance table twice in blob form,
    once as the shell's staging copy and once as the integration's flash
    record, and its 1,536-byte model once.
- **`sram1_as_iram` is inert at this IRAM level.** `.iram0.text` ends at
  `0x40093464`, about 77 KiB of the default 128 KiB.
  - IDF takes D/IRAM out of the heap only in proportion to what the app's IRAM
    uses above `0x400A0000`: `_sram1_iram_len` in `memory.ld.in`, clamped at
    zero. Below that line the option costs nothing and buys nothing.
  - Above the line, the heap pays byte for byte, and the image needs a
    bootloader that knows the region.

## Configurations In This Repository

**The live site configurations are in Home Assistant, not here.** To learn what
a device runs, ask Home Assistant or the device.

| Configuration | Component source | Role |
|---|---|---|
| `dali-starter.yaml` | `ref:` the current tag | Starter and commissioning firmware: the config to flash first on a new bus |
| `dali_test.yaml` | `type: local` | CI coverage config. A fictitious layout, never flashed, and the widest configuration this repository compiles against its own tree |
| `dali_test_locked.yaml` | `type: local` | CI coverage config for a shell with a key, which cannot also have the `port:` that `dali_test.yaml` covers |

`dali_test.yaml` is `type: local` with `path: esphome/components`, so a
configuration and the component it configures always agree within a commit.
Tracked copies of real sites were tried and dropped. They carried an address
layout nobody else could use, and needed editing whenever a site changed.

## Source Layout

| Path | Role |
|---|---|
| `components/dali/` | Reusable C protocol, PHY, scheduler, transport, discovery, commissioning, memory, device types, dispatch |
| `components/dali/dali_shell.c/.h` | The diagnostic CLI as a reusable session: every verb, the blocking transport, the workflow caches |
| `components/dali/dali_cli.c/.h` | Portable CLI core: tokenizing, verb tables, validation, formatting, and peer classification. Shared by both front ends |
| `components/dali/dali_web.c/.h` | The portable half of the browser front end: HTTP request heads, Host and Origin checks, response heads, WebSocket frames, SHA-1 and base64 |
| `components/dali/dali_commissioning.*` | Part 102 control-gear commissioning walk |
| `components/dali/dali_device_commissioning.*` | Part 103 control-device commissioning walk |
| `components/dali/dali_commissioning_audit.*` | The post-scan diff both walks check themselves against |
| `components/dali/dali_snapshot.*` | Records which physical unit (by Bank 0 id) holds which short address, plus group masks and instance settings |
| `components/dali/dali_restore.*` | Turns a snapshot plus a live bus into moves, group edits and instance writes; the checked short-address write |
| `components/dali/dali_group_map.*` | Group-to-member bookkeeping; picks a group light's poll representative |
| `components/dali/dali_event_source.*` | Could this event be that instance's? The matcher behind event-triggered sensor polls, and the profile read that narrows it |
| `components/dali/dali_light_write.h` | Header-only desired/in-flight/confirmed write arbitration |
| `components/dali/dali_refresh_cursor.h` | Header-only refresh-pump cursor |
| `components/dali/dali_dim_curve.*` | IEC 62386-102 arc power level ↔ light output conversion |
| `components/dali/dali_lunatone.*`, `dali_steinel.*` | Vendor-specific helpers |
| `main/main.c` | Native ESP-IDF diagnostic application entry point |
| `main/dali_diag.c/.h` | UART0 binding for the shell; moves bytes only |
| `esphome/components/dali/` | Active ESPHome external component |
| `esphome/components/dali/dali_shell_tcp.cpp` | TCP binding for the shell, and the `select()` loop and session both bindings share |
| `esphome/components/dali/dali_shell_web.cpp` | Web binding for the shell: the page, refusals, and the upgrade to a session |
| `esphome/components/dali/web/shell.html` | The page it serves; vanilla JS, nothing loaded from elsewhere |
| `esphome/components/dali/proto_dali_*.c` | Shims that pull the vendored C in behind ESPHome's source glob |
| `dali-starter.yaml` | Tracked starter and commissioning firmware |
| `dali_test.yaml` | Tracked CI coverage config |
| `test/` | 35 host suites and the vendored Unity runner |
| `tools/dali-shell` | Operator-side client for the TCP shell |
| `AGENTS.md` | Architecture, layer rules, timing/ISR constraints, documentation rules, build, test and CI |
| `todo.md` | Hardware verification procedures, then the development backlog |
| `project_log.md` | Verification history and investigations |
| `CHANGELOG.md` | Per-release changes, with migrations; *Unreleased* collects what `dev` has since the last tag |
| `dali_commands.md` | Every verb and named command table, both surfaces |
| `dali_protocol.md` | Frame layouts, opcode tables by IEC part, event decoding |
| `commissioning_readme.md` | Commissioning workflow: flash, walk the bus, export a config, change a commissioned bus |
| `dali_capability_matrix.md` | Per-capability API/verb/vector/hardware/ESPHome status |
| `steinel_bank2_reference.md` | Steinel HF 360 II: instance layout and Bank 2 tuning |
