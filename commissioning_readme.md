# Commissioning a DALI Bus

How to go from an unknown bus to a configuration you can keep. Flash the starter
firmware, find out what is on the wire, then write your own config from what it
found. For a bus that already works and has to change — a fixture moving to
another room, an address that has to be freed, gear coming off the wall — skip
to [Change a bus that is already
commissioned](#5-change-a-bus-that-is-already-commissioned).

**Last reviewed:** 2026-10-02

`dali-starter.yaml` is mostly a shim: it brings up the bus and opens the
diagnostic shell on a TCP port. The shell is the tool. The buttons and the
command console in that file are a deliberate fallback — see
[From Home Assistant instead](#from-home-assistant-instead).

## 1. Flash the starter firmware

```sh
esphome run dali-starter.yaml
```

Wiring is TX → GPIO18, RX → GPIO19 on a MikroE DALI 2 Click. GPIO16 and GPIO17
are unavailable on WROVER-E — PSRAM uses them.

## 2. Connect to the shell

Run `tools/dali-shell` from any host that can reach the device. It is standard
library only, with nothing to install, and drops straight into the Home Assistant
"Advanced SSH & Web Terminal" add-on. Copying over Samba or the file editor drops
the execute bit, so run the interpreter:

```sh
python3 /config/dali-shell                 # interactive session
python3 /config/dali-shell --list          # nodes answering on this network
python3 /config/dali-shell discover        # one command, then exit
python3 /config/dali-shell export inventory > /config/dali_inventory.json
```

There is no default host. With no `--host` and no `DALI_SHELL_HOST` it browses
mDNS for ESPHome nodes and offers the ones whose shell answers, asking only if
more than one does — so the device name is something you pick out of a list
rather than something you have to type. A node whose shell another session
holds is listed as in use. Connecting to it waits 10 s for that session to end,
then says another session is probably open.

With no client to hand, `nc dali-starter.local 2323` is a complete if unfriendly
substitute: the shell is a plain line protocol. The client adds history, tab
completion, one-shot redirection, and finding the device. That last part matters
inside the add-on, whose resolver has no mDNS — `.local` names do not resolve
there, and bypassing the resolver is the gap the client closes.

Once connected, `help` lists every verb and `list <table>` prints a named command
table. This is the same shell, running the same code, as the serial console on a
native ESP-IDF build — not a subset written for ESPHome.

**One shell session at a time.** Long shell workflows also gate the controller's
other local producers, so a refresh cannot be inserted into a commissioning
probe. A second client waits, connected but unanswered, until the first
session ends. A connection that drops is reclaimed within a minute, and a
client that stops reading in the middle of a workflow is dropped once a write
has made no progress for 10 s, which ends the workflow too. A terminal left open and unused is reclaimed by
the `idle_timeout` in the YAML. This is local serialization, not proof that the
physical DALI bus is single-master; another controller can still transmit.

## 3. Walk the bus

| Verb | What it does |
|---|---|
| `discover` | Full scan: short addresses, device types, groups |
| `inventory` | Reprint the last discover without touching the bus |
| `export inventory` | The same result as JSON — redirect it to a file |
| `export config` | This device's `dali:` block as YAML, entities and all |
| `identify <addr>` | Blink one fixture to confirm which address it is, then put its level back |
| `find switches 300` | Listen for input-device events and map switches |
| `instances <addr>` | What a control device actually offers |
| `sensor poll <addr>` | Read an input instance's current value |
| `commission unaddressed` | Assign short addresses to new gear |
| `max b`, `off b`, `level a3 128` | Drive gear directly while you work |
| `trace on` | Live per-frame trace |
| `capture start … export` | Rolling capture, dumped when something goes wrong |
| `bus check`, `stats` | RX level, scheduler state, fault counters |

A typical first pass is `discover`, then `identify <addr>` under each fixture to
map addresses to rooms, then `find switches 300` while someone presses every wall
switch.

A long verb prints as it goes and holds the bus for as long as it runs —
`find switches 300` is five minutes by design. Ctrl-C in the client drops the
connection. Once the device observes that loss, ordinary work stops at the next
transport boundary. Commissioning is the exception described below: it stops the
addressing walk, but still runs its safety TERMINATE cleanup.

Full verb syntax is in `dali_commands.md`.

Nothing in that table edits a group or moves a short address. Those are
`config` and `config-dtr0` commands rather than discovery verbs, and they have
their own section: [Change a bus that is already
commissioned](#5-change-a-bus-that-is-already-commissioned).

### Assigning short addresses

`commission unaddressed [first-addr] [max-devices]` runs the INITIALISE /
RANDOMISE / COMPARE / PROGRAM SHORT ADDRESS walk, sequenced and checked.

The run silences control devices for its duration. A broadcast Part 103 START
QUIESCENT MODE goes out before INITIALISE and a STOP follows TERMINATE, so an
occupancy sensor or wall switch cannot put an event frame into a COMPARE reply
window, where frame-like activity reads as YES and invents gear that is not
there. Only control devices are affected; lights keep working throughout.

A Part 103 `TERMINATE` goes out with it — before `INITIALISE`, again just after,
and once more on the way out. Quiescence stops a sensor talking; this stops one
that quietly entered its own addressing state when it saw the gear `INITIALISE`
go past, and would then answer `COMPARE` as a fixture that does not exist. It is
never acknowledged by anything, so the shell mentions it only if it could not be
sent.

Two consequences worth knowing. The release is unconditional, so a run also
releases a quiescence you started by hand with `quiescent on all`. And if the
release cannot be transmitted, the shell says so explicitly — control devices may
stay silent, and `quiescent off all` is the fix.

**Add new gear a few units at a time.** Walks over two unaddressed units have
run correctly on real buses, gear twice and control devices once. The
undecodable-activity classification has met a genuine physical collision. Two
things described here have not run on a bus:

- the equal-random-address handling
- the cleanup after a cancelled walk

`todo.md` has the procedures that would close both. Read the post-scan every
time; it is the backstop for both.

Before the walk starts, `commission` pre-scans the bus to learn which short
addresses are already taken. An address that answers that pre-scan with
undecodable activity — two pieces of gear sharing one short address is the
expected cause — is reported as `contested` and held out of the free pool. It
does not stop the pre-scan or the run: the addresses it can prove are free are
still free. Assigning a third device onto a contested address is the fault this
prevents.

```text
Scan complete: 3 device(s) found.
  note: 1 address(es) answered undecodably.
  Likely gear sharing a short address; reserved, not listed, not free.
    a7: contested
```

Nothing on the bus can separate two units *while they share the address* — no
query can be answered by one of them alone. What can be done is to stop them
sharing it. `address a7 clear` de-addresses both at once, and `commission
unaddressed` then gives them distinct addresses, separating them by random
address the way the walk separates anything else:

```text
address a7 clear
commission unaddressed
```

That costs the original assignment, which was never recoverable: a contested
address is not in any backup, because no identity can be read through the
collision. Both units come back at whatever the walk hands them, and `identify`
is how you work out which fixture is which afterwards. A hardware pass — pull
one fixture, re-address the other — is still the alternative if you need one of
them to keep `a7` specifically.

Units that answer alike are harder to see. Two lamps of one product in one state
reply to the status probe with the same bytes, in step, and the bus carries that
as one clean reply. On 2k that hid a lamp moved onto a3 from `discover`, `scan`
and this pre-scan alike: one unit listed, the other simply gone. What gives it
away is the identification number, which no two units share. The scan reads it
at every address that answers, and when that read collides twice running it
lists the address, marks it, and names it:

```text
03: present, LED, status=0x00, v2.0, level=0, groups=[0], contested
Scan complete: 4 device(s) found.
  note: 1 listed address(es) hold more than one unit.
  They answer alike; their identification numbers collide.
    a3: contested
  'address aN clear', then 'commission unaddressed', separates them.
```

The address still reads as occupied, so nothing is assigned onto it, and
everything that holds a contested address back — `restore`, `backup save`, the
post-scan audit — holds this one back too. The same `address a3 clear` and
`commission unaddressed` separate them. This detection is host-tested only. It
depends on the collided read arriving as undecodable activity rather than as
silence, and no bus has shown that yet.

COMPARE now distinguishes silence from observed but undecodable traffic:

- Silence through the reply window is the only valid NO.
- A decoded backward reply is YES only when its byte is exactly `0xFF`. Any
  decoded non-`0xFF` byte is malformed traffic, not NO, and aborts the walk.
- A timestamped, frame-like malformed waveform wholly inside the backward-reply
  window is reported as qualified RX activity. COMPARE alone maps that condition
  to YES, which preserves the positive meaning of overlapping replies.
- Activity that does not qualify as a backward-frame-shaped collision remains
  ambiguous and aborts. RX overflow and an intervening decoded 16- or 24-bit
  forward frame also abort rather than being turned into either YES or NO.

This closes the previous path where an overlapping reply was dropped and then
mistaken for silence. It deliberately does not turn every pulse or decode error
into a device.

Once the opening TERMINATE / INITIALISE / RANDOMISE sequence is handed to the
atomic transport, every later exit converges on one Part 102 TERMINATE attempt:
normal completion, a bus error, front-end cancellation, and even a local wait
timeout whose sequence may finish later. The shell provides a cleanup transport
that ignores the disconnected/cancelled front end, while still reporting normal
scheduler, PHY, timing, and bus errors. Closing the terminal therefore does not
cancel the safety unwind itself.

For code using the shared workflow, `DaliCommissioningResult` records the two
outcomes separately:

- `last_error` remains the primary addressing error. If addressing otherwise
  succeeded, a failed TERMINATE becomes the primary error instead.
- `termination_required` says the opening sequence was handed to the transport;
  it is historical and remains true after successful cleanup.
- `termination_attempted` says the centralized unwind ran.
- `terminate_tx_succeeded` means the no-reply TERMINATE frame was reported fully
  transmitted. It does not prove that every gear accepted it in the presence of
  another bus master or a physical collision.
- `cleanup_error` preserves a cleanup failure without overwriting an earlier
  primary error. `initialisation_state_unknown` is then true because the
  fifteen-minute initialisation window may still be active.
- `quiesce_control_devices` in `DaliCommissioningOptions` turns the bracketing
  on. It is off in a zero-initialized struct, so an out-of-tree caller keeps the
  behaviour it had; the shell sets it.
- `quiescence_started` means START was transmitted, never that any device
  quiesced — nothing acknowledges it, so an empty bus reports the same. A failed
  START does not abort the run: quiescence is hardening, not a precondition.
- `quiescent_state_unknown` is the counterpart of `initialisation_state_unknown`
  and the more visible of the two: quiescence was started and the release could
  not be transmitted, so the installation's sensors may still be silent.

With a live connection, successful cleanup appears as `commission: terminate`.
A failed cleanup reports `cleanup terminate ERR ... initialisation state
unknown`; the firmware also logs the final primary and cleanup state, so a TCP
disconnect does not make that result disappear with the socket.

#### When two gear share a random address

RANDOMISE gives each piece of gear a 24-bit number. Two gear drawing the same
one is roughly a 1-in-100,000 event on a twenty-fixture bus — rare, but the walk
has no way to see it coming: the pair is selected together, programmed together,
and withdrawn together, and every command succeeds.

`VERIFY SHORT ADDRESS` is where it shows. Exactly one device is selected when
VERIFY runs, so one reply decodes and two overlap into something that does not.
The run reads that as "more than one device answered", takes the short address
back off both with PROGRAM SHORT ADDRESS `0xFF`, drops the pair out of the
search, and carries on:

```text
commission: found random=0x4C1E90 -> short 5
commission: random=0x4C1E90 answered from two gear; short 5 taken back, both left unaddressed
commission: found random=0x8823A1 -> short 5
commission: assigned short 5 (count=1)
```

Note that short 5 is reused rather than skipped — the pair gave it back, so the
next fixture found takes it.

At the end:

```text
commission: 1 random address(es) held by two gear
    random 0x4C1E90
  note: each pair was de-addressed and left out of this run.
  They are unaddressed gear now, not missing gear. Run 'commission unaddressed'
  again - they re-randomise, and colliding twice is a 1-in-16M event.
```

**Run it again.** That is the whole remedy — no hardware pass, nothing to
unplug. The pair is back to being unaddressed gear, which is the case
`commission unaddressed` exists for, and the second run draws them new random
numbers.

Two things this does not claim. The de-address is transmitted, not confirmed:
two devices answering QUERY SHORT ADDRESS with the same "no address" reply
collide exactly as they did before, so there is nothing clean to read back. And
the detection can fire on a single piece of gear with a marginal reply waveform.
That costs an extra search round and possibly a different short address than you
expected — it does not damage anything, which is why the run acts on it rather
than stopping to ask.

If the pair cannot be dropped out of the search — WITHDRAW refused, or gear that
ignores it — the run stops rather than searching the same address forever, and
says so. That is the one case where two gear may still be sharing a short
address; the post-scan below is what tells you.

#### Reading the post-scan

A run that assigned anything, or that hit a duplicate, re-scans the bus
afterwards and checks the result against what it thinks it did:

```text
commission: verifying with post-scan
commission: post-scan found=18
commission: post-scan confirmed 3 of 3 assignment(s)
```

`confirmed` counts assigned addresses that answered QUERY STATUS as control
gear. Anything else is named:

```text
    a7: contested - two units answered as one
commission: post-scan confirmed 2 of 3 assignment(s)
  note: 1 assigned address(es) answered undecodably.
  Two gear generated the same random address and were programmed together;
  both hold that short address now and neither can be reached alone.
  Separate them physically, then re-run the walk.
```

An assigned address answering undecodably means two gear hold it. Since the run
itself now catches the equal-random-address case and hands the pair back
unaddressed, seeing it here means the in-run detection missed — twins whose
replies happened to decode cleanly — or the run reported that it could not drop
a pair out of the search. The post-scan is the backstop for the first and the
confirmation for the second. This one does need a hardware pass: pull one
fixture, commission it alone, put it back.

`assigned but silent in the post-scan` is the other failure. VERIFY confirmed the
write, so the gear took the address and then did not answer the scan — a reply
landing outside the attribution window, or gear that left the bus.

Addresses that became contested *without* being assigned are listed separately.
A run cannot program an address it never allocated, so that means the bus changed
underneath the walk: another master, or gear that was mid-boot during the
pre-scan. Contested addresses that were already there before the run are not
reported here at all — they were held out of the free pool and never touched.

One more line has no equivalent on a successful run:

```text
  note: address(es) occupied now that were free before and that this run
  did not record as assignments:
    a4: occupied, unrecorded
```

PROGRAM SHORT ADDRESS goes out before the walk records the assignment, and two
of the abort paths sit between the two. A run that ends there leaves an
addressed unit it never mentions — `a4` above is commissioned, and the run's own
list does not say so. Nothing but this diff can see it.

**A failed run gets the post-scan too**, which is the case it matters most in:
the abort paths are the only ones that can leave a short address written but
unrecorded, or — when the run reports it could not take a duplicate pair back —
two units still sharing one. The scan is read-only, so it runs even when the
cleanup TERMINATE could not be transmitted and the bus may still be in
initialisation state; it says so when that is the case.

`commission devices` checks itself the same way, in the control-device address
space, and prints `d<N>` for the addresses it names. It takes the same
START/STOP QUIESCENT MODE bracket as the gear walk.

That last point reverses an earlier decision, and the reasoning is worth having.
The device walk originally refused the bracket: quiescent mode silences control
devices, and control devices are exactly what it searches for. But quiescent
mode stops a device transmitting *on its own initiative* — it does not stop one
answering a command it was addressed with, which you can see directly by running
`discover` with `quiescent on` in force and watching devices and instances
enumerate normally. So the silencing costs the walk nothing, while what it
removes is the noise most likely to break it: a Part 103 walk searches the event
sources themselves and asks about 25 `COMPARE` questions per device found, and
event traffic can spoil any of them. A frame garbled inside the reply window
reads as YES, and a probe sent right behind an event may never be heard. (A
clean event frame is too long to fit inside the window, so it is never read as
a reply; see `project_log.md`, 2026-09-29.) Of the two walks, this is the one
with more to gain from the bracket, not less.

The bus has since confirmed the one part of that reasoning that was inference.
On 2k, the first `commission devices` run found two devices with no short
address. They answered `COMPARE` from inside an open Part 103 addressing
window, after the bracket's START QUIESCENT MODE.

The remaining commissioning work:

- **The two brackets cover different halves of the same problem.** Quiescence
  stops a control device *transmitting* into the run. The Part 103 TERMINATE
  stops one sitting in its own addressing state and answering COMPARE as gear
  that is not there, a state the Part 102 INITIALISE itself can put it in. The
  reverse guard brackets control-device commissioning with a Part 102
  TERMINATE.
  - Every walk sends them, and walks with them have run on 2k, which carries
    both gear and control devices.
  - No bus has yet shown either one preventing the interference it is for.
    That needs a unit that would otherwise have answered.
  - Neither reaches a device that never received the broadcast.
- **Equal random addresses.** Two gear that generate the same 24-bit random
  address are detected during the run and sent back to being unaddressed. They
  are not placed for you: a second run gives them addresses. See "When two
  gear share a random address" above. The detection has host vectors and no
  bus result.
- **Other masters.** DALI-2 priority and backoff, and complete multi-master
  intervention handling, remain open. Local atomic sequences do not stop
  another physical master.
- **Still owed a hardware run:** cancellation faults, equal random addresses,
  an external master, and a walk over a whole installation's worth of
  unaddressed gear.

The verb is refused unless the YAML says `allow_commissioning: true`. The shell
port is unauthenticated — the same posture as OTA and the web server, but a lower
bar than physical access to a UART — and one typed line can readdress a whole
bus. `dali-starter.yaml` enables it because commissioning is what that firmware
is for. Set it to `false` on anything left flashed on a shared network:
RANDOMISE cannot be undone.

**Or lock the shell.** `encryption:` under `shell:` gives it a key:

```yaml
dali:
  shell:
    encryption:
      key: !secret dali_shell_key   # openssl rand -base64 32
    web:
      port: 8080
```

- The page asks for the key, and its session is encrypted. Nobody without the
  key gets one.
- The TCP port is closed, so `tools/dali-shell` and `nc` do not connect. The
  page has the same terminal. Remove any `port:` line under `shell:`.
- Use a key of its own. The build refuses the `api:` or `ota:` key.
- The page itself still arrives over plain HTTP. The key keeps out whoever does
  not have it, and whoever only listens. It does not stop someone who can alter
  traffic on your network from altering the page and taking the key when you
  type it.
- `allow_commissioning` still applies to whoever has the key.

A web page cannot drive the shell through a browser. A connection that opens
with an HTTP request is closed before any of its lines runs, and the device log
names the address it came from. Releases up to `v2.0.0` lack this: there, a
page open in any browser on the network could send shell lines in the body of
a POST, so keep `allow_commissioning` off on those wherever a browser is used.

The same rule refuses the nine commissioning primitives under `special`
(`initialise`, `randomise`, `search-h/m/l`, `program-short`, `withdraw`, and both
write-memory forms), and `devmem write`, the control-device memory write.
`terminate` always stays available, because it is what
closes an initialise window another tool opened. What each primitive does on
its own, and the few jobs worth reaching for them by hand, is in
[The nine primitives, by hand](#the-nine-primitives-by-hand).

## 4. Turn the result into your config

```sh
python3 /config/dali-shell export config > /config/dali_block.yaml
```

`export config` prints the whole `dali:` block — pins, sensors, shell settings —
and every `light:` and `sensor:` entry naming it. It is reconstructed from the
running firmware rather than from a source file, since the YAML never reaches the
ESP32, so what it prints is what is actually in force. Run `discover` first and
gear the bus reported that no entity drives is appended commented out, ready to
uncomment and name.

Input instances are appended the same way, drafted rather than merely counted: a
scan reads each instance's type and resolution, so the export knows a value
instance's width and knows a push button has no value to poll at all. A button
gets a note pointing at `headless_dispatch` instead of a `sensor:` entry that
would poll forever and publish nothing. What no scan can supply — scale, offset,
unit — is left for you.

If any `headless_dispatch` rule matches `legacy_16bit` frames, the export says so
next to the buttons it lists. Those frames are forward frames and carry no source
address, so a rule may already be handling a button the export has just called
uncovered, and nothing on the bus can prove which device sent it.

The output is a `dali:` block, not a device backup. Nothing ESPHome owns appears
in it: not the node's own blocks, not an entity's unit, device class, id,
`internal`, filters or automations, and not the `button:`, `number:` or `text:`
platforms. Read it as a diff against your source.

From there, work from the example configuration in the README: give the entities
real names and add the sensors you found. Group lights need nothing extra — the
member each one polls for state is discovered, not configured.

## 5. Change a bus that is already commissioned

`commission unaddressed` is a first-pass verb. It finds control gear holding no
short address and gives it one, and it deliberately leaves everything already
addressed alone — which is what makes it safe to run on a live bus, and what
makes it the wrong verb for every change that comes afterwards. Moving a fixture
into another room's group, freeing an address someone else needs, and retiring a
fixture that came off the wall are all ordinary addressed commands against gear
that already answers. They are spread across `config`, `config-dtr0`, and
`special` rather than gathered under one verb, which is why they are easy to
miss.

| What changed on site | What to send |
|---|---|
| A fixture joins a room | `address a<N> add g<G>` |
| A fixture leaves a room | `address a<N> remove g<G>` |
| A whole room moves as one | `config g<S> add-group <D>`, then `config g<S> remove-group <S>` |
| A fixture needs a different short address | `address a<N> set a<M>` |
| A fixture is gone for good | `config-dtr0 a<N> set-short-address-dtr0 255`, then `group forget <N>` |
| New gear on a bus that already works | `commission unaddressed` |
| Anything that re-addresses in bulk | `backup save` first — see [Backup and restore](#backup-and-restore) |
| The whole installation is being redone | Read [Starting over](#starting-over) before typing anything |

Groups and short addresses live in each gear's own non-volatile memory, not in
the ESP32. They survive a controller reflash, a controller swap, and being read
back by a different tool entirely. What does not survive — and what most of the
surprises in this section come from — is the *controller's cache* of that state.

### Group membership

Two verbs, both `config`, both taking the group number as their parameter:

```text
config <target> add-group <0-15>
config <target> remove-group <0-15>
```

`discover` prints what each address currently believes:

```text
05: present, LED, status=0x00, v2.0, level=254, groups=[1,3]
```

and a single address can be asked without walking the whole bus:

```text
query a5 groups-0-7      # bit N set means member of group N
query a5 groups-8-15     # bit N set means member of group N+8
```

Moving one fixture from the hallway (group 1) to the kitchen (group 3):

```text
> address a5 add g3
address: a5 is in g1 g3
> address a5 remove g1
address: a5 is in g3
> max g3                 # it should light with the kitchen
```

`address` reads the membership back out of the gear after each edit and prints
what it found. A group command is unacknowledged, so a driver that took the
change and one that ignored it are identical from the bus until something asks —
which is why the raw spelling below has you ask by hand:

```text
query a5 groups-0-7      # before
config a5 add-group 3
config a5 remove-group 1
config a5 save-persistent
query a5 groups-0-7      # after
max g3                   # it should light with the kitchen
```

Add before removing. Order changes nothing on the bus, but a fixture that is
briefly in both groups answers both, while a fixture briefly in neither is dark
to its own room for as long as it takes you to type the second line.

`save-persistent` is not required by anything this firmware does. Whether a
given driver commits a group edit immediately or on its next save is not
something the bus reports, so the extra frame settles the question rather than
leaving it to be found after a power cut.

A group target moves a whole room at once, which is the difference between one
line and fourteen:

```text
config g1 add-group 3      # every current member of group 1 also joins 3
config g1 remove-group 1   # ...and then leaves 1
```

The second line is addressed to group 1 and tells its members to leave group 1;
the gear evaluates membership when the frame arrives, so the pair does what it
reads as. Run `discover` afterwards — a group-target edit is the one form where
the controller cannot compute the resulting membership from what it already
knows.

Broadcast is refused on both surfaces with `no broadcast group config`.
`config b add-group 3` would put every piece of control gear on the bus into
group 3, and the only command that undoes it — `config b remove-group 3` —
empties the group completely, including the members that belonged there before
you started. The runtime group-query cache cannot represent either operation,
which is why the refusal lives in the shared command layer rather than in one
front end. `raw2` still sends the frame if you genuinely mean it.

Group edits sit in the capability matrix's `Configuration commands (19 names)`
row, whose real-bus column reads `partial`. Verify the result with `discover` or
a group-level `max` / `off` rather than assuming the write landed.

#### What the controller caches, and when it needs a scan

A `light:` entity with `target_type: group` needs one member's short address to
poll for state, because QUERY ACTUAL LEVEL addressed to a group collides as soon
as the group has two members. Nothing has to tell it which: on a node with no
membership in flash the component asks the bus — QUERY GROUPS against each short
address until every group light has a representative — and seeds itself. A scan
then replaces that with verified membership, which is persisted to flash.

`query_address:` remains as an override, for pinning a particular member (a
plain lamp rather than one sharing an input device) and for a `broadcast`
entity, where "everyone" has no member to derive. It is not a required seed,
and on any node that has been scanned it has been inert since the first scan.

Every surface that can change it also updates it:

| What you did | Effect on the controller's group table |
|---|---|
| `add-group` / `remove-group`, either surface | Applied immediately, and a light refresh is started |
| **Scan DALI Bus** button | Rebuilt from the bus, replacing whatever was there |
| `discover` or `commission` in the shell | Rebuilt the same way, from the same walk |
| `restore groups apply` | Each edit applied as if typed, so the table follows without a rescan |
| `set-short-address-dtr0` | Poll targets dropped, and a warning that only a scan can restore them |

What a config command invalidates is decided in one place, whichever surface
ran it, so an edit typed into the shell is not one the entity that polls the
group finds out about later.

Two cases still need a scan, because no amount of bookkeeping can derive them:

- A **group-target** edit whose *source* group has not been scan-verified. The
  controller cannot compute who was affected, so it logs a warning and either
  leaves the destination's cache partial (`add-group`) or clears it
  (`remove-group`). The bus is correct; only the poll target is unknown.
- A **short address that moved**. Which address it moved to is not knowable
  from the command: the `config-dtr0` form carries the new value out of band,
  and the plain `config` form consumes whatever DTR0 already held. Caches keyed
  by the old address are dropped and a warning is logged rather than a new
  address being guessed.

#### Gear that is physically gone

A scan keeps the memberships of gear it did not see, so that a merely offline
fixture is not dropped from its room. The cost is that removed gear stays in the
cache forever, still eligible as a group's poll target. `group forget <addr>` in
the command console is the explicit retirement — it sends nothing, because there
is nothing left to answer, and only edits the cache. See `dali_commands.md` for
its full behaviour. For gear that is still on the wall, `config <target>
remove-group <g>` is the right verb: it reconfigures the device.

### Short addresses on gear that already has one

`address <subject> set <destination>` is the verb for this. Both arguments are
written the way a target is, and it checks the bus rather than trusting the
line you typed:

```text
> address a5 set a13
address: a5 -> a13 (DTR0=27)
address: a13 confirmed, a5 silent
```

Four things happen behind those two lines. The destination is probed and the
move refused if anything answers there — two pieces of gear on one short address
is the `contested` condition described above, and no query can be answered by
one of them alone. The source is probed, so a typo'd subject fails instead
of writing into silence. DTR0 and SET SHORT ADDRESS go out as one sequence, so
nothing can redirect DTR0 between them. Then both ends are read back: `a13` must
answer and `a5` must not.

Only after that does the controller hear about the move, and because the verb
named both ends it can move its group-membership bookkeeping with the gear
instead of dropping it. A re-address through `address` does not cost you a
rescan; the raw spelling below still does.

Every refusal leaves the bus untouched and says which check failed:

```text
> address a5 set a13
address: a13 already answers; refusing to move a5 onto it

> address a5 set a13
address: cannot tell whether a13 is free (rx-activity); nothing sent
```

The second is the important one. Undecodable activity in the reply window is
what two units sharing an address sound like, so it is not read as "free".

`set` is gated exactly as the raw spelling is: a session refuses it with
`refused by session policy` unless the YAML says `allow_commissioning: true`.
The verb is not reachable from the **DALI Command** text entity at all — like
`scan` and `commission`, it claims the bus and runs a multi-frame workflow,
which is not what that surface is for.

#### Taking an address away

`address <aN> clear` de-addresses one unit: it stops answering `aN` and answers
nothing until something addresses it again. Same frames as `set`, with DTR0
holding 255 instead of an encoded destination.

```text
> address a5 clear
address: the stored backup has an anchored entry for a5, so 'restore apply' can
  put this unit back after it is re-addressed
address: a5 -> unaddressed (DTR0=255)
address: a5 cleared -- gear on the bus now reports no short address
address: run 'commission unaddressed' to give it an address again
```

What `clear` can prove is weaker than what `set` can, and the verb says which
half it managed. Silence at `a5` is the direct observation, but it is also what
a driver that lost power looks like, so a broadcast QUERY MISSING SHORT ADDRESS
supplies the other side: is something now alive on the bus without an address.
That is conclusive only as a *change* — on a bus that already had unaddressed
gear the answer is the same before and after, and the verb says so instead of
claiming a confirmation it did not get.

The first line is the one to read before you type this on a fixture you care
about. `restore` matches on the identification number, not the address, so an
anchored backup entry is what makes a clear reversible — via `commission
unaddressed` first, since restore only moves gear that already answers
*something*. Without one, nothing records that this unit belongs on `a5`:

```text
address: no anchored backup entry for a5 -- once cleared, nothing records that
  this unit belongs here
```

`clear` is gated exactly as `set` is; they are one DALI command differing only
in what DTR0 holds. Its main use is the contested address described at the top
of this document, where it is the step that makes a collision resolvable without
a hardware pass.

#### Control devices: `address d<N>`

Everything above addresses control *gear*. Sensors, push-button couplers and
other IEC 62386-103 control devices live in a separate 0..63 address space, and
the same verb reaches them with a `d` prefix:

```text
> address d0 set d4
address: d0 -> d4 (device DTR0=4)
address: d4 confirmed, d0 silent

> address d0 clear
address: d0 -> unaddressed (device DTR0=255)
```

The `d` is not optional. Every other address argument in this shell accepts a
bare number, so `address 5 clear` is gear 5 and always will be; without the
prefix there would be nothing on the line to say which space you meant, and gear
5 and device 5 are unrelated units that may be different physical products.
`address d5 set a7` is refused for the same reason — a move never crosses
spaces.

The checks are the gear ones, over Part 103 frames: the destination is probed
and the move refused if anything answers, the source is probed, the device DTR0
and SET SHORT ADDRESS DTR0 go out as one sequence, and both ends are read back.
The presence question is QUERY NUMBER OF INSTANCES rather than QUERY STATUS,
which is the same question `discover` uses to decide a control device is there.

Two things differ from the gear arms:

**No group arms.** `address d5 add g3` is refused. Part 103 device groups exist,
but nothing in this stack reads them back, and every arm of this verb proves its
result by reading it.

**`clear` proves less.** For gear, silence at the subject is backed by a
broadcast QUERY MISSING SHORT ADDRESS — "and something on the bus is now
unaddressed". Part 103 has no such query here, so silence is all you get, and a
device that lost power looks identical. The verb says so and names the step that
settles it:

```text
address: d0 is silent. Part 103 has no missing-address broadcast here, so that
  is the whole of the evidence -- a device that dropped off the bus reads the
  same
address: run 'commission devices' to give it an address again; finding it there
  is what confirms the clear
```

That is the normal workflow, not a workaround. `commission devices` only
addresses devices that have none, so `address d<N> clear` followed by
`commission devices` is how you re-commission a control device that is already
addressed — and how you produce an unaddressed device to test the walk against
in the first place.

**Use a build from `48009a8` or later.** Earlier firmware, `v2.0.0` included,
gets both device-space encodings wrong. Its `address d<N> set d<M>` loads DTR0
with `(M << 1) | 1` and sends the device to 2M+1, and its `commission devices`
sends INITIALISE `0x00`, which selects the device at d0 rather than unaddressed
ones. On 2k that walk found neither of two cleared devices; the fixed build's
`0x7F` found both, and `restore plan` then matched them to the backup. The
device space takes every address raw; see `dali_protocol.md`.

#### The raw spelling, and the encoding it needs

`config-dtr0 <target> set-short-address-dtr0 <byte>` still does the write with
no checks, and its argument is still the literal DTR0 byte. Every gear command
that carries a short address as *data* rather than as an address byte carries
it **encoded** as `(address << 1) | 1`, with `0xFF` meaning "no short address".
Control devices do not: their DTR0 and PROGRAM SHORT ADDRESS take the address
itself.
Nothing in the raw spelling converts for you: that DTR0 value, and the
parameters of `special program-short` and `special verify-short`, are all raw
bytes in the range `0-255`.

| Short address | Encoded byte |
|---:|---|
| `a0` | `0x01` (1) |
| `a1` | `0x03` (3) |
| `a5` | `0x0B` (11) |
| `a10` | `0x15` (21) |
| `a63` | `0x7F` (127) |
| none | `0xFF` (255) |

Typing the plain number is not rejected, because it is a perfectly valid frame:
`special program-short 5` programs short address **2**, not 5. An even value has
bit 0 clear and is not a valid short address at all. Read the table before you
type the command.

`special program-short`, `special verify-short` and `special initialise` do at
least say what their parameter means before they send it, so a misread line
surfaces on the spot rather than at the next `scan`:

```text
> special program-short 5
special: 5 is not a valid encoded short address
special: a5 encodes as 11
```

The frame still goes out — sending exactly what you typed is what `special` is
for, and an echo that refused would make it something else. `config-dtr0
set-short-address-dtr0` prints no such line: its argument is the literal DTR0
byte and stays that way.

Re-addressing a fixture in place needs no INITIALISE window, no RANDOMISE, and
nothing to terminate afterwards — SET SHORT ADDRESS is an ordinary addressed
configuration command. Written out by hand, the raw spelling and the checks the
`address` verb does for you:

```text
scan                                       # which addresses are occupied
status a13                                 # and nothing answers the destination
config-dtr0 a5 set-short-address-dtr0 27   # a5 becomes a13   ((13<<1)|1 = 27)
config a13 save-persistent
scan                                       # a5 gone, a13 present
identify 13                                # and it is the fixture you meant
```

Check the destination is free first, from `scan` or `discover`. Two pieces of
gear on one short address is the `contested` condition described above, and
nothing on the bus can separate them remotely.

`special verify-short` is **not** the free-address probe it looks like. It
answers about whatever PROGRAM SHORT ADDRESS last wrote to a selected device
inside an initialisation window, which is where `commission` uses it. Outside
that window use `scan`, or `status a13` and see whether anything replies.

Swapping two addresses needs a free third one to stage through, exactly as
swapping two variables does:

```text
address a5 set a20     # a5 -> a20, an address nothing uses
address a8 set a5      # a8 -> a5
address a20 set a8     # a20 -> a8
```

Each line refuses if its destination turns out to be occupied, so a staging
address that was not as free as you thought stops the sequence rather than
collapsing two fixtures onto one address.

To take a fixture out of the address space entirely — because it is being
removed, or because you want `commission unaddressed` to reassign it — write the
"no short address" value:

```text
config-dtr0 a5 set-short-address-dtr0 255
```

The gear stops answering `a5` and still answers broadcast, so it is not lost, and
`commission unaddressed` will pick it up on the next run. The controller drops
what it had cached against `a5` and logs that its group membership is stale, but
it cannot know where the fixture went: run **Scan DALI Bus**, and `group forget
5` in the command console if the fixture is gone for good rather than moving.

The DTR0-consuming configuration commands are host-tested and carry **no
real-bus result** in `dali_capability_matrix.md`. Re-address one fixture, verify
it with `scan` and `identify`, and only then do the rest.

`set-short-address-dtr0` is gated exactly as the `special` primitives are, on
both spellings (`config` and `config-dtr0`) and on every target. A shell
session refuses it with `refused by session policy` unless the YAML says
`allow_commissioning: true`; the **DALI Command** text entity refuses it
outright with `commissioning config; use the native CLI`, the same answer it
gives `special program-short`. Gating one spelling of re-addressing and not the
other would have refused the harder one and permitted the easier one. For the
same reason `raw` and `raw2` are gated when the frame they carry is a
commissioning command — this one or any of the primitives below — with
`commissioning frame; use the native CLI` on the text entity.

### The nine primitives, by hand

`special` exposes the addressing primitives individually. They are refused
unless the session has `allow_commissioning: true`, and the Home Assistant
console refuses them regardless with `commissioning special; use the native CLI`.

| Name | What it does alone |
|---|---|
| `initialise <param>` | Opens a 15-minute initialisation window. `0` = all gear, `255` = only gear with no short address, encoded address = that one device. Echoes which of the three it read; an even parameter other than `0` selects nothing |
| `randomise` | Every gear in the window draws a new 24-bit random address. **Cannot be undone** |
| `search-h/m/l <byte>` | Loads one byte of the 24-bit search address that the next `compare` tests against |
| `compare` | `yes` if any gear in the window has a random address at or below the search address |
| `program-short <encoded>` | Writes the encoded short address into the currently selected gear |
| `withdraw` | Takes the selected gear out of the search, so the walk can find the next one |
| `write-memory`, `write-memory-nr` | Memory-bank writes; grouped here because they are equally unverifiable from the bus |
| `terminate` | Closes the window. **Never gated**, on either surface |

Read as a workflow: `initialise` opens the window, `randomise` scatters the
addresses, then repeated `search-h/m/l` plus `compare` binary-searches down to
the lowest random address present, `program-short` names it, `withdraw` removes
it from the search, and the loop repeats until `compare` says no. `terminate`
closes the window. That is exactly what `commission unaddressed` does, sequenced
through an atomic transport so that no other locally scheduled frame can land
between a search triple and the `compare` that interprets it — which, typed by
hand one line at a time, is not achievable.

So reach for the primitives for the cases the verb does not cover, not to
re-implement it:

- **Closing a window another tool left open.** `special terminate`. This is why
  it is never gated. A Lunatone session that was interrupted, or a `commission`
  run whose cleanup failed, leaves gear in initialisation state for fifteen
  minutes; `terminate` ends it now.
- **Re-addressing exactly one known fixture** when `set-short-address-dtr0` is
  not an option — `initialise` with that fixture's encoded address opens the
  window for it alone.
- **Reading the state of a selection** — `special query-short` and
  `special compare` change nothing and are useful while diagnosing a walk.

Two rules that nothing enforces:

1. Anything that opens a window must be followed by `special terminate`, on
   every path including the ones where you gave up. `terminate` before an
   `initialise` is harmless, so an extra one costs nothing.
2. `randomise` is irreversible. It does not change short addresses, but the
   random addresses a subsequent walk depends on are gone for good.

### Backup and restore

Everything above changes one address at a time and can be undone by typing the
opposite. Commissioning cannot: it destroys short addresses in bulk, and a bus
whose addresses have been shuffled has nothing left to tell you which fixture
used to be which. `backup` and `restore` are the pair that makes that
survivable.

They work because of one fact. Every DALI-2 unit carries an 8-byte
**identification number** at Bank 0 offset `0x0B`, and no addressing operation
changes it — INITIALISE, RANDOMISE, PROGRAM SHORT ADDRESS and a broadcast
de-address all leave it alone. Do not confuse it with the 24-bit *random
address* RANDOMISE generates, which is temporary and exists only to make the
search work. A record of which identification number held which short address is
enough to put every address back afterwards, without a second walk.

```text
backup save        # scan, and record identity -> short address for both spaces
backup status      # what is held, entry by entry
restore plan       # what it would take to match the bus to that record
restore apply      # do it
```

**Take one before anything that re-addresses.** The scan it runs is the same one
`discover` runs, it changes nothing, and it takes seconds:

```text
backup: scanning
backup: recorded 4 entries from 4 address(es)
```

Read the output for the one thing that matters, which is gear it could not
anchor:

```text
backup: 1 entry has no identification number and cannot be restored
  gear a5: id=unknown
```

That fixture will not come back on its own. Learn it now — a5 has to be
re-addressed by hand afterwards — rather than during the restore.

And the worse case, which is the quieter one:

```text
backup: 1 address(es) are contested and NOT recorded here
  gear a7: contested
backup: units sharing one short address answer as one, so no identity can be
  read through them and nothing here can put them back
backup: 'address <aN> clear' frees the gear ones for 'commission unaddressed'
```

A contested **control device** address gets the device-space counterpart:

```text
backup: 'address <dN> clear' frees the device ones for 'commission devices'
```

A device address is marked contested only when it answered with undecodable
activity, which is also what opens the contested arm of `address d<N> clear`.
Devices sharing an address can also read as silence. On 2k, two of them at d0
did. Then nothing marks the address, the backup simply misses them, and
`address d0 clear` answers `does not answer`.

The by-hand clear that worked there:

1. Load device DTR0 with `0xFF`: `raw C130FF len=24`.
2. Send SET SHORT ADDRESS twice at the shared address: `raw2 <addr>FE14 len=24`,
   with `01` for d0.
3. Run `commission devices`.

An unanchored entry is at least an entry — the address is in the record and in
`backup status`, and one fixture needs doing by hand. A contested address
produces no entry at all. One that answered undecodably is marked occupied but
not *present*, and the snapshot records only what is present. One whose
identification number collided is listed, but is left out of the record for
the same reason: it holds more than one unit and no identity to anchor either.
Nothing about those units is in the backup, including their number, so without
this line the first anyone would hear of it is a restore that puts back fewer
fixtures than went in.

#### Putting it back

`restore` puts addresses back; it does not hand them out. It matches recorded
identification numbers against gear that answers at some short address, so every
unit it is going to move must already have one. After a bulk de-address that
means `commission unaddressed` runs first — the walk gives every fixture an
arbitrary address, and the restore turns that arbitrary result back into the
addressing your configuration refers to. A recorded unit that answers nowhere is
reported as a conflict, not waited for.

`restore plan` re-scans, matches each recorded identification number to whatever
holds it now, and prints the moves:

```text
restore: 3 matched, 1 already correct, 2 move(s)
  1. gear a9 -> a2
  2. gear a4 -> a9
restore: run 'restore apply' to execute
```

`plan` is read-only, so run it as often as you like. `apply` executes the moves
as ordinary addressed `SET SHORT ADDRESS` commands and needs
`allow_commissioning: true` over TCP, exactly as `commission` does.

**`restore` opens no INITIALISE window.** That is the property to hold on to:
nothing it sends puts the bus into a state that has to be terminated, so it is
safe on a live installation and safe to interrupt.

`SET SHORT ADDRESS` has no answer, so `apply` checks each move before sending
the next: the fixture answers at its new address, nothing answers at the old
one, and the identification number read there is the one the plan moved. A
confirmed move prints `OK`. If a move fails or cannot be confirmed, it stops
there and says why — the moves after it assumed that one landed:

```text
  2/2 a4 -> a9: sent, not confirmed: the source still answers
restore apply: stopped after 1 of 2 move(s); re-run 'restore plan' to see what remains
```

Run `restore plan` again and it will plan from the bus as it now stands.

Before each move is sent, the fixture is asked to read back the address it is
about to take. A fixture that missed that load would otherwise take whatever
its register last held, so a move that does not read back is not sent at all,
and the run stops with `DTR0 did not load` instead.

Two units that need to swap addresses cannot both move directly, so the plan
stages one through a free address and places it on a later step. A swap with no
free address anywhere fails closed rather than overwriting a fixture. Anything
it cannot place safely — a unit that is not in the backup, a recorded unit that
is no longer on the bus, two units answering with the same identification number
— is listed as a conflict and left alone.

A contested address counts as taken here too, and for the same reason the
pre-scan holds it out of the free pool: something answers there, so putting a
third unit on it would make the collision worse. It is never used as a target,
never borrowed to stage a swap through, and never used to park a unit the backup
has never seen. The plan names it whether or not a move wanted it, because the
units on it are the ones nothing else in the plan can see: a recorded fixture
reported `not on bus` is often one of them. A move that wanted it says so too:

```text
restore: 2 conflict(s):
  gear a4: contested
  gear a1: target contested (4)
restore: free a contested address with 'address <aN> clear', then
'commission unaddressed', then run this again
```

That sequence is worth doing before you take the rest of the restore as final.
Clearing a4 and re-commissioning turns two units nothing could read into two
units that answer separately and read back their own identification numbers — at
which point a second `restore plan` can place them, and whatever the backup
recorded for a4 comes back. Contested **device** addresses are reserved and
reported the same way, and the plan names their counterpart:

```text
restore: free a contested d<N> with 'address <dN> clear', then 'commission
devices', then run this again
```

Devices sharing an address that read as silence are not marked at all; the
backup section above has the by-hand clear for that case.

#### Putting group membership back

Group membership is a separate verb, and usually you will not need it:

```text
restore groups            # what it would take to match the backup
restore groups apply      # do it
```

The reason it is separate is that it repairs a different accident. Group
membership lives in each gear's own memory, keyed to the gear rather than to the
address it answers on, so a commissioning walk does not disturb it — run
`restore groups` after a re-address and it will tell you there is nothing to do.
What does destroy it is a `RESET`, a driver that lost its memory, or a
group-addressed edit that emptied more than you meant.

Because the match is by identification number and the edits go to wherever each
gear answers *now*, this works on a scrambled bus and on a restored one alike.
It does not need `restore apply` to have run first. When the current and
recorded addresses differ the plan shows both:

```text
restore groups: 4 matched, 2 already correct, 2 change(s)
  1. a5 now none -> g1 g3
  2. a9 (backup a2) now g0 g1 -> g1 g4
```

Read that before applying it. This is the one part of a restore that can destroy
something a restore cannot give back: a short address you can always move again,
but a group membership only comes back from a record of what it was. If the
backup predates a regrouping you did on purpose, applying it will undo the
regrouping — which is why the plan prints the whole mask on both sides for every
fixture instead of a count of edits, and why `restore apply` never touches
groups.

Two things it will not guess at, both reported and neither written: a gear the
backup has but whose membership it never read (`no group data in backup` —
treating that silence as "no groups" would empty the gear), and a gear whose
current membership will not read back (`groups unreadable` — the additions would
be right but nothing would say which groups to leave). Afterwards each gear is
read back once and any that did not take the edits is flagged `MISMATCH`; group
commands are unacknowledged, so that read-back is the only thing that tells a
driver which took them from one which did not.

Control gear only. A control device's instance groups come back with `restore
instances`, below; its device groups are not read at all. **Scenes are not
captured at all** — nothing reads scene levels back, so a `RESET` still costs
you those.

#### Putting control-device settings back

A control device keeps each instance's own configuration: whether it is
enabled, which event scheme it reports with, its event priority and filter, and
its three instance groups. `backup save` records those too, and a separate verb
puts them back:

```text
restore instances         # what differs from the backup
restore instances apply   # write it, then read each instance back
```

The event scheme is the one to watch. An integration polls a sensor by short
address and instance number, and only scheme 2 (device/instance) events carry
both, so a sensor whose instance has slipped to another scheme still works but
leans on inference to follow its events, and the integration warns about it.
That happened on 2k: after a day of re-addressing, the Steinel's two emitting
instances were on scheme 0. Run `restore instances` after re-addressing control
devices, and after any `RESET` of one.

Like the group restore, this finds each device by identification number
wherever it answers now, and never runs as part of `restore apply`. An instance
that no longer answers, or is now a different type, is skipped and named. It
records only the generic Part 103 settings: Part 303 hold and report timers and
the like are not captured.

#### Keeping the backup somewhere else

Where a saved backup lives depends on which shell took it. The ESPHome shell
writes it to flash, so it survives a reboot, and `backup status` tells you which
you are looking at:

```text
backup: 4 entries and 5 instance setting(s), loaded from storage
```

**A backup taken by `v2.0.0`, or by `dev` before 2026-10-01, is gone.** That
is when the format went to version 2, to hold instance settings.

- A backup stored by an older build no longer loads, because the stored record
  changed size.
- An exported version-1 file is refused on import.
- After flashing, run `backup save` again.
- If you need a restore from an old backup, run it before upgrading.

That flash is the NVS partition ESPHome's default layout already provides — no
extra partition, and nothing to configure. The shell task stages the blob and
the main loop performs the write, because the preferences API belongs to the
main loop;
NVS itself is flushed on ESPHome's `flash_write_interval`, 60 s by default, or
at a clean shutdown. A `backup save` seconds before a power cut is therefore
still in RAM when the lights go out, and `backup status` after the reboot is
what tells you. Reboots and OTA updates keep it; erasing the chip does not.

**The native serial CLI has no persistent store.** A backup taken there lives
until reboot. `backup export` prints it as the script that reads it back:

```text
backup: 46 byte(s); the lines below re-import it
backup import begin
backup import 44424B31020200000000000000000A 1B2C3D4E5F60718293A4B5C6D7E8F9
backup import 0A1B2C3D4E5F60718293A4B5C6D7E8 F9
backup import end
```

Redirect that to a file and keep the file. To load it back, paste the file in.
With the shell client:

```sh
python3 /config/dali-shell backup export > /config/dali_addresses.txt
```

The chunking is not decoration — a full snapshot is 6416 hex
characters and the shell reads 80-character lines — so the export is printed in
the shape the import accepts rather than as one line you would have to break up
yourself.

While an import is open, `backup save`, `backup export`, `backup status` and
both `restore` verbs refuse and say why. That is deliberate: they share the
buffer the paste is landing in, and a `backup save` typed halfway through a
107-line paste would otherwise destroy it without a word. `backup import abort`
discards a paste that went wrong, and any line that does not parse discards it
for you — a blob missing a line in the middle can still decode into a
plausible-looking snapshot, and that snapshot moves fixtures to the wrong
addresses. Nothing an import can contain touches the backup already held: the
blob is checked end to end before a byte of it is kept.

#### What has not been proven

**The address path has run on a bus, in the version-1 format.** On 2k on
2026-09-29, these all worked, with every move confirmed:

- `backup save`, `export` and `import`
- `restore plan` and `restore apply`, including dependent moves, a swap staged
  through a spare address, and moving aside a unit the backup had never seen

On 1k, `apply` stopped at a move it could not confirm and sent nothing after
it, and a re-plan finished the job.

These have host vectors and nothing more:

- a restore planned against a contested address
- the rejection paths
- `restore groups apply`
- both `restore instances` verbs
- the instance settings `backup save` now records

`todo.md` has the procedures.

A restore is only as good as what `backup save` managed to read. A save cannot
record gear that has no short address. It warns when the bus reports any, so
give that gear an address with `commission unaddressed` and save again.

### Starting over

There is no `decommission` verb, and no single line that returns the bus to
factory addressing. The nearest sequence is a broadcast de-address followed by a
fresh walk:

```text
backup save                                # FIRST: record what is there now
config-dtr0 b set-short-address-dtr0 255   # every gear loses its short address
commission unaddressed                     # every gear gets *an* address back
restore plan                               # ...then put them back where they were
restore apply
```

Nothing in that sequence touches group membership, so there is no `restore
groups` step in it. Add one only if you also issued a `reset`.

The first line is not optional in practice. Once the second one has run, nothing
on the bus knows which fixture used to be a3, and [Backup and
restore](#backup-and-restore) is the only thing that will — so take the backup,
read its output for gear it could not anchor, and keep a copy off the device
with `backup export` if you are on the serial CLI, where it would not survive a
reboot.

Note the order. `restore` matches recorded identities against gear that answers
at some short address, so it can only run **after** the fresh walk has given
every unit one; on a bus that has just been de-addressed it finds nothing and
reports every entry missing. The walk decides which fixture gets which address
arbitrarily, and the restore is what turns that arbitrary result back into the
addressing your configuration already refers to.

Both lines need `allow_commissioning: true`, and neither is reachable from the
**DALI Command** text entity at all — which is the point: this is the pair that
an unauthenticated port should not accept from one typed line.

**Do not run this on an installation you need working.** The first line
reliably destroys the addressing of every fixture. The largest walk on record
is two units, and two units drawing the same random address has never met a
bus (see [Assigning short addresses](#assigning-short-addresses)). So a single
walk putting back a whole installation is unproven.

Until it has a hardware result, redo a bus a few fixtures at a time:

1. De-address a few with `address a<N> clear`.
2. Run `commission unaddressed`.
3. Run `restore plan` and `restore apply`.
4. Move on to the next few.

The rest stay addressed throughout.

What is safe, and usually what "redo the configuration" actually means:

- Re-grouping. Groups are independent of short addresses, so a room can be
  rebuilt entirely with `add-group` and `remove-group`, with no addressing risk
  at all.
- Re-addressing individual fixtures with `set-short-address-dtr0`, one at a time,
  verified with `scan` and `identify`.
- Adding new gear with `commission unaddressed`, which never touches what is
  already addressed.

After any of these, re-export the config and diff it against your source:

```sh
python3 /config/dali-shell export config > /config/dali_block.yaml
```

Short-address changes move `target_address`, and group changes move which
entities exist and which `member_groups` they carry. `export config` reads the
running firmware, so what it prints is what is actually in force.

## From Home Assistant instead

Everything below the shell in `dali-starter.yaml` predates it and does a fraction
of what it does. It stays for three reasons:

- A phone in Home Assistant is not a terminal. Pressing **Identify** while
  standing under a fixture beats SSHing from a ladder.
- The shell allows one session. The buttons keep working while someone else holds
  it, and while nobody holds it at all.
- The button scan and `discover` are separate implementations of the same walk.
  When a result looks wrong, running both is a real diagnostic — if they
  disagree, the disagreement is the finding.

The button workflow:

1. **Find Couplers**, then activate every physical switch within 30 s. Detected
   groups appear in **Couplers Result**. (shell: `find switches`)
2. **Scan DALI Bus** — about 50 s for 16 devices. (shell: `discover`)
   **Group Map** holds a compact group→query summary, persisted in HA, and YAML
   lines stream to the log prefixed with `YAML|`. A scan publishes ready-to-paste
   light YAML only when group discovery is complete; otherwise it keeps the
   previous map and asks you to retry.
3. Set **Target Address** (0–63) and press **Identify** to blink that fixture
   for 10 s. It goes back to the level it had before. Verify control with On /
   Off / Max / Min. (shell: `identify <addr>`)
4. **Bus Monitor** shows the last unsolicited frame. (shell: `trace on`)

To turn a saved log session into a YAML file, when the shell is not an option:

```powershell
(Select-String "YAML| " "$env:USERPROFILE\Downloads\dali-starter-logs.txt") |
  ForEach-Object { $_.Line -replace '.*YAML\| ', '' } |
  Out-File -Encoding utf8 "$env:USERPROFILE\Downloads\dali_lights.yaml"
```

Then add `dali_id:` and real names. `export config` does this in one step and
without the log-line limits.

The **DALI Command** text entity is the third route: one typed line, one result
in **DALI Command Result**. It cannot stream, so it has no `discover`, `find`,
`capture`, or `commission` — the verbs whose value is in watching them work. What
it does have it spells identically to the shell, because both resolve through the
same tables.
Due to how HA works, if you need to send last command again, add a trailing space.
Queries are all lowercase and will fail when automatically capitalised.  

## When something looks wrong

- Run the walk both ways — button scan and `discover`. A disagreement is a
  finding, not noise.
- `bus check` and `stats` for RX level, scheduler state, and fault counters.
- `queue` if commands are being dropped: a non-zero `full` or `busy` is dropped
  work, not deferred work.
- `trace on` for a live per-frame view; `capture start` … `capture export` when
  the interesting event is too fast to watch. Capture around **one command**,
  not a whole `discover`: the ring holds 128 records and a scan generates about
  1900, so all a scan leaves you is its tail. `dali_commands.md` explains how to
  read the export — in particular that `since_tx_us` runs from the end of the
  forward frame to the end of the reply, so the settling time the standard
  talks about is that number minus about 7.5 ms.
- A device that answers one scan and not the next is intermittent, not absent.
  Run `discover` more than once before concluding gear is missing or a group is
  empty — two runs disagreeing is itself the finding.
- Gear that has been physically removed stays in the group cache on purpose, so
  that a merely offline device is not dropped. `group forget <addr>` in the
  command console is the explicit way to retire it.

## Safety notes

- `config <target> reset` resets control-gear variables — and on devices like the
  Steinel HF 360 II it also wipes their proprietary memory bank. Do not issue it
  while tuning.
- Memory writes are never verified by the firmware. Read the value back.
- Input-device configuration writes are experimental: `OK` means the sequence was
  queued, not that the device accepted it.
- Set `allow_commissioning: false` once the bus is commissioned.
