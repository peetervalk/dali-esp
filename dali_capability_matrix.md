# DALI Capability Matrix

**Last reviewed:** 2026-10-02

What has yet to run on a bus is listed in `todo.md`, with the procedure for
each row marked `no` or `partial` here.

One question per row: for a given DALI capability, what exists in the reusable C
stack, whether the CLI exposes it, whether an independent host vector covers it,
whether it has been exercised on a real bus, and whether ESPHome exposes it.

This is a status record, not a conformance claim. What each verb does and how to
call it is in `dali_commands.md`; frames and opcodes are in `dali_protocol.md`.

**Host vector** means a test in `test/` asserts frame layout or behaviour against
values written from the standard rather than read back from the implementation;
where a suite mostly repeats implementation constants, the cell says so.
**Real bus** means the path has been run against physical gear and the result
recorded — not that it is certified.

| Mark | Meaning |
|---|---|
| yes | implemented and covered |
| partial | implemented, with a stated limitation |
| no | not implemented |
| n/a | not applicable at this layer |

Real-bus results predate the 2026-08-10 static audit unless stated, with one
exception: `v1.1.1` was flashed to both sites and run on the installed buses on
2026-08-14, which covers the shell rows below. The 2026-08-11 and 2026-08-12
verb-parity work has still not been exercised verb by verb on a bus.

The ESPHome column names the surface: `console` is the `text:` command entity,
`light`/`button`/`sensor` are entities, `scan` is the discovery workflow, and
`shell` is the diagnostic shell, over TCP or in a browser through `shell:
web:`. Both reach the same session. Neither "console" nor "shell" implies
real-bus verification.

`shell` differs in kind from the others. The rest of the column describes code
written for that surface; `shell` means the surface runs the native CLI's own
implementation, so parity there is structural rather than something to re-check
verb by verb.

## Control gear — IEC 62386-102

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| DAPC level | `dali_control_build_dapc` | `level` | yes | yes | yes (light, console) |
| Arc power MASK | `dali_control_build_dapc_mask` | `level <t> mask`, `mask` | yes | no | yes (console) |
| OFF | `dali_control_build_off` | `off` | yes | yes | yes |
| UP / DOWN | `dali_control_build_up/down` | `up`, `down` | yes | yes | yes (console) |
| STEP UP / STEP DOWN | `dali_control_build_step_up/step_down` | `step-up`, `step-down` | yes | yes | yes (console) |
| STEP DOWN AND OFF | `dali_control_build_step_down_and_off` | `step-off` | yes | partial | yes (console) |
| ON AND STEP UP | `dali_control_build_on_and_step_up` | `on-step` | yes | partial | yes (console) |
| CONTINUOUS UP / DOWN | `dali_control_build_continuous_up/down` | `cont-up`, `cont-down` | yes | no | yes (console) |
| ENABLE DAPC SEQUENCE | `dali_control_build_enable_dapc_sequence` | `dapc-seq` | yes | no | yes (console) |
| GO TO LAST ACTIVE LEVEL | `dali_control_build_go_to_last_active_level` | `last` | yes | no | yes (console) |
| RECALL MAX / MIN | `dali_control_build_recall_max/min` | `max`, `min` | yes | yes | yes (button, console) |
| GO TO SCENE | `dali_control_build_go_to_scene` | `scene` | yes | no | yes (console) |
| Addressed queries (34 names) | `dali_control_build_query` | `query`, `status` | yes | yes | yes (console) |
| Configuration commands (19 names) | `dali_control_build_config` | `config` | yes | partial | yes (console) |
| DTR0-consuming configuration | `dali_control_build_config` + sequence | `config-dtr0` | yes | no | yes (console, minus `set-short-address-dtr0`) |
| Checked re-address / regroup | `dali_restore_write_short_address` (DTR0 read back before the pair) + `dali_group_map_move` + shell workflow | `address` | partial (the checked write and the map; not the handler) | partial (2k, 2026-09-03 to 2026-09-30: `set` with its occupied-destination refusal, `add`/`remove`, and `clear` of one unit and of two sharing an address; the contested arm not run; the DTR0 read-back has one bus reading, from a `clear`) | shell only |
| Checked control-device re-address | `dali_restore_write_short_address` — Part 103 `SET SHORT ADDRESS DTR0`, device DTR0 read back first | `address <dN> set\|clear` | partial (parsing, frames and the checked write; not the handler) | partial (`set` on 2k, 2026-09-29, before the read-back existed) | shell only |
| DTR0/1/2 load | `dali_control_build_dtr` | `dtr` | yes | yes | yes (console) |
| Special/broadcast commands (18 names) | `dali_build_special` | `special` | yes | partial | partial (console) |
| Arbitrary frame | n/a | `raw` | yes (parse, commissioning gate) | yes | partial (`raw`, minus commissioning frames) |
| Arbitrary frame, send-twice | scheduler `send_twice` | `raw2` | yes (parse, commissioning gate) | no | partial (`raw2`, minus commissioning frames) |

Real-bus coverage for queries and DAPC comes from the two site deployments and
recorded diagnostic sessions; a "partial" cell means some names in the group have
been exercised and others have not.

The console's `special` is partial by design: it refuses the nine commissioning
primitives. A level-changing console verb transmits and returns without updating
the light entity; the exception is `dt6 select-curve`, which invalidates the
cached level profile and triggers a refresh.

## Discovery, commissioning, and inventory

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| Short-address scan | `dali_discovery_scan` | `scan`, `discover` | yes | yes | yes (scan, shell) |
| Scan asks again after an intervening frame or RX overflow | `dali_discovery_scan` | `scan`, `discover` | yes | no | yes (scan, shell) |
| Device-type enumeration | `dali_discovery_build_device_types_sequence` | via `discover` | yes | no | yes (scan, shell) |
| Group membership query | `dali_discovery_build_groups_sequence` | via `discover` | yes | yes | yes (scan, shell) |
| Bank 0 identity read | `dali_memory_read_bank0_identity` | `meminfo` | yes | partial | via scan; `meminfo` via shell |
| Shared gear address, units answering alike | `dali_discovery_gear_address_contested` (identity read collides twice) | via `scan`, `discover`, `backup save`, `restore`, the commissioning post-scan | yes | no (2k, 2026-09-30, showed the case going undetected; the detection has not met a bus) | yes (scan log, shell) |
| Inventory export | `dali_discovery_inventory_*` | `inventory`, `export inventory` | partial | yes | yes (YAML lines, shell) |
| Configuration export | n/a — reads live entity state | `export config` | no | yes | shell only; the native build has no YAML to describe |
| Commission unaddressed | `dali_commissioning_commission_unaddressed` | `commission unaddressed` | yes | partial | shell, opt-in |
| Commission control devices | `dali_device_commissioning_commission_unaddressed` | `commission devices` | yes | yes (2k, 2026-09-29) | shell, opt-in |
| Post-scan verification | `dali_commissioning_audit` | automatic in both `commission` walks | yes | partial (clean post-scans on 2k and 1k, gear and devices, 2026-09-03 to 2026-09-30; the contested and unrecorded classes have not met a bus) | shell |
| Address backup | `dali_snapshot_from_inventory` | `backup save`, `backup status` | yes | partial (2k and 1k, 2026-09-03 to 2026-09-30, in format v1; the unaddressed-gear warning on 1k, 2026-09-29; 1k, 2026-11-12: a 16-entry backup loaded from flash after a reboot and `restore plan` planned from it) | shell; persisted to flash |
| Backup blob round trip | `dali_snapshot_encode` / `_decode` | `backup export`, `backup import` | yes | n/a — no bus traffic; round-tripped on the 2k node, 2026-09-29, in format v1; v2 refuses v1 blobs | shell |
| Restore planning | `dali_restore_plan` | `restore plan` | yes | partial (2k, 2026-09-29: dependency order, a swap in each space, and moving aside a unit the backup never saw; 2026-09-30: no move onto a shared address it read as one unidentified unit; a contested target is host-only) | shell |
| Restore spare avoids a missing unit's recorded address | `dali_restore_plan` | `restore plan` | yes | no | shell |
| Restore execution | `dali_restore_write_short_address` per move (DTR0 read back before the pair), each confirmed by `dali_restore_confirm_move` | `restore apply` | partial (move frames, the checked write and confirmation; not the apply loop) | partial (2k and 1k, 2026-09-29: gear and device moves, staging hops and a move-aside included, each confirmed; 1k stopped after a move that did not land. The DTR0 read-back has not met a bus) | shell, opt-in |
| Group restore planning | `dali_restore_plan_groups` | `restore groups` | yes | no | shell; control gear only |
| Group restore execution | n/a — `ADD TO GROUP` / `REMOVE FROM GROUP` per bit | `restore groups apply` | no | no | shell, opt-in; read back per gear |
| Instance settings in the backup (format v2) | `dali_restore_read_instance_settings`, `dali_snapshot_add_instance` | `backup save`, `backup status` | yes | no | shell; persisted to flash |
| Instance settings restore | `dali_restore_locate_device`, `dali_restore_instance_write_mask`, `dali_restore_write_instance_settings` | `restore instances [apply]` | yes | no | shell, opt-in; read back per instance |
| Identify blink | n/a | `identify` | no | yes | yes (button, shell) |
| Smoke check | n/a | `smoke` | no | yes | shell |

The host suite now carries timestamped RX observations from the PHY into the
scheduler. Frame-like undecodable activity in an active reply window becomes
`DALI_ERR_RX_ACTIVITY`; COMPARE alone interprets it as YES, while ordinary
queries retain the ambiguity as an error. The short-address scan is the one
caller that does neither: it records the address as `has_undecodable_activity`,
counts it, keeps walking, and holds the address out of the commissioning free
pool without listing it as a device. The same host coverage asserts that a
cancelled commissioning workflow uses a safety transport to attempt TERMINATE
despite the latched front-end abort, and reports a failed cleanup separately.

**On a bus:**

- The scan's undecodable-activity classification met a genuine physical
  collision on 2k on 2026-09-03.
- Two-unit walks have run correctly on 2k, gear on 2026-09-03 and 2026-09-30,
  devices on 2026-09-29.
- Every walk since 2026-09-29 has sent the broadcast START/STOP QUIESCENT MODE
  bracket. Its ordering, settle, release-on-every-exit and two failure modes
  are host-tested.
  - Its release on the error and cancel paths has not been watched on a bus.
  - It cannot reach a device that does not receive the broadcast.

The equal-random-address path has never run.

Equal random addresses are handled as of 2026-08-26:

- VERIFY reply-window activity is read as co-selection.
- The pair is de-addressed with PROGRAM SHORT ADDRESS 0xFF and dropped from the
  search.
- The short address is left unconsumed, the run continues, and a second run
  places them.

That has host vectors only. Real gear cannot stage it, since nothing writes a
random address; `todo.md` describes a rig with emulated gear. Arbitration
against another bus master remains open.

Cross-part interference is guarded in both directions as of 2026-08-26: a gear
run sends IEC 62386-103 TERMINATE before INITIALISE, again immediately after, and
in the cleanup unwind, so a control device that entered its own addressing state
on seeing the Part 102 INITIALISE cannot answer COMPARE as gear; the
control-device walk sends a Part 102 TERMINATE at the same three points, for the
mirror-image reason. Opt-in through
`DaliCommissioningOptions.terminate_control_devices` and
`DaliDeviceCommissioningOptions.terminate_control_gear`, and non-fatal on
failure. The shell sets both, so both have gone out in real walks on 2k. No bus
has yet had a unit in the state they guard against, so their effect is still
host-tested only. Discovery records undecodable activity in the control-device
address space (`has_undecodable_device_activity`), which reserves that device
address in the Part 103 free-address mask and nothing in the gear one — the two
spaces are independent.

Both walks check themselves against a post-scan as of 2026-09-03, on every exit
that could have written an address, the failure paths included. The diff is
`dali_commissioning_audit`: it partitions the addresses a run claims into
confirmed, contested, and silent, and names two classes the run does not claim —
an address occupied now that was free before and was never recorded as an
assignment (the signature of an abort between PROGRAM SHORT ADDRESS and the
assignment record), and an address newly contested that the run never assigned.
Clean post-scans have run on both buses ("confirmed 2 of 2"). The contested and
unrecorded classes have host vectors only, and `todo.md` stages the first of
them with a spare driver.

The shell rows are the same code the native CLI runs, reached through
`esphome/components/dali/dali_shell_tcp.cpp`. Its commissioning entry point is
`commission unaddressed [first] [max]`; that verb and the nine commissioning
primitives are refused over TCP unless the YAML sets `allow_commissioning: true`,
because the port is unauthenticated.

The shell was flashed and run against a real bus on 2026-08-14 in `v1.1.1`:
discover, identify, live trace, rolling capture, and JSON export were exercised
over the TCP front end. The "Real bus" column above is still recorded from the
native CLI, which is the same implementation reached by a different transport.

## Memory banks

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| Control-gear block read | `dali_memory_build_read_sequence` | `memread` | yes | partial | yes (console) |
| Control-gear Bank 0 identity | `dali_memory_read_bank0_identity` | `meminfo` | yes | partial | via scan |
| Control-device block read | `dali_memory_build_control_device_read_sequence` | `devmem read` | yes | no | yes (console) |
| Control-device byte write | `dali_memory_build_control_device_write_sequence` | `devmem write` | yes | no | yes (console) |
| Write read-back verification | no | no | no | no | no |

No write path reads its value back. Treat every memory write as unverified until
a `devmem read` confirms it.

## Device type 6 — IEC 62386-207

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| ENABLE + command grouping | `dali_dt6_build_command_sequence` | all `dt6` verbs | yes | no | yes (console) |
| Configuration commands (5) | `dali_dt6_*` builders | `dt6 <addr> <name>` | yes | no | yes (console) |
| Queries (19) | `dali_dt6_query_*` | `dt6 <addr> <name>` | yes | no | yes (console) |
| Failure-status decode | `dali_dt6_parse_failure_status` | via `dt6 failure-status` | yes | no | no |
| Discovered dimming curve | `dali_discovery_*`, `dali_dim_curve` | via `discover` | yes | yes | yes (light) |
| Per-entity curve override | `dali_level_profile_validate` | n/a | yes | no | yes (`dimming_curve:`) |

All 24 DT6 names are reachable from the console, and every one goes out through
`dali_dt6_build_command_sequence()`, so ENABLE DEVICE TYPE 6, any DTR0 load, and
the command cannot be separated by other locally scheduled traffic.

## Device type 8 — IEC 62386-209

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| ENABLE + command grouping | `dali_dt8_build_command_sequence` | all `dt8` verbs | yes | no | no |
| Temporary XY / Tc / RGBWAF set | `dali_dt8_set_temporary_*` | `dt8 <addr> set-*` | yes | no | no |
| Activate / copy report | `dali_dt8_activate`, `dali_dt8_copy_report_to_temporary` | `dt8 <addr> activate` | yes | no | no |
| Store commands (6) | `dali_dt8_store_*` | `dt8 <addr> store-*` | yes | no | no |
| Queries (6) | `dali_dt8_query_*` | `dt8 <addr> <name>` | yes | no | no |
| 16-bit colour value read | `dali_dt8_build_colour_value_sequence` | `dt8 <addr> colour <sel>` | yes | no | no |
| Mirek/Kelvin conversion | `dali_dt8_kelvin_to_mirek`, `dali_dt8_mirek_to_kelvin` | via `dt8 colour tc` | yes | n/a | no |
| HA colour-temperature / XY / RGB traits | no | n/a | no | no | no |

DT8 is held back from the ESPHome surface entirely — verbs as well as traits —
until the native verbs have been run against real DT8 gear. There is none on
either site, so exposing it would be publishing an untested surface, not closing
a gap.

## Control devices — IEC 62386-103 and Parts 301/303/304

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| Instance discovery | `dali_discovery_query_input_device` | `instances` | yes | yes | yes |
| Instance event scheme, priority, instance groups in discovery | `dali_discovery_query_input_device` | `instances` | yes | no | yes |
| Instance-group / instance-type / all-instances selectors | `dali_build_instance_command` | `iquery`/`iconfig` `<addr> gN\|tN\|all` | yes | no | yes (`iquery`, `iconfig`) |
| Generic instance queries | `dali_input_build_query_*` | `iquery` | yes | partial | yes (`iquery`) |
| DTR0-selected instance query | `dali_input_build_config_sequence` | `iquery ... instance-config` | yes | no | yes (`iquery <a> <i> <n> <dtr0>`) |
| Generic configuration (10) | `dali_input_build_set_*` | `iconfig` | yes | partial (SET EVENT SCHEME) | yes (`iconfig`) |
| Part 301 push-button timers | `dali_input_pb_*` | `iquery pb-*`, `iconfig pb-set-*` | yes | no | yes (`pb-*`) |
| Part 303 occupancy | `dali_input_occ_*` | `iquery occ-*`, `iconfig occ-*` | yes | partial | yes |
| Part 304 light sensor | `dali_input_light_*` | `iquery light-*`, `iconfig light-*` | yes | partial | yes (`light-*`) |
| Multi-byte input polling | `dali_input_poll_build_value_sequence` | `sensor poll` | yes | yes | yes |
| Event decode | `dali_event_*` | `events`, `capture`, `find switches` | yes | yes | yes |
| Event dispatch rules | `dali_dispatch_*` | n/a | yes | yes | yes |
| Following another master's commands without a rule | `dali_dispatch_follow` | n/a | yes | partial (1k, 2026-12-31, with no rules: on-step, up and off to one group; RECALL MAX, scenes, direct levels, and a press during a scan not seen) | yes (automatic) |
| Reading back only the lights a command can have moved | `dali_group_map_may_share_gear`, `dali_refresh_cursor_request_entries` | n/a | yes | partial (1k, 2026-12-31: one group dimmed, one light of seven read; no groups that share gear) | yes (automatic) |
| Dispatch rules set on the device | `dali_rules_*` | `rule`, which says nothing dispatches there | yes | no | yes (`rule`, `export rules`) |
| Dispatch state from transmission, not admission | `dali_dispatch_cb` | n/a | yes | no | yes |
| Dispatch on instance group vs device group, and on instance type | `DaliDispatchKey.group_kind`, `match_instance_type` | n/a | yes | no | yes (YAML `instance_group`, `device_group`, `instance_type`) |
| Event-source matching for sensor polls (every scheme) | `dali_event_source_*` | n/a | yes | no | yes |
| Quiescent mode | `dali_input_build_quiescent_mode[_broadcast]` | `quiescent on\|off <addr\|all>` | yes | yes (2k, 2026-09-03: `on all` silenced events through a walk, `off all` released them; no read-back exists) | yes (console) |
| Commissioning quiescence bracket | `DaliCommissioningOptions.quiesce_control_devices` | automatic in `commission` | yes | partial (sent in gear walks on 2k and 1k since 2026-09-29; release on the error and cancel paths not watched) | n/a |
| Device-walk quiescence bracket | `DaliDeviceCommissioningOptions.quiesce_control_devices` | automatic in `commission devices` | yes | partial (2k, 2026-09-29: sent, no release failure printed) | n/a |
| Cross-part TERMINATE bracket | `DaliCommissioningOptions.terminate_control_devices` | automatic in `commission` | yes | partial (sent in gear walks since 2026-09-29; nothing on either bus for it to stop) | n/a |
| Part 103 TERMINATE frame | `dali_build_device_special` / `DALI_CMD_DEVICE_TERMINATE` | via `commission` | yes | yes (2k, 2026-09-29, closing `commission devices`) | n/a |
| Device broadcast (0xFF) | `dali_build_device_broadcast_command` | via `quiescent ... all` | yes | yes (2k, via `quiescent ... all`) | yes (console) |

Configuration writes are experimental everywhere. The native CLI says so on every
`iconfig` success line: the result means transmitted, not applied. One has been
read back on a bus: SET EVENT SCHEME, on two Steinel instances on 2k on
2026-10-01.

## Vendor helpers

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| Lunatone sensor queries (7) | `dali_lunatone_build_instance_command` | `vendor lunatone` | yes | no | yes (console) |
| Steinel HF 360 II instance profile | `dali_steinel_hf360_instance_lookup` | `vendor steinel` | yes | yes | yes (YAML, console) |
| Steinel value conversions | `dali_steinel_temperature_*`, `_humidity_*` | `vendor steinel` | yes | yes | yes |

## Bus layer

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| Spacing from received frames: 22 Te after a reply, 13.5 ms after the stop condition of anything else | scheduler, `DALI_AFTER_*_GAP_US` | every verb | yes | yes (2k, 2026-11-12, from `capture` timestamps: at least 10.7 ms after 195 replies and 16.2 ms after 3 events; not yet with a logic analyzer) | yes |
| TX declined while another master's frame is unreported | `dali_phy_tx` → `DALI_ERR_BUS_ACTIVE` | `stats` (`TX deferred (RX)`, which counts declined passes) | yes | partial (2k, 2026-11-12: the counter rises with event traffic and the gaps after events hold; no single decline was matched to a frame) | yes |
| Receiving while the flash is written | `dali_phy.c`, MCPWM capture for the time, the pin for the level; `dali_phy_rx_survives_flash_write` | every verb | partial (the time of an edge) | partial (1k, 2026-12-31: ten walks and coupler presses with nothing malformed; during writes, no reply dropped as echo; edges with the capture unit's time not yet) | yes, but not on an S2, C3 or C2 |
| Sending while the flash is written | `dali_phy.c`, timer interrupt | every verb | no (hardware) | no (1k, 2026-12-31: about 40 of 1,400 frames misshapen with four writes a second) | no |
| Pre-TX idle check from the RX edge stamp | `dali_phy_tx` | every verb | yes | partial (2k, 2026-11-12: `Bus idle fails` 0 through event traffic; the stuck-bus path needs a bench) | yes |
| Other senders go first during a walk | `dali_sched_set_yield`, `DaliTransport.yield` | `discover`, every other `dali_discovery_scan_ex` walk | yes | yes (1k, 2026-12-31: 25 coupler commands during one walk) | yes (**Scan**) |
| Send-twice pair sent again when another frame splits it | scheduler `send_twice` | `raw2`, every send-twice verb | yes | no (no device on site can split a pair; needs a bench) | yes |
| Priority, randomisation, collision detection | none | n/a | no | no | no |

## CLI infrastructure

| Capability | Shared API | Native CLI verb | Host vector | Real bus | ESPHome |
|---|---|---|---|---|---|
| Tokenizing and trailing-token rejection | `dali_cli_tokenize`, `dali_cli_resolve[_in]` | every verb | yes | no | yes |
| Verb table / help parity | `dali_cli_command_*`, `dali_cli_print_help` | `help` | yes | n/a | n/a |
| Argument validation | `dali_cli_parse_*` | every verb | yes | no | yes |
| Named table listing | `dali_cli_print_table` | `list`, `*-list` | yes | n/a | n/a |
| Command tables as JSON | `dali_cli_print_schema` | `schema` | yes | n/a | n/a |
| Response formatting | `dali_cli_print_response` | every query verb | yes | yes | yes (`dali_cli_format_response`) |
| Single-line reply decode | `dali_cli_format_response`, `_format_status` | via `dali_cli_print_response` | yes | no | yes (every query verb) |
| Scheduler queue diagnostics | `dali_sched_queue_stats` | `stats`, `queue` | yes | no | yes (`queue`) |
| PHY/RX counters | `g_dali_stats` | `stats`, `bus check`, `rxdebug` | partial | yes | partial |
| Frame capture | n/a | `capture` | no | yes | yes (bus monitor) |

The console supplies its own verb table to `dali_cli_resolve_in()` — the subset
that suits a Home Assistant text entity — but shares the tokenizer, argument
parsers, arity checking, named tables, and reply decoding. None of the migrated
console paths has been exercised on a real bus.

## Verb parity between the two surfaces

The console implements every native verb whose answer fits one Home Assistant
text state and whose execution fits one enqueue and one completion. What remains
native-only, and why:

| Native verb | Why not on the console |
|---|---|
| `help`, `list`, `schema`, `query-list`, `special-list`, `config-list` | The answer is a block of lines |
| `stats`, `bus check`, `rxdebug`, `read`, `trace`, `reset` | Same, and the counters are already on diagnostic sensors |
| `capture` | Rolling buffer with a terminal-shaped export; the bus monitor covers the live view |
| `scan`, `discover`, `inventory`, `export inventory`, `identify` | Exposed as buttons and text sensors instead |
| `export config` | A whole config block; the scan's `yaml_result` sensor carries the group map the console can fit |
| `rule`, `export rules`, `light`, `export lights` | The answer is the whole list, a line each |
| `restart` | ESPHome's restart button does it |
| `commission unaddressed`, `commission devices` | No guarded workflow here; `special` refuses its primitives for the same reason |
| `config <t> set-short-address-dtr0` | Re-addresses gear from one typed line, the same reason `special program-short` is refused |
| `meminfo`, `instances`, `sensor poll` | Each walks a device and decides the next query from the last reply, which needs a blocking transport. Covered by the scan and the sensor platform |
| `smoke` | Composed of `devmem` write/read; run the parts |
| `dt8` | Held until real DT8 gear is available to test against |

`group forget` runs the other way: it is console-only, because the cache it edits
belongs to the ESPHome component rather than to the protocol stack.

The caches that cache is part of are now fed by both surfaces. A shell session's
`discover` and `commission` publish their inventory through
`DaliShellHooks::inventory_changed`, and a `config` verb reports what it sent
through `DaliShellHooks::config_applied`, so the group-membership table and the
level-profile cache no longer depend on which surface an operator happened to
use. `short_address_moved` has run on 1k, where each confirmed `restore apply`
move carried the group map with it. The inventory and config hooks have no
recorded bus result.

## Known gaps this matrix is tracking

- Most verbs do not have real-bus verification for DT6, DT8, memory writes, or input-device
  configuration. Those rows are the reason the CLI exists.
- `identify`, `smoke`, `capture`, and the inventory JSON export have no host
  vectors. They are composed from covered primitives, but their own output
  formats are unasserted.
- `export config` has none either, and is the one most worth having: its output
  is only useful if it validates, which a host vector could assert against the
  ESPHome schema rather than leaving to a paste-and-see.
- The console's handlers themselves are unasserted. Their parsing, argument
  validation, and reply decoding are shared code with host vectors, but the
  dispatch in `dali_component.cpp` between them is ESPHome/FreeRTOS-bound and
  reachable only on the device.
- Quiescent mode cannot be read back: QUERY QUIESCENT MODE is not
  implemented. Commissioning and the shell's scans release what they started.
  The standalone verb does not, so a device left quiescent by hand stays silent
  until `quiescent off`, or until its own timeout: 15 minutes in TI's device
  firmware, and unknown for the Steinel. That is indistinguishable from a dead
  sensor.
- Part 103 **device groups** have a decode path and no read or write path. They
  are recognised as an event source (`DALI_EVENT_SOURCE_DEVICE_GROUP`) and
  nowhere else: discovery does not query them, the snapshot does not record
  them, `restore groups` is control gear only, and `address <dN> add <gN>` is
  refused rather than sent because nothing could read the result back. A control
  device that is replaced can be given its address back but not its group
  membership.
- `address <dN> clear` has one-sided evidence. Part 103 has no broadcast
  QUERY MISSING SHORT ADDRESS in this stack, so silence at the subject is the
  whole of the confirmation, and `commission devices` is what settles it: on 2k
  it found both of two cleared devices. The device query exists, `0x33`, and is
  not implemented.
- Nothing here claims DALI Alliance certification or complete IEC 62386 coverage.
