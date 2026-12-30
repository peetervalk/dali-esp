# DALI Protocol Reference

> **Spelling.** DALI command names follow IEC 62386, which spells them
> **INITIALISE** and **RANDOMISE** — so those are the spellings used here, in
> the command tables, the CLI verbs (`special initialise`, `special randomise`),
> and the C identifiers that name them. Everything else in this project is
> American English: `tokenize`, `recognize`, `quantize`, and ordinary software
> initialization. The split is deliberate — a command name you cannot grep the
> standard for is worth less than internal consistency of dialect.

Frame layouts, opcode tables, and standard behaviour, mapped to what this
project implements. It is not a replacement for IEC 62386.

**Last reviewed:** 2026-10-02

For the verbs that send these frames, see `dali_commands.md`. For what has been
run against real gear, see `dali_capability_matrix.md`.

## Frame Encoding

### Standard 16-bit forward frame

```text
data = (address_byte << 8) | command_or_level_byte
bit_length = 16
```

| Target | Selector | Address byte |
|---|---:|---|
| Short DAPC | 0 | `(short_addr << 1) \| 0` |
| Short command | 1 | `(short_addr << 1) \| 1` |
| Group DAPC | 0 | `0x80 \| (group << 1) \| 0` |
| Group command | 1 | `0x80 \| (group << 1) \| 1` |
| Broadcast DAPC | 0 | `0xFE` |
| Broadcast command | 1 | `0xFF` |

Selector bit `0` selects DAPC; the second byte is then the requested arc power
level `0x00..0xFE`. `0xFF` is MASK — leave the level unchanged — and is built by
a separate path so that no level arithmetic can arrive at it accidentally.

### DALI-2 24-bit input-device frame

```text
data = (device_address_byte << 16) | (instance_byte << 8) | command_or_event
bit_length = 24
```

For short-addressed input devices, `device_address_byte = (short_addr << 1) | 1`.
Instance byte `0x00..0x1F` addresses one instance, `0xFE` addresses device-level
commands, and `0xFF` addresses all instances where supported.

A control gear and a control device may share a short address: they answer
different frame widths. The 16-bit form reaches the gear, the 24-bit form the
device.

### Send-twice and local frame gaps

Configuration commands must arrive twice inside 100 ms. The scheduler owns that
window: it keeps the local pair adjacent, waits the local forward-frame gap, and
brackets the pair from before the first blocking PHY call until after the second.
When both PHY calls succeed it reports `DALI_ERR_TIMING` if that interval
exceeded 100 ms; a PHY error takes precedence. The pre-call check avoids starting
a repeat with no remaining budget, but if the second call itself crosses the
deadline the late frame may already be on the wire before the error is reported.

Two separately typed commands cannot meet this window, which is why `raw2`
exists and why every multi-frame helper runs as one scheduler sequence rather
than as lines a user is expected to type quickly.

All locally generated forward frames share the same rounded 22 Te minimum gap
from each other. Received frames add their own gaps; see *Bus Timing*.

The halves of a pair must reach a receiver as consecutive frames. When a
decoded forward frame, or undecodable activity, arrives between ours, the
scheduler sends the whole pair again, once, and counts it in `tx_retries`; a
second split ends the step with `DALI_ERR_INTERVENED`. A backward frame between
the halves is not counted, and neither is a frame whose last edge came before
our first half ended. The PHY makes the check reliable: a frame on the wire
when the second half is due makes `dali_phy_tx()` decline, so the frame is
decoded before that half can go out. That the halves must be consecutive is
this project's reading; the standard's text has not been checked on it.

None of this is DALI-2 priority, backoff or multi-master arbitration.

### Timestamped RX observations and reply outcomes

The receive ISR still follows the buffer-first rule: it records edges into the
fixed ring, and task context decodes them. The decoder now reports an observation
containing the decode result, edge count, and first/last edge timestamps. Those
timestamps are a wrapping 32-bit microsecond clock quantized to 2 us. A successful
local transmission separately records its precise end timestamp in the TX ISR.
Unsigned deltas make attribution wrap-safe; task scheduling latency does not move
an observation into or out of a reply window.

For a transaction that expects a backward reply, the whole observation must be
attributable to a window measured from that precise TX end — the end of the
forward frame's last data bit: its first edge cannot precede the opening and
its last edge cannot exceed the 28,664 us closing. The opening is 5,500 us for
undecodable activity and 3,664 us for an observation that decoded as a complete
backward frame; see Bus Timing for why the two differ. The outcomes are
deliberately three-way rather than treating every decode failure as either a
reply or silence:

| Observation in the attributed window | Scheduler result | Meaning |
|---|---|---|
| Valid 8-bit backward frame | `DALI_OK` | Decoded reply |
| Qualified, response-like malformed waveform | `DALI_ERR_RX_ACTIVITY` | Something answered, but its byte could not be decoded |
| Malformed activity that does not meet the response-like qualification, or RX overflow | The corresponding malformed/overflow error | Ambiguous observation; abort rather than inventing an answer |
| No observation | `DALI_ERR_TIMEOUT` | Silence |
| Valid 16- or 24-bit forward frame | Intervention error | Another forward transaction occupied the reply window |

The intervention row is reachable only by a frame short enough to fit. A 24-bit
frame spans about 20.4 ms, so it has to start within 8.3 ms of our frame end,
and a DALI-2 control device waits at least 13.5 ms after any frame before it
transmits: its events never reach the row. One that starts inside the window
outlasts it and is attributed to nothing — the transaction times out while it
is on the wire, and it is routed as unsolicited once it completes. A 16-bit
forward frame that starts before about 14.9 ms, such as a DALI-1 coupler's, can
reach it.

`DALI_ERR_RX_ACTIVITY` is not a general yes response. Only the Part 102 `COMPARE`
operation maps it to YES, because overlapping affirmative backward replies may be
undecodable; silence maps to NO. `VERIFY SHORT ADDRESS`, ordinary queries, and all
other callers preserve it as an error.

The short-address scan is the one caller that neither maps it to an answer nor
aborts. IEC 62386 defines no scan of short addresses 0-63 — the standard's own
device-finding procedure is the random-address binary search, which is
collision-tolerant by construction — so the walk is this project's convention and
its handling of an undecodable address is a local design decision. It follows the
rule the standard applies to answers elsewhere: an invalid answer is neither a
value nor a "no". Such an address is recorded as `has_undecodable_activity`,
counted in `undecodable_count`, and left `present = false`:

- It is **not** reported as a discovered device, because nothing is known about it.
- It is **not** reported free. `dali_commissioning_used_mask_from_inventory()`
  reserves it, so a commissioning run cannot assign a further device onto a
  contested address.
- It does **not** abort the walk. One contested address must not cost the other
  sixty-three, and aborting would take the ESPHome boot scan and the `commission`
  pre-scan down with it.

Gear sharing a short address is the expected cause. The classification has met
one physical collision, on 2k: a driver that regained power on an occupied
address read as `contested`, with the right remedy. Two things are still
unchecked:

- the response-like thresholds, against a capture of the collision itself
- the 5.5 ms edge, against a collision, since it moved to the frame end

Units that answer in step decode as one clean reply instead. The scan catches
those through a colliding Bank 0 identity read; see `dali_commands.md`.

## Control Gear — IEC 62386-102

### Direct arc power

| Code | Meaning |
|---:|---|
| `0x00..0xFE` | DAPC level, selected by address selector bit `0` |

### Output-level instructions

| Opcode | Name |
|---:|---|
| `0x00` | OFF |
| `0x01` | UP |
| `0x02` | DOWN |
| `0x03` | STEP UP |
| `0x04` | STEP DOWN |
| `0x05` | RECALL MAX LEVEL |
| `0x06` | RECALL MIN LEVEL |
| `0x07` | STEP DOWN AND OFF |
| `0x08` | ON AND STEP UP |
| `0x09` | ENABLE DAPC SEQUENCE |
| `0x0A` | GO TO LAST ACTIVE LEVEL |
| `0x0B` | CONTINUOUS UP (62386-102:2022) |
| `0x0C` | CONTINUOUS DOWN (62386-102:2022) |
| `0x10..0x1F` | GO TO SCENE 0..15 |

`UP`/`DOWN` perform one fade step; `CONTINUOUS UP`/`DOWN` fade toward max or min
until a stop condition.

### Configuration instructions

All addressed configuration commands require send-twice scheduling. DTR0-consuming
commands either use whatever DTR0 already holds or a sequence that loads it first.

| Opcode/range | Name |
|---:|---|
| `0x20` | RESET |
| `0x21` | STORE ACTUAL LEVEL IN DTR0 |
| `0x22` | SAVE PERSISTENT VARIABLES |
| `0x23` | SET OPERATING MODE DTR0 |
| `0x24` | RESET MEMORY BANK DTR0 |
| `0x25` | IDENTIFY DEVICE |
| `0x2A..0x30` | SET MAX/MIN/FAILURE/POWER-ON/FADE/EXTENDED-FADE from DTR0 |
| `0x40..0x4F` | SET SCENE 0..15 DTR0 |
| `0x50..0x5F` | REMOVE FROM SCENE 0..15 |
| `0x60..0x6F` | ADD TO GROUP 0..15 |
| `0x70..0x7F` | REMOVE FROM GROUP 0..15 |
| `0x80` | SET SHORT ADDRESS DTR0 |
| `0x81` | ENABLE WRITE MEMORY |

### Status byte

`QUERY STATUS` returns one byte; the eight flags are decoded on both surfaces.

| Bit | Flag | Meaning |
|---:|---|---|
| 0 | `ballast-fail` | Ballast failure |
| 1 | `lamp-fail` | Lamp failure |
| 2 | `arc-on` | Lamp arc power is on |
| 3 | `limit-err` | Requested level was outside the min/max window |
| 4 | `fading` | A fade is running |
| 5 | `reset` | Gear is in its reset state |
| 6 | `no-addr` | No short address programmed |
| 7 | `power-fail` | Power failure since the last reset |

### Device-type discovery

`QUERY DEVICE TYPE` returns `0x00..0xFD` for a single type, `0xFE` when no device
type is implemented, or `0xFF` (MASK) when several are. Only the MASK result
starts `QUERY NEXT DEVICE TYPE` enumeration; each next query returns a strictly
increasing type value, and `0xFE` or no reply ends the list. The discovery
inventory retains up to four types and marks the result truncated if it sees a
fifth.

### Memory bank 0 identity

The Part 102 helper reads control-gear Bank 0 locations `0x03..0x14`: GTIN,
firmware version, the eight-byte identification number, and hardware version.
Location `0x01` is reserved and is not read; `0x02` reports the last accessible
bank and is not identity data. Bank 1 is reachable through generic byte reads but
has no common parser — its contents are optional OEM data.

`READ MEMORY LOCATION` auto-increments the device's offset cursor, so a block
read must stay atomic: an interrupted and retried read returns the bytes after
the ones asked for. Every block read therefore goes out as one scheduler
sequence. The layout has been read on real gear many times. `meminfo`, every
`backup save` and every `restore` confirmation read the identification number
at `0x0B`, and restores have matched units by it.

That is the IEC 62386-102:2014 layout. Gear built to the 2009 edition answers
QUERY VERSION NUMBER with 1, and its Bank 0 ends at `0x0E`. Its identification
number is the four bytes `0x0B`–`0x0E`, and what follows is the
manufacturer's. The identity read does not allow for it, so such gear may get
no identity at all. The layout is python-dali's; no bus here has shown such
gear. See *Bank 0 identity on 2009-edition gear* in `todo.md`.

## Special Commands

Special commands are not addressed in the normal way; every device on the bus
sees them.

| Opcode | Name | Notes |
|---:|---|---|
| `0xA1` | TERMINATE | Closes an initialise window |
| `0xA3` | DTR0 DATA | |
| `0xA5` | INITIALISE | Send twice |
| `0xA7` | RANDOMISE | Send twice |
| `0xA9` | COMPARE | Commissioning walk |
| `0xAB` | WITHDRAW | Commissioning walk |
| `0xAD` | PING | |
| `0xB1`/`0xB3`/`0xB5` | SEARCH ADDRH/M/L | Commissioning walk |
| `0xB7` | PROGRAM SHORT ADDRESS | Commissioning walk |
| `0xB9` | VERIFY SHORT ADDRESS | |
| `0xBB` | QUERY SHORT ADDRESS | |
| `0xC1` | ENABLE DEVICE TYPE | Applies to the next frame only |
| `0xC3` | DTR1 DATA | |
| `0xC5` | DTR2 DATA | |
| `0xC7` | WRITE MEMORY LOCATION | |
| `0xC9` | WRITE MEMORY LOCATION NO REPLY | |

`ENABLE DEVICE TYPE` qualifies only the frame immediately after it. Any
device-type-specific command must therefore travel with its enable in one
sequence — two separately issued lines are not adjacent on the bus.

Opcode `0xC1` is reused across parts: here it is a Part 102 special opcode, and
as the first byte of a 24-bit frame it is the Part 103 special-command address.
See Cross-Part Interference.

## Control Devices — IEC 62386-103

Input devices use instance types, not control-gear DT numbers: Part 301 defines
push-button instance type 1, Part 303 occupancy type 3, and Part 304 light-sensor
type 4.

Commands marked "twice" require two identical addressed frames inside the
send-twice window. A DTR load is a separate 24-bit special command and is not
itself duplicated.

### Instance byte

The second byte of an addressed 24-bit control-device frame selects which
instances act on it:

| Instance byte | Selects | Built here |
|---|---|---|
| `000IIIII` | instance number I, 0-31 | yes |
| `100GGGGG` | every instance in instance group G | yes, `g<G>` in `iquery`/`iconfig` |
| `110TTTTT` | every instance of type T | yes, `t<T>` in `iquery`/`iconfig` |
| `0xFF` | every instance | yes, `all` |
| `0xFE` | the device itself (device-level commands) | yes, by the device builders |
| `001xxxxx`, `101xxxxx`, `011xxxxx`, `0xFC`, `0xFD` | feature forms: on an instance number, group or type, on the device, and broadcast | no |

Neither source is the standard text. TI's Part 103 decoder
(`DALI_ControlDevice_InstCheck` in the MSPM0 SDK) decodes the number, group,
type and broadcast forms exactly so, and python-dali 1.0 encodes them so. TI's
number branch is buggy (its mask is always 0); the group and type branches are
what this table relies on. Not yet exercised on a bus.

The feature forms rest on python-dali alone. This table gave feature-on-type as
`111xxxxx` until 2026-12-02, from memory. That cannot be right, because
`0xFC`–`0xFF` sit inside it.

A query through a group, type or broadcast selector draws one reply per
selected instance, and those collide. `dali_build_instance_command()` accepts
every form above except the feature forms; the device byte has its own
builder.

### Generic instance configuration

| Opcode | Command | DTR | Sends |
|---:|---|---|---:|
| `0x61` | SET EVENT PRIORITY | DTR0 | twice |
| `0x62` | ENABLE INSTANCE | none | twice |
| `0x63` | DISABLE INSTANCE | none | twice |
| `0x64` | SET PRIMARY INSTANCE GROUP | DTR0 | twice |
| `0x65` | SET INSTANCE GROUP 1 | DTR0 | twice |
| `0x66` | SET INSTANCE GROUP 2 | DTR0 | twice |
| `0x67` | SET EVENT SCHEME | DTR0 | twice |
| `0x68` | SET EVENT FILTER | DTR2:DTR1:DTR0 | twice |
| `0x69` | SET INSTANCE TYPE | DTR0 | twice |
| `0x6A` | SET INSTANCE CONFIGURATION | DTR0 and DTR2:DTR1 | twice |

Opcodes `0x6E`, `0x6F`, and `0x70` are reserved in Part 103:2022. They are not
generic report-timer, hysteresis, or deadtime setters.

### Generic instance queries

Single-send commands expecting an 8-bit backward frame. Queries addressed to the
device rather than to one of its instances are under Device-level commands below.

| Instance byte | Opcode | Query |
|---:|---:|---|
| instance | `0x80` | QUERY INSTANCE TYPE |
| instance | `0x81` | QUERY RESOLUTION |
| instance | `0x82` | QUERY INSTANCE ERROR |
| instance | `0x83` | QUERY INSTANCE STATUS |
| instance | `0x84` | QUERY EVENT PRIORITY |
| instance | `0x86` | QUERY INSTANCE ENABLED |
| instance | `0x88` | QUERY PRIMARY INSTANCE GROUP |
| instance | `0x89` | QUERY INSTANCE GROUP 1 |
| instance | `0x8A` | QUERY INSTANCE GROUP 2 |
| instance | `0x8B` | QUERY EVENT SCHEME |
| instance | `0x8C` | QUERY INPUT VALUE |
| instance | `0x8D` | QUERY INPUT VALUE LATCH |
| feature selector | `0x8E` | QUERY FEATURE TYPE — not implemented |
| feature selector | `0x8F` | QUERY NEXT FEATURE TYPE — not implemented |
| instance | `0x90` | QUERY EVENT FILTER 0-7 |
| instance | `0x91` | QUERY EVENT FILTER 8-15 |
| instance | `0x92` | QUERY EVENT FILTER 16-23 |
| instance | `0x93` | QUERY INSTANCE CONFIGURATION — DTR0 selects, DTR2:DTR1 hold the result |
| instance | `0x94` | QUERY AVAILABLE INSTANCE TYPES — DTR2:DTR1:DTR0 complete the 32-bit result |


Feature queries stay unexposed until the addressing layer can encode Part 103
feature selectors. The `0x93` and `0x94` builders construct only the addressed
query frame; a complete typed operation must keep the query and its dependent DTR
reads atomic.

### Device-level commands

Instance byte `0xFE` addresses the control device itself rather than one of its
instances. Configuration commands at this level are send-twice; queries are
single-send.

| Opcode | Command | Sends |
|---:|---|---|
| `0x00` | IDENTIFY DEVICE — not implemented | twice |
| `0x01` | RESET POWER CYCLE SEEN — not implemented | twice |
| `0x10` | RESET — not implemented | twice |
| `0x11` | RESET MEMORY BANK, bank in DTR0 — not implemented | twice |
| `0x14` | SET SHORT ADDRESS DTR0 — DTR0 holds the raw address, `0xFF` for none; see Part 103 special commands | twice |
| `0x15` | ENABLE WRITE MEMORY | twice |
| `0x16`/`0x17` | ENABLE / DISABLE APPLICATION CONTROLLER — not implemented | twice |
| `0x18` | SET OPERATING MODE, mode in DTR0 — not implemented | twice |
| `0x19`/`0x1A` | ADD TO DEVICE GROUPS 0-15 / 16-31, mask in DTR2:DTR1 — not implemented | twice |
| `0x1B`/`0x1C` | REMOVE FROM DEVICE GROUPS 0-15 / 16-31, mask in DTR2:DTR1 — not implemented | twice |
| `0x1D` | START QUIESCENT MODE | twice |
| `0x1E` | STOP QUIESCENT MODE | twice |
| `0x1F`/`0x20` | ENABLE / DISABLE POWER CYCLE NOTIFICATION — not implemented | twice |
| `0x21` | SAVE PERSISTENT VARIABLES — not implemented | twice |
| `0x30` | QUERY DEVICE STATUS — not implemented | reply |
| `0x31` | QUERY APPLICATION CONTROLLER ERROR — not implemented | reply |
| `0x32` | QUERY INPUT DEVICE ERROR — not implemented | reply |
| `0x33` | QUERY MISSING SHORT ADDRESS — not implemented | reply |
| `0x34` | QUERY VERSION NUMBER — not implemented | reply |
| `0x35` | QUERY NUMBER OF INSTANCES | reply |
| `0x36`/`0x37`/`0x38` | QUERY CONTENT DTR0/DTR1/DTR2 | reply |
| `0x39`/`0x3A`/`0x3B` | QUERY RANDOM ADDRESS H/M/L — not implemented | reply |
| `0x3C` | READ MEMORY LOCATION — bank in DTR1, offset in DTR0 | reply |
| `0x3D` | QUERY APPLICATION CONTROL ENABLED — not implemented | reply |
| `0x3E` | QUERY OPERATING MODE — not implemented | reply |
| `0x3F` | QUERY MANUFACTURER SPECIFIC MODE — not implemented | reply |
| `0x40` | QUERY QUIESCENT MODE — not implemented | reply |
| `0x41`–`0x44` | QUERY DEVICE GROUPS 0-7 / 8-15 / 16-23 / 24-31 — not implemented | reply |
| `0x45` | QUERY POWER CYCLE NOTIFICATION — not implemented | reply |
| `0x46` | QUERY DEVICE CAPABILITIES — not implemented | reply |
| `0x47` | QUERY EXTENDED VERSION NUMBER, reads DTR0 — not implemented | reply |
| `0x48` | QUERY RESET STATE — not implemented | reply |

Sources, none of them the standard text:

- **The device-group, missing-address, quiescent-mode and device-status
  rows** come from TI's MSPM0 device firmware and python-dali 1.0. `esp_dali`
  also agrees on `0x30`, `0x33` and `0x41`–`0x44`. See `project_log.md`,
  2026-09-29 and 2026-12-02.
- **In the group commands, DTR1 is the low byte of the mask.** TI says so;
  python-dali names both DTRs without saying which is low.
- **The QUERY DEVICE STATUS bits** are the same in TI and python-dali: 0
  input-device error, 1 quiescent mode, 2 missing short address, 3 application
  active, 4 application-controller error, 5 power cycle seen, 6 reset state.
- **The other not-implemented rows** rest on python-dali alone. TI also routes
  `0x3F` to QUERY MANUFACTURER SPECIFIC MODE.
- **QUERY DEVICE CAPABILITIES' bits,** in python-dali: 0 application controller
  present, 1 more than zero instances, 2 application controller always active.

Quiescent mode suppresses a control device's own bus activity — event frames
above all — until `STOP QUIESCENT MODE` releases it. It matters beyond
commissioning: any operation wanting a quiet bus, such as a scan, a memory block
read, or DT8 bring-up, competes with sensor traffic otherwise. Espressif's
`esp_dali` records that some Part 102 gear mis-decode 24-bit event frames as DAPC
brightness commands, which would make an unquiesced sensor a visible fault rather
than only noise. Unverified here. TI's device firmware also ends quiescent mode
on its own 15 minutes after the last `START`; nothing here shows whether the
Steinel does.

Device address byte `0xFF` addresses all control devices.
`dali_build_device_broadcast_command()` builds that form;
`dali_build_device_command()` still takes a short address and still rejects
anything at or above 64, because 0xFF is an address *byte*, not an address.
Both accept any 24-bit device command, queries included — a broadcast query
collides by construction, which the operator surfaces warn about rather than the
builder forbidding it.

`quiescent on|off <addr|all>` is the verb on both front ends. On 2k, `quiescent
on all` silenced the Steinel's events for a whole walk, and `off all` released
it. Without QUERY QUIESCENT MODE, the silence is the only read-back.

### Part 103 special commands

Part 103 has its own special-command space, distinct from the Part 102 specials
above. The frame is 24-bit with a fixed first byte, the opcode in the second, and
the parameter in the third:

```text
data = (0xC1 << 16) | (special_opcode << 8) | parameter
```

| Opcode | Name | Notes |
|---:|---|---|
| `0x00` | TERMINATE | Closes a Part 103 initialise window |
| `0x01` | INITIALISE | Send twice; `0xFF` all, `0x7F` unaddressed, `0x00`–`0x3F` one device (below) |
| `0x02` | RANDOMISE | Send twice |
| `0x03` | COMPARE | |
| `0x04` | WITHDRAW | |
| `0x05`/`0x06`/`0x07` | SEARCH ADDRH/M/L | |
| `0x08` | PROGRAM SHORT ADDRESS | Raw 6-bit address |
| `0x09` | VERIFY SHORT ADDRESS | Raw 6-bit address |
| `0x0A` | QUERY SHORT ADDRESS | Replies with the raw address, `0xFF` for none |
| `0x20` | WRITE MEMORY LOCATION | |
| `0x21` | WRITE MEMORY LOCATION - NO REPLY | |
| `0x30`/`0x31`/`0x32` | DTR0/DTR1/DTR2 DATA | |
| `0x33` | SEND TESTFRAME — not implemented | The frame comes from DTR0–DTR2. python-dali alone, which does not document the parameter |

Three more specials take a first byte of their own, with two data bytes after
it. None is implemented. TI's device firmware and python-dali both give them:

| First byte | Name |
|---:|---|
| `0xC5` | DIRECT WRITE MEMORY |
| `0xC7` | DTR1:DTR0 |
| `0xC9` | DTR2:DTR1 |

Every other row is implemented. The addressing specials, `0x00`–`0x0A`, are built by
`dali_build_device_special()` with `DALI_CMD_FRAME_24BIT_SPECIAL` as the frame
kind, and `dali_device_commissioning` runs them as `commission devices`; the
DTR loads and memory writes have their own builders,
`dali_build_control_device_dtr_data()` and
`dali_cmd_control_device_write_memory_location*()`. `TERMINATE` came first, on
2026-08-26, because control-*gear* commissioning needs it — see Cross-Part
Interference.

On the bus:

- `DTR0`/`DTR1 DATA` have run inside every device-space Bank 0 read;
  `discover` has read device identities through them on 2k.
- The addressing specials ran in `commission devices` on 2k on 2026-09-29: it
  found and programmed two unaddressed devices with TERMINATE, INITIALISE,
  RANDOMISE, the SEARCHADDR loads, COMPARE, PROGRAM SHORT ADDRESS, VERIFY and
  WITHDRAW.
- The memory writes, `0x20` and `0x21`, have no hardware result recorded here.

**Every Part 103 address parameter is raw.** Only Part 102 encodes an address
as `(short_addr << 1) | 1`, and using that form here silently does the wrong
thing:

- `PROGRAM SHORT ADDRESS` takes the **raw 6-bit address** `0..63`, and `0xFF`
  for none. The Part 102 special of the same name takes `(short_addr << 1) | 1`,
  so sending that encoding to a control device programs address `2n + 1`.
  `VERIFY SHORT ADDRESS` and the reply to `QUERY SHORT ADDRESS` are raw too.
  `esp_dali` and TI's device firmware agree.
- The device-level `SET SHORT ADDRESS DTR0` (`0x14`, above) reads DTR0 raw:
  `0..63`, `0xFF` clears. Hardware-verified on 2k on 2026-09-29, where the old
  `(a << 1) | 1` value, DTR0 = 5 for d2, put a device on d5. TI's firmware and
  Tasmota agree.
- `INITIALISE`'s parameter is a selector: `0xFF` every device, `0x7F` devices
  without a short address, `0x00`–`0x3F` the one device holding that address.
  Part 102 uses `0x00` for all gear and `0xFF` for unaddressed gear, so no value
  carries over. This stack sent `0x00`, from `esp_dali`, until 2026-09-29, when
  it found neither of two unaddressed devices on 2k. Beckhoff's
  `FB_DALI103Initialise`, TI's device firmware and python-dali 1.0 all give
  `0x7F` and `0xFF`, and on 2k `0x7F` found both. Hardware-verified.

Opcode values were transcribed from Espressif's `esp_dali`. TI's MSPM0 SDK
routes every one of them to the same command in its Part 103 device firmware
(`project_log.md`, 2026-09-29), and python-dali 1.0 defines each one the same
way (2026-12-02). None of the three is the standard text.

### Part 301 push button — instance type 1

| Opcode | Command | DTR | Sends |
|---:|---|---|---|
| `0x00` | SET SHORT TIMER | DTR0 | twice |
| `0x01` | SET DOUBLE TIMER | DTR0 | twice |
| `0x02` | SET REPEAT TIMER | DTR0 | twice |
| `0x03` | SET STUCK TIMER | DTR0 | twice |
| `0x0A` | QUERY SHORT TIMER | none | reply |
| `0x0B` | QUERY SHORT TIMER MIN | none | reply |
| `0x0C` | QUERY DOUBLE TIMER | none | reply |
| `0x0D` | QUERY DOUBLE TIMER MIN | none | reply |
| `0x0E` | QUERY REPEAT TIMER | none | reply |
| `0x0F` | QUERY STUCK TIMER | none | reply |

Short, double, and repeat timers use 20 ms units; the stuck timer uses 1 s units.
A device may reject a value below its own reported physical minimum even when the
value is inside the standard-wide range.

### Part 303 occupancy sensor — instance type 3

| Opcode | Command | DTR | Sends |
|---:|---|---|---|
| `0x20` | CATCH MOVEMENT | none | once |
| `0x21` | SET HOLD TIMER | DTR0 | twice |
| `0x22` | SET REPORT TIMER | DTR0 | twice |
| `0x23` | SET DEADTIME TIMER | DTR0 | twice |
| `0x24` | CANCEL HOLD TIMER | none | once |
| `0x25` | SET DETECTION RANGE | DTR0 | twice |
| `0x26` | SET SENSITIVITY | DTR0 | twice |
| `0x29` | QUERY INSTANCE CAPABILITIES | none | reply |
| `0x2A` | QUERY DETECTION RANGE | none | reply |
| `0x2B` | QUERY SENSITIVITY | none | reply |
| `0x2C` | QUERY DEADTIME TIMER | none | reply |
| `0x2D` | QUERY HOLD TIMER | none | reply |
| `0x2E` | QUERY REPORT TIMER | none | reply |
| `0x2F` | QUERY CATCHING | none | reply |

Hold, report, and deadtime use 10 s, 1 s, and 50 ms units respectively. Opcodes
`0x25`, `0x26`, and `0x29..0x2B` are the 62386-303:2017/AMD1:2024 additions and
can be capability-dependent.

Occupancy output is bit-replicated: `0` unoccupied, `85` movement, `170` present,
`255` present and moving.

Event information. Bits 4–9 are clear.

| Bit | Set | Clear |
|---:|---|---|
| 0 | movement | no movement |
| 1 | occupied | vacant |
| 2 | repeat, from the report timer | not a repeat |
| 3 | movement sensor | presence sensor |

Event filter, the bits SET EVENT FILTER takes in DTR0:

| Bit | Enables |
|---:|---|
| `0x01` | occupied |
| `0x02` | vacant |
| `0x04` | repeat |
| `0x08` | movement |
| `0x10` | no movement |

Both tables are python-dali 1.0's. The bus agrees as far as it goes:

- The Steinel's report-timer frame, every 30 s, carries `0x00C`: vacant, no
  movement, repeat, from a movement sensor.
- Its filter reads `0x07`, which turns movement events off.

The standard's tables have not been read. See `project_log.md`, 2026-12-02.

### Part 304 light sensor — instance type 4

| Opcode | Command | DTR | Sends |
|---:|---|---|---|
| `0x30` | SET REPORT TIMER | DTR0 | twice |
| `0x31` | SET HYSTERESIS | DTR0 | twice |
| `0x32` | SET DEADTIME TIMER | DTR0 | twice |
| `0x33` | SET HYSTERESIS MIN | DTR0 | twice |
| `0x3C` | QUERY HYSTERESIS MIN | none | reply |
| `0x3D` | QUERY DEADTIME TIMER | none | reply |
| `0x3E` | QUERY REPORT TIMER | none | reply |
| `0x3F` | QUERY HYSTERESIS | none | reply |

Report and deadtime use 1 s and 50 ms units. Hysteresis is a percentage `0..25`;
`hysteresisMin` is the absolute minimum band height in input-value units, not a
generic deadband.

## Cross-Part Interference

Control gear and control devices share one bus, and each part's commissioning
sequence can disturb the other's. Timestamped reply attribution does not solve
this on its own. Gear commissioning now brackets itself with broadcast
`START`/`STOP QUIESCENT MODE`, which stops a conforming control device from
transmitting into a COMPARE reply window; the same commands are available by hand
as the `quiescent` verb. What that does not cover: a device that never received
the broadcast, and the reverse direction below. It is recorded because it is a
plausible explanation for phantom devices in a mixed-installation binary search,
and because it is separate from the COMPARE collision problem rather than another
face of it. Walks carrying the bracket have run on 2k, a mixed bus, but nothing
there would have interfered without it. So no bus has yet shown it preventing
anything.

`0xC1` means two things depending on frame width. As a Part 102 special opcode it
is `ENABLE DEVICE TYPE`; as the first byte of a 24-bit frame it is the Part 103
special-command address. Gear sitting in an initialise window can therefore act
on the Part 103 special frames that a control-device commissioning run emits.

The reverse also holds. A control device that observes a Part 102 `INITIALISE`
can enter its own addressing state, generate a random address, and answer Part
102 `COMPARE` — appearing in the search as gear that is not there.

Espressif's `esp_dali` brackets each part's commissioning with the other part's
`TERMINATE`, repeats that `TERMINATE` after `INITIALISE` because a device can
re-enter the state, and holds control devices in quiescent mode across the whole
run. Its comments name a Steinel DLS-203-P as the device that forced this
handling. Unverified here.

**Implemented for the gear direction on 2026-08-26.** `commission unaddressed`
now sends a Part 103 `TERMINATE` three times: before `INITIALISE`, again
immediately after the opening sequence, and once more in the cleanup unwind. The
second is the one that earns its place — the addressing state being closed is one
the Part 102 `INITIALISE` itself can open, so closing it beforehand proves
nothing. It is opt-in through `DaliCommissioningOptions.terminate_control_devices`
and is hardening rather than a precondition: a failure is recorded and the run
continues, the same call quiescence makes.

That second send carries a known tension, recorded rather than hidden. It is a
`0xC1`-prefixed frame transmitted while control gear is in an initialise window,
which is exactly the direction of interference described above. Gear that
mis-frames the 24-bit special as 16-bit would read `ENABLE DEVICE TYPE 0`, which
qualifies only the frame immediately after it; the frames that follow here are
specials, which are not device-type-qualified, so a stray enable expires without
effect. The trade is a bounded, argued risk against a phantom device that gets a
short address programmed into nothing. Neither half has been seen on a bus.

The reverse direction is implemented too. `commission devices` sends a Part 102
`TERMINATE` before its `INITIALISE`, again immediately after it, and in the
cleanup unwind (`DaliDeviceCommissioningOptions.terminate_control_gear`): gear
left in an addressing window, or put in one by misframing the `0xC1` specials,
would otherwise act on them. It went out in the `commission devices` walk on
2k. Whether it prevented anything cannot be read from that bus.

## Event Frames

`dali_event` keeps unsolicited frames raw-first. For Part 103 24-bit input-device
traffic it rejects command frames (`bit 16 = 1`), preserves all ten
event-information bits (`bits 9:0`), and decodes the five standard source schemes:

| Source scheme | Encoded source fields |
|---|---|
| Instance | instance type, instance number |
| Device | device short address, instance type |
| Device/Instance | device short address, instance number |
| Device Group | device-group number, instance type |
| Instance Group | instance-group number, instance type |

Device/Instance frames carry no instance type; it has to come from discovery or
configuration rather than be inferred from the event value. Power notifications
use the reserved Part 103 prefix and are represented as a separate frame kind.

### Which instance sent it

An integration polls a sensor by (short address, instance number), and only a
Device/Instance event carries that pair. `dali_event_source` answers "could this
event have come from the instance at (A, I)?" for every scheme:

| Scheme | Carries | Matches (A, I) when |
|---|---|---|
| 2 device/instance | address, instance | both equal: exact |
| 1 device | address, type | address equals, type fits |
| 0 instance | type, instance | instance equals, type fits |
| 3 device group | device group, type | the device is in the group, type fits |
| 4 instance group | instance group, type | the group is one of the instance's three, type fits |

"Fits" uses a profile read from the instance itself — QUERY INSTANCE TYPE,
QUERY EVENT SCHEME and the three instance-group queries — and anything the
profile does not hold counts as fitting. An event only prompts a poll, and the
poll supplies the value, so matching too widely costs queries while matching too
narrowly leaves a sensor on its poll interval. The profile's own scheme is never
used to exclude: an event in an unexpected scheme is the sign that the scheme
changed, and the caller reads the profile again. Device groups are not read yet,
so a device-group event fits every instance whose type fits.

Part 301 push-button event information uses sparse standard values:

| Value | Event |
|---:|---|
| `0x000` | released |
| `0x001` | pressed |
| `0x002` | short press |
| `0x005` | double press |
| `0x009` | long press start |
| `0x00B` | long press repeat |
| `0x00C` | long press stop |
| `0x00E` | button free |
| `0x00F` | button stuck |

### Legacy DALI-1 coupler frames

```text
data = (target_address_byte << 8) | command_or_level_byte
```

Legacy frames identify the target and action, not the source coupler or button.
Existing BF6 couplers use this mode successfully; the ESP32 follows the frames,
with no dispatch rule, and syncs Home Assistant state.

## Vendor Opcodes

Lunatone documents these for its DALI-2 sensor instances. They are 24-bit
instance frames but not generic Part 103 commands, which is why they stay out of
`dali_protocol` metadata and live in `dali_lunatone`. Untested on hardware here.

| Opcode | Name | Response |
|---:|---|---|
| `0x40` | LUNATONE QUERY VALUE MULTIPLICATOR | `UINT8` |
| `0x41` | LUNATONE QUERY VALUE DIVISOR | `UINT8` |
| `0x42` | LUNATONE QUERY OFFSET MSB | `UINT8` |
| `0x43` | LUNATONE QUERY OFFSET LSB | `UINT8` |
| `0x44` | LUNATONE QUERY OFFSET MULTIPLICATOR | `UINT8` |
| `0x45` | LUNATONE QUERY OFFSET DIVISOR | `UINT8` |
| `0x46` | LUNATONE QUERY UNIT | `UINT8` |

Steinel HF 360 II memory-bank layout and its tuning workflow are in
`steinel_bank2_reference.md`.

## Device Type Coverage

| DT | Standard | Status |
|---:|---|---|
| DT6 | IEC 62386-207 | Implemented (`dali_gear_dt6`) |
| DT8 | IEC 62386-209 | Implemented (`dali_gear_dt8`) |
| DT1 | IEC 62386-202 | Not implemented; add following the DT6/DT8 pattern |

## Bus Timing

| Parameter | Value |
|---|---|
| GPTIMER tick | 104 us |
| Bit period | ~833.3 us |
| Half-bit period | ~416.7 us |
| TX stop bits, held idle before the PHY reports TX complete | 1.664 ms (4 half-bits) |
| TX-to-RX settle suppression, from TX complete | 2 ms |
| Reply-window reference | End of the forward frame's last data bit |
| Attribution opens — undecodable activity | 5.5 ms after the frame end |
| Attribution opens — decoded backward frame | 3.664 ms after the frame end |
| Timestamped reply attribution closes | 28.664 ms after the frame end |
| Scheduler reply wait after TX handoff | 25 ms |
| Retry hold-off after an expired reply window | 11.163 ms (11 bit periods + 2 ms), from the timeout |
| Gap before our next forward frame, after our own | 22 Te (9.174 ms), from our own TX complete |
| Gap after a reply to our own query | 22 Te from its end, counted as its last edge plus one half-bit: 9.591 ms from the last edge (`DALI_AFTER_REPLY_GAP_US`) |
| Gap after any other received frame | 13.5 ms from its stop condition, 2 ms after its last falling edge: 15.083 ms from the last edge (`DALI_AFTER_FOREIGN_FRAME_GAP_US`) |
| TX declined while RX is unreported | `DALI_ERR_BUS_ACTIVE` while undecoded edges are under 15.083 ms old |
| Idle required before transmitting | 2 bit periods (1.666 ms) since the RX ISR's last edge, with the line high now; polled only when the stamp cannot decide |
| Stuck bus, before transmitting | Low and no edge for 40 bit periods (33.3 ms): reported at once, or after polling that long |
| RX frame end | 1.25 ms (1.5 bit periods) without an edge |
| Send-twice window | 100 ms |
| Post-RANDOMISE settle, before the first COMPARE | 100 ms |

Every row above except the last is frame-level timing the PHY and scheduler
enforce. The PHY stamps the frame end when the first stop half-bit goes out,
which is where IEC 62386-101 starts the forward-to-backward settling time, and
reports the transmission complete only after the stop bits. The 2 ms handoff
suppression plus the 25 ms reply wait, counted from that completion, gives the
28.664 ms attribution close; observations are accepted by their captured edge
timestamps, not by when task context delivers them.

Until 2026-09-25 every edge was measured from the completion instead, 1.664 ms
later, which put the undecodable open edge 1.664 ms past the standard's minimum
and discarded collisions from gear answering early in the conformant range.

The frame-end reference is this project's reading of IEC 62386-101, not a
quoted clause; the text has not been checked on this point. The bus supports
it: every driver measured on either installation answers inside 5.5–10.5 ms of
the frame end, while measured from after the stop bits four 1k drivers answer
below the minimum. The reasoning is in `project_log.md` (*Stack review* and its
follow-up). Backward compatibility argues the same way: AN1220 and `esp_dali`
put DALI-1's 7–22 Te reply after the stop bits, 4.58–10.83 ms from the last
data bit, and 5.5–10.5 ms nests inside that only when measured from the frame
end (`project_log.md`, 2026-09-29).

A DALI-2 control device waits 13.5, 14.9, 16.3, 17.9 or 19.5 ms after the last
frame on the wire, whoever sent it, for priorities 1–5, in TI's device
firmware. DALI-1 wanted 22 Te after a backward frame. The two received-frame
gaps above follow those two references:

- **After a reply to our own query,** 22 Te. That covers a decoded backward
  frame the reply window accepted, and undecodable activity it claimed, such
  as several gear answering COMPARE.
- **After anything else,** priority 1's 13.5 ms, from the stop condition as
  TI detects it: 2 ms after the frame's last falling edge, which is one
  half-bit before its last edge. That covers an event, another master's
  command, a backward frame that answered someone else, and activity no window
  claimed. Before, our frame followed an event by as little as 1.7 ms, under
  the 2.4 ms an emitter needs to see its own stop condition.

The scheduler arms each gap when the RX observation reaches it, and a gap only
ever extends the hold already armed. A frame the decoder has not finished is
invisible to the scheduler, so the PHY covers it. `dali_phy_tx()` sends nothing
and returns `DALI_ERR_BUS_ACTIVE` while the ring holds edges, or a frame is
half-assembled, and the newest edge is under 15.083 ms old. The scheduler keeps
the step without spending a retry, and the next pass of the DALI task decodes
the frame and arms its gap. `stats` counts each declined pass as `TX deferred
(RX)`. A frame held for the whole of a 24-bit event is declined on several
passes, so the counter reads higher than the number of frames held.

After a reply to our own query the gap is 22 Te, shorter than any DALI-2
device's wait. So queries sent back to back hold event sources off until the
run ends. On 2k, 150 in a row delayed two Steinel events by up to 0.82 s.

This is spacing, not arbitration. Our frame still goes out at the shortest
DALI-2 gap, with no priority of its own, no randomisation within the range, and
no collision detection; see *Priority, collisions and the send-twice pair* in
`todo.md`. Nothing here checks the standard's text; the figures are TI's and
AN1220's.

dali-drivers, python-dali's interface layer, gives one reading of which
priority a controller's frames take:

- The first frame of a transaction goes at a priority from 2 to 5, 5 by
  default.
- Every later frame of it goes at priority 1, "forming an IEC 62386-101 §9.3
  transaction".
- IEC 62386-103 §9.14 is named for choosing the priority.

On that reading, the short gap belongs inside one `DaliSequence` only. Each new
sequence would wait its own priority's settle, and a priority-4 event could go
out between two of them. It is a library's reading, not the text; see
`project_log.md`, 2026-12-02.

The open edge has been two values since 2026-08-25, and which one applies is
decided by whether the observation decoded. `DALI_REPLY_WINDOW_OPEN_US`
(5,500 us) is the standard's minimum settling time and guards *undecodable*
activity, because that is the path `COMPARE` reads as YES and where a wrong call
invents gear. `DALI_REPLY_WINDOW_OPEN_DECODED_US` is derived — the stop bits
plus `DALI_SETTLE_MS` — and applies to a complete 8-bit backward frame,
which carries none of that ambiguity while a query is outstanding: the local
16-bit transmission cannot decode as one, ringing cannot, and another master's
forward frame decodes at its own width — caught by the intervening-frame branch
when it fits the window, and attributed to nothing when it does not. What is
left is the PHY's own RX suppression, which is exactly that sum. Deriving rather than
choosing it is deliberate — a 1k-site DT6 driver varies by 1.7 ms between
consecutive queries, so any hand-picked margin gets overtaken. The RANDOMISE
settle is a commissioning-sequence delay in
`dali_commissioning`, raised from 15 ms on 2026-08-24 to match the figure
Espressif's `esp_dali` attributes to IEC 62386-102 §11.3. It is unconfirmed
against the standard text, but every commissioning walk on 2k and 1k since
2026-09-03 has used it. `commission devices` uses the same 100 ms. python-dali
waits 100 ms after the Part 102 RANDOMISE and 200 ms after the Part 103 one,
and cites nothing for either.

## Sources

- IEC 62386-103:2022 — https://webstore.iec.ch/en/publication/67776
- IEC 62386-301:2017 — https://webstore.iec.ch/en/publication/28605
- IEC 62386-303:2017+AMD1:2024 — https://webstore.iec.ch/en/publication/94036
- IEC 62386-304:2017+AMD1:2024 — https://webstore.iec.ch/en/publication/94037
- Microchip DALI command table —
  https://onlinedocs.microchip.com/oxy/GUID-0CDBB4BA-5972-4F58-98B2-3F0408F3E10B-en-US-1/GUID-DA5EBBA5-6A56-4135-AF78-FB1F780EF475.html
- Microchip TB3200 — https://ww1.microchip.com/downloads/en/Appnotes/90003200A.pdf
- Espressif DALI driver timing notes —
  https://docs.espressif.com/projects/esp-iot-solution/en/latest/electrical_lighting_solution/dali.html
- Espressif `esp_dali` component (Apache-2.0), source of the Part 103 device and
  special opcode values and the cross-part interference notes —
  https://github.com/espressif/esp-iot-solution/tree/master/components/dali
- TI MSPM0 SDK 2.11 DALI middleware (BSD-3-Clause): a Part 103/303 control
  device and Part 102/207 gear, the device-side cross-check for the Part 103
  opcodes and encodings, and the DALI-2 settle and collision timings —
  https://www.ti.com/tool/MSPM0-SDK; user's guide
  https://software-dl.ti.com/msp430/esd/MSPM0-SDK/2_10_00_04/docs/english/middleware/dali/doc_guide/doc_guide-srcs/MSPM0_DALI_Users_Guide.html
- Silicon Labs AN1220, DALI Communication Using the EFR32 (DALI-1 frame
  timing) —
  https://www.silabs.com/documents/public/application-notes/an1220-efr32-dali.pdf
- Beckhoff DALI frame timing and send-twice —
  https://infosys.beckhoff.com/content/1033/tcplclib_tc3_dali/12346803211.html
- Beckhoff DALI-2 Query Input Value —
  https://infosys.beckhoff.com/content/1033/tcplclib_tc2_dali/4346134027.html
- Lunatone DALI-2 instance guide —
  https://www.lunatone.com/wp-content/uploads/2021/10/DALI-2_Instance-Guide_EN_M0024.pdf
- Lunatone DALI-2 sensor instances —
  https://www.lunatone.com/wp-content/uploads/2022/11/Lunatone_DALI-2_Sensor_Instances_EN_M0026.pdf
- Steinel DALI-2 interface description —
  https://www.steinel.de/out/media/interfacedoc/94546_DALI-2%20Interface%20Description_V1.5.pdf
- python-dali 1.0a3 (LGPL-3.0-or-later): a controller-side library, read as
  the second source for Part 103 device commands, the Part 303 event
  information, the feature selectors and the 2009 Bank 0 layout. Values only,
  never code — https://github.com/sde1000/python-dali
- dali-drivers 1.0a5 (LGPL-3.0-or-later): python-dali's interface drivers,
  among them Lunatone's LUBA protocol, and the source of the transaction
  priority reading under Bus Timing — https://github.com/sde1000/dali-drivers
- Tridonic DALI integration for Home Assistant, 0.4.0b2 (Apache-2.0), built on
  the two above — https://github.com/tridonic-com/ha-dali
