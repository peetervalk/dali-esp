# DALI-ESP Project Log

Append-only history. Split out of `current_status.md` on 2026-09-03, because
that file had grown to 140 KB and was being read in full at the start of every
session to answer questions that only its last few sections could answer.

**Nothing here describes current state.** Read `current_status.md` for that, and
`AGENTS.md` for the architecture and the rules. This file holds the evidence
behind those claims: what was verified, when, on what tree, and the
investigations whose conclusions have since been folded into the code.

Two kinds of entry live here:

- **Verification history** — dated records of what was exercised, locally or on
  hardware, and what that pass did and did not cover.
- **Investigations** — the reasoning behind a fix, kept because the reasoning is
  the part that is expensive to reconstruct and easy to get wrong twice.

Other material lives elsewhere:

- **Unreleased changes** used to collect at the end of this file. Since
  2026-10-02 they go straight into `CHANGELOG.md`, under *Unreleased*.
- **Open work**, meaning what still needs a bus and the development backlog,
  is in `todo.md`.

Entries written before 2026-10-02 that point at a P0, P1 or P2 item in
`current_status.md` mean the prioritized list that is now `todo.md`.

Add new entries at the top of their section. The existing verification entries
are grouped roughly by campaign rather than strictly by date, and several refer
to each other by position, so leave their order alone. Never edit an entry to
reflect a later finding: add a new one that supersedes it, and say what it
supersedes.

---

# Verification history

### Verified locally on 2027-01-01 (the echo window ends, and a new command is always sent)

Two fixes for what the entry below found, on top of `2274486`.

- **Host suites: 37/37,** 1,152 cases, five of them new. Built with Clang (Zig 0.17.1),
  with the three Clang-only warnings in `test_discovery.c` and `test_web.c` as before.
- **Two breaks of the echo window each failed a test.** With the old comparison back, the
  one that asks at every minute for five hours fails. Without the allowance for an
  interrupt that runs late, the one for the echo itself does.
- **The other comparisons with our last transmission** were read for the same fault. The
  two in the scheduler that wrap the same way do no harm: one labels trace lines, and the
  other is asked only between the halves of a send-twice pair.
- **Dropping the suppression altogether would have been wrong.** ESPHome's `LightState`
  calls `write_state()` on every loop of a transition, with the same target.
- **Builds,** with no warning from this project's code: 1k's YAML with
  `poll_interval: 300` on ESPHome 2026.12.3, `dali_test.yaml` on 2026.12.1 and on
  2026.9.0, the oldest supported, and the native firmware on ESP-IDF 6.1.1.
  `dali_test.yaml` links at 148,855 B of static RAM, and a light takes 8 B more than it
  did. The changed check is in IRAM, inside the edge interrupt.

Not covered: a device. No host suite reaches `DaliLightOutput`, so that the listener
tells a new command from a transition's repeats is read from ESPHome's source, in
2026.12.1. `dali_test_locked.yaml` and `dali_test_psram.yaml` were not built: neither the
shell nor an atomic changed.

### Observed 2027-01-01 on 1k (deaf to the wall switches for half an hour at a time)

The operator found g2 off and shown as on at 100 % in Home Assistant, and had seen the
like the evening before. 1k ran the `dev` of 2026-12-31 19:48, which by the time is
`2274486`, on ESPHome 2026.12.3, with no rules and no `poll_interval`. Read over the web
shell, with the operator's key, and from Home Assistant's history. Nothing was switched.

- **The lamps were off.** a4, a8, a9 and a12, all of g2, answered QUERY ACTUAL LEVEL
  with 0.
- **Reception was sound, but for one counter.** 18 frames routed since the start, and
  0 malformed, ignored, overflowed or dropped from the queue. `RX settle drop` stood at
  242. It was 0 after three walks on 2026-12-31. A coupler's command has 26 to 32
  edges, so 242 is about eight of them.
- **The cause, read from the code.** The 2 ms after our own frame are armed by the TX
  interrupt and disarmed only by an edge that falls outside them. Whether one does was
  decided by half the range of the 32-bit microsecond clock. A query's answer disarms
  them at once. Nothing answers a command, and if nothing else is heard for 35.8 minutes
  the end of the window looks like one still to come, until 71.6. Then it is right for
  35.8 minutes, then wrong again. The code is from `f3f5c43`, 2026-06-06.
- **The times fit.** Home Assistant last sent g2 a command at 00:33:03, so 1k was deaf
  from 01:09 to 01:45 and from 02:20 to 02:56. The couplers' offs of 03:15:30, for g6,
  g7, g3 and g4, came in a stretch where it could hear, and were followed. So was the
  one of 00:12:01, 219 minutes after the command before it. The press that turned g2 off
  left no trace, so its time is not known.
- **The evening before is the same fault.** g2 was shown on at 00:32:56, when the
  operator set it to 99 % and then to 100 %, and then had to turn it off and on. The
  command before those was of 20:32:47.
- **Why only off and then on worked.** 1k believed g2 to be at 254, and held back a
  command for 254 as redundant.
- **Why it shows now.** Until `73b06e8` every dim, scene and RECALL MAX read all seven
  lights, which put a wrong one right. Since then only the lights that command reached
  are read. 2k polls its sensor every 10 s, and each answer disarms the window.

### Verified on 2026-12-31 on 1k (receiving while the flash is written; `diag2-1k` at `39060de`)

`c1042fe` with the counters and switches of `diag2-1k`, on ESPHome 2026.12.3. One
`discover` each, with 1 kB written four times a second:

| | 16 lamps with types | Malformed frames | Answers lost | Dropped as echo | Garbled | Question sent out of shape |
|---|---|---:|---:|---:|---:|---:|
| `c1042fe` | yes | 0 | 4 of 843 | 0 | 0 | 4 |
| `c1042fe` | yes | 0 | 2 of 838 | 0 | 0 | 2 |
| `c1042fe` | yes | 0 | 6 of 841 | 0 | 0 | 6 |
| Both fixes off | 15, one without its type | 6 | 27 of 805 | 18 | 2 | 7 |

- **Receiving lost nothing.** Interrupts still ran up to 248 us late, and up to 253
  edges a walk came before the DALI task had taken over.
- **Sending did.** Each of the twelve lost answers followed a frame with a half-bit 78 us
  or more off. In one it was the ENABLE DEVICE TYPE before the query, which nothing
  repeats.
- **A coupler during the writes,** with no walk: three dims of 26, 10 and 6 steps, 200.0
  to 202.1 ms apart, and eight other commands. All 50 were decoded, and the edges of the
  decoded frames and our own add up to the 2,444 the interrupt saw. 101 edges came
  inside a write. No interrupt ran more than 93 us late there, so these presses did not
  meet the lateness the walks did. Home Assistant followed the light on and off.
- **The same without the writes:** 44 steps up and 10 down, none missing. The writes were
  meant to be on. `diag flash on` turns itself off at once when the millisecond count is
  even; the walks above counted about 250 writes each.
- **Builds** of `c1042fe`: `dali_test.yaml` on ESPHome 2026.9.0, with ESP-IDF 5.5.5, too.

Not covered: 2k, and a write from the other core.

### Verified locally on 2026-12-31 (two causes of frames lost to a flash write)

The echo window ends when the TX interrupt ends the frame, which `diag2-1k` had tried
on 1k, and an edge gets the time the capture unit latched.

- **Host suites: 37/37,** 1,147 cases, eight of them new. Built with Clang (Zig 0.17.1).
  In one of them a reply whose interrupts run up to 267 us late is malformed by the
  interrupts' time and decodes by the capture unit's.
- **Seven breaks of the clock conversion each failed a test,** two of them only once a
  test was added for each.
- **Builds:** 1k's YAML on ESPHome 2026.12.3, `dali_test.yaml` on 2026.12.1, and the
  native firmware on ESP-IDF 6.1.1 for the ESP32 and for the ESP32-C3, which has no
  capture unit. Every function the capture interrupt reaches is in IRAM.

Not covered: a device. QEMU has no MCPWM.

### Observed 2026-12-31 on 1k (`58a71c7` and `diag2-1k` at `68fbd34`: a flash write still spoils frames)

The capture interrupt was meant to make a flash write harmless. It does not. 1 kB was
written four times a second, on ESPHome 2026.12.3.

**`58a71c7`,** with the writes in the YAML, against five walks without them that day:

| | Without | With |
|---|---:|---:|
| Walks, and how many listed 16 lamps with their types | 5 of 5 | 1 of 3 |
| Malformed frames | 0 | 27 |
| Answers lost, of those that always came without | 0 | 64 of 2,475 |

One walk missed a lamp and one could not read a lamp's type. No answer was read as a
wrong value.

**`diag2-1k`** is `58a71c7` with a record for each frame, and the writes and two
candidate fixes on switches. One walk each:

| | Lost | Dropped as echo | Garbled | Question sent out of shape |
|---|---:|---:|---:|---:|
| No writes | 1 of 836 | 1 | 0 | 0 |
| Writes | 33 of 861 | 18 | 7 | 8 |
| Writes, echo window ended by the TX ISR | 21 of 868 | 0 | 4 | 16 |
| The same, and a frame held open while edges wait | 15 of 859 | 0 | 5 | 10 |

One loss in the third row has no record. "Out of shape" is a half-bit 70 us or more
off, in the frame that got no answer.

- **Replies were dropped as our own echo.** The RX interrupt ignored edges until the
  DALI task had put the PHY back to idle. A write held that task for up to 24 ms, and
  a reply starts from 5.5 ms. The echo counter shows it: without writes it matched the
  edges of the frames sent to 1 in 179,704, with them it was 429 over. This is older
  than the capture interrupt.
- **Interrupts ran up to 267 us late,** against 52 us without writes. RX edges were
  stamped that late. The capture unit's own count was not affected, and no two edges
  were merged into one interrupt.
- **The TX interrupt ran late too,** so half-bits went out up to 248 us long or short.
  About 40 frames a walk had one more than 104 us off. A lamp mostly ignored such a
  question; once one gave another answer than it always does. This is older than the
  capture interrupt too.
- **Why interrupts are late** was not measured. ESP-IDF's `xTaskResumeAll()` works
  through the ticks missed during a flash operation with interrupts off, which fits.
- **A node does this by itself.** In the walk without test writes the task was held
  once, for 17 ms, and one answer was lost to the echo window.
- **The second candidate never had anything to do,** and is dropped.

### Verified on 2026-12-31 on 1k (a browser that closes first, and couplers during a walk; `58a71c7`)

ESPHome 2026.12.3, driven from a PC over the locked web shell. The operator pressed
the couplers.

- **Closing first:** 160 requests whose client closed as soon as it had asked, all
  answered with 404. `diag-1k` freed a connection twice in 3 of 20. No restart, then or
  through about 150 connections ended badly in other ways, and 15 page loads with a
  login of 15.
- **Couplers during a walk:** 25 commands, on, dim up, dim down and off to group 5,
  came during one `discover`. The operator saw "no noticeable problems, maybe a bit
  slower". Each command started about 13 ms after a reply, in the first gap it was
  offered. The walk listed 16 lamps with their types and counted the 25.
- **Ten walks** in all, 55.5 to 56.5 s each, against 49.0 s before a walk yielded. All
  listed 16 lamps with their types, and nothing was malformed, ignored or dropped.

Not covered: a coupler's off during a walk reaching Home Assistant at once. The light
was off before the test and after it.

### Verified locally on 2026-12-31 (a walk that yields the bus)

`dali_sched_set_yield()`, turned on and off by `dali_discovery_scan_ex()` through a new
optional member of `DaliTransport`.

- **Host suites: 37/37,** 1,139 cases, seven of them new. Built with Clang (Zig
  0.17.1).
- **Eight breaks of the new code each failed a suite,** among them: the limit started
  over at each declined pass, the steps of a sequence held too, and the bus's last edge
  compared by stamp and not by age. The last would have ended the yield after 36 quiet
  minutes.
- **By calculation,** 1k's walk gets about 5 s longer: 354 requests that follow a reply,
  14 ms each.

- **Builds,** with all three changes of that day in: 1k's YAML on ESPHome 2026.12.3,
  `dali_test.yaml` on 2026.12.1 and 2026.9.0, `dali_test_locked.yaml`, and the native
  firmware on ESP-IDF 6.1.1.
- **The web shell in QEMU,** the same: refused clients were told 1013, 4001 and 1003 as
  before, 20 times of 20; 80 scripted reloads and 23 Edge sessions all connected.

Not covered: a bus.

### Verified locally on 2026-12-31 (RX by MCPWM capture again, the level from the pin)

`9d1c241` brought back, with one difference: the capture callback reads the pin for the
level after an edge and ignores the direction the capture unit gives. The same code
under `diag-1k`'s counters did seven perfect walks on 1k that day; see the entries
below. This branch itself has not met a bus. QEMU has no MCPWM, so nothing of it runs
there. Every function the interrupt reaches is in IRAM.

### Verified locally on 2026-12-31 (a connection its peer closed first, on top of `e776c40`)

`web_linger()` now asks lwIP for the state after `shutdown(SHUT_WR)`, and closes at
once in `CLOSE_WAIT` and `LAST_ACK`. In QEMU (Espressif 9.2.2, 20260417), on emulated
Ethernet with packets held back 1 to 3 ms, both cores in parallel, ESPHome 2026.12.3,
the diagnostics of `diag-1k` built in:

| | Requests whose client closes at once | Bad frees |
|---|---:|---:|
| Before | 400 | 31 |
| After | 400, then 60 that wait 0.3 s | 0 |

60 plain page loads gave none. Not covered: a device, Wi-Fi.

### Observed 2026-12-31 on 1k (`diag-1k` at `018d853`: why the socket is not told)

This settles what the entry below left open. 20 requests whose client closed its side
before the answer gave 3 bad frees. The first of them, step by step:

| ms | Task | Step |
|---:|---|---|
| 102,835.99 | `dali_shell` | `shutdown(SHUT_WR)`, from `web_linger()`. The peer had closed already, so the connection goes from `CLOSE_WAIT` to `LAST_ACK` |
| 102,836.58 | `dali_shell` | `recv()` finds the end of the data. lwIP's `netconn` layer then shuts the receiving side by itself, which sets `TF_RXCLOSED` |
| 102,837 | `tcpip` | The peer's last ACK. `tcp_input_delayed_close()` takes `TF_RXCLOSED` for a socket that is gone, so it frees the connection and does not call `errf`, which was still set |
| 102,838.19 | `dali_shell` | `close()`, on the pointer the socket still holds. The second free |

- **The window is from `recv()` to `close()`,** 1.6 ms here, and an ACK has to land in
  it. In the request just before, `close()` came 0.23 ms after `recv()`, ahead of the
  ACK, and all was well.
- **Only `LAST_ACK` has it.** In `FIN_WAIT_1`, `FIN_WAIT_2` and `CLOSING`,
  `lwip_netconn_do_close_internal()` lets go of the connection when the receiving side
  shuts. It leaves `LAST_ACK` out. The same code is in ESP-IDF 5.5.5 and 6.1.1.
- **It reproduces in QEMU** once packets are held back 1 to 3 ms: 2 bad frees in 60 such
  requests, none in 60 plain page loads. The 15 to 105 ms tried before missed the
  window.
- **Caught at the close, it costs 1k nothing.** After three it still took connections,
  and a `discover` listed all 16 lamps with nothing malformed. That is seven walks out
  of seven with the level read from the pin.

### Observed 2026-12-31 on 1k (`diag-1k` at `61f557e`: why replies were lost, and the panic caught)

`9d1c241` with counters, on ESPHome 2026.12.3, driven from a PC over the locked web
shell. The operator pressed a coupler for the last part.

**The capture unit reports a wrong direction for some edges.** Over one `discover`,
outside our own frames:

| Level taken from | Edges | Direction wrong | Lamps | Malformed | Undecodable |
|---|---:|---:|---|---:|---:|
| The captured direction, as `9d1c241` | 9,218 | 162 | 13, five without a type | 248 | 120 |
| The pin, read in the same interrupt | 13,390 | 219 | 16 | 0 | 0 |

- **No edge is lost.** The pin alternated at every interrupt, `same_pin` 0. Each wrong
  direction makes two edges look like repeats, and the decoder drops them.
- **It is not chatter and not lateness.** No two edges came within 150 us, and the
  latest interrupt ran under 0.2 ms late. Why the direction is wrong is not known.
- **With the pin read, six walks out of six** listed all 16 with nothing malformed.
- **This supersedes *Our own frames chatter* in the entry below.** Our own frames show
  no close edges either. `Queue admitted` is not a count of frames, so edges per
  admitted entry said nothing.

**The panic, caught as it happened.** 55 s of connections that ended badly gave one bad
free. The block was a TCP connection of 168 B:

- allocated at 427,484 ms by `tcp_alloc`, for an incoming connection;
- freed at 427,572 ms by lwIP's own task, in `tcp_input_delayed_close`, which is the
  peer's last ACK arriving;
- freed again at 427,573 ms by `dali_shell`, in `close()`, with the same trace as the
  panic of that morning.

lwIP is to tell the socket when it does the first. Why this one was not told is open.

- **What sets it off:** a client that asks and closes its own side before the answer.
  3 bad frees in 12 of those, none in 12 each of six other kinds. 23 plain page loads
  gave none.
- **QEMU does not show it,** with the same requests, both cores in parallel and packets
  held back 15 to 105 ms.
- **The receive path has no part in the trace.** The panic can happen on any build with
  the web shell.
- After four bad frees 1k took no new TCP connection. That was this build's doing: it
  left out the free after lwIP had counted the connection out.

**A coupler pressed during a walk waits.** The operator held dim-up through a
`discover`: the bus was visibly busy, and the lamps followed only after a long while.
14 of its commands got through in the first walk, `TX deferred (RX)` rose by 61, and
both walks listed 16 lamps with nothing malformed. Home Assistant showed no change of
the light, which read off at the start of the second walk.

### Verified on 2026-12-31 on 1k (back on the GPIO interrupt)

By the operator's account `ref: 73b06e8`, cleaned and rebuilt on ESPHome 2026.12.3, the
version `9d1c241` had failed on. Up at 12:59:13. The tests ran from a PC over the
locked web shell, with the operator's go-ahead and key.

- **Three `discover` walks listed all 16 lamps,** each `LED`, `v2.0`, with its group and
  no note. 49.0 s each.
- **`stats` over the three:** `Malformed frames`, `Reply RX activity`, `RX ignored`,
  `undecodable`, `RX glitch drop`, `RX settle drop` and `ISR overruns` all stayed 0.
  Each walk added 112 `TX retries` and 224 `Reply timeouts`, which is the 48 empty gear
  addresses and the 64 device ones.
- **40 page loads in Edge, no panic.** 20 without the key, 10 s apart, and 20 that
  logged in, 7 s apart. The counters ran on through them, so 1k did not restart. A few
  pings went unanswered; Home Assistant's sensors did not miss a sample.
- **Our own frames chatter.** `RX TX echo drop` grew by about 51 a frame, where a 16-bit
  frame has at most 34 edges and a 24-bit one 50. Nothing of the kind shows in replies.
- At its start the four lights that were on came up right.
- **`9d1c241` comes out of `dev` with this entry.** The code there is `73b06e8` again,
  byte for byte. The gap that change was to close, a frame lost during a flash write, is
  open again.

### Observed 2026-12-31 on 1k (replies misheard with the capture interrupt, `9d1c241`)

A `discover` and the read-back after it, from the operator, on the build that had
panicked that morning (the entry below). ESPHome 2026.12.3, `Receives during flash
writes: yes`. **The MCPWM receive path loses replies on real hardware.**

- **`discover` listed 12 of 1k's 16 lamps.** a7, a9, a10 and a12 `answered
  undecodably`, and a14 was called contested. Five of the 12 had no device type, and
  a11 no version. It ignored 91 other RX observations.
- **None of those lamps shares an address.** Walks of 1k on the GPIO interrupt list
  all 16. The `address aN clear` the walk suggests would have taken good addresses
  away.
- **Five of the seven lights failed some part of the read-back** that followed: the
  device-type enumeration stopped short on a4, a13 and a1 and was undecodable on a15,
  the level profile was malformed on a1 and undecodable on a2, and g3's level was
  undecodable on a13.
- **Home Assistant was told a wrong state.** After the panic's restart 1k reported g6
  off at 11:44:46. It was on, before and after, and the entity stayed wrong until the
  walk's read-back at 11:51:10. A light that cannot be read at a start shows as off, so
  only lights that are on say anything here: on this build 7 of 8 came up right, over
  two starts, and on the builds before it 9 of 9, over three.
- **Not a stale build.** A clean build of `9d1c241` on ESPHome 2026.12.3 puts all 17
  addresses of the panic exactly where 1k had them.
- **Why is not known.** One difference is a suspect: the GPIO interrupt reads the pin
  for the level after an edge, and the capture callback takes the direction of the
  last edge captured. An edge that chatters could leave that wrong, and the decoder
  then drops it as a repeat.

### Observed 2026-12-31 on 1k (a panic after a page load, on `9d1c241`; cause not found)

The operator's log and 1k's sensors in Home Assistant. The first panic on either
node since the recorder's history begins, 2026-12-21.

- **When.** `9d1c241` came up at 11:40:06. `Served the shell page` is the last line
  before the panic, at 11:44:36.05, and 1k was back at 11:44:46.04. An OTA restart
  takes about 6 s, so it died within about 4 s of the page. No session had opened.
  A browser at the same address opened one at 11:45:14 without trouble.
- **What.** An assertion in `tlsf_free()`, `block already marked as free`, under
  `close()` on a TCP socket. Innermost first: `tlsf_free`, `heap_caps_free`, `free`,
  `mem_free`, `memp_free`, `tcp_free`, `tcp_close_shutdown`, `tcp_close_ext`,
  `lwip_netconn_do_close_internal`, `lwip_netconn_do_delconn`. The crash record ends
  there, so whose socket it was is not known. The page's is the likely one.
- **How the trace was read.** Against builds of the same commit with the node's YAML.
  On the node's own ESPHome, 2026.12.3, all 17 addresses fall on the calls above. The
  compiler merged three branches of `tcp_close_shutdown()` into one `tcp_free()` call,
  so the line number `addr2line` gives there says nothing.
- **What it means.** The connection's memory had been freed already, or its heap
  header was overwritten. The trace does not say which, or by whom.

Not reproduced in QEMU (Espressif 9.2.2, 20260417), on emulated Ethernet, on ESPHome
2026.12.1, where 1k ran 2026.12.3. **QEMU has no MCPWM registers,** so these builds received by the GPIO
interrupt, not by the capture interrupt 1k was running.

- 200 scripted reloads, and 15 sessions in Edge with the key typed in, on the
  ordinary heap. A 16th Edge attempt, the first, got no session; why is not known.
- With `CONFIG_HEAP_POISONING_COMPREHENSIVE` and the whole heap checked every 2 s: 12
  Edge sessions; 164 runs of connections that ended badly (reset mid-page, never closed, idle,
  pushed out with data unread); 65 more, and 7 Edge sessions, with two log clients
  connected and the cores running in parallel; and 59 more while each direction lost
  12% of its packets. No corruption and no panic.

Read from source on the way, and not the cause here:

- **lwIP frees a connection in `TIME_WAIT` without telling its socket.**
  `tcp_abandon()` does it to make room for a 17th, and `tcp_slowtmr()` after 120 s. A
  later `close()` on the first kind takes the `CLOSED` branch and frees it again, which
  would leave this same trace. `web_linger()` is what leaves a socket open in that
  state. 1k's free heap was level at 87,160 B before the page load, where each such
  connection holds about 170 B, so there were none to push it out.
- **The capture interrupt touches no heap.** The driver reads two registers and calls
  the PHY, which stores to a static array.

### Verified locally on 2026-12-31 (RX edges by MCPWM capture, on top of `73b06e8`)

The fix for *P0 — The RX edge interrupt is not IRAM-safe*, as designed in Part 3 of
`todo.md`, *RX capture off the shared GPIO ISR service*, with the operator's
go-ahead. **Nothing here touched a device or a bus, and no host test reaches this
code.** What was checked is that it compiles, and what the interrupt can reach.

- **What changed.** RX edges come from an MCPWM capture channel, whose interrupt is
  its own and is cache-safe by `CONFIG_MCPWM_ISR_CACHE_SAFE`. The GPIO ISR service
  stays as the path for a chip without MCPWM, and for one whose capture timer is
  taken. `dali_phy_reset()` stops the producer with a flag on both paths.
- **One departure from the design.** It wanted the capture register's timestamps,
  converted to `esp_timer` microseconds. The time is still taken in the interrupt,
  which is no longer late once it runs through a flash write. So the settle
  suppression, the reply windows and the idle check compare what they always have.
- **The interrupt reaches nothing in flash.** From IDF's shared dispatcher, the
  driver's handler and the callback, every function was followed through the
  disassembly of four images: both sites' firmware, 2k's with PSRAM, the native
  firmware, and `dali_test.yaml` on ESP-IDF 5.5.5. All of them are in IRAM. The only
  flash addresses among them belong to FreeRTOS's own assertions, read by a chip
  that is already aborting.
- **The driver is the same** on IDF 5.5.5 and 6.1.1: the capture interrupt, its
  option, and its place in IRAM. ESPHome excludes the driver and uses it nowhere.
- **Host suites: 37/37,** which shows only that the decoder and the scheduler were
  not disturbed.
- **Builds.** `dali_test.yaml` on ESPHome 2026.12.1 and on 2026.9.0, the oldest
  supported, which is on ESP-IDF 5.5.5; the two sites' own configs; and the native
  firmware on 6.1.1, whose existing `sdkconfig` took the new option by itself. The
  component alone was compiled for the S3, which has the capture path, and the C3,
  which has only the GPIO one. `dali_test.yaml` links at 148,767 B of static RAM, 32 B
  more.

Not covered:

- A chip. Above all, that edges arrive with the right level: a falling pin is read
  as the bus going high, by the direction the capture reports and not by reading the
  pin.
- A flash write. The procedure is *Receiving while the flash is written* in
  `todo.md`.
- The fallback when the capture timer is taken.

### Verified on 2026-12-31 on 1k (only the light that moved read back; `73b06e8`)

Step 1 of *Couplers followed, and only what moved read back*, as `todo.md` had it.
The operator flashed 1k, with no rules on it, pressed the g5 coupler on, held it to
dim, pressed it off, and sent the log. The count in the `firing` line first appears
in `73b06e8`, so the node runs it.

- **`deferred level query firing: 1 of 7 lights`,** 0.6 s after the last `up`. One
  profile read and one level read followed, both of a0, and only `DALI Group 5` was
  published.
- **0.28 s from the read firing to the light published,** and the bus was done with
  it. The same press took 1.4 s and seven lights on `5ee3592`.
- **1k's stored group map is verified.** Otherwise all seven would have been read.

Not covered: two groups dimmed together, a full refresh on this build, a rule beside
the coupler's own command, and a press during a scan.

### Verified locally on 2026-12-31 (reading back only what moved, on top of `5ee3592`)

A command that leaves a level unknown used to re-read every light. It now re-reads
those that may share a gear with its target, by the group map:
`dali_group_map_may_share_gear()`, a set of entries in `dali_refresh_cursor.h`, and
`lights_reached_by()` in the component. **Nothing here touched a device or a bus.**

- **Host suites: 37/37,** with four new cases for the map and four for the cursor,
  on Zig's Clang as in the entry on following couplers.
  - On 1k's recorded layout, each group reaches itself and no other.
  - Ten faults put into the two each failed a case.
- **Builds.** `dali_test.yaml` and `dali_test_psram.yaml` on ESPHome 2026.12.1, the
  second because an atomic changed; the two sites' own configs, now without rules,
  against the working tree; and the native firmware on ESP-IDF 6.1.1.
  `dali_test.yaml` links at 148,735 B of static RAM, 8 B more.

Not covered:

- `lights_reached_by()` and the arming, which no host test reaches.
- Whether 1k's stored group map is verified. If not, every light is still read.

### Verified on 2026-12-31 on 1k (couplers followed with no rules; `5ee3592`)

Step 1 of *Couplers followed without a rule*, as `todo.md` had it. The operator
took `headless_dispatch:` out of 1k's YAML, flashed it, pressed the g5 coupler on,
held it to dim, pressed it off, and sent the log.

- **Following needs no rule.** One `on-step`, three `up` and one `off` each have a
  `followed` line, and there is no `dispatch observed` line.
- One read fired 0.6 s after the last `up`. a0 read 100, and `DALI Group 5` went on
  at 2 %. Off showed 0.1 s after the frame.
- **The read took 1.4 s and published all seven lights,** six of which had not
  moved. The entry above is the change that followed.

Not covered: RECALL MAX, a scene, a direct level, a press during a scan, and a rule
beside the coupler's own command.

### Verified on 2026-12-31 on 1k (couplers followed, the `observe` rules still in; `5ee3592`)

Steps 1 and 3 of *Couplers followed without a rule* in `todo.md`. The operator
flashed 1k from `ref: dev`, pressed the g5 coupler on, held it to dim, pressed it
off 16 s later, and sent the log. They report that it works. The ESPHome version
was not noted. `followed` lines first appear in `5ee3592`, so the node runs it.

- **Every frame was followed.** One `on-step`, four `up` 0.2 s apart, and one
  `off`: each has a `dispatch observed` line and a `followed` line, to g5, that
  agree.
- **One level read for the whole hold.** It fired once, 0.6 s after the last `up`,
  and read a0 at level 110. `DALI Group 5` went on at 2 %.
- **Off was shown 0.1 s after the frame,** with no query.
- **The read is of every light, not the one that moved.** All seven were asked,
  over 1.4 s, and all seven published again. That is as before; see *P2 — Scene
  and fade UX* in `todo.md`.
- `Heap free (internal)` read 87 kB, and its low-water mark 78 kB.

Not covered:

- Following with no rule: an `observe` rule matched every one of these frames and
  does the same thing, so this run cannot tell the two apart.
- RECALL MAX, a scene, or a direct level. The coupler sent none.
- A press during a scan, and a rule beside the coupler's own command.

### Verified locally on 2026-12-31 (couplers followed without a rule, on top of `2207ac6`)

`dali_dispatch_follow()`, and its call in the DALI task for every event. The
operator's couplers are DALI-1 and older Tridonic ones, programmed to command
groups directly, so no rule can change what they do. All eight rules on the two
sites were `observe`. **Nothing here touched a device, a bus or Home Assistant.**

- **Host suites: 37/37,** `test_dispatch` with four new cases.
  - Following gives what an `observe` entry gives for a frame's own target, for
    every data byte, as a level and as a command, from on and from off.
  - A `toggle` rule on the coupler's own target still alternates, because
    following runs after the rules.
  - Five faults put into the new function each failed a case. A sixth, dropping
    its check for 24-bit events, cannot be seen: the parser gives those no target.
- **With another compiler.** MSYS2 is not at `C:\msys64` on this machine, so the
  suites ran on Zig 0.17.1's Clang, from a scratch folder, each source compiled
  once and without `-Werror`. Unmodified `2207ac6` passed 37/37 the same way, with
  the same three Clang-only warnings, in `test_discovery.c` and `test_web.c`. GCC
  has not compiled this change's tests; CI will.
- **Builds.** `dali_test.yaml` and `dali_test_locked.yaml` on ESPHome 2026.12.1,
  the two sites' own configs against the working tree, 2k's with PSRAM, and the
  native firmware on ESP-IDF 6.1.1. `dali_test.yaml` links at 148,727 B of static
  RAM, the same as before. `dali_test_psram.yaml` was not built: no atomic changed.
- **The page's script parses** in Edge. The one line added to it was not looked at.

Not covered:

- A coupler. The procedure is *Couplers followed without a rule* in `todo.md`.
- The call in the DALI task, which no host test reaches. In particular, a press
  during a scan, where rules do not run and following does.

### Verified locally on 2026-12-30 (lights set up on the device, on top of `37327bd`)

`spares:`, the `light` and `restart` verbs, `export lights`, and the page's
**Lights** view. **Nothing here touched a device, a bus or Home Assistant.** QEMU
as in the entries below, with `aioesphomeapi`, the client library Home Assistant
uses, over the encrypted API. The emulator was told to stop when the firmware
restarts itself and then started again, because it cannot restart in place.

- **Host suites: 37/37,** `test_lights` new with 13 cases.
- **End to end, 15 checks.**
  - Spares in no use are never listed to a client, and nothing is ever sent to
    address 0, which is what an unset target would be.
  - Added lights were listed after `restart` under their own names, with the
    color modes of the YAML's light and a key each.
  - The same three commands to the YAML's light, one for a group and one for an
    address each went to its own target, with the same levels. A coupler's frame
    to the group moved the group light's state.
  - Doubles by name or target, in the list or against the YAML, were refused by
    name.
  - Rename, remove, revert, save and a power cycle each left exactly the lights
    they should.
  - Another firmware over the same flash, whose YAML had gained a `Kitchen` and
    had one spare: only the YAML's `Kitchen` was listed, the log and `light list`
    said why, and going back to the first firmware brought every light back.
  - An export with device lights in it validates.
- **The page, 12 checks on a locked shell:** every option, both ways round the
  order the device checks them in, a light that is added while an option of it is
  refused, saving, restarting and coming back by itself, and starting from the Map
  for a gear and for a group, with a gear put into the page's copy of the
  inventory. The suites of the entries below passed again.
- **On ESPHome 2026.9.0, 13 of those checks,** all but the two that need the
  other firmware. That release derives an entity's key from the name in another
  way, and the lights had other keys, as the YAML's did. `dali_test.yaml` compiles
  there too.
- **A light keeps its key when it moves into the YAML.** On both releases the key
  worked out on the device was the one ESPHome's own build gives an entity of that
  name.
- **Builds.** All three local configs on ESPHome 2026.12.1, and the native
  firmware on ESP-IDF 6.1.1. `dali_test.yaml` links at 148,727 B of static RAM,
  1,536 B more, with four spares in it. A spare takes 352 B.

Not covered:

- Home Assistant itself, and above all what it does with a light that is renamed
  or removed on the device.
- A software restart on a chip, and how long the page waits for one over Wi-Fi.
- The heap a spare costs.

### Verified locally on 2026-12-30 (dispatch rules set on the device, on top of `242a7ec`)

The `rule` verb, `export rules`, the page's **Rules** view, and `dali_rules.c`
under them. **Nothing here touched a device or a bus.** The firmware ran in QEMU
as in the entry below, with one addition that is not in the tree: an API action
that puts a frame in the event queue, as the scheduler's callback does.

- **Host suites: 36/36,** `test_rules` new with 16 cases. "This rule never runs"
  is checked against `dali_dispatch()` itself, over every pair of 22 rules and
  the events they can meet.
- **The device and the YAML schema judge rules alike.** `dali_rule_valid()` and
  `_validate_dispatch_entry()` gave the same answer for 26,460 combinations of
  the fields, 1,945 of them valid. Each valid one came back the same through its
  bytes and its text.
- **End to end, 16 checks.** The DALI task's own log said which rule ran.
  - A changed rule ran from the next event, and a removed one no longer did.
  - A power cycle kept saved rules and dropped unsaved ones. The boot log named
    the YAML's rules as not in use.
  - An empty set could be saved, and ran as no rules, not as the YAML's.
  - `rule forget` brought the YAML's back at once and for good.
  - 60 edits while 498 events went in: no crash, and the last edit ran.
- **The page, 14 checks on a locked shell,** and one more, with an input device
  put into the page's copy of the inventory, for **Add a rule** on the Map. The
  suites of the entry below passed again on both builds.
- **Found on the way:** `export config` wrote `action: off` bare, which YAML reads
  as a boolean, so such an export did not validate. It is quoted now, and an
  export with that rule validates on ESPHome 2026.12.1.
- **Builds.** All three local configs on ESPHome 2026.12.1, and the native
  firmware on ESP-IDF 6.1.1. `dali_test.yaml` links at 147,191 B of static RAM,
  1,008 B more: the YAML's set, the running one and the stored record.

Not covered:

- A real switch, sensor or lamp. In QEMU the PHY cannot send, so each action
  ended as `not sent` after the rule had matched.
- A software restart after a save. QEMU was power-cycled.
- What a save costs in lost RX edges.
- ESPHome 2026.9.0, which the entry below covers for the tree before this.

### Verified locally on 2026-12-30 (a key on the web shell, on top of `434757f`)

`shell: encryption: key:`, the page's two reconnect fixes, and ESPHome 2026.9.0
as the minimum. **Nothing here touched a device or a bus.** The firmware ran in
QEMU (Espressif 9.2.2, 20260417) on emulated Ethernet, built on ESPHome
2026.12.1; the browser was Edge.

- **Host suites: 35/35,** six new cases in `test_web` among them. This machine
  has no MSYS2, so they were built with Clang (Zig 0.17.1) from a scratch
  directory. Clang warns about three lines of `test_web.c` and
  `test_discovery.c` that GCC does not; `-Werror` was off for that reason only.
- **The page's cryptography agrees with others'.** X25519 against RFC 7748,
  section 6.1, and against Python's `cryptography` over 300 random pairs;
  SHA-256, HMAC and ChaCha20-Poly1305 against their published vectors; the
  whole handshake against Python's `noiseprotocol`, and against noise-c on the
  emulated device.
- **A client that breaks the rules gets nothing, 17 checks.**
  - Refused with 4001: a wrong key, ESPHome's own API prologue, a hello of any
    other length, a recorded hello replayed, an altered message, and a message
    sent twice.
  - Refused with 1003: a line in the clear, before the handshake and after it.
    Refused with 1007: a sealed message holding two lines. None of the lines
    ran.
  - A connection that never proves the key is dropped after 10 s, and the shell
    was free to a browser with the key meanwhile.
  - Two browsers that both finish the handshake: one gets the session, the
    other is told it is busy, and the first carries on.
  - Port 2323 is closed. `export config` prints neither the key nor a port.
- **The page, 15 checks with a key and 10 without.** It asks for the key, says
  when one is refused, forgets it on **Lock**, and keeps it when told to.
  Terminal, Help and Map work the same either way.
- **Cost.** 12.1 kB more page (61,941 B against 49,847 B, gzipped). A session
  held under 600 B of heap, and free heap was level over 60 sessions and 60
  refusals. The handshake left 9,492 B of the session task's 12,288 B stack
  unused. Static RAM grew by 16 B.
- **Two faults found on the way, both older than the key.**
  - A reload was answered "busy" whenever the old page's closing frame was lost.
    A packet capture showed that frame sent again 1.2 to 1.5 s later in each
    case. The page now asks again: 24 of 24 reloads.
  - Edge kept a page it had left, with its socket open and no closing frame for
    the 50 s it was watched. The page now closes it when left: the shell was
    free in 0.3 s, 16 times of 16, and Back took it up again.
- **One fault in the new code, found by `dali_test_locked.yaml`.** With no `api:
  encryption:`, nothing pulled `noise_rand_bytes()` into the link, and the build
  failed. That is why that config has none.
- **Not ESPHome's handshake class.** `NoiseResponderHandshake` moves the loop's
  timing, and takes a key pair from a global slot the API server fills, without
  a lock. The shell runs on a task of its own. `dali_shell_lock.h` has the rest.
- **Builds.** `dali_test.yaml` and `dali_test_locked.yaml` compile on ESPHome
  2026.12.1 (ESP-IDF 6.1.1) and on 2026.9.0 (5.5.5), `dali_test_psram.yaml` on
  2026.12.1, and the native firmware on ESP-IDF 6.1.1. 2026.6.0 is refused with
  `This component requires at least ESPHome version 2026.9.0`.

Not covered:

- A device, Wi-Fi, or a bus. QEMU's timing says nothing about a real chip's, so
  the 40 ms the handshake took there is not a figure.
- Any browser but Edge, and any phone.
- A verb that waits on the bus over a locked session. The emulated bus has no
  gear, so `discover` was not run to its end.

### Verified on 2026-12-17 (`release-packaging.yml` from a tag push, `v3.2.1` at `c2c3b84`)

The first tag push to run the release job, which the `v3.2.1` CHANGELOG entry
for it still describes as not having happened. `dev`, `main` and `v3.2.1` went
up in one `git push --atomic`, after `Host Tests`, `ESP-IDF Build` and
`ESPHome Build` had passed on `700dd38`, whose tree the merge has unchanged.
Nothing here touched a device or a bus.

- **Run `49940811437`, both jobs successful,** 00:23 to 00:26 UTC.
  - The build job compiled `v3.2.1` from an empty directory, fetched over
    HTTPS, on ESPHome 2026.12.1 and ESP-IDF 6.1.1, the then-latest release.
  - The release job published `v3.2.1` as Latest and not a prerelease.
- **The Release body is the tag's `## v3.2.1` section,** byte for byte apart
  from trailing blank lines, as extracted locally before the push.
- **CI on the pushed refs passed:** all three workflows on `main` and on
  `dev`, both at `c2c3b84`.

Not covered:

- The prerelease, not-Latest and refusal branches, which still ran only
  against a stubbed `gh`.
- A device. `v3.2.1` has not been flashed.

### Release prep for `v3.2.1`, 2026-12-17 (code at `3ede56f`)

The operator asked for `v3.2.1` once `v3.2.0` was found not to compile on
ESPHome 2026.12, and for the published configs to follow `main` from this
release on. Nothing here touched a device or a bus.

- **The ESPHome pin is 2026.12.1,** the newest stable release on PyPI and the
  version Home Assistant's Device Builder runs.
- **The builds are the ones in the entry below:** `dali_test.yaml` on
  2026.12.1 and 2026.11.0, the native firmware on IDF 6.1.1, and 35/35 host
  suites. None of the code has changed since.
- **`dali_test.yaml` without its `shell:` block compiles on 2026.12.1** with no
  warning, from a copy in a build directory of its own.
- **`dali-starter.yaml` validates against `main`** on 2026.12.1, fetched from
  GitHub. `main` was still `v3.2.0` then.

**Memory, re-measured.** The README table is updated from this.

| Segment | With `shell:` | Without | Region |
|---|---|---|---|
| Static DRAM | 146,167 B (80.9%) | 74,679 B (41.3%) | 180,736 B (`dram0_0_seg`) |
| ↳ `.bss` | 129,544 B | 58,088 B | |
| ↳ `.data` | 16,463 B | 16,431 B | |
| ↳ `.noinit` | 160 B | 160 B | |
| IRAM (`.text` + `.vectors`) | 79,911 B (61.0%) | 79,911 B (61.0%) | 131,072 B |
| App image | 1,086,928 B (59.2%) | 936,304 B (51.0%) | 1,835,008 B |

- **Both DRAM columns grew 2,443 B since `v3.2.0` and IRAM 944 B, while the
  images shrank by 9,687 B and 9,059 B.** None of it is this project's: the
  rename and `std::isfinite` change no code, and the native image is the same
  size as before them. It is ESPHome 2026.12.1 on IDF 6.1.1. Not itemised.
- **The shell costs 71,488 B of RAM and 150,624 B of flash.** At `v3.2.0` it
  cost 71,488 B and 151,252 B.
- **`proto_dali_shell.c.obj` holds 69,593 B of static data,** as at `v3.2.0`.
- **The browser page is 47,776 B,** 3 B more than the `v3.2.0` measurement,
  which predated that prep's three-line edit to `dali_commands.md`.

**`CHANGELOG.md` against the tree.**

- **The four `DALI_SCHED_*` states and `std::isfinite` are in `HEAD` and
  absent at `v3.2.0`.**
- **`idf-build.yml` pins `v6.1.1`, `pyproject.toml` pins `esphome==2026.12.1`,
  and `release-packaging.yml` has its `release` job.**
- **Labels.** The IDF 6.1.1 entry said CI had not run the new pin. It now
  says CI built the release commit, which is the condition this release is
  tagged on.

### Verified locally on 2026-12-17 (ESPHome 2026.12.1 and ESP-IDF 6.1.1, uncommitted on `dev` at `db71638`)

Home Assistant's ESPHome Device Builder had updated to 2026.12.1, and
`dali-1k.yaml` failed to compile there twice, at 00:47 and 00:52; the add-on
log records only `exit code 1`. Other nodes built on the same add-on version.
Nothing here touched a device or a bus.

- **2026.12.1 builds ESP-IDF 6.1.1, up from 5.5.6 at 2026.11.0.** Its
  `ESP_IDF_FRAMEWORK_VERSION_LOOKUP` recommends 6.1.1, with picolibc as the C
  library.
- **The failure reproduced locally.** With the pin moved to 2026.12.1,
  `dali_test.yaml` failed in the same way. With ninja run on to the end, the
  six `esphome/components/dali` C++ files and the generated `main.cpp` failed,
  from two causes and nothing else:
  - picolibc's `<sys/sched.h>` defines `SCHED_IDLE` as 5. ESPHome's
    `helpers.h` includes `<iterator>`, which reaches it through libstdc++'s
    `gthr-default.h`, IDF's `pthread.h` and picolibc's `<sys/types.h>`.
    `DaliSchedState`'s `SCHED_IDLE = 0` then read `5 = 0`.
  - `dali_light_profile.h:34` called `isfinite` unqualified, and picolibc's
    `<cmath>` declares only `std::isfinite`.
  - The C files compiled, but only because of what they include before
    `dali_scheduler.h`. One that included `<pthread.h>` first would have
    failed the same way.
- **The fix:** the four states renamed `DALI_SCHED_*`, and `std::isfinite`
  with `<cmath>`. `v3.2.0` has both faults.
- **Builds after the fix:**
  - `dali_test.yaml` compiles on 2026.12.1, with no warning in any of the
    build logs. The build was incremental over a directory that a manual
    `ninja -k 0` run had used. That run had configured the bootloader
    sub-build with an `esp-14.2.0` compiler, which IDF 6.1.1 refuses. Deleting
    `bootloader` and `bootloader-prefix` cleared it. RAM 146,167 B, flash
    1,086,814 B.
  - `dali_test.yaml` compiles on 2026.11.0, on IDF 5.5.6, from an empty build
    directory, with no warning.
  - The native firmware builds on IDF 6.1.1 after `idf.py fullclean`, with no
    warning. The image is 312,480 B, as on 2026-12-14.
  - All 35 host suites pass.
- **ESP-IDF 6.1.1 on this workstation,** installed by EIM:
  - EIM's prerequisite check failed with `[FAIL] pip:
    C:\msys64\ucrt64\bin\python3.exe: No module named pip`. EIM takes the
    first `python3` on `PATH`, and `C:\msys64\ucrt64\bin` is on the user
    `PATH`. Started from a shell without it, EIM fell back to a CPython with
    pip and installed, with the venv on its own Python 3.11.15.
  - Its failed attempts had prepended `C:\Espressif\tools\python`, its
    `Scripts`, and v6.0.1's `xtensa-esp-elf-gdb\16.3_20250913\...\bin` to the
    user `PATH`. All three were removed.
  - This EIM's generated `Microsoft.v6.1.1.PowerShell_profile.ps1` sets
    `IDF_PATH`, `IDF_TOOLS_PATH` and `IDF_PYTHON_ENV_PATH`. The 2026-12-14
    entry below found a profile that did not, on the other workstation; that
    finding holds for the EIM build it was made with, not for every one.

Not covered:

- A device. Nothing was flashed.
- CI on the new pin.

### Verified locally on 2026-12-14 (native firmware on ESP-IDF 6.1.1, code at `76c51f6`)

The operator replaced ESP-IDF 6.0.1 with 6.1.1, installed by EIM, and asked
for the native build to work on it. `idf-build.yml` moved to `v6.1.1` with it.
Nothing here touched a device or a bus.

- **EIM's profile sets no `IDF_*` variables.**
  `Microsoft.v6.1.1.PowerShell_profile.ps1` puts the tools and its venv on
  `PATH`. It prints `IDF_PATH`, `IDF_TOOLS_PATH` and `IDF_PYTHON_ENV_PATH` at
  the end, but never sets them.
  - `idf.py` then defaults to `~\.espressif` and stops with
    `...\python_env\idf6.1_py3.14_env\Scripts\python.exe doesn't exist`.
  - The workstation's profile now sets all three, to the paths EIM records in
    `C:\Espressif\tools\eim_idf.json`. A fresh shell that loads only the
    profile builds.
- **`build/` was still configured on 6.0.1,** at `C:\esp\v6.0.1\esp-idf`,
  which had been removed. It took `idf.py fullclean` and a full build.
- **The compiler did not change.** Both versions ship GCC
  `esp-15.2.0_20251204`.
- **Two builds, both clean.** One used the workstation's `sdkconfig`. The
  other ran in a separate directory from `sdkconfig.defaults` alone, as CI
  builds.
  - All 30 `components/dali` sources and both `main/` files compiled, with no
    warning from this project's code. Both images are 312,480 B.
  - The workstation `sdkconfig` migrated two symbols:
    `CONFIG_MBEDTLS_ATCA_HW_ECDSA_SIGN` and `..._VERIFY` became
    `CONFIG_MBEDTLS_SECURE_ELEMENT_DRIVER_ENABLED`.
  - All 10 symbols in `sdkconfig.defaults` reach the generated `sdkconfig`
    with their values.
  - The warnings left are IDF's own: five CMake component-validation warnings
    between `wpa_supplicant` and `esp_wifi`, and Kconfig deprecation notes.
- **The `espressif/idf:v6.1.1` image** that `esp-idf-ci-action` pulls exists
  on Docker Hub, pushed 2026-11-13.

Not covered:

- CI, which has not run the new pin;
- a bus: no 6.1.1 build has been flashed. See *The native firmware on
  ESP-IDF 6.1.1* in `todo.md`.

### Verified in CI on 2026-11-19 (the release job, from `68c1cd8`; `v3.2.0` released)

The operator pushed `v3.2.0` and found no GitHub Release. None had ever been
made by a workflow: `v2.0.0`, `v3.0.0` and `v3.1.0` were created by hand, each
with its `CHANGELOG.md` section as the body. At the operator's request,
`release-packaging.yml` gained a job that does the same once the tag has built.
The tag's own copy of the workflow predates that job, so it was run by hand.

- **Run 44518158036,** dispatched from `dev` at `68c1cd8` with `ref: v3.2.0`
  and `release: true`. GitHub accepted the new input, although the default
  branch's copy of the workflow does not declare it.
- **The packaging job built `v3.2.0`** from an empty directory on the latest
  ESPHome. The release job then published `v3.2.0` at 11:51:35Z, as Latest
  and not a prerelease, under `github-actions[bot]`.
- **The body is the tag's `## v3.2.0` section,** 194 lines, identical to the
  section extracted locally.
- **Before the push, a dry run with `gh` stubbed by local git** took four
  cases:
  - `v3.2.0` was released as Latest;
  - `v3.1.0` would have been released with `--latest=false`;
  - `v1.0.5-dev`, which has no `CHANGELOG.md`, was refused with a named error;
  - `main` was refused as not a tag.

  The extraction reproduces the published bodies of `v2.0.0`, `v3.0.0` and
  `v3.1.0`, apart from trailing blank lines the hand-made bodies carry.

Not covered:

- a tag push, which runs the job from the tag's copy of the workflow; the
  first is the next release;
- on GitHub, the prerelease, not-Latest and already-exists branches.

### Verified locally on 2026-11-19 (`v3.2.0` release prep, code at `b8b5269`)

The checks `todo.md` lists for a release. The code is `b8b5269`, the `dev`
head, on which CI's Host Tests, ESP-IDF Build and ESPHome Build passed. The
release-prep change touches only documentation and the two pinned configs.
The operator chose `v3.2.0` as a minor release. Nothing here touched a device
or a bus.

- **The ESPHome pin stays at 2026.11.0.** PyPI lists no later stable
  release.
- **35/35 host suites build and pass** with MSYS2 UCRT64.
- **`dali_test.yaml` compiles on 2026.11.0 with no warning.** So does
  `_local/dali-noshell.yaml`, the same config without its `shell:` block, in a
  build directory of its own. That copy was regenerated from `dali_test.yaml`:
  the old one predated two dispatch rules and the API key change.
- **`dali-starter.yaml` validates** as a copy pointing at the working tree,
  deleted afterwards. Its pin to `v3.2.0` fails `esphome config` until the tag
  exists.

**Memory, re-measured.** The README table is updated from this.

| Segment | With `shell:` | Without | Region |
|---|---|---|---|
| Static DRAM | 143,724 B (79.5%) | 72,236 B (40.0%) | 180,736 B (`dram0_0_seg`) |
| ↳ `.bss` | 127,736 B | 56,280 B | |
| ↳ `.data` | 15,828 B | 15,796 B | |
| ↳ `.noinit` | 160 B | 160 B | |
| IRAM (`.text` + `.vectors`) | 78,967 B (60.2%) | 78,967 B (60.2%) | 131,072 B |
| App image | 1,096,615 B (59.8%) | 945,363 B (51.5%) | 1,835,008 B |

- **Both columns grew about 810 B since `v3.1.0`:** 816 B with the shell and
  808 B without. That is the dispatch pool, the light's echo profile, and
  ESPHome 2026.11.0's own 88 B, as the entries of 2026-11-12 and of this date
  itemise.
- **The shell costs 71,488 B of RAM and 151,252 B of flash.** At `v3.1.0` it
  cost 71,480 B and 150,032 B.
- **`proto_dali_shell.c.obj` holds 69,593 B of static data,** 5 B more than
  at `v3.1.0`.
- **The browser page is 47,773 B,** up from 46,964 B.
  - `shell.html` is unchanged since `v3.1.0`. The page embeds
    `dali_commands.md`, which gained 36 lines.
  - This build's page predates this prep's three-line edit to that file.

**`CHANGELOG.md` against the tree.**

- **Every symbol the `v3.2.0` section names as new is in `HEAD` and absent at
  `v3.1.0`:**
  - `DALI_ERR_BUS_ACTIVE`, `tx_deferred_rx`, and the two gap constants;
  - `dali_dispatch_cb()`, `DaliDispatchDoneCb` and `dali_dispatch_init()`;
  - `bus_held_elsewhere`;
  - the four `dali_light_profile` additions, and `entity_name()`.

  So are the strings `TX deferred (RX)`, `dispatch sent`, `instance
  enumeration failed` and the close reasons. The four removed `DALI_SHELL_*_MAX`
  macros are in `v3.1.0`'s `dali_shell.h` and not in `HEAD`.
- **Three API lines corrected:**
  - `dali_dispatch_cb()` is new, not a changed signature.
  - `dali_dispatch_init()` matters only after the scheduler is re-initialised,
    because the pending slots are static and start empty.
  - `bus_held_elsewhere` sits after `bus_release`, not at the end of
    `DaliShellHooks`. The in-tree binding assigns every hook by name.
- **The labels match the entries of 2026-11-12 and 2026-11-19.** None
  changed.
- **The section now opens with a summary.** It names the two things an
  upgrade can meet: `devmem write` behind the policy, and the C API lines.

**Docs brought up to date for the tag:**

- The starter's `allow_commissioning` comment, `commissioning_readme.md` and
  `dali_commands.md` now name `devmem write` among what the policy refuses.
- The README no longer says the pre-transmit idle check busy-waits on every
  frame. Its host suite count reads 35.

Not covered: a flashed `v3.2.0` build, and a bus. `release-packaging.yml` runs
on the tag only once it is pushed.

### Verified locally on 2026-11-19 (the `get_name()` deprecation, on `7e5d456`)

The fix for the four warnings in the entry below: a helper, `entity_name()` in
`dali_component.h`, reads an entity's name through `get_name_progmem()` from
2026.11.0 on and through `get_name()` before, switching on
`ESPHOME_VERSION_CODE`. The light, the sensor and the export's text sensors use
it. The tree was not committed when this was run. Nothing here touched a device
or a bus.

- **`dali_test.yaml` compiles on 2026.11.0 with no warning.** It rebuilt the
  seven translation units that include `dali_component.h`, the three that
  warned among them. RAM (143,724 B) and flash (1,096,615 B) are the same to
  the byte as without the fix. On the ESP32 the new accessor returns the
  pointer `get_name()` did.
- **It compiles on 2026.6.0, the `manifest.json` floor, with no warning.**
  - The run used `uvx --from esphome==2026.6.0`, on an ignored copy of
    `dali_test.yaml` named `dali-test-floor`, so that it kept its own build
    directory.
  - That version builds through PlatformIO, with ESP-IDF 5.5.4.
  - The generated `version.h` reads 2026.6.0, so the older branch is the one
    that compiled. The newer one would not have: 2026.6.0 has no
    `get_name_progmem()`.

### Verified locally on 2026-11-19 (ESPHome pin to 2026.11.0, code at `27d48cc`)

The operator's Home Assistant now builds with ESPHome 2026.11. Its compiles of
1k and 2k, both `ref: dev`, showed deprecation warnings that the 2026.10.2 pin
could not reproduce, so the pin moved. Nothing here touched a device or a bus.

- **The pin moved to 2026.11.0,** released 2026-11-18 and the only stable
  2026.11 on PyPI. ESP-IDF stays at 5.5.6.
- **`uv lock` did not resolve until Intel macOS was left out.**
  - On Darwin x86_64, 2026.11.0 requires `cryptography==50.0.2` and
    `aioesphomeapi==46.25.1`, which requires `cryptography<49` there.
    2026.10.2 required 48.0.1 on that platform.
  - uv locks every platform at once, so one platform's conflict fails the
    whole lock.
  - `[tool.uv] environments` now excludes Darwin x86_64. Nothing here builds
    there, and CI runs on `ubuntu-latest`.
- `uv lock` updated 15 packages and removed `bitstring` and `tibs`. Among them,
  `aioesphomeapi` went from 46.12.0 to 46.25.1 and `esptool` from 5.4.0 to
  5.6.0.
- **`dali_test.yaml` compiles on 2026.11.0** in a full rebuild of 931 steps.
  It has four warnings and no other, all the same deprecation:
  `EntityBase::get_name()`, to be removed in 2027.5.0.
  - They come from three call sites: `dali_config_export.cpp:165`,
    `light/dali_light_output.h:83` and `sensor/dali_input_sensor.h:38`. Two
    translation units include the light's header, so it warns twice.
  - They are the warnings the operator's builds showed.
- **RAM is 143,724 B,** 88 B over the 143,636 B at `5b88772` on 2026.10.2.
  Since `5b88772` only documentation has changed, so the 88 B are ESPHome's.
- **The replacements do not exist at the floor.** `get_name_to()`,
  `write_name_to()`, `get_name_progmem()` and `get_log_name()` are new in
  2026.11.0. Neither 2026.6.0, the `manifest.json` floor, nor 2026.10.2 has
  them. This was read from `entity_base.h` in the PyPI wheels. Both versions
  generate `ESPHOME_VERSION_CODE`.

### Verified on 2026-11-12 on 2k (a refresh no longer resends a reading; `5b88772`, ESPHome 2026.10.2)

*A refresh no longer resends a bus reading* in `todo.md`, run with the
operator's go-ahead, and the compile the local entry below left open.

**The build.**

- The operator pushed `5b88772` at 20:53:11 and flashed both nodes from `ref:
  dev`, with `refresh: 0s`. 1k reports a build at 20:53:28, 2k at 20:53:51.
- ESPHome rewrites that stamp only when the sources or the config change.
  `5b88772` is the only change on `dev` since the 17:1x builds. So both nodes
  run it, unless a config change alone set the stamp. The commit was not read
  from either device.
- **`dali_test.yaml` compiles on ESPHome 2026.10.2** from the working tree at
  `5b88772`, in a fresh build directory, with no warning. RAM is 143,636 B,
  24 B over the second batch: each light's echo now carries its profile, and
  each light holds `profile_known_`.

**2k, two sessions of three `discover` walks back to back,** the same session
that sent `tx off to group 0` at 19:45. The 2k log streamed at DEBUG.

- **Every walk found a0–a4 in g0, and d0 with 4 instances.** The lamps were
  on at level 85 this time, so a resent echo would have read `tx level 85 to
  group 0`.
- **The race recurred after the third walk of each session.** Two refresh
  passes ran back to back, the second starting as the first pass's reading
  arrived:

  | Session | Second pass's `query level profile` | First pass's reply, level 85 | `'DALI Group 0' >> ON` | Second pass's `query actual level` |
  |---|---|---|---|---|
  | 1 | 20:57:15.380 | 20:57:15.386 | 20:57:15.486 | 20:57:15.765 |
  | 2 | 20:59:24.355 | 20:59:24.363 | 20:59:24.473 | 20:59:24.817 |

  At 19:45 the same order ended in `tx off to group 0`, 48 ms after the second
  pass's level query.
- **No `dali.light` line appeared at all in either session,** and no W or E
  line.
- **The quiescence bracket released each time.** The Steinel's lux events
  resumed at 20:59:24.453. Their event information alternates between 1 and
  2.
- Someone was in the corridor during the second session, with occupancy
  reading `Present + Moving`. No further walks were run.

Not covered: 1k, where the group lights' members could disagree and a resend
would be visible; and a profile that changes between the push and the write,
which only the host vector reaches.

### Verified locally on 2026-11-12, third batch (a refresh no longer resends a reading; uncommitted on `dev` at `cdd4bcd`)

The fix for *A refresh can send a bus reading back as a command*, in
*Investigations*. Nothing here touched a device or a bus.

- **The two decisions moved into `dali_light_profile.h`,** where the host
  suite reaches them:
  - `dali_light_profile_changed()` decides whether a refreshed profile
    invalidates the cache;
  - `DaliLightEcho`, with `dali_light_echo_record()` and
    `dali_light_echo_take()`, recognizes the echo of a reading.

  `DaliLightOutput` calls them. It keeps a `profile_known_` flag, which the
  first profile sets and nothing clears. `begin_level_profile_update()` no
  longer clears the echo.
- **35/35 host suites build and pass.** `test_light_profile` has 22 tests, up
  from 14:
  - the first profile and each field's change count as changed, and an
    unchanged refresh does not;
  - an echo matches its own reading once;
  - an echo of OFF matches OFF only;
  - a different write consumes the echo;
  - an echo survives a profile change that would map its brightness to
    another level;
  - the 2k sequence replayed through `dali_light_write`: a reading of OFF,
    an unchanged refresh, then the echo. The echo is recognized, and the same
    OFF taken as a command is suppressed.
- **`dali_light_output.cpp` passes a syntax-only check** with the flags of the
  `dali_light_output.cpp` entry in `_local/.esphome/build/dali-2k`'s
  `compile_commands.json`, with no warning. A deliberate error in a probe
  file was reported, so the check was live.
  - That tree is from 2026-08-13: ESP-IDF 5.5.5, with that day's ESPHome
    headers.
  - No other source includes the two changed headers.
- **Not covered:** a compile of `dali_test.yaml`, the native build, which does
  not build the ESPHome layer, and a bus. The bus check is in `todo.md`, *A
  refresh no longer resends a bus reading*.

### Verified on 2026-11-12 on 1k and 2k (received-frame spacing, the close reasons, a busy shell; `cdd4bcd`, ESPHome 2026.10.2)

Part 1 of `todo.md`, run with the operator's go-ahead, without `identify`.

**The method:**

- **The build.** The operator flashed both nodes from `ref: dev`. They report
  ESPHome 2026.10.2, compiled at 17:11 (1k) and 17:13 (2k), after `cdd4bcd`
  reached `origin/dev` at 16:27. The ref was inferred from those times, not
  read from a device.
- **Sessions.** Everything ran from the workstation over the LAN: 1k at
  192.168.1.103 and 2k at 192.168.1.216.
  - `tools/dali-shell` took a piped script, so each run was one session, with
    `sleep` in the script to pace lines.
  - Raw sockets were used where a client had to misbehave.
- **Logs.** Both device logs were streamed with `uv run esphome logs`, 1k at
  INFO and 2k at DEBUG. Neither showed a W or E line except the HTTP refusal
  below.
- **Bus traffic.** All of it was queries, three `discover` walks on 2k, and
  45 `quiescent off all` broadcasts, which change nothing on a device that is
  not quiescent. Lamp state did not change, but one walk was followed by an
  OFF the firmware sent itself; see *A refresh can send a bus reading back as
  a command*, in *Investigations*.

**1k, no bus traffic but the restore scan.**

- **`exit` by end of input.** The log read `Shell session closed: the client
  closed it`.
- **A client that stops reading.** A raw socket set `SO_RCVBUF` to 256, sent
  `help`, `schema`, `help`, `schema` and never read.
  - The log read `Shell session closed: the client stopped reading (errno 11)`
    10.6 s after the session opened.
  - Per *Why a session closed*, step 2, `find switches 120` was the trigger.
    It writes only when an event arrives, too little to fill the send buffer
    of a client that has stopped reading, so it would not have triggered it.
- **`restore` after the update's reboot.** `backup status` read `16 entries and
  0 instance setting(s), loaded from storage`. `restore plan` read `16
  matched, 16 already correct, 0 move(s)`. Its scan took 49 s. The step that
  saves a new backup was not run, to leave the stored one alone.
- **A busy shell stays reachable.** A session was held for 50 s. During it:
  - `--list` read `dali-1k  192.168.1.103  DALI shell on 2323, in use`, in
    4.3 s.
  - `dali-shell` with no `--host`, stdin a pipe, listed 1k as `(in use)` and
    stopped with `Pass --host to choose one`.
  - `--host 192.168.1.103` reported `accepted the connection but sent no
    greeting in 10s: another session is probably open` after 10.4 s. On
    2026-11-11 the same step read `timed out`.
  - When the held session ended, the device accepted the two probes from its
    backlog. Each logged `Shell session opened from unknown` and then `Shell
    session closed: the client reset the connection (errno 104)`, in the same
    millisecond. The `--host` attempt closed in order.
- **HTTP refusal, by curl rather than a browser.** A POST to port 2323 logged
  `Closed a connection from 192.168.1.246 that opened with an HTTP request;
  nothing it sent was run` at WARN, then `Shell session closed: it opened with
  an HTTP request`. curl reported `Received HTTP/0.9`, so the device sent no
  bytes before closing.

**2k, received-frame spacing.** The Steinel's lux instance emitted
`0x008002` every 3.000 s and the occupancy instance `0x00840C` every 30 s. On
2026-11-11 the lux event read `0x008001`.

- **Six captures of 25 `query a0 status` each, back to back:** 150 replies
  and no event at all.
  - The two events of that interval came late: 0.82 s and 0.17 s after their
    3 s marks.
  - Mapped onto the capture clock through the node's own sensor polls, they
    fall at about the gaps between captures, when capture was off. That
    mapping is good to about 0.15 s.
  - So while queries ran back to back, about 10.7–12 ms apart, the Steinel did
    not transmit. It needs 13.5 ms or more of idle.
- **One capture of 50 queries, 200 ms apart:** five events were captured, on
  their 3 s marks.
- **Gaps measured,** from an `rx` record to the next `tx`, less the forward
  frame's 17 or 25 bit periods:

  | After | n | Least `timestamp_us` difference | Required | Least gap |
  |---|---:|---:|---:|---:|
  | A reply to our query | 195 | 24,870 | 23,752 | 10.7 ms |
  | An event, before a 16-bit frame | 2 | 30,414 | 29,244 | 16.2 ms |
  | An event, before a 24-bit frame (the poll the occupancy event requests) | 1 | 37,172 | 35,908 | 16.3 ms |

  Before the change these read about 17,000 and 15,900 for a 16-bit frame.
- **`since_tx_us` held steady:** 16,038–16,082 over a0's 200 replies, and
  14,144–15,392 over the Steinel's 9 replies to the node's own polls.
- **One query in 200 got no reply.** It went out 26,196 µs after the previous
  reply's last edge, a 12.0 ms gap. Nothing followed it: no RX activity and
  nothing malformed. The scheduler resent it 54,680 µs later and a0
  answered.
  - Across all of that, `Bus idle fails` stayed 0.
  - Since the update's reboot, a little over two hours earlier, `Reply
    timeouts` had reached 5 in 1,701 admitted frames by the time the walks
    began.
- **`TX deferred (RX)`** read 1,365 at the start, rose to 1,431 by the paced
  run's `stats`, a few minutes later, and then did not move again. The
  scheduler adds one each time the PHY declines a pass, so one frame held
  behind an event can add several.

**2k, three `discover` walks,** with `stats` before and after each.

- **Every walk found a0–a4 in g0** (LED, v2.0, level 0), and d0 with
  `4 input instance(s) enumerated`. No enumeration failure was printed.
- **The walks took about 28.5, 28.5 and 28.0 s,** from each `Bus claimed by
  scan` to the next.
- **Each walk added exactly 128 `TX retries` and 256 `Reply timeouts`.** The
  quiesced walk of 2026-09-04 added 132 and 264, with the Casambi still at
  d1.
- **`TX deferred (RX)` and `RX events routed` did not move** in any walk. The
  quiescence bracket silences the Steinel, so nothing arrives to defer behind.
  *Spacing from received frames*, step 4, expected deferrals above zero.
- **The bracket released.** The lux events stopped after 19:43:59.622 and
  resumed at 19:45:27.408, 1.9 s after the last walk. The occupancy heartbeat
  resumed at 19:45:53.316, on its 30 s period.

**2k, the send-twice pair.** 45 `quiescent off all` were sent 200 ms apart
under one capture: 90 frames `0xFFFE1E`, one poll and its reply, and no event.

- **The halves were 32,130–33,068 µs apart,** release to release. Less the 25
  bit periods of the second, that is an 11.3–12.2 ms gap.
- **The Steinel emitted nothing during the run.** Its last lux event came at
  19:42:49.066, 0.4 s before the session opened. The next came at
  19:43:02.611, 3.0 s after the last broadcast, and every one after that is
  on the new phase. The 30 s occupancy heartbeat also skipped: 19:42:33.029,
  then 19:43:29.671.
- **So STOP QUIESCENT MODE restarts the Steinel's report timers,** even when it
  was not quiescent, and a train of them silences it. The procedure that used
  it to make a split likely cannot produce one. In any case the 11.3–12.2 ms
  between our halves is shorter than the 13.5 ms a DALI-2 device waits before
  transmitting, so a conforming device should never split our pair.

Not covered:

- every check that needs `identify`, a restart, a browser or a second
  machine;
- *A Home Assistant scan holds the bus against the shell*: neither site config
  declares the scan button;
- *`devmem write` needs the commissioning policy*: both nodes allow
  commissioning;
- the idle timeout, keepalive, and anything that writes an address, a group or
  an instance setting.

### Verified locally on 2026-11-12, second batch (`dev` at `f0a9236` plus uncommitted changes)

The P1 and P2 items that need no bus: the split send-twice pair, the PHY's
idle check, five of the stack review's hardening items, and the two
`tools/dali-shell` items. Nothing here touched a device or a bus.

- **35/35 host suites build and pass.** New or changed vectors:
  - `test_scheduler`, 99: five for the split pair, including a backward
    frame and a frame from before the pair, neither of which may split it.
  - `test_phy_decode`, 38: four for the idle verdict, including a stamp old
    enough that the 32-bit age wraps, which must fall back to polling rather
    than read as stuck.
  - `test_ringbuf`, 8: the clear leaves `head` alone and keeps full capacity.
  - `test_cli`: the two device memory-write frames turned from open to gated.
  - `test_input_poll`: step 0 has one retry, the latch reads none.
- **The native firmware builds** on ESP-IDF 6.0.1, with no warning.
- **`dali_test.yaml` compiles on ESPHome 2026.10.2** with no warning. RAM is
  143,612 B, 8 B over the first batch. The new log strings are in the ELF.
- **`tools/dali-shell` against local fake servers,** on Windows with the
  repo's Python 3.12, 8/8:
  - a silent probe reads in use and closes with a reset, which the server
    saw as `ConnectionResetError`;
  - a greeted probe reads ready and closes in order;
  - the session socket has `SO_KEEPALIVE` on;
  - `schema` parses, and one that never answers gives up at its deadline,
    shortened to 1.5 s for the check, not the 400 s command timeout.

  The script is not in the repo. The Linux keepalive options did not run.
- **Not covered:** a bus, either node, a device's TCP stack, and every
  ESPHome-layer change, which no host suite reaches.

**The send-twice pair, decided.** `todo.md` had said to end the step with
`DALI_ERR_INTERVENED` and let the caller resend. Most send-twice commands are
queued fire-and-forget, though, from the console, the integration and config
verbs, and nothing would resend them. They are idempotent in practice, so the
scheduler resends the whole pair once itself. Undecodable activity between the
halves counts as a split, because a second pair costs little and a voided one
loses the command.

### Verified locally on 2026-11-12 (`dev` at `3931557` plus uncommitted changes)

The four P0 items in `todo.md`, worked on in the order of *Which P0 first* in
*Investigations* below, plus four of the small P1s. Nothing here touched a
device or a bus.

- **35/35 host suites build and pass** with MSYS2 UCRT64. New vectors:
  - `test_scheduler`, 94, up from 87: six for the received-frame spacing and
    the PHY's decline, and one that splits the guard-reference test so each
    half asserts what it names. Six existing tests changed expectation: each
    assumed our next frame went out 22 Te after our own, with a reply or event
    received in between.
  - `test_phy_decode`, 34, up from 28: the unreported-RX check.
  - `test_dispatch`, 41, up from 33: acting on transmission. Two existing
    tests now finish the frame before reading the toggle.
  - `test_restore_plan`: three for the spare that avoids a missing unit's
    address.
  - `test_discovery`: three for asking an address again.
- **The native firmware builds** on ESP-IDF 6.0.1, with no warning.
- **`dali_test.yaml` compiles on ESPHome 2026.10.2** with no warning. RAM is
  143,604 B, 696 B over the 142,908 B measured at `v3.1.0`. The map puts
  680 B of that in the dispatch pool, 10 B in the new sequence counter, edge
  stamp and claim count, and the rest in alignment. The new log strings are in the ELF, so
  the build was not a stale tree.
- **Not covered:** a bus, either node, `dali_test_psram.yaml` (no atomic
  changed), and the shell and component changes, which no host suite reaches.

### Verified locally on 2026-11-11 (`v3.1.0` release prep, code at `7512686`)

The checks `todo.md` lists for a release. The code is `7512686`, the `dev`
head that both nodes run and on which CI's Host Tests, ESP-IDF Build and
ESPHome Build last passed. The release-prep change touches only
documentation, the two pinned configs and the ESPHome pin. Nothing here
touched a device or a bus.

- **The ESPHome pin moved to 2026.10.2,** the newest release on PyPI, where
  2026.11.0 is still in beta. It is also the version both nodes were built
  with. `uv lock` changed only `esphome`. ESP-IDF stays at 5.5.6.
- **`dali_test.yaml` compiles on 2026.10.2 with no warning.** It was built
  as two throwaway copies with their own build directories, so as not to
  touch the operator's: one as it is, and one without its `shell:` block.
- **35/35 host suites build and pass** with MSYS2 UCRT64.
- **The native firmware** was not built locally. CI's ESP-IDF Build passed on
  `7512686`.
- **`dali-starter.yaml` with `web:`.** The operator chose to turn the browser
  shell on in the starter and in the README example. A copy of the starter
  pointing at the working tree validates on 2026.10.2. Its pin to `v3.1.0`
  fails `esphome config` until the tag exists.

**Static DRAM and the shell's share, re-measured.** The README table is
updated from this. `dali_test.yaml` has `web:` on, so the shell column
includes the browser binding and its page.

| Segment | With `shell:` | Without | Region |
|---|---|---|---|
| Static DRAM | 142,908 B (79.1%) | 71,428 B (39.5%) | 180,736 B (`dram0_0_seg`) |
| ↳ `.bss` | 126,920 B | 55,472 B | |
| ↳ `.data` | 15,828 B | 15,796 B | |
| ↳ `.noinit` | 160 B | 160 B | |
| IRAM (`.text` + `.vectors`) | 78,939 B (60.2%) | 78,939 B (60.2%) | 131,072 B |
| App image | 1,088,688 B (59.3%) | 938,656 B (51.2%) | 1,835,008 B |
| lwIP sockets | 17 | 12 | |

- **The shell costs 71,480 B of RAM and 150,032 B of flash.** At `v3.0.0` it
  cost 69,720 B and 92,652 B.
- **`proto_dali_shell.c.obj` holds 69,588 B of static data, exactly as at
  `v3.0.0`.** Every cache is the size it was. The 1,760 B more RAM is
  outside it, presumably in the bindings. Not itemised.
- **Of the 57,380 B more flash, 46,964 B is the gzipped page,**
  `dali_shell_web_page_gz`, which sits in flash rodata.
- **The web binding adds three lwIP sockets:** 17 with the shell, against 14
  at `v3.0.0`.

**`CHANGELOG.md` against the tree.**

- **Every symbol the v3.1.0 section names as new is in `HEAD` and absent at
  `v3.0.0`:** the `dali_web_*` functions, `dali_cli_print_schema()`,
  `WEB_HEAP_FLOOR_BYTES`, `pump_trace()` and `at_line_start_`, and the
  `contested_gear` and `identity_collision` keys. The lock-free assertions are
  gone: `is_always_lock_free` was in three files at `v3.0.0` and is in none
  now.
- **The constants hold their stated values:**
  - the heap floor, 16,384 B;
  - the web port, 8080 by default, with 80 refused;
  - the session task, priority 1;
  - `DALI_CLI_FORMAT_MAX`, 160, so `schema` goes out in 159-byte chunks;
  - the output buffer, 512 B;
  - the inventory, `schema_version` 3.
- **Labels brought up to date:**
  - The two *Fixed* network-shell items are now hardware-verified, from the
    entry below this one.
  - Step 3a now covers Chrome, the send timeout and a second client.
  - `dali_web` now notes that it runs on a device and has been driven by a
    browser.
  - `export inventory` version 3 notes that it ran on both buses, with both
    new lists empty.
- **One item added:** the starter's `web:` block, under *Changed —
  `dali-starter.yaml`*, labelled unverified in that file.

Not covered: a flashed `v3.1.0` build. The nodes run `7512686`, and the tag
adds only documentation and configs on top. CI and `release-packaging.yml`
run on the tag only once it is pushed.

### Verified on 2026-11-11 on 1k (the web shell in Chrome; the TCP send timeout and a second client; `7512686`, ESPHome 2026.10.2)

Part of *The web shell* and *TCP shell hardening* in `todo.md`, on the build
of the entry below. The operator did the browser steps in Chrome. The TCP
steps were run with the operator's go-ahead, from the workstation, with the 1k
device log streamed.

**In Chrome, by the operator.**

- **A second tab** reported the shell busy. **Reconnect** got a session once
  the first tab was closed.
- **Closing a tab mid-`discover` stops it.** The device log read `Bus claimed
  by scan` at 01:54:12.415 and `Shell session closed` at 01:54:22.980. The
  walk ended 10.6 s in, where a full 1k walk takes 44.7 s.
  - So Chrome drops the connection when a tab closes, and the walk ends at
    its next write. A browser that sent a close frame and waited would have
    let it run to the end.
  - When the tab closed was not recorded, so the delay after it is unknown.
- **The `fetch()` to port 2323 from the Home Assistant page's devtools
  console** did not complete: the operator reports devtools refused it. The
  reason was not recorded, and the device logged no refusal.

**The send timeout, from WSL Ubuntu.** The client set `SO_RCVBUF` to 1024
before connecting (Linux reports 2,304), sent `schema` five times and never
read.

- **The session closed 20.5 s after it opened,** where `todo.md` expected
  10–12 s. A client connecting 25 s in got the banner and prompt in 0.10 s.
- **20 s is two timeouts.** `send_all()` retries a send that moved some bytes
  before its 10 s `SO_SNDTIMEO` expired, and marks the peer lost only when one
  moves nothing. The first send ran into the full window part way, and the
  retry moved nothing. So a client that stops reading is dropped 10–20 s
  later, and a client that trickles a few bytes per 10 s can hold it longer.
- **The device log gives no reason.** It reads `Shell session closed`, where
  the idle timeout reads `Shell session closed on idle timeout`.
- **While stalled, the session held about 7.9 kB:** free heap fell from
  89,492 B to 81,592 B, and came back when the session closed. Min free went
  from 76,736 B to 73,548 B.

**A second client, from the workstation.** The procedure asks for second and
third machines. The device sees only connections, so one machine was used.

- **A raw second connection while a session was open** connected and received
  nothing for 5 s. Its banner and prompt arrived 0.10 s after the first
  session closed.
- **`dali-shell --list`** read `dali-1k  192.168.1.103  DALI shell on 2323, in
  use`, and 2k as free. It printed the one-session note on stderr.
- **`dali-shell` with no `--host`,** stdin not a terminal, listed both nodes
  with 1k marked `(in use)`. It then failed with `no node chosen; pass --host
  to skip the question`, as designed: Windows reports the NUL device as a
  terminal.
- **`dali-shell --host 192.168.1.103 help`, with the session still held,**
  exited after 10.2 s with `cannot reach 192.168.1.103:2323: timed out`. The
  procedure expected `sent no greeting in 10s: another session is probably
  open`.
- **With the session released 4 s in,** the same command connected and printed
  `help` 4.1 s after it started.

**Why the connect timed out: closed probes fill the backlog.**

- The TCP listen backlog is 2 (`open_listener(port_, 2)`).
- **A connection that closes politely keeps its place.** The `--list` probe
  and the no-`--host` probe each connected, read silence and closed with a
  FIN. Both stayed queued until the session ended, and then the device
  accepted and closed each at once. So the third connection was never
  answered.
- **Reproduced by hand,** with a session held:
  - Two probes closing with a FIN: a third connect timed out after 8 s.
  - Two probes closing with a reset (`SO_LINGER` 0): a third connect was
    accepted in 0.05 s, and got its banner as soon as the session ended.
- **Even reset, the dead connections stay in the socket layer's queue.** When
  the session ended, the device accepted each, logged `Shell session opened
  from unknown`, and closed it within 8 ms. Only their place in the TCP
  backlog was freed early. That is enough.
- None of these steps moved min free.
- Filed in `todo.md` as *P2 — Closed probes fill a busy shell's queue*.

Not covered: keepalive; the HTTP refusal from a browser; a second browser; the
access point; Help under a refusing policy; `allowed_hosts`; the 503.

### Verified on 2026-11-11 on 1k and 2k (output sent only when the shell waits, and trace during a verb; `7512686`, ESPHome 2026.10.2)

*Output sent only when the shell waits, and trace during a verb* in Part 1 of
`todo.md`, run with the operator's go-ahead. The two *Verified locally*
entries below describe the fixes, which are `0330b6a` and `7512686`. This
entry also covers trace during a verb on the TCP binding, which *the web shell
with bus traffic* below left open.

- **The build.** The operator flashed both nodes from `ref: dev` at `7512686`,
  at 01:29–01:30. The devices report ESPHome 2026.10.2.
- **The method.** Restarts were made with the `Restart` button through Home
  Assistant. Web sessions used the Python client of the entries below.
  - TCP sessions used `tools/dali-shell` one-shot, and a raw socket for trace.
  - Both device logs were streamed with `uv run esphome logs`, which logs
    `Heap min free (internal)` every 10 s.
  - Neither log showed a W or E line throughout.

**Heap.** Two runs, each from a restart and 2 minutes idle. Each cell is the
`Heap min free (internal)` sample after the step.

| Step | 2k | 1k |
|---|---|---|
| **Run 1:** restart, 2 min idle | 94,432 B | 80,300 B |
| Page load | 92,156 B (−2,276) | 76,788 B (−3,512, page load and `help` in one sample) |
| Web `help` | 91,708 B (−448) | (as above) |
| Web `help` again, no page load | unchanged | unchanged |
| **Run 2:** restart, 2 min idle | 94,648 B | 80,292 B |
| `help` over TCP | unchanged | 79,632 B (−660) |
| Page load | 92,180 B (−2,468) | 76,796 B (−2,836) |
| Web `help` | 91,432 B (−748) | unchanged |
| `discover`, untraced and traced, on web and TCP | unchanged | unchanged |

- **`help` went out as 9 text frames,** 4,405 B with the largest 512 B, on
  both nodes. Before, it went out as 116.
- **After a page load, web `help` lowered the floor by 448 B and 748 B on 2k,**
  and by nothing on 1k. Before, the same sequence lowered it by 9,392 B and
  4,624 B.
  - In absolute terms, the floor after `help` is now 91.4–91.7 kB on 2k,
    against 83.3 kB, and 76.8 kB on 1k, against 72.8 kB.
  - Read as the entry *the web shell on a device* below reads a dip, `help`
    now costs about 14 kB on 2k, against 23 kB before, and less than the
    13.2 kB gap on 1k.
  - Its nine 512 B frames still leave in about 20 ms, so they are still nine
    segments in flight at once.
- **`help` over TCP** was not measured before the fix. After it, 2k did not
  move and 1k moved 660 B.
- **A page load reaches the same floor as before.** Its delta varies with
  where the floor stood, but the bottom it reached matches the earlier
  entry: 92.2–92.9 kB on 2k and 76.8–77.6 kB on 1k. The page did not
  change.
- **The traced walks did not move either floor,** though the web one sent 317
  frames in 27.5 s.

**`discover` streams, web, 1k.** The 16 address lines arrived 2.07–2.16 s
apart: 20 frames in 44.6 s, with the prompt in the same moment as the last
line. That matches before the fix.

**Trace during a verb, web, 2k.** The client ran `trace on`, idled 30 s, ran
`discover`, idled 30 s, and ran `trace off`. It recorded every frame.

- **Between commands, before the walk:** 21 `[BUS]` lines. Among them were
  the Steinel's `RX 0x008001` about every 3 s, one `0x00840C`, and the
  integration's own polls with their replies.
- **During the walk:** 938 `[BUS]` lines in 317 frames.
  - The first came 0.1 s after the command. They ran through to the prompt:
    91–109 per 2 s while the address lines ran, and 36–54 per 2 s through the
    instance enumeration after them.
  - 631 TX and 307 RX. Every RX arrived 13–16 ms after its TX, inside the
    reply window.
  - The trace of an address's last transaction came just after its line, one
    wait behind. After `00: present`, for example, came a0's `TX 0xC106`,
    `TX 0x01F0` and `RX 0x83`, and then a1's first query, `0x0390`.
  - **No trace line split an output line,** and no `[trace] N line(s)
    dropped` came at all, against 925 before. No single wait raised more than
    16 lines.
  - The five address lines arrived 2.2 s apart. The walk took 27.5 s, as
    before.
- **Afterwards:** no Steinel event during the walk. They resumed 1.3 s after
  the prompt, and 12 arrived in the 30 s that followed.

**Trace during a verb, TCP, 1k.** A raw socket sent `trace on`, then
`discover`.

- **2,086 `[BUS]` lines over the 45.7 s walk,** about 52 a second while the
  address lines ran. No output line was split, and no drop note came.
- **The address lines arrived 2.13–2.22 s apart.** So the walk took about 1 s
  longer than the untraced one above.
- **The prompt and a trace line can share a line.** The walk's last frames
  release its bracket: `0x7FFE35` and `0xFFFE1E`, each sent twice. They do not
  call the abort hook, so their trace lines are pumped after the prompt, as
  every trace line between commands always has been. Over TCP the stream
  read `> [BUS] TX 0x7FFE35 (24-bit)`. The page is unaffected, because it
  sends the prompt in a frame of its own.

Not covered:

- a browser; every session here was a script;
- the interactive `dali-shell` client under `trace on`.

### Verified locally on 2026-11-11 (trace during a verb; uncommitted on `dev` at `0330b6a`)

The fix for the lost trace, measured in *Verified on 2026-11-11 on 1k and 2k
(the web shell with bus traffic)* below. The operator approved it the same day,
before either fix was flashed. It sits on `0330b6a`, which is the change in
the entry below.

- **What changed,** in `dali_shell_tcp.cpp` and `.h`:
  - `aborted_cb()` now empties the deferred trace ring before it sends,
    through a new `pump_trace()` that `session_tick()` uses too. The note
    `[trace] N line(s) dropped` is written in both places.
  - **Only at a line start.** `at_line_start_` records whether the last byte
    written ended a line, across flushes. A verb can print part of a line,
    wait on the bus, then finish it. A trace line pumped in between would
    split the line, and the page reads lines. So those trace lines wait for
    the next wait.
  - `dali_shell.h` says the same in the comment on
    `dali_shell_pump_deferred_output()`.
- **What to expect.** Each wait carries the lines the previous wait raised, so
  a verb's trace runs one transaction behind its own output. A single wait
  that carries more than 16 frames, such as a long sequence, can still
  overflow the ring. The note reports that.
- **Type-checked, not built:** `dali_shell_tcp.cpp` and `dali_shell_web.cpp`,
  which includes the changed header, both compile cleanly with the same flags
  as below.

Not covered: an image and a device. The procedure is *Output sent only when
the shell waits, and trace during a verb* in Part 1 of `todo.md`.

### Verified locally on 2026-11-11 (output sent only when the shell waits; uncommitted on `dev` at `d1bd007`)

The fix for `help`'s heap dip, measured in *Verified on 2026-11-11 on 1k and
2k (the web shell on a device)* below. The operator approved it the same day.

- **What changed,** in `dali_shell_tcp.cpp` only:
  - `write_cb()` and `write_ws()` no longer send at a line end.
  - `bus_claim_cb()` sends what is gathered before it claims the bus, because
    a claim waits up to 5 s (`BUS_CLAIM_DRAIN_WAIT_MS`) for queued traffic to
    drain.
  - Output still goes out from `aborted_cb()` before every bus wait, from
    `session_tick()` after the prompt, and when the 512 B buffer is full.
- **Every wait in the shell was checked first.**
  - Each transaction and each sequence calls the abort hook before it waits:
    `shell_sched_sync_impl()` and `shell_sched_sequence_sync()`.
  - So does the listening loop in `find switches`, every 50 ms.
  - Two waits pass through neither hook, and both are short: the walks'
    settle delays, through `shell_discovery_delay_ms()` (40 ms quiescent, 100 ms
    randomise), and `shell_reset_sync()`, under 1 s.
  - The cleanup frames that release a bracket do not call the hook. A walk's
    last lines can wait behind them, for a few frames.
- **Type-checked, not built.** The edited `dali_shell_tcp.cpp` and the
  committed one both compile cleanly with `-fsyntax-only`, with no warning,
  using the flags and toolchain of `_local/.esphome/build/dali-2k`. That tree
  dates from August, before `dali_web`, so its ESPHome headers are old. A
  planted typo failed as expected, which shows the check sees the file.
- **Nothing in `components/dali` changed,** so the host suites and the native
  build were not rerun.

Not covered: an image, a device, and the heap reading the fix is for. The
procedure is *Output sent only when the shell waits* in Part 1 of `todo.md`.

### Verified on 2026-11-11 on 1k and 2k (the web shell with bus traffic; `d1bd007`, ESPHome 2026.10.2)

The bus half of *The web shell* in `todo.md`, run with the operator's go-ahead
by the same Python client as the entry below. The operator excluded `identify`
on 2k and allowed it on 1k a0. Leaving mid-walk was run on 1k only. 1k has no
control devices, so its walk's quiescence bracket has nothing to leave
quiesced.

- **From the operator, in a browser:** Help and Map look right, and so does
  phone width. The operator also reports that the Casambi CBU-DCS is no
  longer on 2k.
- **`discover` streams.** On 1k each address line arrived as the walk
  finished that address, about 2.15 s apart: 20 frames over 44.7 s, the prompt
  last. 2k was the same, over 27 s.
- **What the Map draws,** from `export inventory` in the same session as the
  walk:
  - **1k:** 16 LED gear at a0–a15, in groups 0 and 2–7 as recorded. Nothing
    contested or undecodable.
  - **2k:** a0–a4, all in g0, with the Steinel's four instances at address 0.
    `contested_gear` is empty, so a3 no longer holds two lamps. Nothing
    answered at d1, where the Casambi was, or at a5.
  - A new session starts with an empty inventory, as *Map* step 1 expects.
- **`identify a0` on 1k** blinked a0 between min and max for 10 s, then
  switched it off again. The operator saw it. `status a0` then read the lamp
  off.
- **Waiting on a verb, on 1k.** With `discover` running, a `GET /` on a second
  connection waited 41.7 s. It was served as the walk ended, and the upgrade
  after it got 1013.
- **Leaving mid-walk, on 1k.**
  - **Closing the connection** 8 s into `discover` ended the session 2.6 s
    later, at the walk's next write. When the client process exited mid-walk,
    the session ended 2 s later in the same way.
  - **A close frame, with the connection kept open, did not stop it.** The
    walk ran its full 44.7 s, and only then did the device answer with 1000.
    The binding reads nothing while a verb runs.
  - So whether closing a tab stops a verb depends on the browser: whether it
    drops the connection or waits for the closing handshake. No browser has
    been observed yet.
- **Trace, on 2k.**
  - **Between commands,** `[BUS]` lines arrived as they happened: the
    integration's own Steinel polls and their replies, and the Steinel's
    events, `RX 0x008001` about every 3 s and `RX 0x00840C`.
  - **During `discover`, none arrived.** At the prompt the device reported
    `[trace] 926 line(s) dropped`, and 925 on the second walk. Filed as *P2 —
    Network trace loses what a verb puts on the bus*.
  - **Every RX that follows any TX carries the time since it,** so an event
    9.9 s after a poll reads `9923.9 ms after TX`. Noted against the frame
    decoder in Part 3 of `todo.md`.
- **The quiescence bracket released after both 2k walks.** The Steinel's
  events resumed within a second of each walk ending. The device log shows
  `Bus claimed by scan` and nothing about the release.

Not covered:

- a second browser tab;
- closing a real browser tab mid-verb;
- Help under a refusing policy;
- the access point;
- trace during a verb on the TCP binding. It drains the same buffer in the
  same place, so the same loss is expected.

### Verified on 2026-11-11 on 1k and 2k (the web shell on a device; `d1bd007`, ESPHome 2026.10.2)

Steps 3a and 3b of *A browser GUI for the shell* in `todo.md`, on a device for
the first time. Nothing here put a frame on the bus.

- **The build.** The operator flashed both nodes from `ref: dev` at `d1bd007`,
  first on the evening of 2026-11-10 and again at 00:14 on 2026-11-11 to add a
  `restart` button to `_local/dali-1k.yaml` and `_local/dali-2k.yaml`. The
  devices report ESPHome 2026.10.2, compiled at 00:14, not the 2026.10.0 pin in
  `pyproject.toml`. `Reset reason` read `Reboot request from esphome.ota`.
- **The evening before,** the operator opened the page in a browser on both
  nodes and reports that it works and that heap use is small. Which views and
  verbs were used was not recorded. Home Assistant shows the low-water mark
  falling in the minute after each boot: on 2k from 92,780 B to 78,944 B, on
  1k from 80,344 B to 74,692 B. No 10 s free-heap sample caught either dip.
- **The client for everything below** was a Python script on the workstation
  (192.168.1.246), not a browser. It sends what the page sends: the same
  handshake, `Origin` as `http://` plus `Host`, and one masked text frame per
  line. Each refusal came from a request made by hand. The 2k device log was
  streamed with `uv run esphome logs` for the refusal checks.

**Heap, one step every 30 s from a fresh boot.** `Heap min free (internal)`
latches, so each step was spaced to land in its own 10 s sample. Nothing used
the shell between the boot and the first step.

| Step | 2k, min free after | 1k, min free after |
|---|---|---|
| Boot, settled | 94,432 B | 78,568 B |
| Page load, 46,964 B in 0.10–0.13 s | 92,896 B (−1,536) | 77,568 B (−1,000) |
| Second page load | 92,728 B (−168) | 77,408 B (−160) |
| Session opened, idle | unchanged | unchanged |
| `schema`: 15,971 B in 36 frames | unchanged | unchanged |
| `export inventory`: 260 B, nothing discovered since boot | 92,696 B (−32) | unchanged |
| `help`: 4,405 B in 116 frames, in 0.25 s | **83,304 B (−9,392)** | **72,784 B (−4,624)** |
| Session closed | unchanged | unchanged |

- **An open session holds 300–500 B.** Free heap read 105,772–106,116 B on 2k
  with the session open, and 106,300 B before and after. On 1k it was
  90,440–90,784 B open, against 91,148 B before.
- **The sensor shows only the part of a dip below the previous floor.** It sums
  each region's own low-water mark. Most free RAM is one region here, with the
  largest block 98,304 B of 106,472 B on 2k. So a dip's depth is about the
  drop plus the gap between free heap and the floor at that moment, which was
  12–13 kB on both nodes. On that reading:
  - **A page load costs about 13.5 kB on both nodes.** That is about the
    5,760 B send buffer held twice, once by lwIP and once by the Wi-Fi driver.
    The 16 kB floor in `dali_shell_web.cpp` is enough to serve one.
  - **`help` costs about 23 kB on 2k and 18 kB on 1k.**
  - Opening a session, `schema` and `export inventory` stayed within the gap,
    so each cost less than about 12 kB.
- **`help` is the many-small-segments burst again.** Both bindings flush at
  every line end, so `help` goes out as 116 frames, one per line, where
  `schema` makes 36 of 512 B. Under `TCP_NODELAY` up to 16 segments wait for
  an ACK, each in a full-MSS buffer: the mechanism of the 2026-11-09 `schema`
  spike, a line at a time instead of a byte at a time. Filed in `todo.md` as
  *P2 — A fast multi-line verb goes out one segment per line*.

**The page and its refusals, on 2k.** Each answer and log line was as
specified:

| Request | Answer | Device log |
|---|---|---|
| `GET /` with `Host` `dali-2k.local:8080`, `192.168.1.216:8080`, `dali-2k:8080` or `DALI-2K.Local:8080` | 200, gzip, `X-Frame-Options: DENY`, `frame-ancestors 'none'` | D, served |
| `Host` `evil.example:8080`, `dali-2k.local` (no port, so 80), or `dali-2k.local:8081` | 403 | W, naming the sender and `Host` |
| `/nothing`, `/index.html` | 404 | I |
| `/ws` without upgrade headers | 426, with `Upgrade: websocket` and `Sec-WebSocket-Version: 13` | I |
| `/?q=1` | 200 | D |
| Upgrade with `Origin` `http://homeassistant.local:8123` | 403 | W |
| Upgrade with no `Origin` | 403 | W |
| `Origin` with a trailing slash, with `https://`, or naming `.local` while `Host` is the IP | 403 | W |
| `Origin` matching `Host` in other letter case | 101 | I, session opened |
| Upgrade with a byte after the head | 400 | I |
| `Sec-WebSocket-Version: 8` | 426 | I |
| `Host` and `Origin` both `evil.example:8080`, as DNS rebinding sends them | 403, on `Host` | W |
| A request line with spaces in its target | 400 | I |

The last row was an accident: Git Bash rewrites an argument that starts with
`/` into a Windows path before a native program sees it, so `/nothing` went
out as `C:/Program Files/Git/nothing`. Set `MSYS_NO_PATHCONV=1`, or use
PowerShell, for this kind of test.

**The session, on 2k.**

- **A second upgrade during a web session** got 101 and then close 1013,
  `DALI shell busy: another session is connected.`, logged at W.
- **During a TCP session,** `GET /` was served and an upgrade got 1013.
- **During a web session,** a TCP client connected and received nothing for
  4 s. Its banner arrived 10 ms after the web session closed.
- **Ping** got a pong with the same payload, and a line after it ran.
- **Malformed frames** each closed the session with the RFC's code and the
  reason the page shows, logged at W: binary 1003, a LF inside a text frame
  1007, an unmasked frame 1002, and a frame with FIN clear 1009.
- **Close:** ours with 1000 was answered with 1000, then the device closed the
  connection. No frame from the device was masked or fragmented, across every
  session.
- **HTTP to the TCP port,** as `curl --http0.9 --data-binary $'x\r\nhelp\r\n'`,
  got the banner, the prompt and `HTTP request refused: this port is the DALI
  shell, not a web server.`, with no `help` output. The W line named the
  sender. curl then reports a reset, because the TCP binding closes without
  reading the rest of the request, as it did before the `select()` rewrite.
- **`export config`** printed `web:` with `port: 8080` under `shell:`. Neither
  node sets `allowed_hosts`, and the printer writes the list only when there
  is one, so those lines were not exercised.
- **The idle timeout, on 1k at `idle_timeout: 10min`.** A web session that
  sent nothing was closed after 600.2 s with 1001, `idle timeout`. The log
  read `Shell session closed on idle timeout`.

Not covered:

- **Anything that needs a browser:** the Help and Map views, the status line,
  phone width, and the access point. The cross-origin check was made with a
  hand-written `Origin`, which exercises the device's decision. That a browser
  sends its real `Origin` is the browser's part.
- **Anything that needs bus traffic:** `discover` streaming into the page,
  trace lines, Identify, a page load waiting on a verb, and closing a tab
  mid-verb.
- **The 503 below the heap floor.**
- **The other TCP checks after the rewrite:** the send timeout, keepalive, a
  second TCP client and `--list`, and connections in the first 30 s after boot.

### Verified locally on 2026-11-10 (Help and Map, step 3b; uncommitted on `dev` at `f8e3a29`)

Step 3b of *A browser GUI for the shell* in `todo.md`. The operator approved
it, and the two C additions below with it, the same day.

- **The C additions.**
  - `dali_cli_print_schema()` flags each `special` entry `commissioning`.
  - `dali_cli_print_json_address_list()` is new.
  - `cmd_export_inventory()` is at `schema_version` 3, with `contested_gear`,
    `undecodable_device` and `identity_collision`.
- **Host suites pass, 35 of 35.** `test_cli` gains four vectors, 105 tests in
  all: every special's flag against `dali_cli_special_is_commissioning()`,
  nine of them true; and the address list empty, ascending across bit 32, and
  full with a 32-character key.
- **Mutation pass: 5 mutants, 5 killed.** A 32-bit shift, swapped separators,
  the flag always false, the flag on the query table too, and the list buffer
  cut to 256. The objects were deleted before each build, for the reason in
  the 2026-11-09 entry below.
- **No vector covers `cmd_export_inventory()` itself.** `dali_shell.c` has no
  host harness. Only the address-list printer it calls is covered.
- **The page in a browser.** In scratch, not the repository: a Python stand-in
  for the web port, and headless Edge driven over the DevTools protocol.
  - The stand-in served the page through `_build_web_page()` from
    `__init__.py`. Its `schema` reply was the real output, from a host
    program linking `dali_cli.c`; the inventory was hand-written in the
    printer's format, modelled on 2k.
  - **34 checks passed at 390 px and 1280 px, with no script or console
    error.** Among them: quiet lines stay out of the terminal; a trace line
    sent before `schema`'s echo still reaches it; `commission` and nine
    struck-through specials under a refusing policy; 62 of 63 verbs link to
    a section; no stray markdown; the map's 128 cells, with three shared;
    the detail in view on a phone and beside the grids on a desktop; Discover
    and Identify sent as lines.
  - **Screenshots were read for layout.** That led to dots for instance counts
    and `2+` for a shared address, both of which had been clipped at phone
    width.
  - **The first section-matching rule sent six verbs elsewhere,** among them
    `special` to *Encoded short addresses* and `dt6` to *Recipes*. The rule
    now looks for the code block that opens each `##` section. Every verb
    then resolved to its own section, except `devinfo`, which
    `dali_commands.md` did not mention. It now does.
- **Device builds, no compiler warning.**
  - `uv run esphome compile dali_test.yaml` on 2026.10.0: RAM 142,908 B,
    unchanged, and flash 1,088,519 B, +42,664 over 3a. The page is
    46,964 B.
  - `idf.py build` on IDF 6.0.1: `dali_esp.bin` is `0x4a3f0` bytes.

Not covered: any device, and any browser against the real binding. The checks
are in *The web shell*, Part 1 of `todo.md`.

### Verified locally on 2026-11-10 (the web binding, step 3a; uncommitted on `dev` at `f8e3a29`)

Step 3a of *A browser GUI for the shell* in `todo.md`, approved by the operator
the same day.

- **What was built.**
  - `dali_shell_web.cpp` is the browser binding.
  - `dali_shell_tcp.cpp` now waits in one `select()` over both listeners, the
    session and two web slots, instead of in `accept()` and then `recv()`.
  - The schema gains `shell: web:` with `port` (default 8080) and
    `allowed_hosts`. `dali_test.yaml` sets both.
  - `web/shell.html` is the page, gzipped into a `static const` array in
    `main.cpp` at codegen.
- **`uv run esphome compile dali_test.yaml` on 2026.10.0 succeeded with no
  compiler warning.** RAM 142,908 B and flash 1,045,855 B, against 141,660 B
  and 1,031,259 B in the 2026-11-09 entry below. `main.cpp` holds the
  4,735-byte page and calls `set_web_port(8080)`,
  `add_web_allowed_host("dali.lan")` and `set_web_page()`.
- **The schema refuses six bad blocks,** each with its own message, through
  `esphome config` on copies of `dali_test.yaml`:
  - port 2323, the shell's own;
  - port 80;
  - 6053, held by `api`;
  - 3232, held by `ota` (`esphome`);
  - `dali.lan.`, with its trailing dot;
  - `dali.lan:8080`, with a port.
- **The page's script parses** under `node --check`. The page is 13,069 bytes,
  4,735 gzipped. A CSS fallback for `100dvh` was added after the compile; the
  C++ is unchanged by it.
- **Nothing in `components/dali` changed,** so the host suites and the native
  build were not rerun, and `dali_test_psram.yaml` was not compiled: no atomic
  was touched.

Not covered: any device, any browser, and the TCP binding's behaviour since its
loop changed. The procedures are *The web shell* and *The TCP binding after the
`select()` rewrite* in Part 1 of `todo.md`.

### Observed 2026-11-10 on 2k (`schema` in chunks, TCP output gathered; `f8e3a29`)

Reported by the operator. 2k ran the change in the entry below, committed as
`f8e3a29`, with `Heap free (internal)` at `update_interval: 1s`.

- **Opening an interactive `tools/dali-shell` session no longer dips free
  heap.** The 28 kB drop at connect is gone. An open session holds about
  300 B, as before.
- **The prompt arrives at once,** consistently across repeated connections. It
  took close to 10 s before.

So the spike was the burst of one-byte segments `schema` made, not the
connection. That answers step 1 of *A browser GUI for the shell* in `todo.md`:
a connection costs about 300 B, and a heap floor for the web binding only needs
to be a reserve.

Not recorded: connections in the first 30 s after boot, where most of the
priority-4 resets happened, and the order of interleaved `discover` and
`trace on` output.

### Verified locally on 2026-11-09 (`schema` in chunks, TCP output gathered; uncommitted on `dev` at `2c32956`)

The two fixes left after the priority change below.

- **`schema` moves to `dali_cli_print_schema()` in `dali_cli.c`.** It writes
  through a 160 B chunk, flushed only when full and at the end.
  `cmd_schema()` in `dali_shell.c` now calls it, and
  `shell_json_escape_print()` and `shell_print_gear_table_json()` are gone.
- **The TCP binding gathers writes in a 512 B buffer.** It sends at a line
  end, from `aborted_cb()` before each bus wait, once per pass of the session
  loop (which carries the prompt), before close, or when the next write would
  not fit. A longer write goes straight through.
- **The old output is the reference.** A host program transcribing the
  pre-change `cmd_schema()` produced 15,539 bytes in 6,660 writes, 6,132 of
  them one byte (15,538 with commissioning on). `dali_cli_print_schema()`
  produces the same bytes under both policies, in 98 writes.
- **The host suites pass, 35 of 35.** `test_cli` gains four vectors, 101 tests
  in all:
  - every write but the last is a full 159-byte chunk;
  - the output is well formed: brackets balance, escapes are valid, and no
    control character sits in a string;
  - every verb, its subcommands, every table and the list separators are
    present;
  - the policy is reported.
- **Mutation pass: 10 mutants, 9 killed.**
  - The survivor drops JSON escaping. It is equivalent on today's tables: the
    output holds no backslash, so no table string has a quote or backslash.
  - A first run killed `subcommands` dropped only after a check was added.
  - **A trap in that pass.** `mingw32-make` compares mtimes in whole seconds.
    A mutant written, built and restored inside one second left its object in
    place. The baseline then failed, and every result was suspect until the
    script deleted the object before each build.
- **Device builds.** Neither printed a compiler warning.
  - `uv run esphome compile dali_test.yaml` on 2026.10.0: RAM 141,660 B
    (+512, the buffer) and flash 1,031,259 B.
  - `idf.py build` on IDF 6.0.1: `dali_esp.bin` is `0x4a1e0` bytes.

Not covered: any device. Connect time, the heap at connect and the order of
interleaved trace output are in *Opening an interactive session*, Part 1 of
`todo.md`.

### Observed 2026-11-09 on 2k (shell task at priority 1, `2c32956`)

Reported by the operator. 2k built `dev` at `2c32956`, which carries the
change in the entry below.

- **No reset across sequential interactive `tools/dali-shell` connections.** At
  priority 4, three connections in four reset it.
- **Each connection still takes close to 10 s.** That is the client waiting for
  `schema`: about 6,500 one-byte segments, at most 16 awaiting an ACK at once.
  2k runs `power_save_mode: LIGHT`, which delays those ACKs. One-shot mode
  sends no `schema` and was not timed.

Not recorded: whether a connection was made in the first minute after boot,
which is where most of the resets happened.

### Verified locally on 2026-11-09 (shell task at priority 1; uncommitted on `dev` at `b05520a`)

The fix tried first for the entry below. `SHELL_TASK_PRIORITY` in
`dali_shell_tcp.cpp` goes from 4 to 1, level with ESPHome's loop task.

- **Before the change, two things were read:**
  - **Hooks.** Every hook the session calls into `DaliComponent` already hands
    state over through atomics or `portMUX` critical sections. So a loop task
    that can now interrupt the shell mid-hook adds no race.
  - **Timing.** The scheduler expands send-twice pairs and enforces their
    100 ms bound on the DALI task. The shell only waits for the result.
- **`uv run esphome compile dali_test.yaml` succeeds on 2026.10.0** with IDF
  5.5.6. It printed no compiler warning. RAM is 141,148 B and flash
  1,031,159 B.

Not covered: any device. 2k builds `ref: dev` from GitHub, so it cannot run
this until it is pushed.

### Observed 2026-11-09 on 2k (the reboot on connect is the task watchdog)

This supersedes one claim in the entry below: *lwIP's send queue does not
reach 28 kB on its own*. The log is the operator's, printed by ESPHome's
`esp32.crash` handler on the boot after a crash.

- **The crash record:**
  - `Reason: Task wdt`, `Crashed core: 1`, PC `0x4000BFF0` (ROM).
  - The decoded backtrace, innermost first: `vPortExitCritical`,
    `esp_task_wdt_reset`, `esphome::arch_feed_wdt`,
    `Application::feed_wdt_slow_`, `Application::loop`, `loop_task`.
- **A rollback came first.** The new image, with the 1 s heap sensor and the
  reset-reason sensor, crashed soon after its first boot, and the device came
  back on the previous image. A second flash stayed.

What it shows:

- **The task that missed its deadline is ESPHome's loop task.**
  - The ESPHome IDF build watches no idle task:
    `CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0` and `_CPU1` are unset.
  - The loop task is the one ESPHome subscribes. In 2026.10.0 it runs at
    priority 1, pinned to core 1 (`components/esp32/core.cpp`).
- **The loop was held off, not stuck.** It was caught inside its own feed, so
  it had just got the CPU back after more than 5 s. The backtrace shows the
  victim. Whatever held it off is not in it.
- **The rollback is `enable_ota_rollback: true`.** `safe_mode` confirms a new
  image only after `boot_is_good_after`, 1 min by default. An image that
  crashes before then is replaced by the previous one. So a connect soon after
  an OTA can silently revert the update.
- **The 28 kB is lwIP's transmit buffers.** It is about 25 kB of buffers, plus
  segment and driver overhead:
  - ESP-IDF builds lwIP with `LWIP_NETIF_TX_SINGLE_PBUF` set to 1. So
    `tcp_pbuf_prealloc()` allocates a full MSS, 1,440 B plus headers, for
    every new segment, whatever its length. `TCP_NODELAY` does not change
    that.
  - Under `TCP_NODELAY`, each one-byte `send()` leaves as its own segment.
  - Up to `TCP_SND_QUEUELEN`, 16, of them can wait for an ACK.

Not settled: what held the loop for 5 s.

- On core 1, the tasks above the loop's priority 1 are the DALI task (10) and
  the shell task (4). lwIP's tcpip thread (18) has no affinity.
- `CONFIG_LWIP_TCPIP_CORE_LOCKING` is on. So each of `schema`'s sends runs
  TCP, IP and the Wi-Fi driver's transmit path in the shell task, under the
  same lock the loop's own sockets take.
- That makes the shell task the suspect. It is not shown.

### Observed 2026-11-09 on 2k (the shell client rebooted the device on connect)

Reported by the operator. This corrects *Output does not cause it* in the
entry two below.

- **Three of four `tools/dali-shell` connections rebooted 2k.**
  - A reboot is likelier soon after boot. It has happened before.
  - After the reboot, the client sat silent until interrupted with Ctrl-C.
  - The reset reason was not recorded.

Read from the code the same day:

- **An interactive session runs `schema` as soon as it opens.** The path is
  `setup_readline()`, then `fetch_schema()`.
- **`schema` writes one character at a time.** `shell_json_escape_print()`
  writes each character with its own `shell_printf()`, so each one is a
  `send()` under `TCP_NODELAY`. Counted from the tables in `dali_cli.c`, that
  is about 5,700 one-byte writes and about 860 others. No other verb writes a
  character at a time.
- **So the banner was not all a session wrote at open.** `schema` followed it,
  and the entry two below missed that. The 28 kB spike, about 7 s long, fits
  this burst better than connection setup. Not tested.
- **lwIP's send queue does not reach 28 kB on its own.** With `TCP_NODELAY`,
  lwIP does not apply `TCP_OVERSIZE` to these writes, and `TCP_SND_QUEUELEN`
  caps the queue at 16 pbufs. Where the rest goes is not known.
- **2k's resolved config** shows `watchdog_timeout: 5s`,
  `power_save_mode: LIGHT`, and `enable_lwip_assert` and
  `enable_lwip_check_thread_safety` on. ESPHome's loop and the shell task both
  run on core 1, the shell at priority 4.
- **The client waits up to 400 s.** `fetch_schema()` uses the 400 s command
  timeout. A rebooted device sends nothing, and neither does the waiting
  client, so no reset arrives to end the wait.
- **`_local/dali-2k.yaml` gains a `debug` `reset_reason` text sensor.** It
  validates with `uv run esphome config`. It is not flashed.

### Observed 2026-11-09 on 2k (heap free through a TCP shell session)

Supersedes *Held or a spike* in the entry below, which was written before this
reading. Read by the operator, with the same build and sensors.

- **`Heap free (internal)`** fell from about 108 kB to about 80 kB when the
  session opened. About 7 s later it was back, to about 300 B below where it
  had been. Those 300 B returned at about the time the session closed. The
  sensor samples every 10 s, so the 7 s is approximate.

What that shows:

- **Opening a session costs about 28 kB for seconds. Holding one costs about
  300 B.** That is about what lwIP's control blocks for one connection take.
- **The 300 B fit the largest block's fall.** The block fell by about 28 kB,
  the size of the spike, and stayed down until close. That is what a small
  allocation placed just past the spike's buffers would do: their release
  leaves a 28 kB hole in front of it. This is consistent, not proven.
- **Output does not cause it.** The banner and first prompt are 56 bytes, and
  `discover`, which writes far more, set no new low.

Not settled:

- **The cause.** Something in lwIP or the Wi-Fi driver at connection setup, or
  a coincidence: this is one opening.
- **Whether it repeats per connection.** A browser opens two or three
  connections close together for one page: `GET /`, `GET /ws`, and
  `/favicon.ico` unless the page names an icon. If each costs 28 kB for
  seconds and they overlap, 108 kB falls to about 25 kB.

### Observed 2026-11-09 on 2k (heap with a TCP shell session open)

Step 1 of *A browser GUI for the shell* in `todo.md`, run by the operator. 2k
ran `_local/dali-2k.yaml`, which fetches `ref: dev`; the commit was not
recorded. Its three template sensors read `MALLOC_CAP_INTERNAL |
MALLOC_CAP_8BIT` every 10 s. `Heap free (internal)` was not read.

- **Heap min free (internal)** fell from 99,828 B to 76,612 B when a TCP shell
  session opened. `discover`, `trace on` and closing the session left it there.
- **Heap largest block (internal)** fell to 77,824 B while the session was
  open, and was back above about 106 kB after it closed.

What that shows:

- **`discover` and `trace on` cost nothing beyond the session.** Min free
  latches its lowest value. It moves only on a new low, and cannot rise when a
  session closes. Neither verb took the heap below where opening the session
  had.
- **The drop from idle is larger than 23 kB.** 99,828 B was the low-water mark
  since boot, not the idle level. Free is never below the largest block, so
  idle free was at least about 106 kB. The lowest point with a session open was
  therefore up to about 30 kB below idle. The sensor sums each region's own
  low, so 76,612 B is at or below the true minimum.
- **Closing releases it.** The largest block returned to above 106 kB.
- **The binding allocates nothing at open.** `DaliShellServer` creates its task
  and 12,288 B stack in `setup()`. Its receive buffer is 64 B on that stack,
  and `dali_shell_attach()` copies the session into a static. The cost is
  below the binding, in lwIP and the Wi-Fi driver.
  - On 2k those allocate from internal RAM. Its YAML sets no sdkconfig option
    for it, and the `dali_test_psram.yaml` build leaves
    `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP` unset. 2k's own build tree is not on
    this machine.

Not settled:

- **Held or a spike.** Two readings fit:
  - about 30 kB held for the whole session;
  - a spike at open, after which one small allocation that lives as long as
    the session splits the large block.

  `Heap free (internal)` at idle, mid-session and after close tells which.
- **What in lwIP or the Wi-Fi driver takes it.** An idle connection's PCB is
  small, and its send and receive buffers (5,760 B each) fill only under
  traffic.
- 1k, and what a second connection costs while a session is open.

### Verified locally on 2026-11-09 (`dali_web`, the browser front end's portable half; uncommitted on `dev` at `bf7e93c`)

Step 2 of *A browser GUI for the shell* in `todo.md`. Nothing touched a device
or a bus. No browser has spoken to it either: no binding exists yet.

New files:

- `components/dali/dali_web.c/.h`;
- `test/test_web.c`;
- `esphome/components/dali/proto_dali_web.c`.

`dali_web.c` is also listed in `components/dali/CMakeLists.txt`.

- **The host suites pass, 35 of 35.** `test_web` has 59 tests.
  - Published vectors are used as published:
    - FIPS 180 SHA-1: `abc`, the empty message, the 448-bit two-block message
      and a million `a`;
    - RFC 4648 base64;
    - the RFC 6455 §1.3 accept value;
    - RFC 6455 §5.7 frames. The masked text and masked pong are accepted. The
      unmasked text and ping are refused. The 256-byte and 64 KiB headers are
      encoded.
  - Python's `hashlib` supplied the SHA-1 digests at the padding boundaries
    (55, 56, 63, 64, 65, 119 and 120 bytes) and a second accept value.
  - Request heads are fed as Chrome and Firefox send them, and as the attacks
    send them:
    - DNS rebinding;
    - cross-site hijacking, with foreign, `null`, `https`, suffix-extended and
      wrong-port Origins;
    - duplicate Host, whitespace before a colon, obs-fold, bare CR and
      absolute-form;
    - an overflowed Host or Origin that would otherwise store as an exact
      match;
    - a port that wraps a `uint32_t` to the listener's.
- **Mutation pass: 56 mutants, 56 killed.** The first run killed 53 of them.
  - Two survivors were test gaps, now closed:
    - No close reason of 124 or 125 bytes was exercised.
    - No non-canonical key set only padding bits 2 and 3 (`E`, `I`).
  - The third was equivalent. A guard in `req_fail()` kept the first fault, but
    the skip phase never calls it twice, so the guard is gone. The head-limit
    path has a guard that does matter. A vector was added for it, and its
    mutant is killed.
- **Device compilers.** `-fsyntax-only` ran with the flags of a sibling file in
  two builds, and neither printed anything:
  - the native IDF 6.0.1 build, with xtensa gcc 15.2.0 and `dali_group_map.c`
    as template;
  - the last ESPHome build of `dali-2k`, with xtensa gcc 14.2.0 and
    `proto_dali_cli.c` as template.

  A probe file with a planted error is reported under the native flags, so
  silence there means clean.

Not covered:

- Any binding, browser, device or bus.
- `uv run esphome compile` and `idf.py build`. Both now compile one more file.
  The ESPHome flags came from a build tree dated 2026-08-12.
- Flash and RAM cost. Nothing references the module yet, so `--gc-sections`
  should drop it, as it drops `dali_shell.c` from a config with no `shell:`
  block. No image was linked to confirm it.

### Observed 2026-11-09 through Home Assistant (console entities and heap sensors)

Read with ha-mcp. Nothing was written to Home Assistant or to a device.

- **No installation uses the HA console.** Neither 1k nor 2k exposes a DALI
  `text` console, a DALI `button` or the Target Address `number`. A search for
  `dali` returns 8 lights and 10 sensors.
  - Two automations reference DALI entities: *2k Corridor – presence light
    control* and *2k trepimade on/off*.
  - Both use only `light.dali_2k_dali_group_0` and
    `sensor.2k_koridor_dali_2k_zone_2_occupancy`.
  - No script or scene references one.
  - That answers the open question in *A browser GUI for the shell*. Nothing
    writes to the console.
- **Heap, daily statistics from 2026-10-30 to 2026-11-08:**

  | Node | Build | debug `free` | `heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT)` |
  |---|---|---|---|
  | 1k | `v3.0.0`, no PSRAM | mean 146.6 kB; no day below 144.7 kB | 86,016 B since a restart around 2026-11-04; 84,288 B before it |
  | 2k | `dev`, PSRAM | mean 156.8 kB | 4,276,596 B, because it counts the PSRAM |

- **The debug `free` sensor overstates usable heap by about 52 kB.**
  - ESPHome reads `free`, `block` and `min_free` with `MALLOC_CAP_INTERNAL`. That
    is `debug_esp32.cpp` in 2026.9.1 and in the pinned 2026.10.0.
  - `MALLOC_CAP_INTERNAL` includes the IRAM between `_iram_text_end` and
    `0x400A0000`. That IRAM takes 32-bit access only, so no socket buffer can
    come from it.
  - In the 2026-08-13 ELFs of both sites, `_iram_text_end` is `0x4009300C`,
    which leaves 53,236 B.
  - So 1k has about 94 kB of byte-addressable heap at idle. The design's "about
    80 kB" is consistent with that.
  - PSRAM does not change it. ESPHome's `psram:` sets
    `CONFIG_SPIRAM_USE_CAPS_ALLOC`, so plain `malloc()` never reaches PSRAM.
- `_local/dali-2k.yaml` replaces both sensors with three template sensors on
  `MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT`: free, largest block and minimum
  free. It validates with `uv run esphome config` on 2026.10.0. It is not
  flashed.

### Verified locally on 2026-10-22 (PSRAM build fix; uncommitted on `dev`)

The fix in *Investigations*, "`v3.0.0` does not compile with PSRAM". Nothing
touched a device or a bus.

- The host suites pass, 34 of 34. `test_light_state_mailbox` covers the
  light-state mailbox's `publish()`, now an exchange.
- `uv run esphome config dali_test_psram.yaml` validates on 2026.10.0.
- `uv run esphome compile dali_test_psram.yaml` compiles on 2026.10.0 with
  IDF 5.5.6, with no compiler warnings. ESPHome reports RAM 61,172 B and flash
  811,071 B.
- **The build exercised the failing case.**
  - The sdkconfig has `CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND=y` and
    `CONFIG_SPIRAM_USE_CAPS_ALLOC=y`.
  - `build.ninja` carries `-mdisable-hardware-atomics`.
  - In the ELF, `mark_state_from_bus`, `mark_raw_value`, `apply_bus_state`,
    `apply_value` and `pump_write_` call `__atomic_exchange_4` or
    `__atomic_compare_exchange_4`.

Not covered:

- CI, which runs when this is pushed.
- The ESP32-S3, which gets the same flag.
- `dali_test.yaml`, whose header comment changed and nothing else.
- A flashed PSRAM image.
- Nobody put an assertion back to watch this config fail. The flag in this
  build and the original report are the evidence that it would.

### Verified locally on 2026-10-22 (ESPHome pinned with uv; uncommitted on `dev`)

ESPHome had no pin anywhere. The workstation ran 2026.9.1 because nobody had
updated it, and CI ran whatever `pip install esphome` resolved to, which was
2026.10.0 from its release on 2026-10-21. The maintainer works from two
machines, which made a third version possible. `pyproject.toml` now pins
2026.10.0, `uv.lock` its dependencies, and `.python-version` Python 3.12.
`esphome-build.yml` installs from the same files. `release-packaging.yml` stays
on the latest release on purpose. No C source changed, and nothing touched a
device or a bus.

- `uv lock` resolved 104 packages across platforms. `uv sync --locked`
  installed 93 on Windows, on a CPython 3.12.15 that uv downloaded.
- `uv run esphome config dali_test.yaml` validates.
- `uv run esphome compile dali_test.yaml` compiles on 2026.10.0, with no
  compiler warnings.
  - It selects ESP-IDF 5.5.6, where 2026.9.1 selected 5.5.5.
  - The version change forced a clean rebuild.
- One configuration warning: the OTA `password` "wastes significant flash and
  RAM" next to the API encryption key. It is not new: 2026.9.1 makes the same
  check. The same change drops the password; see *Investigations*, "The
  example configs drop the OTA password".

Sizes with `shell:`, against the v3.0.0 build on 2026.9.1 in the next entry.
Sections are from `xtensa-esp32-elf-size -A`. The image is `dali-test.bin`. That
entry does not say how it measured, so take the image row as indicative.

| Segment | 2026.9.1 | 2026.10.0 | Change |
|---|---|---|---|
| `.dram0.bss` | 125,496 B | 125,192 B | −304 B |
| `.dram0.data` | 16,136 B | 15,828 B | −308 B |
| IRAM (`.text` + `.vectors`) | 78,947 B | 78,939 B | −8 B |
| App image | 1,036,267 B | 1,032,224 B | −4,043 B |

Not covered: CI on the new workflow, which runs when this is pushed. Also not
covered: the second machine, a build without `shell:`, and a flashed image. The
README memory table still describes `v3.0.0` on 2026.9.1, which is correct for
that tag.

### Verified locally on 2026-10-22 (`v3.0.0` release prep, code at `7c9c465`)

The checks `todo.md` lists for a release. The code is `7c9c465`, the `dev`
head CI last passed; the release-prep change touches only documentation and
the two pinned configs. Nothing touched a device or a bus.

- 34/34 host suites build and pass with MSYS2 UCRT64.
- `dali_test.yaml` compiles on ESPHome 2026.9.1 (ESP-IDF 5.5.5), with no
  warnings. That closes the Part 1 item asking for it: until now only `esphome
  config` had run on 2026.9.1. A copy without its `shell:` block, renamed so it
  built in its own directory, compiles as well.
- The native firmware builds on IDF 6.0.1.

**Static DRAM and the shell's share, re-measured.** The README table is
updated from this.

| Segment | With `shell:` | Without | Region |
|---|---|---|---|
| Static DRAM | 141,792 B (78.5%) | 72,072 B (39.9%) | 180,736 B (`dram0_0_seg`) |
| ↳ `.bss` | 125,496 B | 55,808 B | |
| ↳ `.data` | 16,136 B | 16,104 B | |
| IRAM (`.text` + `.vectors`) | 78,947 B (60.2%) | 78,947 B (60.2%) | 131,072 B |
| App image | 1,036,267 B (56.5%) | 943,615 B (51.4%) | 1,835,008 B |
| lwIP sockets | 14 | 12 | |

- The shell costs 69,720 B of RAM and 92,652 B of flash.
- `proto_dali_shell.c.obj` holds 69,588 B of static data. The largest items
  are `s_input_cache` (13,440 B), `s_capture` and `s_capture_export` (9,728 B
  each), `s_inventory` and `s_inventory_scratch` (6,408 B each), `s_backup`
  (4,612 B), the restore plan (4,412 B) and `s_backup_blob` (3,208 B).
- The 2026-09-04 entry put the session caches at 62 KiB. The same caches, the
  backup's wire form included, read 53,532 B (52.3 KiB) now. Not reconciled:
  that entry does not list what it summed.
- The app image is smaller in both builds than on 2026-09-04, by 17,472 B and
  29,468 B. The 2026-10-02 build already read 1,036,283 B. Not investigated.

**`CHANGELOG.md` against the tree.**

- Every symbol the v3.0.0 section names as new is in `HEAD` and absent at
  `v2.0.0`. Three apparent exceptions are older names that share a prefix, or
  an existing hook the section only says is now called. `dali_cmd_instance_group()`
  is gone.
- The constants hold their stated values: the reply window's decoded edge at
  3,664 us and its close at 28,664 us, the 5,500 us undecodable edge,
  INITIALISE `0x7F` for unaddressed devices, snapshot format 2, and a blob 768
  B larger.
- Every quoted output string is in the source.
- One label was wrong. The removal of `restore apply`'s per-move `short address
  changed ... stale until the next scan` line was labelled hardware-verified on
  1k. That run, the seventh session on 2026-09-29, predates the removal, made
  locally on 2026-09-30, and logged the line. The label now covers only what
  that run showed.
- Five items had no label and now carry one: the claim drain, the console's
  `raw` refusal, `idle_timeout`, the cleared-lamp log line and the socket
  count.

Not covered: any device or bus, and a flashed `v3.0.0` build. CI and
`release-packaging.yml` run on the tag only once it is pushed.

### Moved from `current_status.md` on 2026-10-02 (records that had no entry here)

`current_status.md` now describes capabilities only, without dates. Its dated
material already had entries here, except for the records below. They are kept
as they stood there, under their own dates.

**At the `v2.0.0` tag, 2026-09-18.**

- 31/31 host suites built and passed, locally and in CI.
- `dali_test.yaml` passed `esphome config` and `esphome compile` on ESPHome
  2026.9.0. That config is `type: local`, so this validated the Python schema
  in `esphome/components/dali/__init__.py` against the tree. It also compiled
  the C++ layer and the vendored C from it.
- The native ESP-IDF firmware built in CI, compiling the same
  `components/dali` C under a second toolchain.
- The tag built as an external component in an empty directory, with no
  checkout around it (`release-packaging.yml`). That is the only check that a
  consumer can fetch and build it.
- It was not a hardware pass. The real-bus results behind `v2.0.0` came from
  `dev` during development, not from a flashed `v2.0.0` build.

**Static DRAM and the shell's share, 2026-09-04.** Two builds of the same `dev`
tree for the classic ESP32 with esp-idf: `dali_test.yaml`, and the same config
without its `shell:` block.

| Segment | With `shell:` | Without | Region |
|---|---|---|---|
| Static DRAM (`.data` + `.bss` + `.noinit`) | 133.9 KiB (76%) | 69.1 KiB (39%) | 176.5 KiB (`dram0_0_seg`) |
| IRAM (`.text` + `.vectors`) | 76.7 KiB (60%) | 76.7 KiB (60%) | 128 KiB (`iram0_0_seg`) |
| App image | 1,053,739 B (57%) | 973,083 B (53%) | 1.75 MB partition |

- The shell cost 64.8 KiB of RAM and 78.8 KiB of flash.
- Its session caches were 62 KiB of static `.bss` between them: the
  input-instance cache, two capture rings, two inventories and the held backup.
- `dali_shell.c` is compiled unconditionally through the `proto_dali_shell.c`
  shim. Nothing outside `dali_shell_tcp.cpp` references it, so `--gc-sections`
  drops all of it when the block is absent.

**Static DRAM since then.**

| Date | Static DRAM | Note |
|---|---|---|
| 2026-09-25 | 138,248 B | 1.5 KiB of it is the restore plan's per-move identification number, added that day so `restore apply` can confirm each move |
| 2026-10-01 | 138,656 B | |
| 2026-10-01 | 141,728 B | the version-2 backup |
| 2026-10-02 | 141,792 B | |

The entries below have the detail.

**IRAM end.**

- `.iram0.text` ended at `0x40093464` on 2026-09-25, with the cache-safe
  GPTIMER and GPIO options on.
- `current_status.md` later recorded `0x4009369F`, for a build it did not
  date.
- The 2026-10-02 build in the next entry reads `0x40093464` again, as
  `_iram_text_end` in `xtensa-esp32-elf-nm`.

All of these are far below `0x400A0000`, the line above which `sram1_as_iram`
starts to cost heap.

### Verified locally on 2026-10-02 (TCP shell hardening; uncommitted on `dev`)

Three fixes to the TCP front end, found while assessing a browser GUI for the
shell. A GUI would make each of them worse, so they come first. Nothing touched
a device or a bus.

- **A browser could drive the shell.** A cross-site form, or a no-cors fetch with
  a text/plain body, POSTs to `http://<device>:2323/` with no CORS preflight.
  2323 is not on the browsers' blocked-port list. Nothing in
  `dali_shell_feed_byte()` or the TCP loop told such a request from a shell
  client, and an error line does not end a session. So the request line and the
  headers resolved as unknown verbs, and then every line of the body ran as a
  command. On a build with `allow_commissioning: true`, which
  `dali-starter.yaml` sets, that reaches `commission` and RANDOMISE. Browsers
  that ask before a public page reaches the local network narrow this; they do
  not close it.
  - The fix classifies the start of each connection in `dali_cli_peer_sniff()`.
    An uppercase method token of up to 20 characters, one space, then `/` or
    `*` is HTTP. That is every request form a browser sends to an origin
    server, `OPTIONS *` preflights and WebSocket handshakes included. Verbs are
    lowercase and matched case-sensitively, so nothing the shell accepts can
    open that way.
  - It decides before any CR or LF. So the binding sniffs each byte before
    feeding it and holds nothing back: no line can reach dispatch ahead of the
    verdict. The partial line an HTTP peer leaves in the shell's line buffer is
    cleared by the next attach.
  - Only the first line is examined, because a browser cannot put bytes ahead
    of its own request line. The binding logs the sender's address at WARN,
    writes one refusal line, and closes.
- **The send timeout** (the P1 item). `SO_SNDTIMEO` is 10 s. lwIP returns a
  partial count when a timed-out send moved some bytes, and -1 with
  `EWOULDBLOCK` when it moved none. `write_cb()` already retried the first and
  marked the peer lost on the second, so only the option and a comment
  changed. 10 s rather than "a few": a send blocks only once the 5,760-byte
  send buffer is full, which a live reader drains in milliseconds, while a lost
  segment on poor Wi-Fi costs a retransmission backoff of a second or more.
- **Keepalive.** Probes start after 30 s of silence, every 5 s, and give up
  after 3, so a vanished peer is reclaimed in about 45 s. That matters most
  with `idle_timeout: 0`, where a dead idle session used to hold the shell
  until reboot.
- **Socket registration.** ESPHome sizes `CONFIG_LWIP_MAX_SOCKETS` to the sum of
  what components register through `socket.consume_sockets()`, and the shell
  registered nothing. It now registers one TCP listener and one TCP client. One
  client is enough: `serve()` runs each session to completion before the next
  `accept()`.
- **Docs.** The binding header and `commissioning_readme.md` both said a second
  connection is accepted and told the shell is busy. The comment on `listen()`
  in the binding already said otherwise: nothing is accepted while a session
  runs, so a second client waits in the backlog. Both now say so.
  `tools/dali-shell`'s `probe_shell()` docstring makes the same assumption
  and is untouched; a node with a session open fails its probe.
  `dali-starter.yaml` and the README example pin `v2.0.0`, so their
  `idle_timeout` comments still describe the tag; see the unreleased changes.

Results:

- 34/34 host suites. `test_cli` has 7 new vectors (97 tests), including the
  attack's full shape: a POST whose body carries `scan`. A mutation pass killed
  all six mutants: the `*` target dropped, the method bound off by one, a
  leading hyphen accepted, CR/LF leaving the verdict open, the verdict not
  final, and lowercase accepted as a method.
- `dali_test.yaml` compiles on ESPHome 2026.9.0 (IDF 5.5.5) with no warnings
  in the component. The build log reads `Setting CONFIG_LWIP_MAX_SOCKETS to 14
  (TCP=7 [api=3, captive_portal=3, dali.shell=1], UDP=3 [...], TCP_LISTEN=4
  [api=1, dali.shell=1, ota=1, web_server_base=1])`, against 12 before. Static
  RAM is 141,792 B, +64 B. lwIP's `sockets` table accounts for 40 B of it: 280 B
  for 14 slots. Flash is 1,036,283 B. The new ELF carries both new log strings.
- The native IDF 6.0.1 build passes, `dali_cli.c` recompiled.

Not covered: any device. The `current_status.md` P1 item *Run the TCP shell
hardening on a device* lists the three checks.

### Verified locally on 2026-10-01 (backup format v2: instance settings; uncommitted on `dev`)

The option chosen in *Instance settings in the backup*, under Investigations:
the snapshot format goes to version 2 and records each control device's instance
settings, and `restore instances` puts them back. Nothing touched a bus.

- **Model and codec.** `DaliInstanceSettings` holds type, enabled, event
  scheme, priority, filter and the three instance groups, each optional. A
  snapshot holds up to 64 of them, each tied to its device's entry index. The
  wire format puts the instance count in the old reserved byte 6 and appends
  12-byte instance records after the entries. The decoder takes version 2
  only, and validates every instance record before writing anything: it must
  name a device entry, appear once, use known flag bits and hold sendable
  values.
- **Read, decide, locate, write** in `dali_restore`. The read takes about
  eleven queries per instance. It records "disabled" only when QUERY INSTANCE
  ENABLED is silent *and* QUERY INSTANCE STATUS shows instanceActive clear, so
  a lost YES is never saved as disabled. The write mask names each recorded
  field the device reports differently or not at all, never a priority outside
  2-5. A device is located by identification number, with contested addresses
  excluded. The write sends one DTR-load-plus-send-twice sequence per field,
  ENABLE or DISABLE last.
- **Shell.** `backup save` reads every instance of every recorded control device
  inside its bus claim and names any it left out or that did not answer.
  `backup status` lists them under their device. `backup import` names a
  version-1 blob when it refuses one. `restore instances [apply]` prints the
  differing fields as `now -> recorded`, writes and reads back per instance,
  and is gated like `restore groups apply`.
- **ESPHome.** No code change beyond a comment: the persisted record is sized by
  `DALI_SNAPSHOT_BLOB_MAX` and grows with it.

Results:

- 34/34 host suites. `test_snapshot` has 6 new vectors (to 32) and its
  full-snapshot vector now fills the instance table too. The new suite
  `test_restore_instances` has 15, against a mock control device with real
  registers that applies the writes, so the read-back vectors say what a device
  would report.
- `dali_test.yaml` compiles on ESPHome 2026.9.0. Static RAM is 141,728 B,
  +3,072 B: the 768-byte instance table twice in blob form and the 1,536-byte
  model once.
- The native IDF 6.0.1 build passes and carries the new verb strings.

Not covered: any bus, and no mutation pass. Every backup and restore bus result
recorded before this entry was taken in the version-1 format.

### Verified locally on 2026-10-01 (event-source matching and instance groups; uncommitted on `dev`)

The work the ninth session's finding led to: sensors match events of every
scheme, and instance groups can be read, addressed and dispatched on. Reasoning
in *The Steinel's events lost their device address*, under Investigations.
Nothing touched a bus.

- **`dali_event_source`**, a new pure-C module: the matcher, the scheme-change
  test, and the five-query profile read (type, scheme, three instance groups)
  with its parser. `test_event_source` holds 19 vectors, among them the 2k
  Steinel's two heartbeats in both schemes it has been seen in.
- **The integration** asks each sensor's matcher instead of comparing a
  Device/Instance address. A source profile per sensor is read after boot,
  after a scan, after a shell workflow and after an `iconfig` to its device:
  one read at a time, only while the scheduler queue is at most half full. A
  read cancelled by a scheduler reset keeps the old profile. An event in a
  scheme the profile did not expect marks the sensor for a re-read, at most
  every five minutes. A non-2 scheme is reported once, and a change whenever it
  happens.
- **Instance selectors.** `dali_build_instance_command()` accepts `0x80|G` and
  `0xC0|T`; `iquery` and `iconfig` on both surfaces take `gN`, `tN` and `all`.
  A new shell hook, `instance_config_applied`, lets a TCP-shell `iconfig`
  trigger the profile re-read; the console path does it directly.
- **Discovery** reads each instance's event scheme, priority and three instance
  groups, shown by `instances` and `export inventory`. The record's three enum
  fields are now stored as bytes to pay for that (see the RAM figure below).
- **Dispatch keys** gain `group_kind` and an instance-type match; YAML gains
  `address_kind: instance_group` / `device_group` and `instance_type:`, and
  `export config` writes them back.
- **`dali_cmd_instance_group()` removed.**

Results:

- 33/33 host suites. New vectors beyond `test_event_source`: 1 in `test_cli`,
  1 in `test_protocol`, 2 in `test_discovery`, 2 in `test_dispatch`. Every
  `test_dispatch` key initializer gained the three new fields, since a
  positional initializer that stops early fails `-Wmissing-field-initializers`.
- `esphome config dali_test.yaml` is valid with two new dispatch rules
  exercising `instance_group`, `instance_type` and `device_group`. Three
  deliberately invalid copies are refused with the intended messages:
  `instance_group` on a legacy frame, `instance_type` on a legacy frame, and a
  short-address rule naming both an instance and an instance type.
- `dali_test.yaml` compiles on ESPHome 2026.9.0, and the firmware carries the
  new strings. Static RAM is 138,656 B. The new instance fields alone had made
  it 143,776 B, because the shell caches 16 devices of 32 instance records;
  narrowing the three enum fields to bytes brought it under the 139,416 B of the
  build before them.
- The native IDF 6.0.1 build passes and carries the new shell strings.

Not covered: any bus, and no mutation pass. The group and type selectors rest
on TI's decoder and recall of the standard, so their first bus run is also
their first independent check.

### Verified on hardware 2026-10-01, ninth session (2k bus: the Steinel's event scheme, `dev`)

The operator reported the Steinel's occupancy as noticeably slower over the
preceding days. Driven from the `dali-shell` script against the 2k node, with
the ESPHome logger at DEBUG. The node was reflashed before the session; the ref
is not recorded, and nothing found depends on it.

`instances 0`:

```text
 0: type=4 light, usable=standard, source=standard, enabled=yes, resolution=11, status=0x02
 1: type=3 occupancy, usable=standard, source=standard, enabled=yes, resolution=2, status=0x02
 2: type=0 generic, usable=unverified, source=standard, resolution=16, status=0x00
 3: type=0 generic, usable=unverified, source=standard, resolution=8, status=0x00
```

Instance 1, through `iquery 0 1`:

| Query | Reply | Reading |
|---|---|---|
| `type` | 3 | occupancy |
| `enabled` | yes (`0xFF`) | |
| `status` | `0x02` | active, no error |
| `error` | timeout | |
| `event-scheme` | 0, read twice | instance scheme: no device address |
| `event-priority` | 4, read twice | |
| `event-filter0` | `0x07` | |
| `occ-report-timer` | 30 | 30 s |
| `occ-deadtime` | 10 | 500 ms |
| `occ-capabilities` | `0x00` | no Part 303 range or sensitivity control |
| `occ-detection-range`, `occ-sensitivity` | 255 each | MASK |
| `input-value` | 0 | vacant, no movement |
| `input-value-latch` | timeout | nothing past a 2-bit value |

Instance 0 read `event-scheme` 0 and `event-priority` 4. `occ-hold-timer` was
not read.

- **Before the fix, no event matched a sensor.** The DEBUG log carried `rx
  type=4 inst=0 evt=1` every 3.0 s and `rx type=3 inst=1 evt=12` every 30.0 s,
  and no `event poll requested` line. These are the two heartbeats the
  2026-09-04 capture recorded as `0x008001` and `0x00840C`, decoded under the
  instance scheme. Lux published every 30 s, on its poll interval.
- **`iconfig 0 <i> set-event-scheme 2` landed on both instances.** Each printed
  `transmitted; verify with iquery`, and `iquery` then read 2 for each. This is
  the first `iconfig` write read back on a bus.
- **Events trigger polls again.** From 10:41:23.8 lux events read `rx a0
  inst=0 evt=1`, with no poll request, consistent with lux carrying
  `poll_on_event: false`. The next occupancy heartbeat arrived as `rx a0
  inst=1 evt=12` at 10:41:55.074, and `event poll requested: addr=0 inst=1
  info=12 raw=00840C` followed at 10:41:55.077. That raw value is the
  2026-09-04 frame, byte for byte. The 10:42:25 heartbeat did the same.

Not covered:

- A vacant-to-occupied transition after the fix. Every occupancy event in the
  log is the 30 s heartbeat, `evt=12`.
- The poll's result. The component logs none, and the occupancy entity's own
  state line does not appear in the log, where lux, temperature and humidity
  do.
- What set both instances to scheme 0. See *The Steinel's events lost their
  device address*, under Investigations.
- Whether the scheme survives a bus power cycle.

### Verified locally on 2026-09-30 (shared-address detection; uncommitted on `dev`)

Implements the fix proposed in *Two units that answer alike share an address
invisibly*, under Investigations, for the eighth session's finding below.
Nothing touched a bus.

- `discovery_enrich_device()` keeps the Bank 0 identity read's error. On
  `DALI_ERR_RX_ACTIVITY` it reads once more, and a second collision sets
  `has_identity_collision` on an entry that stays `present`. Silence and
  malformed replies are not classified. The walk counts the address in
  `identity_collision_count`, from the status path and from the device-probe
  path, where a decoded QUERY GROUPS can find gear too.
- `dali_discovery_gear_address_contested()` is the one test for a contested
  gear address, undecodable or collided. The planner's collector, the
  snapshot, the commissioning audit's occupancy and `backup save` read it.
- The planner reports every reserved address as a new `contested` conflict,
  whether or not a move wanted it, in both address spaces and in the group
  plan. The proposal had only the reservation. Without the report the bench
  would have lost `restore plan`'s one pointer to a3, since a reserved address
  is no longer reported as `identity unknown`.
- The snapshot leaves a collided gear entry out rather than recording it as one
  unanchored unit. The device entry at the same number is kept.
- The audit counts a collided address as contested, not confirmed. That is also
  what an equal-random-address collision between two units of one product
  looks like after the walk.
- `shell_fill_missing_identities()` retries collided addresses too, through the
  new `dali_discovery_inventory_store_identity()`: a read that decodes there
  withdraws the collision.
- Shell: `discover` and `scan` append `, contested` to the unit's line and print
  a note naming the address with the remedy. `inventory` marks and counts it,
  `backup save`'s contested block covers both kinds, and the restore remedy line
  follows a `contested` conflict as well as `target contested`. The ESPHome scan
  logs the addresses as warnings.
- 12 new vectors: 5 in `test_discovery` (to 68), 4 in `test_restore_plan` (to
  41), and 1 each in `test_restore_groups` (20), `test_snapshot` (26) and
  `test_commissioning_audit` (18). Two restore vectors that read `conflicts[0]`
  now find their conflict by kind. 32/32 suites pass.
- 13 mutants, each killed: no retry; retry on any failure; never classify;
  classify any failure; each of the two walk paths not counted; the helper
  ignoring collisions; `store_identity` keeping the flag; no `contested` report
  in either plan; and the collector, the snapshot and the audit each reading
  undecodable activity only.
- The native IDF 6.0.1 build and a `dali_test.yaml` compile on ESPHome 2026.9.0
  both pass, and both images carry the new strings. The five changed C files
  re-run through their IDF compile commands, and `dali_scan.cpp` through its
  ESPHome one, with `-fsyntax-only`: no diagnostics.

Not covered: any bus. In particular, whether a collided identity read arrives
as `RX_ACTIVITY` at all; a collision that reads as silence or as a malformed
reply is still missed.

### Verified on hardware 2026-09-30, eighth session (2k bus: two lamps on one short address, `dev`)

The bench that two P1 items in `current_status.md` asked for: two drivers put
on one short address on purpose, after a `backup save`. Run twice. The operator
pasted the opening of the first run and all of the second; the first run's
clear and walk are reported, not pasted. `discover` printed the version as
`v2.0`, which only `e46216e` onwards does, so the build carries the DTR0
read-back. The exact ref and the surface are not recorded.

Bus at start: 5 LED gear at a0–a4, all off and in group 0, and control devices
at d0 and d1. `backup save` recorded `7 entries from 5 address(es)`, stored 141
bytes, and named no unanchored entry.

- **`config-dtr0 a4 set-short-address-dtr0 7` put a4's lamp on a3**, on top of
  the lamp already there. 7 is `(3 << 1) | 1`, the gear encoding of a3. The two
  lamps are the same product in the same state: status `0x00`, level 0, group
  0, version 2.0.
- **Every walk read a3 as one unit and the other lamp as gone.** `discover` and
  `scan` listed a0–a3 and `4 device(s) found`, with a3 `present, LED,
  status=0x00, v2.0, level=0, groups=[0]` and no contested note. The commission
  pre-scan read `occupied=4`, and the walk found no unaddressed gear. Nothing
  named a3, and the operator's reading was that a lamp had vanished with no way
  to tell where. Why, read from source and not captured: two units answering
  in step with the same byte superimpose into one valid frame, and the scan
  calls an address contested only when QUERY STATUS fails to decode. See *Two
  units that answer alike share an address invisibly*, under Investigations.
- **`restore plan` was the only output that pointed at a3.** On the second run
  it read `5 matched, 5 already correct, 0 move(s)`, meaning a0–a2 and d0–d1,
  and three conflicts: `gear a3: identity unknown`, `gear a3: not on bus` and
  `gear a4: not on bus`. The Bank 0 read at a3 failed, as two different
  identification numbers answering at once should. No move went onto a3, so the
  planner stayed safe, but through its unidentified-unit path: the contested
  reservation was never set. `target contested` could not have appeared,
  because the unit the backup places on a3 is one of the two sharing it, so no
  move aims there.
- **`address 3 clear` freed both lamps through the single-unit path.** It
  printed the anchored-entry note for a3, `a3 -> unaddressed (DTR0=255)` and
  `a3 cleared -- gear on the bus now reports no short address`. The contested
  arm did not open. No `DTR0 needed a second load` line, so the read-back
  passed on the first load with both units answering it: DTR0 is loaded by
  broadcast, so they held the same value. That is the read-back's first bus
  reading. The broadcast QUERY MISSING SHORT ADDRESS read one decoded YES from
  two unaddressed units, so `more than one unit` did not appear: every unit
  answers YES with the same byte. The fifth session left that third reading
  unseen; it now looks like one that cannot be relied on.
- **`commission unaddressed` separated them.** It read `occupied=3`, gave short
  3 to random `0x6E0DE5` and short 4 to `0xD81575`, with QUERY SHORT ADDRESS
  echoing `0x07` and `0x09`, and its post-scan found 5 and confirmed 2 of 2. By
  the operator's report, the first run's clear and walk did the same.

Not covered:

- Which lamp the walk put on a3 and which on a4. No `restore plan` after the
  second walk is in the output.
- Which error the Bank 0 read at a3 returned: `identity unknown` covers every
  failure.
- `address <aN> clear`'s contested arm, `target contested` and the post-scan
  audit's contested path. Units that answer alike reach none of them.

### Verified locally on 2026-09-30 (DTR0 read-back, clear lines, version display; uncommitted on `dev`)

Implements the fix proposed in *A lost DTR0 load re-addresses a unit to
whatever DTR0 last held*, under Investigations, and two findings of the seventh
session below. Nothing touched a bus.

- `dali_restore_write_short_address()` sends DTR0 and QUERY CONTENT DTR0 at the
  unit as one sequence, and SET SHORT ADDRESS as a second only when the unit
  read the value back. After a wrong, silent or unreadable read-back it loads
  once more, then gives up with nothing further sent. `restore apply` and all
  four `address` arms write through it. The frames still come from
  `dali_restore_build_move_sequence()`, so that builder's vectors keep pinning
  them.
- `dali_restore_confirm_move()` asks the source when the target is silent.
  `TARGET_SILENT` now means the unit stayed, and the new `UNIT_MISSING` that it
  answers at neither end. `address set` in both spaces reports the same
  distinction.
- `restore apply` reports a move to the integration when it is confirmed, no
  longer when it is sent. The `config_applied` call is gone, and with it the
  device log's `short address changed ... stale until the next scan` before
  every restore move.
- The ESPHome clear lines say what changed: the integration stopped polling the
  address for group state, and the gear keeps its groups.
- `discover` and `inventory` print the version as major.minor through
  `dali_cli_format_gear_version()`, and anything below 2.0 as the raw byte.
- `test_restore_confirm` grew from 17 vectors to 33. The mock bus now moves
  units as SET SHORT ADDRESS would, and can make the unit miss a DTR0 load or a
  pair. One vector pins the hazard on the builder's bare frames: a unit that
  misses the load lands on a5, on top of the unit there. The write's vectors
  run the same bus and leave every unit where it belongs. `test_cli` gained two
  vectors, to 89. 32/32 suites pass.
- Six mutants, each killed: the read-back always accepted (5 vectors fail), no
  second load (5), no source probe after a silent target (1), a collided
  read-back never allowed (1), `pair_attempted` never set (1), and the version
  halved again (1).
- `dali_shell.c`, `dali_cli.c` and `dali_restore.c` type-check clean with the
  IDF 6.0.1 flags of `dali_group_map.c` from `build/compile_commands.json`.
  `dali_component.cpp` type-checks clean with the flags of the 2026-08-13
  `dali-1k` ESPHome build tree, whose headers predate 2026.9. An error injected
  into each edited function was caught by both checks.

Not covered: any bus; an ESPHome compile at 2026.9.1; any control device
answering QUERY CONTENT DTR0 (`0x36`), which the device arms now depend on.

### Verified on hardware 2026-09-29, seventh session (1k bus: `identify`, `backup save`, `restore apply` reporting and its stop, `dev`)

The bus run the three local entries below asked for, on 1k, where the lamps sit
in seven groups. Driven from the `dali-shell` script against the 1k node, with
the device log captured alongside. The user reports the build as the latest
commit, `398eda1`. The device log reads ESPHome 2026.9.1, compiled 23:12 that
evening; Home Assistant and the workstation had both just moved to 2026.9.1.

Bus at start: 16 LED gear at a0–a15, in groups 0 and 2–7. The lamps at a2 and
a5 are in g6 and g0.

- **`identify` puts a mid level back.** From level 160 at a0, `identify 0`
  ended `identify: done, level 160 restored`, and the next `discover` read a0
  at 160.
- **`backup save` names gear it cannot record.** With a5 cleared, it read
  `recorded 15 entries from 15 address(es)`, then `gear on the bus reports no
  short address and is NOT recorded here` and the remedy. Once `commission
  unaddressed` had put the unit back, it recorded 16 of 16 and printed neither
  line. The broadcast QUERY MISSING SHORT ADDRESS behind the note read YES,
  then silence.
- **An unaddressed unit acts on its group commands.** a5 was cleared and
  re-commissioned twice. Each walk assigned a5, the lowest free address, with
  fresh randoms `0x4CDA55` and `0x3749A2`, and each post-scan confirmed 1 of 1.
  Between the second clear and its walk, `level g0 90` went out. The next
  `discover` read a5 at 90 in group 0, where the `off g0` before the clear had
  left it off. A cleared unit keeps its group registers, as `dali_commands.md`
  says, and still acts on them. This is the first bus reading of the second
  half.
- **The device log says the opposite.** Each clear logged `a5 cleared: retired
  from every group it was known in`, then `a5 no longer answers ... the unit
  comes back only through 'commission unaddressed'`. What was retired is the
  integration's group-map entry, which only chooses the address a group light
  polls. The user flagged the first line as misleading; the second overstates
  the same way. P1 item in `current_status.md`.
- **A swap by hand, and a restore that stopped.** `address a5 set a16`,
  `address a2 set a5` and `address a16 set a2` swapped the two lamps. Each move
  was confirmed and logged `group membership followed the move`. `restore plan`
  read `16 matched, 14 already correct, 3 move(s)`, staging a2 -> a16, the
  lowest free address. The first `restore apply` confirmed that hop, then
  printed `2/3 a5 -> a2: sent, not confirmed: nothing answers at the target`
  and `stopped after 1 of 3 move(s)`, and sent nothing further. That is the
  first bus run of the stop after a failed move, which the 2k entries below
  list as host-tested only. The next `restore plan` read 2 moves, a5 -> a2 and
  a16 -> a5, so the unit at a5 had not moved. A second `restore apply`
  confirmed both, and `discover` showed every lamp at its recorded address and
  in its recorded group. Why the move failed is under Investigations, *A lost
  DTR0 load re-addresses a unit to whatever DTR0 last held*.
- **Each confirmed gear move reaches the integration.** The device log has
  `group membership followed the move` for each of the three restore moves
  that were confirmed, and nothing of the kind for the one that was not.
- **Every restore move also logs `short address changed ... stale until the
  next scan`, before it is confirmed.** `shell_restore_apply_move()` calls the
  `config_applied` hook as soon as the frames are sent. The line was false for
  the move that failed, and for the three that landed the next line
  contradicts it. `address` makes no such call and logged none.
- ESPHome logged `dali took a long time for an operation (338 ms)` once, at
  23:27:43, before the first clear. Not investigated.
- `dali_test.yaml` passes `esphome config` on 2026.9.1 on the workstation.

Not covered:

- `identify` from max and from off, and the ESPHome Identify button.
- Which of the failed move's three frames the unit missed.
- `restore groups`, and every contested-address path.

### Verified locally on 2026-09-29 (`identify` puts the level back; uncommitted on `dev`)

Fixes the `identify` report in the sixth-session entry below. Nothing touched a
bus.

- `cmd_identify()` reads QUERY ACTUAL LEVEL before blinking. Afterwards it
  sends OFF for 0 or DAPC for 1–254 through the abort-exempt path, so a front
  end that disconnects mid-blink still gets the lamp put back. A failed read,
  or MASK, means no restore: the shell says so before the blink, and the lamp
  ends at min as before.
- The ESPHome Identify button queues the same query in its first slot and the
  same restore when its 10 s are up. It relies on the scheduler running its
  queue in order, so the query answers before the first half-blink, and on
  every completion callback firing, a reset included. When the level is
  unknown it ends on RECALL MIN LEVEL, as the shell does. A refused final frame
  is retried for up to 2 s, then logged. The address is taken once, at the
  start.
- `dali_shell.c` and `dali_cli.c` type-check clean with the IDF 6.0.1 flags,
  and an error injected into the new restore call was caught.
  `dali_component.cpp` type-checks clean with the flags of the 2026-08-13
  `dali-1k` ESPHome build tree, whose ESPHome headers predate 2026.9. The new
  code uses no ESPHome API beyond logging and `millis()`. An error injected
  into it was caught.
- 32/32 host suites pass after the help-text change in `dali_cli.c`. No host
  vector reaches either identify path.

Not covered: any bus, and an ESPHome compile at the current version.

### Verified on hardware 2026-09-29, sixth session (1k bus: reply-window reference, `dev`)

The first bus result for the frame-end reference that the stack-review fixes
introduced. One narrow capture, on the 1k node the user had just flashed with
current `dev`. The exact ref is not recorded. The user expects it to include
`985b6c6`, the commit that carries the fixes in the entry below.

```text
> query a13 groups-0-7
groups-0-7: 0x08
tx 0x1BC0  timestamp_us 75934772
rx 0x08    timestamp_us 75949062  since_tx_us 14290
```

- The reply was accepted on the first attempt: two records, no retry. `0x08`
  is group 3, which a13 has read since August.
- In August the same query to the same gear read `since_tx_us` 12742, 12936
  and 13120, measured from the old stamp after the stop bits. Moving the stamp
  to the frame end predicts those plus 1664, which is 14406–14784. The reading
  is 116 us under that span, and 1170–1548 us above the August readings. a13
  wandered 378 us across its three August samples, so one sample cannot pin the
  offset closer than that. It does place the stamp: a scheduler that had fallen
  back to the task clock at TX return would read below the August figures, not
  above them.
- From the frame end, a13 settles in 14290 − 7500 = 6790 us. That is inside
  5.5–10.5 ms and near the 7 ms nominal. The August samples, re-anchored, give
  6906–7284 us.
- The 2026-09-25 local entry named `dali_phy_tx()`'s completion loop and the
  ISR's frame-end stamp as what a bus should see first. Both have now run:
  every frame the node sends goes through that loop, and this capture shows the
  stamp it leaves.

Not covered: the undecodable edge, moved to 5.5 ms from the frame end, which
judges overlapping replies rather than a single decoded one; the decoded edge
at its boundary (3.664 ms), which a13 clears by about 3 ms; and the 28.664 ms
close.

The user also reported that `identify` leaves the lamp at min level, whether it
started at max or off. That is what the code does. `cmd_identify()` sends
RECALL MAX LEVEL and RECALL MIN LEVEL five times each, 1 s apart, ending on
MIN, and never reads the level it started from. The ESPHome identify button is
built the same way: it starts on MIN, sends a half-blink every 500 ms for 10 s
and restores nothing, and which half it ends on depends on loop timing. The
button is code reading only. Fixed in the entry above.

### Verified locally on 2026-09-29 (`restore apply` reports its moves, `backup save` warns about unaddressed gear; uncommitted on `dev`)

Two fixes to `dali_shell.c` for what the fifth 2k session found. The first is
described under Investigations (*`restore apply` publishes the scan it planned
from*). Nothing touched a bus.

- `restore apply` calls `short_address_moved(from, to)` after each gear move it
  confirms, in plan order. It no longer publishes the planning scan through
  `inventory_changed` when it finishes. An unconfirmed move reports nothing,
  and device moves report nothing, as before. The hook's contract in
  `dali_shell.h` now names both callers.
- `backup save` sends a broadcast QUERY MISSING SHORT ADDRESS inside its bus
  claim, after the identity reads. A YES prints that gear on the bus has no
  short address and is not recorded, with the remedy. RX activity reads as
  more than one such unit. An unreadable answer says a unit may be missing.
  The save still completes. The control-device space has no counterpart,
  because Part 103 QUERY MISSING SHORT ADDRESS is not implemented.
- `dali_shell.c` type-checks clean with the IDF 6.0.1 flags of
  `dali_group_map.c` from `build/compile_commands.json`. The committed version
  is also clean, so no diagnostic is new. The same check flagged an error
  injected at the edited line, which shows it compiles the device code rather
  than skipping it.
- No host vector covers either change, because no suite links the shell. No
  host suite includes `dali_shell.h` either, so the 32 suites were not re-run.
  On the ESPHome side only a comment in `dali_component.cpp` changed.

Not covered: any bus, and an ESPHome compile.

### Verified on hardware 2026-09-29, fifth session (2k bus: move-aside, `address` clear, backup export/import, `dev`)

Covers the last address-restore path the entries below left without a bus
result: moving aside a unit the backup has never seen. It is also the first bus
run of `address <aN> clear`, `backup export` and `backup import`. Driven from
the `dali-shell` script against the 2k node. The output carries the same
markers as the entries below; the exact flashed ref is not recorded.

Bus at start: as the entry below left it, with every unit at its recorded
address.

**2k's d1 is the Casambi CBU-DCS kept there for testing**, confirmed by the
operator in this session. Its GTIN in the backup is 6430082060120 (GS1
Finland), and its identification number is `CA5A000E000000FF`. Entries below
that call d1 "the DALI-2 PB coupler" or "the coupler" mean this unit. Nothing
they measured changes, only the name.

The fixture was built in four steps: export the backup, clear a4's lamp, save
a new backup without that lamp, then free a3 so that `commission unaddressed`
puts the lamp there. That leaves a unit no backup knows holding an address a
recorded unit is owed.

- **`backup export`** printed the 7-entry backup as an import script of 141
  bytes.
- **`address a4 clear` worked, and the missing-address check gave the two
  readings one unit can produce.** It printed the stored backup's anchor note,
  sent DTR0 = 255, and reported `a4 cleared -- gear on the bus now reports no
  short address`. The broadcast QUERY MISSING SHORT ADDRESS read silence before
  the write and a decoded YES after. That is the check's first bus reading. The
  third reading, RX activity from several missing units, did not arise.
- **`backup save` recorded `6 entries from 4 address(es)`, and said nothing
  about the lamp it could not see.** See the P1 item in `current_status.md`.
- **`commission unaddressed` put the cleared lamp on a3.** First `address a3
  set a4` (DTR0 = 9) freed a3. The walk then read `occupied=4`, found random
  `0x5B529F` and assigned short 3, with QUERY SHORT ADDRESS echoing `0x07`. Its
  post-scan confirmed 1 of 1. The walk takes the lowest free address, and a3
  was it.
- **`restore plan` moved the unknown unit aside before placing the recorded
  one.** It read `6 matched, 5 already correct, 2 move(s)`: `a3 -> a5 (not in
  the backup, moved aside)`, then `a4 -> a3`, with the conflict `gear a3: not in
  backup`. `restore apply` confirmed both moves. The moved-aside lamp was
  confirmed by its own identification number, read at a5.
- **The operator reading holds up.** The P1 item that asked for this run
  warned that a displacement and a placement look alike in the apply log. They
  do (`1/2 a3 -> a5: OK`, `2/2 a4 -> a3: OK`), but `apply` reprints the plan,
  note included, directly above them. The one line that could mislead is the
  conflict: it names a3, the address the unit was leaving, which a recorded
  lamp holds once the apply finishes.
- **`backup import` brought the 7-entry backup back intact.** It printed `7
  entries from 141 byte(s)` and `stored (141 bytes)`. The decode checks the
  exact length, so every chunk arrived exactly once. The paste displayed
  garbled on screen. The terminal echoed the part of the paste that arrived
  while the script was waiting for the device's answer to `begin`. The script
  then read the buffered lines one at a time, and nothing was sent twice.
- **The imported backup drove the last restore.** It read `7 matched, 6
  already correct, 1 move(s)`, `a5 -> a4`, and the move was confirmed.
  `discover` then showed every unit where the session found it, with a4 in
  group 0. The lamp kept its group registers through the clear and the
  re-commission, as `dali_commands.md` says a de-addressed unit does.

Found while reading the apply path for this entry: `restore apply` hands the
integration its pre-move scan. See *`restore apply` publishes the scan it
planned from*, under Investigations. 2k cannot show it, because every lamp
there is in g0.

Not covered:

- The stop after a failed move, and a contested target in either planner.
  Both are host-tested only.
- `address <aN> clear` against a shared address, and `address <dN> clear` on
  any unit.
- `restore groups`.

### Verified on hardware 2026-09-29, fourth session (2k bus: swaps in both spaces, `dev`)

Covers two gaps in the entry below: no gear move had run under `restore
apply`'s confirmation, and the planner's staging hop had never sent a frame.
Driven from the `dali-shell` script against the 2k node. The output carries the
same markers as the entry below; the exact flashed ref is not recorded.

Bus at start: as the entry below left it, with every unit at its recorded
address.

- **A device swap is staged through a spare address.** `address d0 set d2`,
  `address d1 set d0` and `address d2 set d1` swapped the Steinel and the
  Casambi, with device DTR0 2, 0 and 1, each one confirmed. `restore plan` read
  `7 matched, 5 already correct, 3 move(s)`. The Casambi went d0 -> d2
  `(staging, placed by a later step)`, then the Steinel d1 -> d0, then the
  Casambi d2 -> d1. `restore apply` confirmed all three.
- **A gear swap is staged the same way, and gear moves now run under the
  confirmation.** `address a0 set a5`, `address a4 set a0` and `address a5 set
  a4` swapped the lamps recorded at a0 and a4. DTR0 was 11, 1 and 9, which is
  `2N+1` as on 2026-09-03. The plan staged a0 -> a5, then placed a4 -> a0 and
  a5 -> a4, and `restore apply` confirmed all three. For gear, the
  confirmation reads the identification number over Part 102 memory, so both
  of its read paths have now run.
- Each plan staged through the lowest free address in its space, d2 and a5,
  which is the rule in `restore_find_spare()`. No recorded unit was missing,
  so the P1 defect in that function (it can pick a missing unit's recorded
  address) had no chance to show.
- **`address` refuses an occupied destination.** `address a0 set a3` answered
  `a3 already answers; refusing to move a0 onto it`. The 2026-09-03 session
  had only seen this check pass.
- **The session ended with the bus matching the backup.** `backup status`
  listed the 7 entries as `loaded from storage`. `restore plan` read `7
  matched, 7 already correct, 0 move(s)` and `bus matches the backup; nothing
  to do`.

Not covered:

- No move failed, so the stop after a failed move is still host-tested only.
- No unit that the backup has never seen was on the bus, so the move-aside
  path has not sent a frame.
- Neither `address aN clear` nor `address dN clear` ran.

### Verified on hardware 2026-09-29, third session (2k bus: device-space moves, `dev`)

The device-space moves that the entry below left with host vectors only. Driven
from the `dali-shell` script against the 2k node. The build carries `48009a8`
and the stack-review fixes: `address` printed `device DTR0=2` for d2, and
`restore apply` ended with `each confirmed on the bus`. The exact flashed ref is
not recorded.

Bus at start, per `discover`: a0–a4 lamps in group 0; d0 the Steinel (4 input
instances), d1 the Casambi CBU-DCS (1).

- **`address dN set dM` loads DTR0 raw and lands.** `address d1 set d2` ran
  first, then `address d0 set d1`. Each loaded DTR0 with the destination and
  ended `dM confirmed, dN silent`. On `v2.0.0` the first would have sent the
  Casambi to d5.
- **`restore plan` found both devices by identification number at their new
  addresses, and put the way back in order.** After the first move it read
  `7 matched, 6 already correct, 1 move(s)`, d2 -> d1. After the second it read
  `5 already correct, 2 move(s)`, with d1 -> d0 ahead of d2 -> d1. The Casambi
  cannot return to d1 until the Steinel has left it.
- **`restore apply` made both moves and confirmed each one before sending the
  next.** It printed `1/2 d1 -> d0: OK`, `2/2 d2 -> d1: OK`, and `2 move(s)
  applied, each confirmed on the bus`. Each `OK` means
  `dali_restore_confirm_move()` passed: the destination answered QUERY NUMBER
  OF INSTANCES, the source was silent, and the Bank 0 identification number
  read at the destination matched the backup's. This is the first bus run of
  the confirmation and of any device-space `restore apply`. It also met the
  case the confirmation was added for (*`restore apply` does not confirm a move
  before the next one depends on it*, under Investigations).
- The lamps read `status=0x04, level=85` again. The `0x00, 0` that the entry
  below left unexplained was the lamps being off (status bit 2 is lamp arc
  power on), not an effect of the reflash.

Not covered:

- No move failed, so stopping after a failed move has host vectors only.
- No gear move has run under the confirmation. The one gear move on record
  predates it.
- No cycle arose, so the planner's staging hop has not sent a frame.
- `address dN clear` did not run.

No `restore plan` followed the apply. It was not needed: the two confirmations
had already read both identification numbers at their recorded addresses.

### Verified on hardware 2026-09-29, later (2k bus: control-device commissioning, `dev`)

The first bus run of the Part 103 commissioning walk, and the recovery the
earlier 2k entry left open. Driven from the `dali-shell` script against the 2k
node on a `dev` build carrying the encoding fix, committed as `48009a8`; the
exact flashed ref is not recorded.

Bus at start: a0–a4 lamps; the Steinel and the PB coupler both unaddressed.

- **`commission devices` found both devices with INITIALISE `0x7F`.** Pre-scan
  `occupied=0`; the search found random `0xE1F4F7` and programmed it to d0,
  then `0xFE0E00` to d1; `no more unaddressed devices`; TERMINATE. The post-scan
  found 5 addresses and confirmed 2 of 2 assignments. This settles INITIALISE
  on the bus, the first control-device COMPARE, SEARCHADDR, PROGRAM SHORT
  ADDRESS and VERIFY traffic, and the device post-scan. The walk takes its
  quiescence bracket unconditionally and printed no bracket failure.
- **`discover` put each unit back where it was:** d0 with 4 input instances,
  the Steinel, and d1 with 1, the coupler. The Steinel drew the lower random
  address and the walk assigns in search order, so the original layout came
  back by chance.
- **`restore plan` matched all 7 units to the backup taken before the earlier
  session** — `7 matched, 7 already correct, 0 move(s)` — so it read both
  device identification numbers through the new addresses.

Not covered: no device-space move ran, so the raw DTR0 in `address dN set` and
in `restore apply` has host vectors only. Equal random addresses did not arise.
The lamps read `status=0x00, level=0` against `0x04, 85` in the earlier
session. Nothing in this session addressed gear, and the node was reflashed in
between; the change is not attributed here.

### Verified locally on 2026-09-29 (Part 103 encoding fix, uncommitted on `dev`)

The fix for the two encodings the next entry found wrong on 2k. Nothing touched
a bus.

- `address d<N> set d<M>`, `address d<N> clear` and `restore apply` build their
  frames with the new `dali_restore_build_move_sequence()`: device DTR0 raw,
  gear DTR0 `(a << 1) | 1`, `0xFF` unencoded in both. Before, no host suite
  linked the shell, so nothing pinned those frames — which is how both writers
  loaded the gear form into devices unseen.
- `DALI_DEVICE_INITIALISE_UNADDRESSED_PARAM` is `0x7F`. The device-commissioning
  mock used to assert the constant, so it passed whatever the walk sent; it now
  selects devices by the parameter the way a device does (`0xFF` all, `0x7F`
  unaddressed, `0..63` that address), and a new vector puts an addressed device
  at d0 beside an unaddressed one.
- 32/32 host suites build and pass with MSYS2 UCRT64. `test_restore_confirm`
  has 17 vectors (4 new: device, gear, clear, bad arguments);
  `test_device_commissioning` 30 (1 new, 1 renamed).
- Mutation-checked. Restoring `0x00` fails 12 device-commissioning vectors —
  the in-order assignment reads "Expected 2 Was 0", which is the 2k result —
  and the d0 vector sees the addressed device taken. Restoring the gear
  encoding for devices fails the device-move vector (`0xC13005` for d2).

### Verified on hardware 2026-09-29 (2k bus: both Part 103 addressing encodings, `v2.0.0`)

Settles the two open encodings in *A device-side source sides with Beckhoff on
both Part 103 encodings*, under Investigations; that entry stays as written.
Driven from the `dali-shell` script against the 2k node, which the operator
reports runs `v2.0.0`. Nothing in the code changed.

Bus at start: a0–a4 lamps in group 0; d0 the Steinel (4 instances, id
`05259F98068FE190`), d1 the DALI-2 PB coupler (1 instance, id
`CA5A000E000000FF`). `backup save` recorded 7 entries from 5 addresses,
including both device identities.

**Device SET SHORT ADDRESS (DTR0) reads DTR0 raw.** `address d1 set d2` loaded
device DTR0 = 5 and reported d2 silent. `raw 05FE35 len=24 wait` (QUERY NUMBER
OF INSTANCES at d2) timed out; `raw 0BFE35 len=24 wait` (d5) answered 1. The
coupler went to 5, as TI, Tasmota and Beckhoff have it, so `(a << 1) | 1` is
wrong for the device space. On `v2.0.0` and `dev` alike, `address dN set dM`
sends a device to 2M+1, and every device-space move in `restore apply` does the
same.

**The way-back recipe made a collision.** The investigation entry's "back from
d5" frames return a unit to d0, because they were written for the Steinel.
Run against the coupler, `dtrcheck 5 0 0` and `raw2 0BFE14 len=24` put it on d0
beside the Steinel. `raw 01FE35 len=24 wait` then read `ERR malformed`;
`discover` listed neither d0 nor d1 as an input device and noted 2 RX
observations ignored. The recipe should have said "to the address it came
from".

**`address d0 clear` could not reach its contested arm.** It answered "d0 does
not answer; nothing to clear": the presence probe read the two colliding
replies as a timeout, not as undecodable activity, and only the latter opens
the contested path. A collision of these two units is silence to the probe.

**Cleared by hand**: device DTR0 = `0xFF` (`raw C130FF len=24`), then SET SHORT
ADDRESS at d0 sent twice (`raw2 01FE14 len=24`). `0xFF` means "none" under
either encoding. The `commission devices` pre-scan that followed read
`occupied=0`, so both units left d0 and neither holds an address.

**INITIALISE (device) `0x00` does not select unaddressed devices.** With both
units unaddressed and no other control device on the bus, `commission devices`
reported `no more unaddressed devices`, `assigned=0`. Every Part 103 special
opcode this stack sends matches TI's device-side decoder (TERMINATE `00`
through QUERY SHORT ADDRESS `0A`, DTR0 `30`), which leaves INITIALISE's
parameter as the one input that disagrees with the independent sources. Read
as TI and Beckhoff have it, `0x00` selected the device at d0 and d0 was empty.
Not excluded: a fault further into the walk, since RANDOMISE, SEARCHADDR and
COMPARE have never run on a bus. A `0x7F` rerun separates the two.

**Left on the bus:** a0–a4 unchanged. The Steinel and the coupler both hold no
short address, so everything keyed to d0 and d1 is dark until a build with both
encodings fixed commissions them and `restore plan` / `restore apply` returns
each to its recorded address by identification number. That depends on the
backup taken at the start: a `backup save` before the restore would record both
units as absent.

### Verified locally on 2026-09-25 (stack-review fixes, uncommitted on `dev`)

Seven findings from the *Stack review* below, fixed in the working tree on top of
`7f26fef`; what changed is in *Stack review follow-up*, under Investigations.
Nothing is committed and nothing touched a bus.

- 32/32 host suites build and pass with MSYS2 UCRT64. `test_restore_confirm`
  is new: 13 vectors against a mock bus of gear and device units that tracks
  DTRs and auto-increments memory reads. With new and rewritten vectors,
  `test_scheduler` has 87, `test_cli` 87, `test_protocol` 73,
  `test_restore_plan` 37 and `test_transport` 15.
- Three mutations, each caught and reverted:
  - routing events only in `SCHED_IDLE` and `SCHED_WAIT_REPLY`, as before,
    fails `test_event_during_tx_guard_is_routed`,
    `test_24bit_rx_during_settle_is_routed` and
    `test_event_on_the_wire_before_a_queued_query_is_routed`;
  - anchoring the reply window to the TX return instead of the frame end fails
    `test_precise_phy_tx_end_is_preferred_over_delayed_task_clock` and
    `test_window_uses_frame_end_and_guard_uses_tx_return`;
  - arming the 22 Te guard from the frame end, which shortens it by the stop
    bits, fails the latter.
- The native firmware builds on IDF 6.0.1: `dali_esp.bin` is `0x474f0` bytes,
  72 % of the app partition free.
- `dali_test.yaml` compiles on ESPHome 2026.9.0 (IDF 5.5.5). Its generated
  sdkconfig has `CONFIG_GPTIMER_ISR_CACHE_SAFE`,
  `CONFIG_GPTIMER_ISR_HANDLER_IN_IRAM` and `CONFIG_GPIO_CTRL_FUNC_IN_IRAM` set,
  plus `CONFIG_ESP_TIMER_IN_IRAM`, which the TX ISR also relies on. Static RAM
  is 138,248 B (76.5 %). The first compile read 139,000 B; reordering
  `DaliRestoreMove` so its enums lead recovered 752 B. IRAM ends at
  `0x40093464`, below the `0x400A0000` line the `sram1_as_iram` note in
  `current_status.md` depends on.
- No host vector reaches the ESPHome- and FreeRTOS-bound parts: the drain in
  `try_claim_bus()`, the console's `raw` refusal, the sdkconfig options,
  `dali_phy_tx()`'s completion loop, and the ISR's frame-end stamp. The last
  two are what a bus should see first.

### Verified locally on 2026-09-25 (host suites and CI state, `7f26fef`)

31/31 host suites build and pass with the MSYS2 UCRT64 toolchain. CI is green at
`7f26fef` on both `main` and `dev` (Host Tests, ESP-IDF Build, ESPHome Build),
and the `v2.0.0` Release Packaging run passed. No ESPHome or IDF build was run
locally and nothing touched a bus. Done as part of the stack review under
Investigations, which is where the findings are.

### Verified on hardware 2026-09-04 (2k bus: retry and event-rate counters, `b64f81f`)

One `discover` on 2k unquiesced, then `stats`; then `quiescent on all`, a second
`discover`, and a second `stats`. Lamps were off this session (`status=0x00`,
`level=0`, against `0x04`/85 the night before); five devices found on both
walks, identically, a5 still physically disconnected. The unquiesced walk noted
**36** control-device events, against 14-17 on 2026-09-03. The quiesced walk
printed no note.

Only the second interval is measurable: the two `stats` snapshots bracket
`quiescent on all` plus one quiesced walk, and nothing bracketed the first walk.
Across that interval:

| Counter | Delta |
|---|---:|
| TX retries | +132 |
| Reply timeouts | +264 |
| `rx_event_unroutable` | +0 |
| `rx_reply_early` / `late` / `superseded` | +0 |
| `unsolicited_events_routed` | +19 |
| Malformed, bus idle failures, ISR overruns | +0 |

Absolute figures at the first snapshot, used by the investigation entry: 3553
events routed, 242 unroutable, against an uptime of ~2 h 56 m — the 2k bus-status
sensor in Home Assistant last went `OK` at 22:11:29 on 2026-09-03.

What this pass establishes: `TX retries` is retired as a diagnostic for reply
loss, since a fully quiesced walk still produces 132 of them, and the 2k event
rate now has a number attached. What it does not: the unquiesced walk's counter
deltas were never captured, there is no 1k comparison, and the `7d8a4f5`
quiescence bracket is still unexercised — run 2 asserted quiescence by hand.

**Idle `capture`, same session.** 111 s, 128 records with 8 dropped, 40 events
and 23 polls. Device 0 / instance 0 emits `0x008001` every **3.000 s** — 37
intervals, all between 2998 and 3004 ms, `event_information` constant at 1.
Device 0 / instance 1 emits `0x00840C` every 30.01 s, also with a constant
payload. Both are timers rather than value reports, and they confirm the
recorded instance layout: 0 is lux, 1 is occupancy. 40 events over 111 s is
**0.36 events/s**, agreeing with the 0.36/s derived from the lifetime counters
above.

**Walk timing and a lost query, same session.** A `discover` on 2k takes **29
s**; two consecutive walks noted 33 control-device events each. Against the
3.000 s and 30.01 s timers, 29 s allows ~10.6 emitted frames, so the wire
carried at least 3.2x the idle rate. On the first of those two walks a0 was
detected as `input-device(4 instances)` but its enumeration line never printed —
`dali_discovery_query_input_device()` failed for a device the same walk had just
proved present, and the loop has no else branch, so nothing was reported. The
second walk enumerated it. Not covered: how often that happens, and whether it
stops under `quiescent on all`.

**Scan duration scales with present gear, not with empty addresses (1k, ref
unknown).** A 1k `discover` — 16 gear, 48 empty addresses, no note, no DALI-2
control devices — took **45 s**, against 29 s for a 2k walk with 5 gear and 59
empty addresses. Fewer timeouts and more time. Two measurements, two unknowns:

| | Cost |
|---|---:|
| Empty address | **~0.34 s** |
| Present device | **~1.79 s** |

(59a + 5d = 29, 48a + 16d = 45; both walks reproduce to within 0.1 s.) A present
device costs about five empty ones, because `discovery_enrich_device()` runs
groups, device type, version, actual level, a gear-profile sequence, and QUERY
NUMBER OF INSTANCES — the last of which times out on every 1k gear address,
there being no control devices on that bus. The empty-address figure implies
~85 ms per timed-out attempt (four per address) against a protocol-timing
minimum near 55 ms, so roughly a third of a walk is round-trip latency rather
than wire time.

The consequence for anything that counts events per walk: walk length is a
property of bus composition, so those counts are not comparable across buses,
nor across sessions if gear is added or removed. The ref this 1k node runs is
not known — the local build tree for `dali-1k` was last compiled 2026-08-13 and
carries neither the split counters nor the quiescence bracket, but that dates
the last compile on this machine, not the flash.

### Verified on hardware 2026-09-03, 22:20 (2k bus: split RX counters, `b64f81f`)

The experiment the seven-way counter split was built for, run on the one ref
that can still run it. `b64f81f` carries the split counters and *not* the scan's
quiescence bracket, so it is the last build able to observe the event traffic
the bracket removes; from `7d8a4f5` on, an operator-driven walk silences the
thing being measured. Driven from the `dali-shell` script against the 2k node.

Bus at start: a0 (lamp + Steinel HF 360 II, 4 input instances), a1 (lamp +
Casambi CBU-DCS, 1 instance), a2-a4 lamps, all five in group 0. a5 — the LED
driver that contested a4 earlier the same day — was physically disconnected
before this session, so five devices is the expected result, not a shortfall.

Four `discover` runs, three unquiesced and a fourth under `quiescent on all`:

| Run | Devices | early/late note | events | other note |
|---|---:|---|---:|---|
| 1 | 5 | absent | 17 | absent |
| 2 | 5 | absent | 14 | absent |
| 3 | 5 | absent | 16 | absent |
| 4, `quiescent on all` | 5 | absent | none | absent |

Every run enumerated a0-a4 identically — `present, LED, status=0x04, v4,
level=85, groups=[0]`, with 4 and 1 input instances at a0 and a1. No address
drift between runs, no undecodable activity, no contested line.

**The absent notes are the result, not the counts.** `shell_discover_bus()`
prints the early/late line whenever `early_rx > 0 || late_rx > 0`, and the
other-observations line whenever `other_rx > 0`, where `other` sums
`rx_reply_superseded`, `rx_undecodable_ignored` and `rx_ignored_unclassified`.
Neither line appeared on any run. So across three unquiesced walks of 64
addresses each: **early = 0, late = 0, superseded = 0, undecodable = 0,
unclassified = 0**, and the 14-17 reported each time was
`rx_event_unroutable` + `rx_event_no_subscriber` in full. Those counts sit
inside the 11-39 band the old undifferentiated note reported on this bus, and
every one of them is control-device event traffic. Under quiescence the note
disappears entirely — the fourth run reproducing, on a build that can name what
it is silencing, the single quiesced scan of the earlier session that evening.

The conclusion this settles is in the investigation *The 2k "late gear" reading
was event traffic* below.

What this pass does not cover: the quiescence bracket added in `7d8a4f5` — run 4
asserted quiescence by hand, which is a different code path from the bracket and
exercises none of its release-on-exit behavior; the bracket's error and
cancellation unwinds; and any bus but 2k. 1k has no DALI-2 control device
emitting events, so it can reproduce neither arm of this experiment.

### Verified on hardware 2026-09-03 (2k bus: backup/restore, commissioning, contested)

First bus result for the commissioning and backup/restore work accumulated on
`dev` since `v1.1.1`. Driven from the `dali-shell` script against the 2k node, on a `dev` build carrying the reworked backup/restore
(at or near `7e9ee6e`). The exact flashed ref is not recorded — see the
Installation State note in `current_status.md`: nothing in this repository is
evidence of what a device runs.

Bus at start: a0 (lamp + Steinel HF 360 II, 4 input instances), a1 (lamp +
DALI-2 PB coupler, 1 instance), a2, a3 and a5 plain lamps, all in group 0. Plus
one unpowered LED driver holding a4, invisible to every probe. That unit
regaining power mid-session is what produced the collision below.

**Exercised, with a result:**

- `backup save` / `backup status` — four saves across the session, 6 to 8
  entries spanning both address spaces, gear identities and group masks
  recorded. A group edit made between two saves (`0x0001` to `0x0002`) appeared
  in the later one, so the snapshot reads the bus rather than a cache.
- `restore plan` / `restore apply` — a one-move plan computed against a live
  scan, applied, and confirmed by `discover`.
- `address <aN> set <aM>` — four moves. The destination-free pre-check and the
  both-ends read-back (`a4 confirmed, a5 silent`) fired correctly on every one.
  DTR0 encodings observed as 9, 13, 11 for a4, a6, a5, all `2N+1`.
- `address add g1` / `remove g0` — write plus membership read-back.
- `commission unaddressed` — two genuinely unaddressed units, full
  INITIALISE/randomise/COMPARE walk, randoms `0x96B1F4` and `0xEC97DF`,
  post-scan confirmed 2 of 2 with `QUERY SHORT ADDRESS` echoes `0x09` and
  `0x0B`.
- `quiescent on all` / `off all`, `identify`, `meminfo`, `status`, `off`,
  `config-dtr0`. `meminfo a5` returned the same identification the backup had
  recorded independently.

**The contested classification met a real collision.** When the unpowered a4
driver regained power, two pieces of gear answered a4 at once and the scan
reported `a4: contested` with the correct remedy text. This is the first
physical two-unit collision behind `RX_ACTIVITY`, which every commissioning
safety claim rests on and which until now had only host vectors. It is the scan
path (`has_undecodable_activity`) that was exercised; the commissioning
post-scan audit's own contested path still has no bus result, because the
commission run that followed was clean.

**Not exercised, still owed a bus:**

- Equal-random-address handling. The two commissioned units drew distinct
  randoms, so that path never ran. It remains the largest untested slice.
- `commission devices` (control-device commissioning), `backup import`,
  `backup export`, `restore groups`.
- DT6, DT8, memory writes, input-device configuration writes.

Three defects and one design gap came out of this session; each has an
investigation entry below.

### Verified on hardware 2026-08-14 (`v1.1.1`)

`v1.1.1` was flashed to both sites and exercised on the installed buses. This is
the first hardware result for the diagnostic shell and for the level-window work,
and it clears four items recorded as unverified under 2026-08-12:

- The diagnostic shell over TCP: discover, identify, live trace, rolling capture,
  and JSON export, driven from a terminal over the network front end rather than
  a serial cable.
- The per-short-address MIN/MAX and dimming-curve profile: the query, the
  physical-output interpolation for standard and linear curves, and the
  `min_level`, `max_level`, and `dimming_curve` overrides.
- The Home Assistant on-code floor at code 3: 1 % lands on MIN exactly, and
  codes 1-2 clamp onto it.
- `poll_on_event`: the 2k site has been reflashed, so the per-instance default
  has a hardware result rather than a measurement of the old behavior plus a
  compile of the new.

Unchanged by this pass: the DT6 and DT8 command sets, memory writes, and
input-device configuration writes still have host vectors and no real-bus
result. `dali_capability_matrix.md` states which is which per capability.

### Verified locally on 2026-09-02 (ESPHome 2026.8.1 schema, suite re-run)

Working tree at `dev` `e26f442`, clean.

- All 26 host suites build and pass (`mingw32-make --directory build test`).
  No change from the 2026-08-26 pass; this is a re-run, not new coverage.
- `dali_test.yaml` passes `esphome config` on **ESPHome 2026.8.1**, one minor
  release above the 2026.7.4 recorded on 2026-08-26. Because that config is
  `type: local`, this validates the Python schema in
  `esphome/components/dali/__init__.py` against the working-tree component.
- Scope, stated precisely: `esphome config` exercises the Python schema only. It
  does not compile the ESPHome C++ layer or the vendored C stack, so 2026.8.1
  has no compile result here and the `manifest.json` floor of `>=2026.6.0`
  remains advisory. `esphome compile` under 2026.8.1 is the missing half.
- Not a hardware pass. No flash, no bus.

### Verified locally on 2026-08-25 (commissioning P0 slice)

- The PHY now exports task-context RX observations for decoded frames, malformed
  waveforms, and ring overflow, including wrapping first/last-edge timestamps and
  an edge count. The scheduler anchors the reply window to the ISR-captured TX bus
  release and attributes observations through 27 ms after that point, including
  replies decoded while the owner task still says `WAIT_SETTLE`. The open edge
  was 5.5 ms for every observation in this slice; it was later split per
  observation kind — see "1k bus: gear that replies just before the attribution
  window opens" for the two edges now in force.
- Commissioning COMPARE now has three outcomes instead of treating every missing
  byte as NO. Silence is NO; a decoded `0xFF` or qualified undecodable backward
  activity is YES; short/ambiguous malformed activity and overflow abort with an
  error. A decoded backward byte other than `0xFF` is malformed. Only COMPARE maps
  `DALI_ERR_RX_ACTIVITY` to YES; VERIFY and single queries propagate it.
- The short-address scan no longer aborts on `DALI_ERR_RX_ACTIVITY`. Propagating
  it out of a single query is right; propagating it out of the 0-63 walk meant one
  contested address failed the whole scan, which took the ESPHome boot scan (0
  devices, no group-membership rebuild) and `commission`'s own mandatory pre-scan
  down with it. Such an address is now recorded as `has_undecodable_activity`,
  counted in the new `undecodable_count`, and left `present = false`: not listed
  as a device, not offered to commissioning as free, and not fatal to the walk.
  Marking it absent instead would have been worse than aborting — the free-address
  mask would have handed a contested address to the next assignment. Real bus
  errors still abort. Host-tested only; the underlying classification still needs
  a physical collision capture.
- Every admitted commissioning opening now unwinds through one cleanup path. It
  attempts TERMINATE even if cancellation or a lost TCP peer prevents the normal
  waiter from knowing how far the opening sequence progressed. The device shell's
  dedicated cleanup transport bypasses front-end cancellation but preserves
  scheduler/bus failure; transports without that optional channel still record a
  failed attempt. The result keeps the primary operation error when both fail and
  records whether TERMINATE was transmitted or initialisation remains unknown.
- The reply window now opens at 5.5 ms rather than 7 ms. 7 ms is the nominal
  forward-to-backward settling time; attributing from the nominal timed out any
  compliant gear answering at the fast end of the range, which is a fault the
  pre-timestamp code did not have because it accepted any decoded backward frame
  in `WAIT_REPLY` regardless of arrival. A regression test pins a decoded reply at
  6 ms — inside the range, below the nominal — as accepted. The citation is still
  owed; see the P0 item.
- `dali_commissioning.c` no longer depends on FreeRTOS. The post-RANDOMISE settle
  comes from a new optional `DaliTransport::delay_ms`, and commissioning refuses a
  transport that supplies none before it transmits anything — a skipped settle
  otherwise presents as an empty bus rather than as an error. The module's header
  claim of no task dependency is true again, and the 100 ms settle now has a host
  vector asserting it happens exactly once with RANDOMISE as the last frame sent.
  The ESPHome scan transport deliberately supplies no wait: it never commissions,
  and the explicit rejection is preferable to a path that silently works.
- `dali_dispatch` no longer asserts levels it cannot know. RECALL MAX (both the
  action and the legacy-observe path) and TOGGLE's on branch report on-with-level-
  unknown instead of claiming 254, which was wrong for any gear with a reduced MAX
  LEVEL; STEP DOWN AND OFF reports unknown and leaves the toggle alone instead of
  claiming off, which only held if the gear was already at its minimum. OFF still
  reports level 0, which is exact on any gear. Operator-visible consequence: a
  wall switch driving RECALL MAX or STEP DOWN AND OFF through a coupler now
  updates its Home Assistant entity when the deferred query lands, roughly 600 ms
  later, instead of instantly at a value that could be wrong. RECALL MIN and the
  dim/step actions have always behaved this way, so this makes the set
  consistent rather than introducing a new lag. If the delay proves annoying in
  use, the fix is a "known on, level unknown" state in `DaliDispatchResult`
  rather than a return to asserting 254.
- `notify_lights()` propagates a broadcast result to every light entity. It
  previously required the entity's target type to equal the result's, so a
  broadcast matched only broadcast entities and ordinary short-address lights
  never saw it.
- `DaliError` reaches an operator by name on both surfaces. `dali_error.c` holds
  the single name table — `dali_error_name()` returns NULL for a code this build
  does not know, `dali_error_text()` renders that case as `error <n>` into a
  caller buffer — so no defined code prints as a bare number and an undefined one
  still carries its value. `DALI_ERR_RX_ACTIVITY`, which a commissioning run now
  produces routinely, reads as `rx activity` instead of `ERR 12` in the native
  shell and `err` in a Home Assistant text state. A host vector fails if a new
  enumerator is added without a name. Deliberately unchanged: `no reply` stays the
  ESPHome wording for a timeout, the shell keeps its `ERR` prefix ahead of the
  name so line shapes and greps survive, and the inventory JSON `query_error`
  field stays numeric. ESP_LOG lines still print numbers.
- The reply-error path now spends the retry budget on the codes that carry no
  meaning. `MALFORMED` (one unreadable waveform) and `OVERFLOW` (an event dropped
  because the RX ring filled, a local resource fault rather than a fact about the
  bus) decrement `retries_left` and re-arm the TX gap through the same
  `sched_retry_active_step()` the timeout branch uses; only commands whose
  response is retry-safe ever hold a budget, so this is exactly as safe as the
  timeout retry already was. `DALI_ERR_RX_ACTIVITY` deliberately does not retry:
  COMPARE reads it as YES, and a second attempt meeting silence would invert a
  correct YES into a NO. Previously a single blip anywhere in the reply window
  ended the step, and with it the sequence that owned it — for commissioning, the
  whole run. Host-tested for both retry codes, budget exhaustion, and the
  RX_ACTIVITY exclusion.
- Precedence between a decoded reply and later in-window noise is settled as it
  stood, and now says so in the source. Three mechanisms agree that noise wins
  regardless of arrival order — the guarded decoded-frame latch, the unconditional
  `s_reply_received = false` in `sched_latch_reply_error()`, and `SCHED_WAIT_REPLY`
  testing the error first — and the priority ladder applies the same fail-closed
  rule to error-versus-error. The reasoning is that an address answering cleanly
  while something else adds frame-like activity is genuinely ambiguous, most
  obviously two devices sharing a short address, and a confident single value
  would hide that. The known cost is recorded with it: for an ordinary query a
  spike at 19 ms discards a byte decoded at 8 ms. The retry split above softens
  it — that case now re-asks rather than failing outright.
- Part 103 quiescent mode is implemented end to end. `START`/`STOP QUIESCENT MODE`
  (`0x1D`/`0x1E`, instance byte `0xFE`, send-twice, no reply) are in the command
  table; `dali_input_build_quiescent_mode[_broadcast]()` build the frames; and
  `quiescent on|off <addr|all>` is a verb on both the native shell and the ESPHome
  console. The send-twice pair goes to the scheduler as one transaction rather
  than two enqueues, so nothing can land between the halves.
  `dali_build_device_broadcast_command()` closes the gap that made `all`
  impossible: address byte `0xFF` is not a short address, so it needed its own
  builder rather than a sentinel through `dali_build_device_command()`, which
  still rejects anything at or above 64. Both surfaces warn on `on`, because a
  quiesced device reports no events and nothing here tracks or releases the
  state — a forgotten `quiescent on all` presents as dead sensors. Host-tested
  for frame layout, the send-twice table flag, broadcast-versus-addressed
  distinctness across all 64 addresses, and argument rejection; no bus has run it.
  Whether the standard also ends the state on its own timer is not established
  here, so `off` is documented as the only reliable release.
- Gear commissioning brackets itself with broadcast quiescence. A send-twice
  START QUIESCENT MODE goes out before INITIALISE and a STOP follows TERMINATE on
  every exit path, so a conforming control device cannot put an event frame into
  a COMPARE reply window, where frame-like activity reads as YES and invents gear
  that is not there. Both live outside the opening `DaliSequence`, as its own
  transactions: `DaliSequenceStep` carries a frame and no duration, and the start
  sequence's atomicity exists to hold dependent pairs together rather than to
  carry unrelated steps.
  Decisions worth keeping: a failed START does not abort the run, because
  quiescence is hardening rather than a precondition and refusing to commission
  over it would trade a working operation for a risk the operator may not have;
  the release goes through the cleanup transport for the same reason TERMINATE
  does, so a cancelled run or a dropped TCP peer cannot be what leaves an
  installation's sensors silent; and `quiescence_started` is set from the
  transmit alone, separately from the settle that follows, because a settle
  failure after a successful transmit still leaves the bus quiesced and still has
  to be unwound.
  The settle before INITIALISE is `DALI_COMMISSIONING_QUIESCENT_SETTLE_MS`, 39 ms,
  and is deliberately not presented as a standards figure: it is two 24-bit frame
  times, long enough for an event frame already on the wire when START arrived to
  finish. If the standard specifies an entry time it is not read here, so the
  constant is bounded below by an argument that is checkable without it.
  `quiesce_control_devices` is off in a zero-initialized `DaliCommissioningOptions`,
  so an out-of-tree caller keeps its previous behaviour; the shell sets it and
  reports the two states that matter — a START that never went out, and a release
  that failed, which leaves control devices silent and names `quiescent off all`
  as the fix. Host-tested for ordering against INITIALISE and TERMINATE, the
  settle accounting, release on failure and on cancellation, both failure modes,
  and rejection before any traffic when the transport cannot wait. No bus has run
  it, and it cannot reach a device that never receives the broadcast.
- Spelling is now consistent, and the rule is which *thing* is being named
  rather than which dialect. The trigger was a real inconsistency: `special
  initialise` and `special randomize` sat on adjacent lines of the same CLI
  table.
  **DALI command names use the standard's `-ise` spelling.** IEC 62386 spells
  them INITIALISE and RANDOMISE, so matching the standard beats matching the
  surrounding prose — a name that differs from the spec is a name you cannot
  grep the spec for. This covers the command-table strings, both CLI verbs, the
  identifiers that denote a command or the protocol state one opens
  (`DALI_CMD_INITIALISE`, `DALI_CMD_RANDOMISE`, `dali_cmd_initialise()`,
  `dali_cmd_randomise()`, `DALI_INITIALISE_UNADDRESSED_PARAM`,
  `DALI_COMMISSIONING_RANDOMISE_SETTLE_MS`,
  `DALI_COMMISSIONING_START_STEP_INITIALISE`/`_RANDOMISE`,
  `DALI_COMMISSIONING_EVENT_INITIALISED`/`_RANDOMISED`,
  `DaliCommissioningResult::initialisation_state_unknown`), and every prose
  reference to the commands or to the fifteen-minute initialisation state.
  **Everything else is American.** `tokenize`, `recognize`, `quantize`,
  `normalize`, `serialize`, and ordinary software initialization —
  `Initialize the ring buffer`, `zero-initialized struct`, `s_initialized`,
  `main.c`'s "Initialization complete" — all take the `z`.
  Net effect on the operator surface: `special initialise` is unchanged from
  where it started, and `special randomize` became `special randomise`. The word
  migration itself was driven by an explicit list rather than a suffix regex, so
  `otherwise`, `raise`, `noise`, `precise`, `size`, and `advertise` were never
  candidates.
- Documentation cross-references audited. `dali_command_reference.md` was cited
  five times and `esphome_verb_readme.md` once; neither has existed since the
  2026-08-11 documentation split. Both are gone from the Source Layout table,
  which now also lists `test/`, `tools/`, `dali_commands.md`, `dali_protocol.md`,
  and `commissioning_readme.md`. The Documentation Policy and the
  hyphenated-filenames item point at the files that exist. One stale path fixed
  in prose: `dali_cli.c` has lived in `components/dali/` since the console
  adopted it, not `main/`. Every remaining `.md` file reference in the tree now
  resolves; `README.md` and `AGENTS.md` were already correct.
- The four GitHub workflows were reviewed and need no change. Verified rather
  than assumed: `actions/checkout@v7`, `actions/setup-python@v7`, and
  `actions/cache@v6` are all current majors; ESP-IDF `v6.0.1` is a real tag, and
  the pin is deliberate because it matches the tracked sdkconfig header, though
  `v6.0.2` now exists in that line; ESPHome 2026.8.1 requires Python
  `>=3.12,<3.15`, so the workflows' 3.12 is valid; the six dummy secrets CI
  writes cover the five `dali-starter.yaml` actually uses; and `test/build/` is
  gitignored, so no workstation CMake cache can leak into a run. No workflow
  hardcodes a suite or module count that `dali_error.c` would have invalidated.
- All 26 host suites pass. Focused totals are PHY 28, scheduler 78, transport 14,
  discovery 56, commissioning 32, and dispatch 31. Native ESP-IDF 6.0.1 and ESPHome 2026.7.4
  builds pass. These are host and compile results only: no flash, captured
  collision waveform, or commissioning run was used in this pass.
- Multi-device commissioning therefore remains restricted to the documented
  single-unaddressed-device envelope until HIL proves overlapping replies. Part
  103 quiescence, equal-random-address recovery, external-master arbitration, and
  the 100 ms post-RANDOMISE value still need standards/hardware validation.

### Verified locally on 2026-08-26 (cross-part TERMINATE, device-space contested)

Gaps 1, 2, and 5 of the mixed-device list. Gaps 3, 4, and 6 are untouched.

- **A Part 103 special-command path exists.** `DALI_CMD_FRAME_24BIT_SPECIAL` is a
  new frame kind — a 24-bit frame whose first byte is the fixed `0xC1`
  special-command address rather than a device address, which is what
  distinguishes it from the existing `DALI_CMD_FRAME_24BIT_DEV`.
  `DALI_CMD_DEVICE_TERMINATE` (opcode `0x00`) is the first and so far only
  command in it, built by `dali_build_device_special()`. The two TERMINATEs are
  deliberately not reachable through each other's builder; a vector pins that.
- **Gear commissioning brackets itself with it.** Three sends: before
  `INITIALISE`, immediately after the opening sequence, and in the cleanup
  unwind. Only the second one addresses the actual fault — a control device
  enters its own addressing state *because of* the Part 102 `INITIALISE`, so a
  send before it closes nothing relevant. The other two are hygiene and
  symmetry with the quiescence bracket.
- **The one judgment call, recorded rather than hidden.** That second send is a
  `0xC1`-prefixed frame transmitted while control gear sits in an initialise
  window, which is the cross-part interference direction `dali_protocol.md`
  warns about. Gear that mis-frames the 24-bit special as 16-bit reads `ENABLE
  DEVICE TYPE 0`, which qualifies only the next frame; the frames that follow
  are specials and are not device-type-qualified, so the stray enable expires
  without effect. Bounded argued risk against a phantom device that gets a short
  address programmed into nothing. If that trade is judged wrong, deleting the
  second send is a one-line change.
- **Opt-in and non-fatal**, matching quiescence exactly.
  `DaliCommissioningOptions.terminate_control_devices` is off in a
  zero-initialized struct, so an out-of-tree caller keeps the frames it already
  sent; the shell sets it. A failure records `cross_part_error` and the run
  continues — hardening is not a precondition. The shell prints a line only on
  failure, because nothing acknowledges a Part 103 TERMINATE and a success line
  would claim more than the bus said.
- **Quiescence does not cover this and the docs no longer imply it might.**
  Quiescent mode stops a control device transmitting on its own initiative. It
  does not stop the device entering addressing state on an `INITIALISE` it
  observed, nor answering a `COMPARE` it was addressed with.
- **The device address space stops being invisible.** The Part 103 instance
  probe in `dali_discovery_scan()` treated everything that was not `DALI_OK` as
  "no device", `DALI_ERR_RX_ACTIVITY` included — so two control devices sharing
  a device short address were dropped entirely rather than merely unreadable.
  Now recorded as `has_undecodable_device_activity` and counted in
  `undecodable_device_count`, reported by both `discover` surfaces as `dN:
  contested`.
- **Kept out of the gear mask on purpose.** The two address spaces are
  independent, so the device-space flag is separate from
  `has_undecodable_activity` and reserves nothing:
  `dali_commissioning_used_mask_from_inventory()` is unchanged and still
  gear-only. Reserving a gear address because a control device collided at the
  same number would be a different bug from the one this fixes. A vector asserts
  both flags and both counters independently.

Four new commissioning vectors and one new discovery vector; `test_commissioning`
goes 43 → 47, `test_discovery` 56 → 57, all 26 suites pass. Mutation-checked:
removing the post-`INITIALISE` TERMINATE fails two of the four. `dali_shell.c`
and all four ESPHome translation units compile clean against their real flag
sets. No bus has run any of it.

### Verified locally on 2026-08-26 (equal-random-address detection)

Step 2 and step 3 of the equal-random-address plan, which collapsed into one
change once the recovery turned out not to need a nested INITIALISE window.

- `VERIFY SHORT ADDRESS` now has three outcomes.
  `dali_commissioning_verify_from_sequence()` and
  `dali_commissioning_verify_short_address()` return
  `DaliCommissioningVerifyOutcome` — CONFIRMED, SILENT, MULTIPLE — instead of a
  bool. Qualified reply-window activity on the VERIFY step alone becomes
  MULTIPLE with `DALI_OK`; on the PROGRAM step it stays an error, because a
  collided write says nothing about how many devices exist. This is the one
  place COMPARE's activity rule is extended rather than copied: COMPARE folds
  activity into YES because for COMPARE the third state *is* YES.
- Why the inference holds: VERIFY is answered only by selected devices, and the
  PROGRAM in the same atomic sequence does not change the selected set. One
  responder decodes, two overlap and do not. It is the only point in the walk
  where co-selection is provable — COMPARE is a wired-OR and cannot distinguish
  one device from two.
- It is safe in both directions, which is what justifies acting on a heuristic.
  A false positive (one device with a marginal backward waveform) costs an extra
  search round and a different short address than expected, no damage. A false
  negative (twins whose replies happen to decode) leaves a duplicate for the
  post-scan to catch. The two layers compose; neither has to be perfect. It does
  inherit the quiescence caveat: a control device that never received the
  broadcast can still put frame-like activity into that window.
- Recovery, without a nested INITIALISE. On MULTIPLE the walk sends PROGRAM
  SHORT ADDRESS `0xFF` — taking the address back from both, since selection is
  by random address — then WITHDRAW, then continues. The short address is
  deliberately left unconsumed, so the next device found takes the address the
  pair gave back. The twins end unaddressed rather than sharing an address,
  which is where they started and what a later run handles: re-running
  re-randomises them, and colliding twice is 2^-24.
- One collision costs one address's worth of progress, not the run. Same
  reasoning the short-address scan already applies to one contested address
  among sixty-four.
- The WITHDRAW is not optional and its failure is not survivable. Without it the
  next `find_next_random_address()` converges on the same random address and the
  walk never terminates, so a transmit failure aborts the run. A withdraw that
  transmits but does not take is caught separately: the walk remembers the last
  duplicated random address and stops if it comes back, because nothing about
  retrying will change it.
- `DaliCommissioningResult` gains `duplicate_count`,
  `duplicate_random_addresses[4]`, and `duplicate_recovery_failed`;
  `DaliCommissioningEventKind` gains
  `DALI_COMMISSIONING_EVENT_DUPLICATE_RANDOM_ADDRESS`. The shell prints each
  collision as it happens and summarises at the end, on the failure path too —
  a de-addressed pair is unaddressed gear waiting for another run, not gear that
  vanished.
- Transmission, not confirmation. Two devices answering QUERY SHORT ADDRESS with
  the same `0xFF` collide exactly as they did before, so there is no clean
  readback for the de-address. Reported the way TERMINATE and quiescence are.

Three new host vectors and three updated ones; `test_commissioning` goes from 40
to 43 and all 26 suites pass. The mock gained a de-address path, a VERIFY that
answers for however many devices hold the address, and a WITHDRAW that can be
made a no-op to exercise the loop guard. Checked against a mutation: removing the
de-address fails two of the three new tests rather than passing quietly.
`dali_shell.c` compiles clean against the ESP-IDF flag set. No bus has run any
of it, and none is expected to — at ~1.2e-5 per run this is vector territory.

### Verified locally on 2026-08-26 (commissioning post-scan verification)

Prompted by a documentation-currency pass that turned into an audit of what the
commissioning walk can and cannot detect. The audit's findings are the P0 item
"Equal random address and mixed-device commissioning" below; this entry is the
one piece of it that needed no protocol work and shipped immediately.

`commission`'s post-scan printed a device count and nothing else. That is the
exact shape that hides an equal-random-address collision: two gear that RANDOMISE
to the same 24-bit value are selected together, programmed together, and
withdrawn together, so the walk reports one assignment, one short address ends up
with two gear on it, and every step returns `DALI_OK`. The post-scan already saw
it — QUERY STATUS to that address draws two overlapping replies and lands as
`has_undecodable_activity` — the result was simply never read.

- `cmd_commission` now snapshots the pre-scan as two 64-bit masks (gear present,
  answered undecodably) before the walk touches the bus, and diffs the post-scan
  against them. Masks rather than a second inventory because the shell keeps one
  4868-byte scratch buffer that the post-scan overwrites, and a second copy on
  the shell task's stack is the crash this project already fixed once.
- Every assignment is now classified: confirmed, contested, or silent. The run
  prints `post-scan confirmed N of M assignment(s)`, names each address that
  failed, and explains the contested case as the equal-random-address collision
  it almost certainly is — both gear hold the address, neither can be reached
  alone, and separating them is a physical job.
- Diffing against the pre-scan is what makes the report honest. A contested
  address that was already there is held out of the free pool and never
  assigned, so it must not be reported as damage this run did. Addresses that
  became contested without being assigned are named separately, because a run
  cannot program an address it never allocated: that is a bus that changed
  underneath the walk.
- Detection only. Recovery still needs the walk to notice co-selection at VERIFY
  and re-open a per-address INITIALISE window on the pair; see the P0 item.
- The failed-run path still returns before any post-scan. That is where a
  collision is most likely — an `RX_ACTIVITY` abort on VERIFY is the twin case —
  but the bus state after a failed TERMINATE is not one to scan without thinking
  about it first. Left as-is deliberately, recorded in the P0 item.

`dali_shell.c` compiles clean against the ESP-IDF flag set (`-Wall -Werror
-Wextra`). It is not in the host suite, so there is no vector for this and no bus
has run it: an equal-random-address collision is roughly a 1-in-10^5 event on a
20-device bus, which is precisely why it needs a mocked vector rather than a
hardware session.

### Verified locally on 2026-08-25 (reconfiguration surface)

Prompted by a documentation gap: group membership had no obvious verb, and
`commission` only ever addresses gear that has none, so nothing described how to
change a bus that already works. Writing that section surfaced three defects,
each an inconsistency between the two command surfaces rather than a protocol
fault.

- `set-short-address-dtr0` is now gated as a commissioning command.
  `allow_commissioning` covered `commission` and the nine `special` primitives
  and nothing else, so `special program-short` was refused from the Home
  Assistant text entity while `config-dtr0 b set-short-address-dtr0 255` — which
  de-addresses an entire installation — was accepted there with
  `allow_commissioning: false`. The gate refused the harder spelling of
  re-addressing and permitted the easier one. `dali_cli_config_is_commissioning()`
  now names it; the shell requires `DALI_SHELL_ALLOW_COMMISSION` and the console
  refuses it outright, matching the specials. Both spellings are covered: with
  DTR0 already holding `0xFF`, plain `config <t> set-short-address-dtr0` does the
  same thing as the DTR0 form.
- Broadcast group edits are refused in one place. The console rejected
  `config b add-group <g>`; the shell accepted it after a generic multi-target
  warning — a front end gating a verb, which is what the architecture rule in
  `AGENTS.md` exists to prevent. `dali_cli_config_rejects_broadcast()` and
  `DALI_CLI_MSG_NO_BROADCAST_GROUP` now hold the rule and its wording, and both
  surfaces report it identically. `raw2` remains the deliberate way to send the
  frame.
- A shell session now tells the component what it changed.
  `dali_shell_tcp.cpp` bound `inventory_changed` to `nullptr`, so a shell
  `discover` or `commission` never rebuilt the group-membership table, and a
  `config` verb reached no hook at all — a group edit typed into the shell was
  correct on the bus while a group light went on polling the member it had
  before. `DaliShellHooks` gained `config_applied`, the ESPHome binding
  implements both hooks, and `DaliComponent::on_config_applied()` is now the one
  place deciding what a config command invalidates, called by the console path
  too. `DaliComponent::apply_inventory_snapshot()` holds the group rebuild that
  was private to `dali_scan.cpp`, so the button scan and a shell walk publish
  through the same code. `commission` publishes its post-scan inventory rather
  than only the pre-scan one.
- Cache writes Core 0 owns are deferred rather than made from the session task:
  `external_profile_forget_mask_` is set by whichever task ran the edit and
  drained by `loop()` ahead of `pump_refresh()`, the same shape
  `external_refresh_request_` already had.
- A short address that moved is reported, not guessed. The new address is not
  knowable from the command — the DTR0 form carries it out of band and the plain
  form consumes whatever DTR0 held — so caches keyed by the old address are
  dropped and a warning says a scan is needed. Inventing a poll target would be
  worse than admitting the gap.
- Two host vectors added in `test/test_cli.c` assert both predicates by name and
  by set size, so a later config name cannot join or leave either set silently.
  All 26 host suites pass. `dali_shell.c`, `dali_cli.c`, and `main/dali_diag.c`
  compile clean against the ESP-IDF 6.0.1 flag set; `dali_component.cpp`,
  `dali_scan.cpp`, and `dali_shell_tcp.cpp` compile clean against the ESPHome
  flag set.
- Host- and compile-verified only. No bus has run any of it: the group-edit
  round trip, the console refusals, and the post-commission inventory publish all
  need a hardware pass. `Configuration commands (19 names)` still reads `partial`
  on the real-bus column and `DTR0-consuming configuration` still reads `no`.

### Verified on hardware 2026-08-25 (group representative discovery)

A group light needs one member's short address to poll, because QUERY ACTUAL
LEVEL addressed to a group collides the moment the group has two members. That
representative had to be written into the YAML as `query_address` — a fact about
the bus kept in a file the ESP32 never sees, which goes stale silently the day
the fixture is replaced. The bus can answer the question itself.

- `DaliComponent` gained a cold-start group seed sweep. When no membership
  snapshot is restored from flash, it walks short addresses running
  `dali_discovery_build_groups_sequence()` — QUERY GROUPS 0-7 / 8-15 — and seeds
  `s_group_map` with what answers, stopping as soon as every group-type light
  entity has a representative. Armed in `setup()` under exactly the condition
  that used to select the YAML seed, so a commissioned installation never pays
  for it.
- It seeds rather than publishing a snapshot. The result is explicitly
  unverified, so a scan supersedes it exactly as it supersedes a hand-written
  seed and `dali_group_map_scan_covers_known_members()` keeps its meaning.
  Seeding only addresses that actually answered is also safer than the YAML
  form, which could name an address that does not exist and would then block
  every future scan snapshot.
- Nothing about it blocks. `pump_group_seed_sweep()` is a state machine advanced
  by whichever loop pass observes the previous answer, shaped like
  `pump_refresh()` and sharing `s_refresh_query_in_flight_` with it so there is
  one component-issued query on the bus at a time. It yields to `scan_running_`,
  which is the same gate a shell workflow claims, and re-derives what it still
  wants after each completion so a scan or a console `add-group` landing
  mid-sweep disarms it within one address.
- Nothing is persisted from it: only a scan or an explicit edit writes flash.
  A cold node therefore re-derives on each boot until its first real scan, which
  is the same lifecycle the YAML seed had.
- `query_address` stays, as an override rather than a required seed. A
  `broadcast` entity still needs it — "everyone" has no member to derive — and
  pinning a particular member (a plain lamp rather than one sharing an input
  device) is a judgement no sweep can make. `dali_test.yaml` keeps it so the
  override stays under test; the README example and site configs no
  longer need it.
- `export config` no longer drafts a `query_address` into the group entities it
  proposes. It names one member in a comment instead, so the export cannot
  reintroduce the hardcode it was just used to remove.
- **Run on the 1k bus with every `query_address` removed from the YAML, and it
  did the job.** With no seed and no snapshot in flash it seeded groups 0, 2
  and 6 from the bus; the refresh then polled them via a5, a4 and a2, which are
  the lowest member of each group and so exactly what `dali_group_map_pick()`
  should return. It reported `group mask 0x00B8` — groups 3, 4, 5, 7 — as
  unseedable, which two `discover` runs appeared to confirm: a1 did not answer
  at all, and a0, a13, a15 answered QUERY STATUS but returned no group data.
  A third run then read all sixteen devices including `a13 groups=[3]` and
  `a15 groups=[7]`, so the correct reading is that this gear is intermittent
  and the sweep caught it on a bad run — not that those groups are empty. See
  Installation State.
- That is an installation finding, not a firmware one, and it is still the case
  for the feature: those four groups had `query_address` pointing at gear that
  answers unreliably, so their state readback was unreliable too, and nothing
  said so. The hardcode was not providing a dependable reading, only hiding
  that the reading was in doubt. How much of seven days of Home Assistant
  history for those entities is bus-confirmed and how much is optimistic
  command state cannot be separated after the fact.
- One real defect, in observability rather than behaviour: the per-address
  `ESP_LOGD` lines and the arming `ESP_LOGI` are emitted within the first
  fractions of a second of `loop()`, before a network log viewer attaches, so
  on a device watched over the API the entire walk is invisible and only the
  closing line survives. That was enough to make a working sweep look like a
  total failure for two rounds of diagnosis. The close now always prints
  `walked N, M answered, K silent` plus the last failing address, error and
  step, so the summary alone distinguishes an empty bus from a broken query
  path. Per-address detail still needs a serial capture.
- The cost model is still unmeasured. The visible window did not contain the
  start of the walk, so no timing can be read off it; the worst case — a
  configured group with no gear, forcing the full 0-63 walk with a reply
  timeout per step — has not been timed. On this bus the walk does run to 63,
  because four groups went unseeded, and boot was not visibly delayed.
- Open design question the hardware raised: a single pass asks each address
  once, and the query sequence's own retries were not enough to catch
  intermittent gear. Re-asking non-answering addresses while groups are still
  wanted would fix it at the cost of boot traffic. Not implemented — it needs
  a count of how often a pass actually misses, which one boot cannot give.

### Verified locally on 2026-08-12 (console verb parity)

- The ESPHome console now implements every native CLI verb whose answer fits one
  Home Assistant text state and whose execution fits one enqueue and one
  completion. Added: the Part 102 fade/step instructions (`up`, `down`,
  `step-up`, `step-down`, `step-off`, `on-step`, `cont-up`, `cont-down`,
  `dapc-seq`, `last`), `scene`, `mask`, `status`, `dtr`, `special`, `dt6`,
  `memread`, `vendor`, and the DTR0-selected form of `iquery`. What stays
  native-only is listed with its reason in `dali_capability_matrix.md`.
- All 24 DT6 names are reachable from the console under the native CLI's
  spellings, through `dali_dt6_build_command_sequence()`, so a DTR0 load, ENABLE
  DEVICE TYPE 6, and the command cannot be separated by other locally scheduled
  traffic.
- `dt6 select-curve` drops the address's cached level profile and starts a
  refresh, matching what `config_changes_level_profile()` already did for
  SET MIN/MAX LEVEL and RESET. The curve is what every brightness the light
  layer sends is computed from, so leaving it cached would misreport and
  miscommand in both directions.
- Reply decoding is now shared. `dali_cli_format_response()` and
  `dali_cli_format_status()` produce the one-line form the console publishes,
  and `dali_cli_print_response()` is that line plus the newline, plus the
  per-field block for a status byte. A yes/no query therefore answers `yes` on
  both surfaces rather than `255` on one. This is an operator-visible change to
  the `command_result` string; see the release-notes item below.
- `special` refuses the nine commissioning primitives marked by
  `dali_cli_special_is_commissioning()` — INITIALISE, RANDOMISE, the three
  SEARCH ADDRESS registers, PROGRAM SHORT ADDRESS, WITHDRAW, and both WRITE
  MEMORY LOCATION forms — because this integration exposes discovery, not a
  guarded commissioning workflow. TERMINATE stays available as the remedy for a
  window another tool opened. Host vectors assert the set in both directions.
- A console verb that moves the level now arms the deferred level query the
  Part 103 dispatch path already used after a dim or scene, instead of leaving
  Home Assistant to catch up on the next periodic poll. It covers `level`, `off`,
  `up`, `down`, the four step verbs, `cont-up`/`cont-down`, `last`, `max`, `min`,
  and `scene`; `mask` and `dapc-seq` are excluded because neither changes the
  level. The 600 ms arming window is unchanged, so a burst of step commands still
  costs one refresh rather than one query each. Verified by compile only — the
  wiring is in `dali_component.cpp` and has no host vectors, like the rest of the
  console's dispatch.
- 65 host vectors now cover `dali_cli`; all 26 suites pass. `dali-diag` and
  `dali-1k` compile clean with no new warnings. None of this has been run on a
  bus.

### Verified on hardware 2026-08-12

- Arc power level and light output are no longer treated as the same quantity.
  `components/dali/dali_dim_curve.c` implements the IEC 62386-102 logarithmic
  curve, `output(X) = 10 ^ ((X - 1) / (253 / 3) - 3)`, and the ESPHome light
  entity converts through it in both directions. Level 85 is 1 % of maximum
  light, not the 33 % a linear reading of 85/254 reported, and a requested 1 %
  now sends level 85 rather than level 3 — which was 0.1 %, dark enough to look
  like a failed command.
- Confirmed on the 1k site: a lamp already sitting at 1 % light output read 1 %
  in Home Assistant after the flash, where it had read 33 % before. This is the
  first hardware verification of any work past `v1.0.1`.
- The conversion has to round-trip exactly or the light entity mistakes the echo
  of its own bus reading for an operator command and transmits it.
  `test_dim_curve` asserts level → output → level for all 254 levels, plus the
  standard's anchor points computed independently in double precision.
- The on/off threshold moved from `brightness >= 1/254` to `brightness > 0`.
  The dimmest legal level emits 0.1 %, below the old linear floor, so a level-1
  observation would otherwise have echoed back to the bus as OFF.
- Input sensors take a per-instance `poll_on_event` option, default `true`.
  An event is not evidence of a change: the Steinel reports instance 0 every
  3.0 s and instance 1 every 1.0 s with an unchanged value, so following every
  event replaced the configured 30 s lux interval with the device's report rate.
  Measured cost on the live bus: every lux poll delayed the next occupancy event
  by about 95 ms, and roughly one poll in ten returned no reading at all.
  Occupancy keeps `true` for latency; lux, temperature and humidity are `false`.
- 26 host test executables pass. The ESPHome protocol wrapper set matches the 22
  reusable C source files.
- The 2k site configuration compiles against the working tree as a local ESPHome
  2026.7.4 external component; the image is 938591 bytes.

Not verified as of that date, and worth stating plainly (the first three are
cleared by the 2026-08-14 entry above):

- The 2k site has not been reflashed, so `poll_on_event` has no hardware result.
  Everything above about the poll rates is measurement of the old behavior plus
  a compile of the new.
- ESPHome now acquires and caches a per-short-address MIN/MAX/curve profile for
  refreshes, uses physical-output interpolation for standard and linear curves,
  and accepts `min_level`, `max_level`, and `dimming_curve` overrides. The
  profile query and HA mapping are host-tested and compile in a local ESPHome
  fixture, but have no hardware result yet.
- The Home Assistant on-code floor moved from brightness code 1 to code 3. The
  percent slider emits `round(255 * pct / 100)`, so code 3 is the lowest it can
  produce and codes 1-2 survive only in an explicit `brightness:` service call.
  With MIN pinned to code 1 the gear's floor rendered as 0 % — indistinguishable
  from OFF — and the slider could not return to it: on the 85..254 window both
  sites report, 1 % landed on level 106, leaving levels 85-105 unreachable from
  the UI. Codes 3..255 now span the window, so 1 % is MIN exactly and codes 1-2
  clamp onto it. The cost is two codes of resolution: 50 % and 100 % do not move
  and 10 % shifts by two levels. This is also what finally makes the "a
  requested 1 % now sends level 85" claim above literally true rather than
  approximately so. Host-tested in `test_light_profile`; no hardware result yet.
- A group or broadcast entity maps brightness through the union of its known
  members' windows, not one representative's. Gear clamps any arc power level
  into its own MIN/MAX whatever the sender believed, so a narrower window cannot
  make a mixed group uniform — it can only make levels the hardware could reach
  unreachable, and would cap the group at its dimmest member's ceiling. Each
  member therefore dims until it hits its own floor and holds. Members are only
  counted once a scan has read their limits; until then the union is whatever is
  known, which for a fresh device is the representative alone. A group whose
  members disagree on the dimming curve falls back to the standard curve, since
  no single mapping drives both correctly.
- An observed level outside an entity's window is reported as the nearest level
  in it rather than refused. That happens legitimately — a narrower configured
  window, or a group member answering for a level the whole group was given.
- Existing Home Assistant scenes and automations that store a brightness
  percentage now produce very different light output — 20 % was level 51
  (0.4 % light) and is now level 195 (20 % light). They need re-tuning. Home
  Assistant's 8-bit brightness also can no longer reach levels 1-50; brightness
  1 maps to level 51. The console `level` verb still reaches the full range.

### Verified locally on 2026-08-11

- The native CLI is now table-driven, and the half of it that decides what a
  typed line means is portable and host-tested. `components/dali/dali_cli.c` owns
  tokenizing, the verb table, argument validation, the named command tables, and
  response formatting; `main/dali_diag.c` keeps the FreeRTOS task, the blocking
  scheduler slots, and the long-running workflows. A verb is reachable only
  through the one table, and `dali_diag.c` switches over `DaliCliCommandId` with
  no default case, so a table entry without a handler is a `-Wswitch`
  diagnostic. 57 host vectors cover this layer.
- Trailing tokens are now rejected for every verb instead of ignored. The table
  carries each verb's argument-count bounds and `dali_cli_resolve()` enforces
  them before a handler runs, so `level a1 100 junk` is refused rather than
  acted on. The same class of bug remains open in the separate ESPHome console
  parser, which does not share this code.
- Help and `list <table>` are generated from the same tables the parser
  dispatches on, so they cannot describe a command the CLI does not accept. The
  host suite additionally asserts that every `DaliCliCommandId` has a table
  entry, that verb and table names are unique, and that every verb appears in
  help.
- The table entries are checked against the shared stack rather than trusted:
  every `query` name must map to an addressed 16-bit command that expects a
  reply, every `config` name to a send-twice configuration command whose
  `uses_dtr0` column agrees with `dali_control_config_uses_dtr0()`, every
  `special` name to a special frame, and any ranged opcode must declare a
  parameter. A name pointing at the wrong `DaliCommandId` would otherwise
  transmit a different command than the operator asked for, silently.
- New typed verbs: `memread`/`meminfo` for Part 102 control-gear memory,
  `devmem read`/`devmem write` for Part 103 control-device memory, `dt6` and
  `dt8` for the device-type command tables including the 16-bit colour value
  read, `iquery`/`iconfig` for Part 103 instance query and configuration,
  `vendor lunatone`/`vendor steinel`, and `list` for any named table. `iconfig`
  reports transmitted, not applied, and says so on every success line.
- The native CLI names the control-device memory verbs `devmem read`/`devmem
  write` while the ESPHome console calls the same operations `memread`/
  `memwrite`. Native `memread` is the Part 102 control-gear form. The two use
  different DTR and memory opcodes, so the divergence is deliberate and
  documented rather than silent; converging the two consoles is not scheduled.
- Every new multi-frame verb runs as one scheduler sequence.
  `dali_dt6_build_command_sequence()` and `dali_dt8_build_command_sequence()`
  carry [DTR0..DTRn] + ENABLE DEVICE TYPE + command, and
  `dali_input_build_config_sequence()` carries the Part 103 control-device DTR
  loads plus the command, with no ENABLE step because Part 103 does not use one.
  No step in any of them carries a retry budget: a lone retransmission of the
  command would run without its enable, and a repeated DTR write cannot be told
  apart from the caller's next value. These live in the reusable stack, so the
  ESPHome DT8-to-Home-Assistant mapping can use them later.
- `raw2` sends one arbitrary frame twice through the scheduler's send-twice
  path. Two manually typed `raw` commands cannot meet the 100 ms window, so a
  send-twice command entered that way was never the command the standard
  describes. Frame parsing bounds the value by the stated width, so a mistyped
  length is refused rather than transmitted as a differently framed command.
- CONTINUOUS UP and CONTINUOUS DOWN (IEC 62386-102:2022 opcodes 11 and 12) are
  in the shared command table with `dali_control_build_continuous_up/down()` and
  the `cont-up`/`cont-down` verbs. Standard-derived vectors cover the opcodes,
  the short/group/broadcast address bytes, the send-once metadata, and rejection
  of a non-zero parameter, which would otherwise walk into the GO TO SCENE range.
- Arc power MASK (255) has its own builder, `dali_build_dapc_mask()` and
  `dali_control_build_dapc_mask()`, reachable as `mask <target>` or
  `level <target> mask`. The ordinary DAPC builders still reject 255, so no
  level arithmetic can land on MASK and silently stop meaning "set this level".
- `dali_capability_matrix.md` is the new per-capability record: shared API,
  native verb, host vector, real-bus result, and ESPHome exposure. It is what
  makes the remaining gap legible — DT6, DT8, memory writes, and input-device
  configuration are implemented and host-covered but have never been run against
  physical gear.
- A verb whose first argument is a fixed keyword declares those keywords in the
  same table row, and the handler tests membership with
  `dali_cli_has_subcommand()` rather than comparing its own literal. This was
  added after the first version of the table advertised `bus on|off` while the
  handler accepted only `bus check`: help told the operator to type a command
  that could not work, and nothing caught it. A host vector now asserts that
  every declared keyword is recognized and appears in the usage line.
- All 24 host executables pass. The new CLI suite is 59 cases; protocol is now
  66, control 31, DT6 21, DT8 46, and input config 9.
- The native firmware builds with ESP-IDF 6.0.1 (`0x3C0A0`-byte application
  image). A local compile-test config builds the working-tree component with
  ESPHome 2026.7.4 (919611-byte OTA image); the shared-stack header changes did
  not disturb the ESPHome wrapper set.
- These changes are host- and compile-verified only. No new verb has been
  flashed or exercised on hardware, and neither site deployment has been re-tested.

- Light command deduplication is now committed only by a scheduler completion.
  Previously the cached on/level was written as soon as `dali_control_*`
  returned `DALI_OK`, which means queued, not transmitted: a command that later
  failed on the bus left the cache asserting success, and the identical retry
  from Home Assistant was then suppressed, so the gear stayed at the old level
  with nothing able to correct it. A failed transmission now invalidates the
  cache instead — the real level is unknown, so nothing may be suppressed
  against it — and re-arms the same desired state for one bounded retry.
  `DALI_LIGHT_WRITE_TX_RETRIES` bounds it so a dead bus cannot generate traffic
  indefinitely, while the cache stays invalid so an operator's repeat still
  reaches the bus.
- The same change closes a silent drop: outside a scan, a queue-full enqueue
  previously returned without retaining the command at all. Enqueue rejection is
  transient back-pressure, so the desired state is now retained and retried on a
  later loop, matching what the scan path already did.
- The arbitration is a portable header, `components/dali/dali_light_write.h`,
  with the ESPHome entity holding one `DaliLightWrite`. Only one command per
  light is in flight at a time, so a completion can never be attributed to the
  wrong level, and a bus readback arriving while a command is in flight is
  refused rather than committed over the state that command is establishing.
  A newer desired state supersedes a failed one, so a stale level is never
  resurrected over more recent operator intent. 19 independent host vectors
  cover the enqueue/transmission distinction, the retry budget, observation
  precedence, and the argument boundaries.
- `dali_control_set_level_cb()` and `dali_control_off_cb()` are the new
  completion-carrying forms. Three control vectors assert that their `DALI_OK`
  precedes transmission and that a PHY failure surfaces only in the completion.
  The completion runs on the DALI task, so it reaches Core 0 through a new
  single-slot `DaliLightCommandMailbox` that reports how many completions it is
  acknowledging and whether any failed.
- The scheduler reports queue admission diagnostics through
  `dali_sched_queue_stats()`: depth, capacity, high-water, admitted, and
  rejections split into queue-full and reset-barrier. A rejected submission is
  dropped work, because the scheduler never retries one on the caller's behalf.
  Native `stats` includes them, native `queue [reset]` and the ESPHome console
  `queue [reset]` report them directly, and ESPHome logs a warning whenever
  either rejection counter advances. The console verb generates no bus traffic
  and is therefore the only one accepted during a scan.
- Remaining unchecked enqueue paths now handle their failures. The identify
  blink retains its phase and deadline on a rejected enqueue so the next loop
  retries that half-blink instead of stalling at one level; the diagnostic
  on/off/max/min/refresh buttons report a rejection on the diagnostic text
  sensor and in the log; headless dispatch distinguishes an unmappable frame,
  which stays at debug level, from a matched entry whose action was refused,
  which is now a warning. A refused dispatch action remains intentionally
  dropped rather than replayed against a stale physical context.
- All 23 host executables pass. The scheduler suite is 50 cases, control 29, and
  the new light-write suite 19.
- The native firmware builds with ESP-IDF 6.0.1 (`0x38AA0`-byte application
  image). A local compile-test config builds the working-tree component with
  ESPHome 2026.7.4 (919515-byte image).
- These changes are host- and compile-verified only. They have not been flashed
  or exercised on hardware, and neither site deployment has been re-tested.

- The correctness audit closed the remaining local split-transaction paths.
  Every existing dependent discovery, commissioning, memory, DT8, and input-
  polling executor now uses `dali_transport_run_sequence_atomic()` and rejects a
  frame-only or incomplete transport before sending traffic. The ordinary
  stepwise runner remains available only for callers that explicitly accept
  local interleaving. This does not exclude a separate physical DALI master.
- Native `sensor poll` now uses the same atomic input-value sequence as ESPHome.
  Response retry policy is command-aware: QUERY NEXT DEVICE TYPE, READ/WRITE
  MEMORY LOCATION, and QUERY INPUT VALUE LATCH never retry after a lost reply,
  while idempotent reads retain their retry budget. The native typed `query` and
  `special` paths use that policy too.
- Scheduler reset is owner-task deferred and fenced. Active and queued
  transactions/sequences receive exactly one `DALI_ERR_CANCELLED` completion,
  partial sequence results are retained, queue admission stays closed through
  the reset callback, and the native CLI resets the PHY only inside that owner-
  task barrier. It no longer orphans synchronous diagnostic slots or races a
  blocking PHY transmit.
- A 16- or 24-bit forward frame arriving during a local reply window now aborts
  the pending query with `DALI_ERR_INTERVENED`; a later backward byte cannot be
  misattributed as its reply and the invalidated query is not retried. Physical
  collision/activity plumbing is now host-tested as described in the 2026-08-25
  slice; real-bus collision waveforms and arbitration remain open below.
- ESPHome scans gate all component-owned producers, wait for already admitted
  work to drain, and retain due sensor/refresh requests. Identify timing pauses;
  console/diagnostic commands are rejected; headless events are drained but
  actions are intentionally suppressed rather than replayed. HA light targets
  are stored as packed desired on/off+level values and retried after scan/queue
  pressure, so bus readback cannot overwrite them and more pending lights than
  queue slots drain over successive loops.
- Incomplete group enrichment no longer replaces or persists an authoritative
  empty map. `DGP2` invalidates legacy `DGP1` snapshots that older firmware may
  have created from partial scans; known members must be positively observed
  before replacement; incomplete scans retain the old map, withhold YAML, and
  surface the condition in HA. A valid gear group reply also classifies gear
  when the initial status reply was missed. Pure input devices no longer consume
  control-gear commissioning addresses.
- Broadcast toggle state is tracked, so repeated broadcast TOGGLE alternates
  rather than always issuing RECALL MAX.
- All 23 host executables pass. Focused totals include transport 12, input poll
  8, discovery 47, commissioning 20, memory 40, DT8 42, scheduler 50, dispatch
  30, group map 29, control 29, light write 19, and protocol 61 tests.
- The native firmware builds with ESP-IDF 6.0.1 (`0x387D0`-byte application
  image). A local compile-test config builds the working-tree component with
  ESPHome 2026.7.4 (ESP-IDF 5.5.5; 918608-byte OTA image).
- These audit fixes are host- and compile-verified only. They have not been
  flashed or exercised on hardware, and neither site deployment has been re-tested.

- Commissioning's opening is one three-step sequence built by
  `dali_commissioning_build_start_sequence()`: TERMINATE, INITIALISE
  (unaddressed), RANDOMISE. INITIALISE and RANDOMISE are send-twice, so three
  logical steps become five forward frames. No step retries, because a repeated
  RANDOMISE would hand out a fresh set of random addresses.
- That grouping also closed a leftover-state bug. If INITIALISE went out and
  RANDOMISE then failed, the old code returned the error without a TERMINATE,
  leaving the gear in initialisation state for the full fifteen minutes with
  nothing on the bus aware of it. The 2026-08-25 cleanup now conservatively
  issues TERMINATE after every admitted opening sequence, even when cancellation
  leaves local progress unknown; a queue-admission failure needs no cleanup.
  Fault-injection vectors cover operation and cleanup failures independently.
- The DT8 16-bit colour value read is now one four-step sequence built by
  `dali_dt8_build_colour_value_sequence()`: DTR0 = selector, ENABLE DEVICE
  TYPE 8, QUERY COLOUR VALUE for the MSB, then QUERY CONTENT DTR0 for the LSB
  the gear left behind. This was the last workflow where an interleaved frame
  produced a wrong answer rather than an error: any DTR0 write landing between
  the two reads replaced the low byte, and the caller received a plausible but
  incorrect 16-bit value.
- The same change removes a third retry hazard of the READ MEMORY LOCATION
  kind, and the most damaging one found so far. QUERY COLOUR VALUE previously
  retried once, but it is answered under the preceding ENABLE DEVICE TYPE and
  it overwrites the selector in DTR0 with the result's low byte. A retransmitted
  step would therefore have been read as a request for whatever selector that
  byte happened to name, returning a different colour attribute under the
  caller's original label. It now carries no retry budget. QUERY CONTENT DTR0
  changes nothing and keeps its budget.
- `DaliDt8Transport` and `DaliDt8TransactionFn` are now aliases of the shared
  `DaliTransport` and `DaliTransactionFn`, so every module in the stack takes
  the same transport value.
- Commissioning's order-dependent groups now run as sequences too.
  `dali_commissioning_build_search_sequence()` carries the SEARCH ADDRH/M/L
  triple, `dali_commissioning_build_search_compare_sequence()` extends it with
  the COMPARE the triple exists to answer, and
  `dali_commissioning_build_program_verify_sequence()` pairs PROGRAM SHORT
  ADDRESS with its VERIFY read-back. The binary search and the assignment loop
  use the combined forms, so no frame can land between a search-address write
  and the COMPARE that interprets it, or between an address write and its
  confirmation.
- The sequence readers keep the standard "silence means no" rule but scope it to
  the query step. A reply-window timeout on COMPARE or VERIFY is a negative answer
  with `DALI_OK`; a failure on any earlier step is returned as the error it was.
  Qualified malformed activity on COMPARE is YES, while an ambiguous waveform,
  overflow, or a decoded byte other than `0xFF` aborts rather than becoming NO.
  Previously a failed SEARCH ADDR write or dropped collision could walk the
  binary search past a real device. Independent host vectors cover these cases.
- The software side of the COMPARE collision inversion is therefore closed, but
  the classifier has not seen a captured overlapping `0xFF` response on hardware.
  Commissioning remains supported only with one unaddressed device until that HIL
  result exists; Part 103 event quiescence is also still absent.
- Discovery's order-dependent query groups now run as sequences instead of
  independent transactions. `dali_discovery_build_device_type_query_sequence()`
  pairs ENABLE DEVICE TYPE with the query it enables,
  `dali_discovery_build_groups_sequence()` carries both group queries, and
  `dali_discovery_build_device_types_sequence()` holds the whole multi-type
  enumeration. With an atomic transport no other locally scheduled transaction
  can be interleaved, so the DT6 and DT8 enrichment bytes recorded during a busy
  scan can no longer be read under a device type that local traffic already
  cleared. A separate physical master can still interpose.
- The same change removes two retry hazards of the READ MEMORY LOCATION kind.
  The DT query step carries no retry budget, because ENABLE DEVICE TYPE is
  consumed by the command that follows it and a lone retransmission would be
  answered under the device's default type. No step of the enumeration retries
  either, because QUERY NEXT DEVICE TYPE advances the device's own list and a
  repeated step would skip a type. Both previously retried once.
- The enumeration is a fixed six-step block: QUERY DEVICE TYPE followed by five
  QUERY NEXT DEVICE TYPE steps, one more than `DALI_DISCOVERY_MAX_DEVICE_TYPES`
  so an over-long list is still reported as truncated. It re-issues QUERY DEVICE
  TYPE as its first step so the answer sequence restarts inside the atomic
  block. The cost is paid only by gear that reports multiple types: seven frames
  instead of four for a two-type device, since every fixed step transmits
  regardless of where the list ended. Single-type gear is unaffected and keeps
  its retry budget on the standalone query.
- Replies gathered before a failing enumeration step are still stored, so a
  sequence that aborts part-way contributes the types it had.
- Host vectors cover the three sequence layouts against standard-derived frames
  and argument boundaries, the reply readers, low/high group assembly, partial
  and failed results, the ascending-list and sentinel termination rules, and
  truncation at capacity. The current discovery suite has 47 cases.
- Commissioning vectors cover the three sequence layouts against standard-derived
  frames, the retry budgets, argument boundaries, YES/NO/timeout readings, and
  the distinction between a negative answer and a failed earlier step. All 16
  commissioning cases pass, including the nine pre-existing ones unchanged: the
  migration emits the same frames in the same order with the same retry budgets,
  so the existing bus-level expectations still hold. The current commissioning
  suite has 20 cases.
- DT8 vectors cover the four-step layout against standard-derived frames, the
  per-step retry contract, selector and address placement, argument boundaries,
  MSB/LSB assembly, and the partial and failed cases. All 42 DT8 cases pass,
  including the four pre-existing colour-read cases unchanged.
- All 23 host suites pass.
- These changes are host- and compile-verified only. The atomic paths themselves
  have not been exercised on a real bus, no site has been re-scanned to confirm
  the multi-type enumeration against actual DT6/DT8 gear, and commissioning has
  not been re-run against hardware.
- Scheduler sequences now record one backward frame per reply-bearing step, so a
  workflow needing replies from several steps fits in one atomic queue entry.
  Replies live in a single 64-byte `DaliSequenceResult` held for the active
  sequence only, so the 16-entry queue does not grow; the native CLI's four
  synchronous slots grow by about 64 bytes each.
- Host vectors cover per-step capture, retention of replies gathered before a
  later step aborts, and the accessor boundaries.
- Multi-byte input polling is the first workflow moved onto that primitive.
  `dali_input_poll_build_value_sequence()` emits QUERY INPUT VALUE followed by
  one QUERY INPUT VALUE LATCH per remaining byte, and
  `dali_input_poll_value_from_sequence()` assembles the reading only when every
  step replied. The ESPHome sensor path no longer chains two independent
  transactions, so the bytes of one latched reading cannot be separated by other
  bus traffic, and a full queue can no longer strand a half-finished read.
  Independent vectors cover the frame layout, argument boundaries, MSB-first
  assembly, and the partial and failed cases. The native CLI uses this executor
  too; both production transports provide scheduler-backed atomic grouping.
- Memory reads have typed sequence builders for both forms:
  `dali_memory_build_read_sequence()` for Part 102 control gear and
  `dali_memory_build_control_device_read_sequence()` for Part 103 control
  devices, each emitting DTR1, DTR0, then one READ MEMORY LOCATION per byte,
  with `dali_memory_read_from_sequence()` collecting the bytes only when every
  read replied. Read steps deliberately carry no retry budget because READ
  MEMORY LOCATION advances DTR0. A block is capped at
  `DALI_MEMORY_MAX_SEQUENCE_READ_BYTES` (5), the space left after the two setup
  steps. The ESPHome console `memread` now uses the typed control-device builder
  instead of a hand-assembled `0x3C` frame. Independent frame vectors cover both
  forms, the block layout, argument boundaries, and the partial and failed cases.
- `components/dali/dali_transport.c` is the new home of the bus abstraction that
  discovery, commissioning, memory, and input polling share. `DaliTransport`
  keeps the existing per-frame `transact` and adds an optional
  `transact_sequence` that runs a whole `DaliSequence` without other locally
  scheduled work interleaved.
  `dali_transport_run_sequence()` uses it when present and otherwise issues the
  steps individually — same frames, no atomicity — and
  `dali_transport_supports_atomic_sequence()` lets a caller tell the two apart.
  Dependent high-level executors use the strict atomic runner and never silently
  take that fallback. The ESPHome scan task and native CLI provide the atomic form.
- `DaliDiscoveryTransport` and `DaliMemoryTransport` are now the same type, so
  the hand-rolled struct conversion in discovery is gone and one transport value
  serves every module.
- Blocking callers size their wait with `dali_transport_sequence_timeout_ms()`
  instead of a single-frame constant. The native CLI previously waited 200 ms for
  a whole sequence, which a seven-step sequence can exceed several times over.
- Memory reads run through the transport in chunks of at most five bytes, each
  chunk re-issuing its own DTR1/DTR0. This removes the READ MEMORY LOCATION retry
  hazard recorded below: read steps carry no retry budget, so a lost reply now
  fails the read instead of silently returning the following location. The Bank 0
  identity read that discovery performs costs six extra setup frames (26 instead
  of 20) in exchange for a re-established offset at every chunk boundary.
- All 23 host test executables pass, with 50 cases in the scheduler suite, 8 in
  the input-poll suite, 40 in the memory suite, and 12 in the transport suite
  covering capability reporting, the atomic and fallback paths, failure
  truncation, reply retention, argument handling, and the wait budget.
- The ESPHome protocol wrapper set matches the 20 reusable C source files.
- The ignored compile-test configuration builds the working-tree component with
  ESPHome 2026.7.4 (ESP-IDF 5.5.5); the current OTA image is 918608 bytes. This
  is a newer ESPHome than the 2026.6.2 recorded
  below; the three pinned YAMLs were not re-checked against it.
  The local compile-test config had been switched to the `v1.0.1` git source and
  was restored to `type: local` with `path: ../esphome/components`, without
  which the compile test verifies the release rather than the working tree.
- The native ESP-IDF firmware builds with ESP-IDF 6.0.1; the application binary
  is `0x387D0` bytes.
- A C++ translation unit mirroring the ESPHome memory-read callback compiles
  against the new API, confirming the signature and accessors work from C++.
- This change is host- and compile-verified only; it has not been run on hardware.

### Verified locally on 2026-08-10

- The audit began from commit `0302d70` (tag `v1.0.1`); all three working-tree
  deployment YAMLs now reference that tag.
- All 21 host test executables pass.
- The native ESP-IDF firmware builds successfully with ESP-IDF 6.0.1.
- All three pinned YAMLs pass `esphome config` with ESPHome 2026.6.2 and
  resolve the published `v1.0.1` external component.
- The current `dev` worktree compiles and links as a local ESPHome 2026.6.2
  external component through a local compile-test config; dispatch schema boundary
  and backwards-compatibility cases also pass.
- The ESPHome protocol wrapper set matches the 19 reusable C source files.
- The input-device configuration opcode audit is complete against Part 103:2022,
  Part 301:2017, and the Part 303/304 2017+AMD1:2024 command tables. Incorrect
  generic timer aliases and non-standard Part 301/304 commands have been removed
  from the supported surface; independent golden vectors cover the corrected
  command frames.
- Control-gear device-type discovery now distinguishes the DALI-2 single,
  multiple, and no-type/end replies, rejects malformed enumeration, and reports
  fixed-list truncation. Host vectors cover the sentinel and capacity boundaries;
  this path has not been re-verified on hardware.
- Part 102 control-gear identity discovery now reads the DALI-2 Bank 0 identity
  fields at `0x03..0x14`, including hardware version, without touching reserved
  location `0x01`. The unsupported duplicate Bank 1 identity model is removed,
  and invalid short addresses are rejected before bus traffic. Independent host
  vectors cover the layout and address boundaries; hardware is not re-verified.
- ESPHome control-device `memwrite` now queues its seven dependent logical steps
  as one contiguous scheduler entry, including adjacent expansion of both
  send-twice commands. Host tests cover nine-frame ordering, queue-boundary
  admission, and execution before a following local command; the ESPHome build
  is verified, but the write path has not been re-verified on hardware.
- Cross-core light-state updates now use one packed atomic latest-value mailbox,
  so on/off and level cannot be mixed across updates and a newer publish cannot
  be erased by the consumer. A portable C++ host suite covers empty, coherent,
  coalesced, and successive publish/take behavior; hardware is not re-verified.
- Every ESPHome command-console path now reports scheduler admission failures
  consistently: queue pressure is `queue full`, other rejections are `err`, and
  direct commands publish `OK` only after successful enqueue. Async commands
  publish `pending`, and generation-gated callbacks prevent an older completion
  from overwriting the newest command result. This is compile-verified; the
  console parser/result layer still has no direct host test.
- ESPHome full-light refresh now admits only one query at a time, retains its
  cursor on scheduler queue pressure, pauses admission during scans, and
  coalesces overlapping requests into one follow-up pass. Short-address lights
  query their own target by default, and a successful scan requests fresh state
  using the rebuilt group map. Portable cursor tests cover retries, skips, and
  coalescing; the ESPHome integration compiles, but hardware is not re-verified.
- Scheduler RX handoff and transmit spacing are now independent. Locally generated
  forward frames wait a rounded 22 Te guard after a local transmit attempt.
  Send-twice operations conservatively bracket both blocking PHY calls and, when
  both PHY calls succeed, fail with `DALI_ERR_TIMING` if the second call returns
  beyond 100 ms. A PHY error takes precedence. Pre- and post-PHY checks detect
  both delayed scheduler service and a blocking transmit that crosses the
  deadline. Host tests cover exact scheduler boundaries, clock wrap, retry/reset
  state, and sequence failure; hardware is not re-verified.
- Tracked source and documentation files are valid UTF-8; no active mojibake
  cleanup is required.

---

# Investigations

## Can the web page be the main configuration? — prototyped 2026-12-30

The operator set the direction: configuration in the web page, the terminal
second, the Home Assistant scheme deprecated. Two things decided whether that
fits inside ESPHome, and both were prototyped in a scratch copy of `434757f`.
Nothing in the tree changed, and nothing here touched a device or a bus.

**A light can be added without a recompile.** ESPHome 2026.12.1 refuses to
create entities at run time, so 16 spare lights were compiled in, hidden. At
boot, before the lights' own `setup()`, each was given a name and target from
NVS. The build ran in QEMU (Espressif 9.2.2, 20260417) on emulated Ethernet,
and `aioesphomeapi` connected over the encrypted API:

| Boot | Edit made before it | Lights listed |
|---|---|---|
| 1 | none | `YAML light` |
| 2 | add `Kitchen` (g5) and `Hall lamp` (a12) | `YAML light`, `Kitchen`, `Hall lamp` |
| 3 | remove `Kitchen`, rename `Hall lamp` to `Hallway` | `YAML light`, `Hallway` |

- Unused spares were never listed.
- `export config` over TCP listed `Hallway` with its target, with no change to
  the exporter.
- The rename changed the entity key, `0x4c43f63a` to `0xc919e691`.
- Each boot was a cold start of the emulator. **A software restart crashes
  there,** in ESP-IDF's `esp_intr_alloc()`, before any component starts. A
  control run with no edit crashed the same way. Both ran the prototype build,
  so it does not show that the released firmware restarts cleanly in QEMU.
- An earlier run lost the second of two edits. The test had disconnected before
  the firmware received it; waiting for each to be confirmed fixed that.

**The page can hold an encrypted session.** A page on a plain-HTTP origin in
Edge ran the client side of `Noise_NNpsk0_25519_ChaChaPoly_SHA256` with the
noble libraries (curves 2.5.2, hashes 2.5.1, ciphers 2.5.0).

- `isSecureContext` was false and `crypto.subtle` undefined, so the page must
  bring its own.
- The handshake took 50 ms, and three lines went out and came back.
- A wrong key and a wrong prologue were both refused.
- The other end was Python's `noiseprotocol`, not ESPHome's responder.

**Sizes.** The page grows from 47,776 B to 65,770 B gzipped. A spare light
takes 312 B of static RAM. The unmodified `dali_test.yaml` links at 146,167 B of
180,736 B.

The design that follows from this is in `todo.md`, Part 3, *The web interface
as the main configuration*.

## python-dali 1.0 and Tridonic's Home Assistant integration, read against the open items — 2026-12-02

Read from source against `current_status.md` and `todo.md`. Nothing in the
code changed, and nothing touched a bus. What changed in the other documents
is listed at the end.

Three sources, all on the controller side:

- **`tridonic-com/ha-dali`** 0.4.0b2, at `e741911` (2026-11-30), Apache-2.0.
  It is a pre-release copy of Tridonic's DALI integration, which is headed for
  Home Assistant core. It drives Lunatone's DALI-2 USB (`17B5:0201`) or the
  DALI-USB HID interface (`17B5:0020`). It queries known gear every 30 s and
  walks all 64 gear addresses every 5 minutes.
- **python-dali** 1.0a3 (PyPI, 2026-11-27), `sde1000/python-dali`,
  LGPL-3.0-or-later: commands, events, memory-bank maps and the addressing
  walks. Earlier entries cite an older python-dali; 1.0 is a rewrite.
- **dali-drivers** 1.0a5 (PyPI, 2026-11-27), `sde1000/dali-drivers`,
  LGPL-3.0-or-later: the interface drivers, split out of python-dali for 1.0,
  among them one for Lunatone's serial protocol, LUBA.

The two libraries are LGPL, so they are a source of values and expected results
here, never of code. Like `esp_dali` and Beckhoff, they show what a controller
sends, not how a device decodes it, and their test fakes model none of the edge
behaviour below. Where a value rests on python-dali alone, the text says so.

### Values it confirms

python-dali agrees with this project on every value compared:

- every Part 102 opcode, the specials included;
- the 23 DT6 and 28 DT8 opcodes, and DT8 colour-value selectors 0–14;
- the Part 301, 303 and 304 instance opcodes, and the nine Part 301 event
  codes;
- the five event-source layouts, bit for bit;
- the Bank 0 offsets `0x02`–`0x14`.

It is a second source for Part 103 values that had only one, or had a disputed
one:

- ADD TO and REMOVE FROM DEVICE GROUPS, `0x19`–`0x1C`: send-twice, with the
  mask in DTR1 and DTR2. TI was the only source. python-dali does not say which
  DTR holds the low byte.
- QUERY MISSING SHORT ADDRESS `0x33`, QUERY QUIESCENT MODE `0x40`, QUERY DEVICE
  GROUPS `0x41`–`0x44`, and QUERY DEVICE STATUS `0x30` with TI's seven bits.
- The device-group address byte, `10GGGGG1`.
- The three specials with their own first byte: `0xC5` DIRECT WRITE MEMORY,
  `0xC7` DTR1:DTR0 and `0xC9` DTR2:DTR1.
- Device INITIALISE: `0x7F` selects unaddressed devices and `0xFF` all.
  *Stack review follow-up* → *Part 103 addressing encodings: what the sources
  say* found python-dali documenting no values. 1.0a3 does, and agrees with
  Beckhoff, TI and the 2k walk of 2026-09-29.

It also defines 22 device-level commands and one special, SEND TESTFRAME, that
`dali_protocol.md` had no row for. They are listed there now, as not
implemented, on python-dali alone.

### The Part 303 event information

Supersedes *The Steinel's events lost their device address* → *The Part 303
event information*, which called the bit assignment recalled, and the last
paragraph of *A device-side source sides with Beckhoff on both Part 103
encodings* → *Opcodes: a second independent source*.

python-dali decodes it so:

| Bit | Set | Clear |
|---:|---|---|
| 0 | movement | no movement |
| 1 | occupied | vacant |
| 2 | repeat, from the report timer | not a repeat |
| 3 | movement sensor | presence sensor |

Bits 4–9 must be clear. Its Part 303 event-filter bits are occupied `0x01`,
vacant `0x02`, repeat `0x04`, movement `0x08` and no movement `0x10`.

So the Steinel's 30 s frame, `0x00840C`, reads "vacant, no movement, repeat",
from an instance that calls itself a movement sensor. Its filter reads `0x07`:
occupied, vacant and repeat events on, movement events off. The assignment now
rests on python-dali and on the bus, where the period matches the report timer
of 30. The standard's table is still unread.

### The feature-instance selector

`dali_protocol.md` gave the feature forms of the instance byte as `001xxxxx`,
`101xxxxx` and `111xxxxx`, as recalled. python-dali encodes
feature-on-instance-type as `011TTTTT`, from `0x60`. The recalled form cannot
be right anyway: `111xxxxx` holds `0xFC`–`0xFF`, which are the feature-device,
feature-broadcast, device and broadcast bytes. The table now gives `011xxxxx`,
on python-dali alone. No code changes, since `dali_build_instance_command()`
refuses every feature form.

### Transmit priority, as one library reads it

dali-drivers sends the first forward frame of a transaction at a priority the
caller picks from 2–5, 5 by default. Each later frame goes at priority 1,
"forming an IEC 62386-101 §9.3 transaction". ENABLE DEVICE TYPE takes the
caller's priority, and the command after it priority 1. For choosing the
priority it points to IEC 62386-103 §9.14. The integration never passes one,
so every transaction it starts goes at 5. The HID interface ignores the value
and transmits at a fixed priority.

That is a library author's reading, not the text, but it accounts for what 2k
showed on 2026-11-12. This stack sends 9.6 ms after a reply to its own query,
and at priority 1's 13.5 ms after anything else. So 150 independent queries in
a row acted as one long transaction, and held off the Steinel, at event
priority 4, for up to 0.82 s. Read as dali-drivers reads it, only the frames
inside one `DaliSequence` would keep the short gap. Each new sequence would
wait its own priority's settle, which lets a priority-4 event in between.

### Bank 0 on 2009-edition gear

python-dali keeps a second Bank 0 layout, for gear that answers QUERY VERSION
NUMBER with 1, which is gear built to IEC 62386-102:2009. Its bank ends at
`0x0E`, its identification number is the four bytes `0x0B`–`0x0E`, and what
follows is the manufacturer's. `dali_memory_read_bank0_identity()` always reads
`0x03`–`0x14`, and its byte-by-byte fallback gives up at the first byte that
does not answer. Such gear, if silent past `0x0E`, would get no identity at
all, though its GTIN and a four-byte number are readable, and `backup save`
could not anchor it.

Neither site is known to carry such gear. 2k's five read version 2.0, and 1k's
sixteen all went into the backup of 2026-09-29. No bus has shown the failure;
it is in `todo.md` as a gap.

### Settle times set differently

Neither side cites the text.

| Wait | python-dali | This stack |
|---|---|---|
| After Part 102 RANDOMISE | 100 ms | 100 ms |
| After Part 103 RANDOMISE | 200 ms | 100 ms |
| After broadcast START QUIESCENT MODE | 200 ms | 39 ms, two 24-bit frames |

The `commission devices` walks on 2k found their devices at 100 ms. The longer
wait is a lead only if a walk misses one.

### What the integration assumes that 2k disproved

- **Shared addresses.** It probes each gear address twice with QUERY CONTROL
  GEAR PRESENT, and calls the address shared when both answers are framing
  errors. Its stated premise is that two gear answering YES always garble.
  *Two units that answer alike share an address invisibly* found otherwise:
  units of one product answer in step, and the bus carries one clean YES. The
  shared a3 of 2026-09-30 would have passed its check.
- **Equal random addresses.** Its walk calls a random address shared only when
  COMPARE at that one address answers with a framing error. The same in-step
  answer defeats that.
- **Brackets.** Its gear walk sends neither START QUIESCENT MODE nor the Part
  103 TERMINATE, and it re-addresses without reading DTR0 back.

### What it does that the Home Assistant items ask about

- **Addressing faults.** It raises Home Assistant repairs:
  - for unaddressed gear and for unaddressed control devices, each from a
    broadcast QUERY MISSING SHORT ADDRESS in its own space;
  - for a shared gear address;
  - for an unpowered or overloaded bus, from the interface's reject code.

  The addressing repairs carry a fix. For a shared address, the fix clears it,
  re-commissions its units into free addresses, and moves the unit recorded
  there, by identification number, back onto it. An ESPHome node cannot raise
  a repair itself.
- **Brightness.** It is linear in light output: the inverse of the logarithmic
  dimming curve, or of the linear one where DT6 reports it. This stack made the
  same choice. It differs in two ways:
  - MIN LEVEL only limits what it sends. Nothing is rescaled across MIN–MAX.
  - It sends the lowest level whose read-back brightness is nearest the
    request. A level it sets reads back as the brightness that produced it, so
    the slider does not jump.
- **Stale input sensors.** Not addressed. Occupancy is event-driven, and shows
  the last event's occupied bit for as long as the interface answers. The Part
  303 repeat event is a liveness signal that neither stack uses yet.
- **Configuration entities.** Fade time, fade rate, extended fade time, MIN,
  MAX, power-on and system-failure levels are number and select entities. Each
  is read back after its write, because the gear clamps what it stores.
- **Diagnostics.** It reads:
  - Bank 1, the Part 251 luminaire data;
  - Bank 202, Part 252 energy;
  - Banks 205–207, the Part 253 diagnostics and rated life;
  - Bank 208 on DT1 gear;
  - Tridonic's Bank 4 Lifetime Indicator, on Tridonic gear only.

  The changing banks are read every 15 minutes, apart from the light poll, and
  the static ones are cached across restarts. A latched bank is latched for the
  read: `0xAA` is written to location `0x02` before it, and `0xFF` after.
- **DT8.** The light takes its Kelvin range from QUERY COLOUR VALUE selectors
  128–131: the configured Tc limits, or the physical ones where those are
  unset. python-dali also names selector 15, RGBWAF control; 64–82, the
  primaries; 192–208, the temporary values; and 224–240, the report values.
  `dt8 colour` names only 0–14.
- **Part 306.** It handles the general sensor, instance type 6, through DTR0
  and QUERY MEASUREMENT VARIABLE (`0x5F`), with python-dali's unit and quantity
  tables. This stack has Parts 301, 303 and 304.
- **Sensor metadata.** Each sensor's resolution and scaling are read until two
  consecutive answers agree. A single corrupt reply, cached once, had skewed a
  temperature by about 290 °C.

### The Lunatone USB as a scripted second master

dali-drivers drives Lunatone's DALI-2 USB over LUBA, and lists articles
24166096 and 24138246 as tested. Lunatone's protocol document,
https://www.lunatone.com/wp-content/uploads/2021/04/LUBA_Protocol_EN.pdf, was
not read for this entry. From the driver:

- Each frame goes out at a priority 1–5 that the caller sets. When a frame is
  flagged send-twice, LUBA sends the pair itself.
- Each frame the interface sees on the bus comes back as an event with a
  16-bit time tick. Event information 63 marks a framing error, and 62 a lone
  start and stop bit.
- A refused frame carries a reason: bus voltage (1), initialise mode (2),
  quiescent mode (3), buffer full (4), and others. A walk's broadcast START
  QUIESCENT MODE may therefore silence the interface too.

Every frame waits a DALI-2 settle, so driven this way it cannot split a
send-twice pair whose halves are 11.3–12.2 ms apart. It can put a frame into
our reply window, 13.5 ms or more after a query nothing answers. The DALI-USB
HID interface also reports the traffic it sees, but transmits at a fixed
priority. Which of the two the maintainer's unit is has not been recorded.

### Changed alongside

- `dali_protocol.md`:
  - the feature-form row;
  - the 2009 Bank 0 layout;
  - the Part 303 event information and filter bits;
  - rows, marked not implemented, for the 22 device-level commands, SEND
    TESTFRAME, and the `0xC5`/`0xC7`/`0xC9` specials;
  - python-dali beside TI as a source for the Part 103 device commands;
  - the priority reading and the Part 103 RANDOMISE settle, under Bus Timing;
  - the three sources.
- `todo.md`:
  - the priority item and the device-group item;
  - both items that want an external master;
  - the brightness and stale-sensor decisions;
  - *DT8 in Home Assistant* and *More device types*;
  - two new items, *Bank 0 identity on 2009-edition gear* and *DiiA memory
    banks*.
- `current_status.md`: the 2009 Bank 0 limitation.

## The Steinel's identity and settings, before a Bluetooth firmware attempt — 2026-11-17

This is a read-only snapshot of d0, taken after the power cycle below and
before the operator tried to reach the unit over Bluetooth. A firmware update
may return settings to factory, so this is the record to restore from.

**Identity,** read with `devinfo 0`:

| Field | Value |
|---|---|
| GTIN | `03 A5 25 F1 65 58`, which is 4007841064280: HF 360 II DALI-2 IPD UP |
| Firmware | 1.2 |
| Hardware | 1.0 |
| Identification | `05 25 9F 98 06 8F E1 90` |

**Settings:**

| Setting | Value |
|---|---|
| Short address | d0 |
| Instances 0–3 | Scheme device-instance, priority 4. Groups as in `instances 0` above |
| Instance 1, occupancy | Report timer 30, hold timer 3, deadtime 10, event-filter0 `0x07` |
| Instance 0, light | Report timer 3, hysteresis 5, deadtime 20, hysteresis-min 20 |
| Bank 2 | `0x00`=`0D`, lock `FF`, type `6B` (107). Offsets `0x04`–`0x05` read `FF FF` and `0x06`–`0x0D` read `64`, all factory default |
| Bank 3, offset `0x03` | `01`: Bluetooth is active only while the short address is MASK |

**Bluetooth is off while the unit holds d0.**

- Steinel's DALI-2 Interface Description V1.5, section 7.1, defines the
  Bank 3 setting. `0x00` keeps Bluetooth always off. `0x01`, the factory
  value, keeps it on only while unaddressed. `0x02` keeps it always on.
- The setting exists on type 100 and above, and this unit is type 107.
- `steinel_bank2_reference.md` says the apps "will not discover the 064280".
  At `0x01` on an addressed unit, they could not have found it.
- Unverified: whether setting `0x02` makes the unit visible, and whether it
  takes effect without a power cycle.

**Shell limit.** `devmem read` caps a read at 5 bytes, where
`dali_commands.md` says 16. A read across an offset that answers NO, such as
`0x01`, stops at that offset with a timeout.

## A bus power cycle clears the Steinel hang — 2026-11-17

This follows *The Steinel's measurements freeze while its DALI side stays
healthy*, below, and answers its first open item. The 2k DEBUG log ran across
the whole cut.

**Before the cut: the lamps' failure level went to MASK.** a0–a4 all read
SYSTEM FAILURE LEVEL 254 and POWER ON LEVEL 254. At 254 the corridor would
have gone to full for the length of the cut, with people asleep on the floor.
The operator agreed to the change.

- The write was `config-dtr0 g0 set-failure-dtr0 255`, then `config g0
  save-persistent`.
- Each lamp then read failure level 255 and `actual` 0. Nothing visible
  changed.
- **The bus is left in that state.** a0–a4 hold failure level 255, and their
  power-on level is still 254.

**The cut.** The operator cut DALI power only, at about 00:41, for about 10 s.

| Time | Log |
|---|---|
| 00:40:59.119 | Last hung heartbeat, `inst=0 evt=1023`. Heartbeats so far fell at x.11–x.12 s |
| 00:41:03.141 | `DALI bus stuck`, then `phy_tx failed: 2`. `Bus Status` read `Bus stuck (1 total)` |
| 00:41:10.592 | First frame after the bus returned: `inst=0 evt=1023` |
| 00:41:10.670 | `inst=1 evt=12`, then `DALI bus recovered after 1 fault(s)`. `Bus Status` read `OK (1 past fault)` |
| 00:41:13.6, 16.6, 19.6, 22.6 | `inst=0 evt=1023`, on a new phase. The lux poll at 00:41:18 read 655 |
| 00:41:24.147 | `inst=0 evt=2`, the first normal payload |
| 00:41:26.155 onward | `evt=1` and `evt=3` every 3 s, at x.15–x.18 s. The lux poll at 00:41:48 read 2 lx |
| 00:41:31.626 | `inst=1 evt=11`, then `Present + Moving`. The corridor automation sent level 85 to group 0 |
| 00:41:43 | Temperature 20.9 °C and humidity 36 %, the first changes since about 20:10 |
| 00:42:09.610 | `inst=1 evt=8`, then `Unoccupied` |

- Temperature and humidity polls run every 60 s, so none landed in the first
  seconds after power-up.
- No all-ones reading of either was seen this time, unlike 2026-09-13.

**After the cut, read-only:**

- `instances 0` was identical to before the cut.
- `occ-report-timer` read 30 and `occ-hold-timer` read 3.
- All four input values were live.
- QUERY DEVICE STATUS read `0x20`. It already read that before the cut, so it
  says nothing here.
- a0–a4 answered with failure level 255 and `actual` 85.
- Against the snapshot taken just before the cut, the counters moved as
  follows:
  - bus-idle fails 0 → 1
  - RX glitch drops 41 → 327
  - malformed frames 4 → 5
  - undecodable 3 → 4
  - reply timeouts 1572 → 1584
  - TX retries 787 → 793

**Reading:**

- **A 10 s cut of bus power clears the hang.** The Steinel came back on d0
  with its settings intact.
- **Light reads full scale before the first measurement too.** For 14 s after
  the bus returned, the light channel reported full scale, then real values.
  The heartbeat changed phase when the bus returned, which suggests the DALI
  side restarted. So full scale is also what the channel reports before its
  first measurement after power-up. The hung state therefore looks like a
  light channel that never got a measurement. That is inference.
- **The ESP32 handled the bus-only power cycle without help.** This is the
  first one observed on 2k. `bus_fault` reported the outage as a stuck bus, at
  the first transmit that found the bus low, about 3 s into the cut. It
  recovered on the first frame after the bus returned.

**Still open:** whether to keep failure level 255 or restore 254, plus the
second and third open items of the entry below.

## The Steinel's measurements freeze while its DALI side stays healthy — found 2026-11-16

Supersedes nothing. On 2026-11-16 the operator walked through the 2k corridor
for several minutes and the lights did not respond. The unit was examined the
same night, read-only, before its power reset: 2026-11-17 00:20–00:28. The
sources were Home Assistant history and statistics, the 2k DEBUG log, and
queries over the TCP shell. 2k ran `5b88772`, built 2026-11-12 20:53. Nothing
addressed gear, and nothing quiesced.

**Timeline from Home Assistant, 2026-11-16, local time:**

| Time | Last change |
|---|---|
| 19:30:37 | Occupancy `Present + Moving`, the last detection |
| 19:31:10 | Occupancy `Unoccupied`, the normal hold expiry; none since |
| 20:01:41 | Humidity, to 37.0 %; none since |
| 20:10:41 | Temperature, to 20.4 °C; none since |
| 20:14:45 | Lux, 1.28 → 655.35, which is raw `0xFFFF`; none since |

- Over the previous seven days, temperature changed 1699 times and humidity
  2054 times. Four hours with no change is not an ordinary night.
- The lux poll 30 s before 20:14:45 was normal.
- Home Assistant sent nothing to the 2k bus between 19:36:10, when group 0
  went off, and 20:20.

**What the bus shows:**

- **Polls are answered.** Lux reads `0xFF 0xFF`. Temperature and humidity
  publish 20.4 °C and 37 % every 60 s.
- **Events run on their healthy timers.**
  - Instance 0 sent 76 events in 227 s, one every 3.0 s.
  - Instance 1 sent 7 events in 227 s, one every 30 s, each `0x00840C`
    (`evt=12`).
  - Both cadences, and the instance 1 frame, match the idle capture of
    2026-09-04.
  - The instance 0 payload does not. Its `event_information` is `0x3FF`. The
    2026-09-04 capture and the 2026-10-01 log both show `0x001`.
- **`instances 0` matches the record.** Types, resolutions, schemes,
  priorities and groups are as recorded. Instance status reads `0x02`, `0x02`,
  `0x00`, `0x00`, the same as the baseline. QUERY INSTANCE ERROR gets no reply
  from any instance.
- **Device-level queries,** sent as `raw 01FExx len=24 wait`:

  | Opcode | Query | Reply |
  |---|---|---|
  | `0x30` | DEVICE STATUS | `0x20`: power cycle seen, and nothing else |
  | `0x31` | APPLICATION CONTROLLER ERROR | none |
  | `0x32` | INPUT DEVICE ERROR | none |
  | `0x3E` | OPERATING MODE | `0x00` |
  | `0x40` | QUIESCENT MODE | none |
  | `0x45` | POWER CYCLE NOTIFICATION | none |
  | `0x48` | RESET STATE | none |

  - `dali_protocol.md` sources `0x30` and `0x40`. The other opcodes are Part
    103 as recalled, and their replies agree with the status byte's bits.
  - This was the first QUERY DEVICE STATUS sent to the Steinel. Nothing here
    clears power-cycle-seen, so `0x20` has no baseline.
- **`stats` is clean.** Malformed frames 4, bus-idle fails 0, RX overflow 0,
  queue drops 0. Reply timeouts did not move over a passive 20 s window.

**Reading.** The Steinel's DALI side is healthy. It answers, keeps its report
timers, is not quiescent, and reports no error at device or instance level.
Its measurements have stopped:

- The light channel reads full scale.
- Temperature and humidity return the last values they had.
- Occupancy reads 0, and its heartbeat is the healthy idle one. The bus
  therefore cannot show that motion detection has stopped; only the walk did.

That an acquisition path stalled behind a live DALI interface is inference.
Nothing points at the ESP32:

- The bus counters are clean.
- The Steinel is not quiescent.
- The 2026-09-13 episode below predates the 2026-11-12 build.

**Earlier episodes.** Neither is recorded elsewhere in this log. Both come from
Home Assistant's long-term statistics, as hourly max and min.

- **2026-09-13, about seven hours, with the same signature as 2026-11-16.**
  - Lux reached 655.35 in the 05:00 hour and held it through the 11:00 hour,
    max equal to min.
  - Over the same hours, temperature held at 20.7 and humidity at 55.5.
  - Recovery came in the 12:00 hour. Lux recovered, while temperature touched
    6548.5 (`0xFFFF`) and humidity 127.5 (`0xFF`). That is what a power-up
    looks like before the first measurement, which fits a power reset.
- **2026-10-03.** Lux reached 655.35 within the 15:00 hour only, while
  temperature and humidity kept changing. It was either a single full-scale
  reading or a short episode that cleared itself. Hourly statistics cannot
  tell which.

Across the 94 days of statistics, lux reached 655.35 on those three days and
on no others. No other day's maximum exceeded 84.

**Open:**

- **The power reset.** Does lux, temperature and humidity come back through
  all-ones, as on 2026-09-13?
- **Does the Steinel restart itself?** Clear power-cycle-seen after the reset
  with Part 103 RESET POWER CYCLE SEEN, a device-level send-twice command that
  is not implemented here. Confirm its opcode first, because IDENTIFY DEVICE
  sits beside it. If bit 5 is set at the next episode, the unit rebooted on its
  own.
- **Detection.** Nothing flags this state. *An input sensor holds its last
  value* covers a device that stops answering, and this one answers. Lux at
  655.35 is present in all three episodes and absent from every other day.

## A refresh can send a bus reading back as a command — found 2026-11-12

Supersedes nothing. Seen on 2k during the bus session of the same date; see
*Verified on 2026-11-12 on 1k and 2k* above.

**What was seen.** The third of three back-to-back `discover` walks ended at
19:45:25.5, and the 2k log then read:

```text
19:45:25.504 query level profile: light target type=1 addr=0 via short 0
19:45:26.079 query actual level: light target type=1 addr=0 via short 0
19:45:26.406 query level profile: light target type=1 addr=0 via short 0
19:45:26.413 query actual level reply: light target type=1 addr=0 level=0
19:45:26.508 'DALI Group 0' >> OFF
19:45:26.793 query actual level: light target type=1 addr=0 via short 0
19:45:26.841 tx off to group 0
```

- Two refresh passes ran back to back for the one light. The refresh cursor
  holds one pending request, and two had arrived.
- Nobody asked for the OFF. Home Assistant's history shows the light off and
  the occupancy sensor `Unoccupied` throughout. Neither automation that
  targets `light.dali_2k_dali_group_0` ran after 16:13 UTC.
- The lamps were already at level 0, so nothing visible happened.

**Two facts in `dali_light_output.cpp`, both since `6c4569e` (2026-08-12):**

1. **The deduplication cache is dropped on every refresh.**
   - `begin_level_profile_update()` sets `profile_ready_ = false`.
   - `set_level_profile()` then computes `changed = !profile_ready_ || ...`.
   - So `changed` is always true after a refresh, and
     `dali_light_write_invalidate()` always runs.
   - The comment on `begin_level_profile_update()` says the opposite is
     intended: "if the profile comes back unchanged ... the cached level still
     means what it meant. Dropping it every refresh would make every repeat
     command retransmit."
2. **A refresh forgets a pending echo.**
   - `apply_bus_state()` pushes a reading into ESPHome with
     `LightCall::perform()`, and records it so that `write_state()` can
     recognise the echo.
   - ESPHome calls `write_state()` from the light's own loop, later.
   - `begin_level_profile_update()` clears `echo_valid_`. A refresh that
     starts in between turns the echo into what looks like an operator
     command.

**The likely sequence:**

1. The first pass reads level 0. `dali_light_write_observe()` records OFF as
   known, and `perform()` schedules the echo.
2. The second pass starts and clears the echo.
3. `write_state()` arrives and is taken as a command for OFF.
4. The second pass's profile lands, and fact 1 invalidates the cache that
   would have suppressed it.
5. `pump_write_()` sends OFF.

Device log lines from different tasks reach the stream in a shared buffer, so
their order above is approximate. The sequence fits the log, but it has not
been reproduced.

**Either fact alone needs the other.** Without fact 1 the arbiter would have
matched the OFF to the known state and suppressed it. Without fact 2 the echo
would have been recognised. So fixing fact 1 alone stops this case. A profile
that has genuinely changed still invalidates the cache, as it should, so fact
2 stays open for that case.

**Why it matters beyond a no-op OFF:**

- A group light reads its level from one member, its `query_address`.
- If the members disagree, the resent echo is a group DAPC at that member's
  level, and it moves every other member. That would be visible.
- Two passes coincide whenever two refresh requests arrive close together:
  - a walk's completion together with the deferred level query;
  - walks run back to back;
  - a periodic poll landing beside either of those.
- Fact 1 is narrower than it reads. Each pass reads the actual level last,
  and `dali_light_write_observe()` refills the cache from that reading. So the
  cache is empty only from the profile reply to the level reply. Here the OFF
  went out at 26.841, after the second pass queued its level query at 26.793
  and before any reply was logged.

Filed in `todo.md` as *P1 — A refresh can resend a bus reading as a command*.

## The four P0 items, and spacing from received frames — decided 2026-11-12

Supersedes nothing. Builds on *Nothing spaces a forward frame from a received
one* (2026-09-29) and *Stack review* (2026-09-25).

### Which P0 first

The four P0 items were checked against the tree before any was started.

- **Spacing from received frames** was the only one with bus evidence behind
  it: a0's lost query on 2k on 2026-09-04, the pattern the retry backoff
  broke, and the frame a 1k `restore apply` lost after another unit's reply.
  `todo.md` said to measure first with a logic analyzer, which is not on site.
  A measurement would say whether spacing explains the 1k loss, not whether to
  space: TI, AN1220 and `esp_dali` all wait far longer than this stack did.
- **Confirm transmission** was half out of date. The refresh pump reads levels
  from replies and publishes nothing from admission; it only moves its cursor
  on admission. Headless dispatch was the real case: `notify_lights()` ran
  straight after `dali_dispatch()` queued the frame.
- **The RX interrupt** is real and rare, and has no fix that is not a design
  choice; see *RX capture off the shared GPIO ISR service* in `todo.md`.
- **Reserving the scheduler for a scan** was narrower than its label. Every
  multi-frame shell verb already claimed the bus, and each scan step is one
  sequence. Only the network shell's unclaimed frames could land between
  steps.

### The gaps

The operator chose the two values on 2026-11-12:

- **After a reply to our own query, 22 Te,** AN1220's DALI-1 spacing after a
  backward frame, and the gap this stack already left after its own frames.
- **After anything else, 13.5 ms,** TI's priority-1 minimum.

TI counts its wait from the stop condition, which its receiver detects 2 ms
after the last falling edge: 1.2–1.6 ms after a frame's last edge. Counting
13.5 ms from the last edge would have gone out up to 1.6 ms before TI's
shortest gap. So both gaps are counted from a frame's last edge, with the
difference built in:

| Gap | From the last edge |
|---|---|
| 22 Te from the frame end, at most one half-bit after the last edge | 9,591 us |
| 13.5 ms from the stop condition: last falling edge, one half-bit before the last edge, plus 2 ms | 15,083 us |

A frame always ends on a rising edge into idle, after a low half-bit, so its
last falling edge is one half-bit before its last edge. That holds for decoded
frames, not for every undecodable observation; for those it is an estimate.

### Where the scheduler cannot see

Arming the gap when an observation arrives is not enough on its own. The
decoder reports a frame only after 1.25 ms of silence, and `dali_phy_tx()`
runs on the same task as `dali_phy_rx_process()`. A frame on the wire when the
scheduler calls the PHY was therefore invisible to it: the PHY waited it out
and transmitted 1.7 ms later. That is the path the 2026-09-25 review called
deterministic.

The PHY now declines instead. While the ring holds edges, or the decoder has a
frame half-assembled, and the newest edge is under 15,083 us old,
`dali_phy_tx()` returns `DALI_ERR_BUS_ACTIVE` without sending. The scheduler
keeps the step, spends no retry, and returns. The task loop decodes the frame
on its next pass, 1 ms later, and the scheduler arms its gap. The age bound
means a lone edge the decoder never finishes, or a bus stuck low, holds
transmission no longer than the longest gap. After that the idle wait reports
a stuck bus, as before. Event traffic no longer reaches the busy-wait at all,
because a frame on the wire has an edge at least every bit period.

### Dispatch

A transmitting action's effect is held in one of 17 slots until the
scheduler completes its frame. The scheduler completes every admitted
transaction exactly once, cancellations included, so the slots cannot leak.
One vector cycles 51 actions through them to show it.

A TOGGLE that decided from the confirmed state alone would regress a quick
double press: the second would read "off" while the first's RECALL MAX was
still queued, and send RECALL MAX again. So it decides from the confirmed state
with the latest queued action for that target applied on top. If that queued
frame fails, its slot is released and the confirmed bit was never changed, so
the view falls back without anything having to undo it.

### What was left open

- **An address a walk cannot read.** `todo.md` asked for "retry once, then
  record it as unreadable and reserved". The retry is in. Recording needs a
  flag that every consumer of `dali_discovery_gear_address_contested()`
  reserves, without calling the address contested. It also needs a restore
  conflict kind of its own, since the remedy is a rescan. A second failure
  still ends the walk, which is safe.
- **The scan reservation** is a gate checked before enqueue, now checked by the
  network shell too. A reservation at `dali_sched_enqueue()` stays at P2.
- **The send-twice pair.** Writing the spacing showed that a frame from
  another master between our two halves is routed as an event, and the second
  half still goes out. It is now under *Priority, collisions and the
  send-twice pair*.

## `v3.0.0` does not compile with PSRAM — found 2026-10-22

The maintainer added `psram: mode: quad` to `_local/dali-2k.yaml`, a WROVER-E
config pinned to `v3.0.0`, and built it in the Home Assistant ESPHome add-on.
The compile stopped in `dali_light_output.cpp`:

```text
dali_light_state_mailbox.h:36:40: error: static assertion failed: light-state mailbox requires lock-free 32-bit atomics
dali_light_command_mailbox.h:47:40: error: static assertion failed: light-command mailbox requires lock-free 32-bit atomics
```

The same config without `psram:` builds. `dali_input_value_mailbox.h` makes
the same assertion, so a sensor would have failed next. No tracked config
enabled PSRAM, so CI never built this way.

**The cause,** read from the IDF 5.5.4 tree under `~/.platformio`. The pinned
ESPHome builds with 5.5.6, which was not read.

- `newlib/Kconfig`: `STDATOMIC_S32C1I_SPIRAM_WORKAROUND` defaults to
  `SPIRAM && (IDF_TARGET_ESP32 || IDF_TARGET_ESP32S3) && !IDF_TOOLCHAIN_CLANG`.
  It has no prompt, so no `sdkconfig_options` entry can clear it.
- `newlib/project_include.cmake` adds `-mdisable-hardware-atomics` to every
  compile when it is set. S32C1I does not work on PSRAM addresses.
- `newlib/priv_include/esp_stdatomic.h`: IDF's `__atomic_*_4` check the address.
  Outside external RAM they call the S32C1I version; inside it, they take a
  `portMUX` spinlock.

**What the flag does to the code,** from `xtensa-esp32-elf-g++` 14.2.0
(`esp-14.2.0_20260121`, PlatformIO's copy) at `-O2`, on a test file:

| Operation | Default | `-mdisable-hardware-atomics` |
|---|---|---|
| `store` (release) | `memw`, `s32i` | Same |
| `__atomic_load_n` (acquire) | `l32i`, `memw` | Same |
| `exchange` | Inline `l32i`/`s32c1i` loop | `call8 __atomic_exchange_4` |
| `__GCC_ATOMIC_INT_LOCK_FREE` | 2 | 1 |

- **The PHY is unaffected.** `dali_ringbuf.c` uses only atomic loads and
  stores, so the ISR side compiles to the same instructions.
- **The mailboxes never needed lock-free atomics.** Every `publish()` runs on
  the DALI task: `on_command_complete_`, `mark_state_from_bus`, and
  `mark_raw_value` from `on_input_value_done`. Every `take()` runs in `loop()`.
- **The build already relied on IDF's emulation.**
  `external_profile_forget_mask_` is a `std::atomic<uint64_t>`, which has
  never been lock-free on Xtensa.

**A store can be lost, but only in PSRAM.** In the emulated path the reader's
exchange takes the spinlock, reads, and writes 0. A plain store from the
other core does not take the lock. If it lands between that read and that
write, the published value is overwritten.

- The light-state and input-value mailboxes publish with a store.
- In internal RAM the exchange is a hardware CAS loop, which retries instead.
- ESPHome's `psram:` sets `CONFIG_SPIRAM_USE_CAPS_ALLOC`, so `new` and
  `malloc` never return PSRAM. The mailboxes are members of objects ESPHome
  creates with `new`. They are therefore in internal RAM, and the emulated
  path is not reached.

**The fix.**

- The three `static_assert`s are removed.
- The light-state and input-value mailboxes publish with `exchange`, so in the
  emulated path both sides take the same lock. This is defensive: it costs one
  CAS loop per publish, and it does not depend on where the object lives.
- The command mailbox is unchanged. Every write in it is already a
  compare-exchange or exchange.
- `dali_test_psram.yaml` compiles the tree with PSRAM in CI.

**Not changed:** the flags in `dali_component.cpp` that a writer `store`s and a
reader `exchange`s, such as `external_refresh_request_` and
`s_group_members_dirty_`.

- They have the same exposure in principle.
- The statics are in `.bss`, which is internal RAM.
- The members belong to the component object, allocated with `new`.
- `CONFIG_SPIRAM_USE_MALLOC` forced through `sdkconfig_options` would still
  keep allocations under `SPIRAM_MALLOC_ALWAYSINTERNAL` (16 KiB by default)
  internal. The size of the component object against that was not checked.

## The example configs drop the OTA password — decided 2026-10-22

ESPHome warned on both tracked configs: `'ota' password wastes significant flash
and RAM; using 'encryption' instead is recommended`.

- Both set an OTA `password:` alongside an `api:` encryption key.
- 2026.9.1's `components/esphome/ota/__init__.py` makes the same check, in
  longer words, so the v3.0.0 compile on 2026.9.1 printed it too. That entry's
  "no warnings" means compiler warnings, or missed this one.

**What ESPHome offers.** A bare `encryption:` under `ota:` inherits the `api:`
key and makes OTA require it. `esphome config dali_test.yaml` with that block:

| ESPHome | Result |
|---|---|
| 2026.8.2 | Rejected: `[encryption] is an invalid option for [ota.esphome]` |
| 2026.9.0 | Accepted |
| 2026.9.1 | Accepted |
| 2026.10.0 | Accepted |

In the example configs it would have raised their floor to 2026.9.0, above the
component's `>=2026.6.0`.

**The decision.** The maintainer chose to drop both, so the example configs
carry neither an OTA password nor OTA encryption. The `api:` key stays.

- The maintainer's live devices already run that way.
- ESPHome's builder tells a user who wants more how to add it.
- CI no longer writes an `ota_password` secret, because nothing reads it.
- Both configs validate on 2026.10.0 with no warnings. `dali_test.yaml`
  compiles with no compiler warnings. Its image is 1,031,232 B, 992 B smaller
  than with the password.

**What follows,** read from 2026.10.0's `espota2.py`:

- **OTA is not authenticated.**
  - Firmware built with 2026.9.0 or later, with an API key, offers encrypted
    OTA, and the uploader takes the offer.
  - Without `ota: encryption:` the device still accepts a plaintext upload.
  - So "the same posture as OTA", in the README, `commissioning_readme.md` and
    the shell's code comments, stays true.
- **A device flashed with an earlier starter.**
  - If built with 2026.9.0 or later, the encrypted upload authenticates it and
    its password is not asked for. 2026.9.1's warning says so.
  - If built with anything older, it asks for the password, so the first
    upload of the new starter needs `password:` once.
- **From 2027.3.0** the uploader stops falling back to plaintext when a device
  does not offer encryption. That is only firmware older than 2026.9.0, or
  firmware without an API key.

## CI cached a PlatformIO directory that ESPHome no longer uses — found 2026-10-22

`esphome-build.yml`'s compile job cached `~/.platformio` as "PlatformIO
toolchains". The project has not built with PlatformIO for a long time: ESPHome
builds ESP32 with its own ESP-IDF and keeps it in `~/.cache/esphome/idf`.

Evidence from the `dev` run 39753482023, on ESPHome 2026.10.0:

- The restore found nothing.
- The save failed with `Path Validation Error: Path(s) specified in the action
  for caching do(es) not exist`.
- The compile downloaded IDF 5.5.6 to `/home/runner/.cache/esphome/idf` and
  installed it from scratch. That took about one minute of a 2.7-minute job.

The step now caches `~/.cache/esphome/idf` without `dist/`, keyed on `uv.lock`
alone, with no `restore-keys`.

- ESPHome's `espidf/framework.py` skips the install when the stamp file in the
  tree matches, so the downloaded archives are not needed after a restore.
- The pin chooses the IDF version, which is why the key is `uv.lock`.
- A fallback restore would carry every past IDF version forward, which is why
  there are no `restore-keys`.

Unverified until CI runs it. The first run should save the cache, and the
second should restore it and skip `Downloading ESP-IDF`. Whether the restore
beats the download is not yet measured.

## The Steinel's events lost their device address — found 2026-10-01

Found in the ninth session. What the bus showed was observed; the integration's
side is read from source; what changed the scheme is not known.

Supersedes one sentence of *What a device RESET clears*, below: "The Steinel
emits in scheme 2" held on 2026-09-04 and did not hold on 2026-10-01, until the
session put it back.

### Why scheme 0 is slow rather than broken

Every input sensor is polled on its own `poll_interval`, 30 s by default,
whatever the bus does. An event only brings that poll forward.
`on_dali_unsolicited()` in `dali_component.cpp` sets `poll_requested` on a
registered sensor when three things hold:

- the event is a Device/Instance frame;
- its device address and instance number equal the sensor's;
- the sensor has `poll_on_event`.

The loop polls a requested sensor at once. The event information is never the
value.

A sensor's YAML carries an address and an instance number and nothing else that
could identify an event source. Each other scheme lacks one of the two:

| Scheme | Carries |
|---|---|
| 0, instance | instance type and number, no address |
| 1, device | address and instance type |
| 3, device group | device group and instance type |
| 4, instance group | instance group and instance type |

None can be matched to a sensor without metadata the YAML does not hold, and the
code declines to guess. Such an event is decoded, logged at DEBUG and queued for
headless dispatch, and the sensor waits for its interval. A state change then
reaches Home Assistant anywhere from 0 to `poll_interval` later, rather than one
query after the event. Headless dispatch splits the same way: `key_matches()` in
`dali_dispatch.c` matches a rule keyed on a short address only against events
that carry one, which are schemes 1 and 2.

Nothing reports the fallback.

### When it changed

The 2026-09-04 capture recorded `0x008001` and `0x00840C`. Both have bit 23
clear and bit 15 set, which is the Device/Instance layout. The ninth session
found 0 on both emitting instances, so both changed at some point between those
two dates.

A RESET is unlikely, on the evidence available:

- `steinel_bank2_reference.md` gives Steinel's defaults as hold timer 1, report
  timer 5 and event filter 7.
- The report timer reads 30, as the 30.01 s heartbeat of 2026-09-04 says it
  did then.
- The filter reads 7, which matches the default, so it tells neither way.

A RESET would also have returned Bank 2 to factory values, so `devmem read 0 2 4
10`, read against any earlier tuning, would settle it. `occ-hold-timer` against
the default of 1 is one more data point.

The one recorded change to the Steinel in the window is 2026-09-29:

1. its address was cleared to MASK by hand (`raw C130FF`, `raw2 01FE14`);
2. it sat unaddressed until `commission devices` put it on d0;
3. it was moved through d1 and d2 and back.

A Part 103 rule may switch schemes 1 and 2 to scheme 0 when the short address is
deleted, and not switch them back. That rule is recalled rather than sourced;
TI's `DALI_103_setShortAddress()` has no such step. If it exists it fits
everything seen: both instances at once, exactly 0, nothing else touched.

To separate the moves from the clear, on 2k with the scheme at 2:

1. `dtrcheck 0 0 5`, since the `address` arms now read DTR0 back.
2. `address d0 set d2`, `address d2 set d0`, then `iquery 0 1 event-scheme`.
3. `address d0 clear`, `commission devices`, then `iquery 0 1 event-scheme`.

### Event priority settles the emitter-spacing candidate

Both emitting instances read event priority 4. Instances 2 and 3 report
`status=0x00` and emit nothing; neither the 2026-09-04 capture nor the ninth
session's log has an event from them. *Whether that explains the backoff
depends on a0's event priority*, under Investigations, set the rule: at 4 or 5
the emitter-spacing mechanism does not explain 8/8. So it does not. The
decisive test named there, the pre-backoff build under `quiescent on all`, is
what remains.

### Instance settings in the backup: the decision it waits on

What the 2026-10-01 work did not do is put each instance's settings — event
scheme, priority, filter, instance groups — into the device backup so a restore
can put them back. The model change is small; where the bytes live is not:

- The snapshot holds up to 128 entries and a device can have 32 instances, so
  a per-entry instance table is out of the question. A bounded table of, say,
  64 instance records at about 12 bytes adds 768 bytes to the blob and to each
  RAM copy of it: the shell's `s_backup` and `s_backup_blob`, and the
  integration's `s_address_backup`.
- ESPHome loads a preference by its stored size. Growing
  `AddressBackupPersist` makes a backup saved by an older build unreadable, so
  an upgrade silently drops it unless the new build migrates it.

Three ways to do it:

1. **Blob v2.** One backup, a version bump, a decoder that still reads v1, and
   a persisted record that grows — with migration code, or with the loss
   accepted and stated in the release notes.
2. **A second record beside the first.** The address backup stays v1, so
   nothing stored is lost. Instance settings go in their own blob, under their
   own preference key and in their own export line. It costs a second buffer
   and a second import step.
3. **Declare it in YAML instead.** A sensor states the scheme it needs, and the
   integration writes it back when its profile read finds otherwise. That
   repairs the case that actually happened without any backup at all, but it
   makes the integration write to devices on its own initiative, which nothing
   in it does today.

### Decided: version 2, and old backups are dropped

The operator chose the first option on 2026-10-01: bump the blob format and
accept that older backups are lost. The decoder reads version 2 only, so an
exported version-1 file is refused (`backup import` names it as one), and a
backup an older ESPHome build stored no longer loads because the stored record
changed size. `ADDRESS_BACKUP_MAGIC` was kept: it is the NVS key, so the first
version-2 save overwrites the old entry rather than stranding it in the
partition. Implementation in the verification entry of the same date.

### The Part 303 event information

`evt=12` is `0x00C`. It arrives every 30 s, and the report timer is 30. That
fits bit 2 being the repeat flag of a report-timer event, which *Opcodes: a
second independent source* could not place from TI's code. If bits 0 and 1 are
movement and occupied and bit 3 is the movement-sensor type, the heartbeat reads
"vacant, no movement, repeat". That bit assignment is recalled, not sourced; the
matching period is the only bus evidence.

## Two units that answer alike share an address invisibly — found 2026-09-30

Found in the eighth session. What the bus did was observed; why is read from
source.

### Why nothing flagged it

The scan classifies an address by its QUERY STATUS reply alone
(`discovery_scan_walk()`): decoded is present, silence is absent, and
undecodable activity is contested. Two units on one address reply to the same
frame at nearly the same moment, and the bus carries the AND of the two. Where
their bits differ, a bit comes out low in both halves, and `decode_half_bits()`
rejects any bit that is not a clean low-high or high-low pair. So differing
replies make the address contested. Where the bytes agree and the timing is
close, the superposition is one valid frame. Two lamps of one product, off and
in one group, agree on status, level, groups, version and device type, which is
everything the walk asks before Bank 0.

Every walk goes through `discovery_enrich_device()`: `scan`, `discover`, both
commissioning scans, `backup save` and the `restore` refresh. It reads the
Bank 0 identity at every present gear address, and that read is the one question
two units cannot answer alike, because their identification numbers differ. At
a3 it failed, which is what `restore plan`'s `identity unknown` reports. But
enrichment keeps the identity only on `DALI_OK` and drops the error, so a
collision there becomes "no identity" and nothing more.
`dali_memory_read_from_sequence()` does return the sequence's error, so the
distinction is there one call up.

Safety held because an address shared this way still reads as occupied. The
commissioning pre-scan will not assign onto it, `address set` refuses it as a
destination, and the planner treats an unidentified unit as immovable. What was
lost is the location. To the operator a unit vanished, and nothing says it is
sharing an address rather than unpowered.

The YES/NO queries behave the same way for a different reason. Every unit
answers YES with `0xFF`, so several in step decode as one YES. The `more than
one unit` wording that `address clear` and `backup save` print on RX activity
from QUERY MISSING SHORT ADDRESS therefore appears only when the units' timing
garbles their replies.

### Fix, proposed and not implemented

Keep the identity read's error in `discovery_enrich_device()`. On a read that
fails with undecodable activity, read once more, so that one frame hit by a
DALI-1 coupler is not taken for a second unit. If it fails the same way again,
record the address as shared: it answers, and more than one unit is behind it.

- `scan` and `discover` name the address, with the `address <aN> clear` /
  `commission unaddressed` advice the contested note already gives.
- The planner reserves it, as it reserves a contested address. `backup save`
  warns instead of recording it as one unanchored unit.
- A new flag rather than `has_undecodable_activity`, because the address does
  answer, and the inventory's contested addresses are deliberately not
  `present`. The cost is that every reader of the contested flag must read both.

It adds no frames to a bus without a shared address. Gear with an empty Bank 0
stays invisible. For that gear, QUERY RANDOM ADDRESS is the fallback probe, and
it works only while the units' random addresses differ.

## A lost DTR0 load re-addresses a unit to whatever DTR0 last held — found 2026-09-30

Found by reading the move that failed in the seventh session. The miss was
observed once; the rest is read from source.

### What the bus showed

The second move of the first `restore apply`, a5 -> a2, sent DTR0 = `0x05` and
then SET SHORT ADDRESS DTR0 twice to a5, and the scheduler reported all three
frames sent. The confirmation found nothing at a2, and the next `restore plan`
found the unit still at a5. By the device log's timestamps the three frames
took about 70 ms, which is what three frames 22 Te apart take, so no stall
split the pair. The unit missed one of the three frames, and nothing in the
log says which.

### Why this miss was harmless, and the next one need not be

The move before it ended with its confirmation, which reads the identification
number from Bank 0 at the destination. That read loads DTR1 = 0 and DTR0 =
`0x0B` by broadcast, then advances DTR0 only in the unit it reads. So when move
2 began, every other unit on the bus held DTR0 = `0x0B`, the one at a5
included. `0x0B` is `(5 << 1) | 1`, the gear encoding of a5.

- If the unit missed the DTR0 frame, SET SHORT ADDRESS ran with `0x0B` and
  wrote a5 again.
- If it missed a frame of the pair, SET SHORT ADDRESS did not run.

Either way it stays at a5, which is what the re-plan found. The first case was
harmless only because the move started *from* a5. Every move after the first
in a plan begins with the same stale `0x0B`, so the same miss from any other
source puts the unit on a5, whoever holds it. On 2k's fourth session the
staging hop went to a5, so a miss on the next move would have put the second
lamp on top of the staged one. The confirmation would then have reported
`nothing answers at the target` and stopped. It reads the target first, so it
would not have said that the unit had left its source, or that a5 was now
contested.

`address set` and `address clear` send the same unverified pair, and a miss
there writes whatever the unit's DTR0 last held, typically an offset from the
last memory read. The device space has the same shape: its Bank 0 read leaves
the device DTR0 at `0x0B`, which Part 103 reads raw, as d11.

### Which frame is the likelier miss

The DTR0 frame was the only one of the three to follow another unit's backward
frame, the last identification byte from a16. The pair followed our own DTR0
frame by the 22 Te guard. The scheduler spaces nothing from a received frame,
so the DTR0 frame went out about 2.9 ms plus task latency after that reply,
where AN1220 waits 9.17 ms (*Nothing spaces a forward frame from a received
one*, below).

The evidence either way is thin:

- Gear moves that load DTR0 straight after another unit's reply, with a value
  other than the stale one: three on 2k, in the fourth and fifth sessions,
  landed; this one on 1k did not.
- The second apply's second move, a16 -> a5, also followed another unit's
  reply. But it wanted `0x0B`, the stale value, so it would have landed
  whether or not the load did. It tests nothing.
- Every `address set` loads DTR0 straight after the moving unit's own reply to
  the source probe. Three did so on 1k in this session, and all landed. A
  receiver that treats another unit's backward frame as a framing error, and
  waits longer before listening again, would miss only after another unit's
  reply. That is a guess about the drivers, not a reading.

### Fix, proposed and not implemented

Read DTR0 back from the source before sending the pair. Send DTR0 and QUERY
CONTENT DTR0 (`0x98`, device `0x36`) at `from` as one sequence, and the SET
SHORT ADDRESS pair as a second sequence only if the reply is the value loaded.
The unit then holds the right DTR0 whenever the pair runs, so a lost frame of
the pair can only do nothing, and a lost load is named when it happens rather
than surfacing as a silent target. A contested `clear` needs an exception,
because two units answering the read-back may collide. Separately, the
confirmation could probe the source when the target is silent, to tell "did not
move" from "moved somewhere else".

## `restore apply` publishes the scan it planned from — found 2026-09-29

Found by reading `cmd_restore()` for the fifth 2k session. No bus has shown it.

An apply ends by publishing `s_inventory` through the `inventory_changed` hook,
under a comment saying that short addresses moved and every cached view is
stale. But `s_inventory` holds what `shell_restore_refresh()` stored before
the plan was built: the planning scan, taken before the first move. The
component's `apply_inventory_snapshot()` rebuilds its group map from that scan
and marks the map for persisting. So after any apply that moves gear, each
moved unit's groups are filed under the address it left. A group light can
then take a poll representative outside its group, and the stale map survives
a reboot until the next scan. That path does not touch level profiles, so the
MIN/MAX cached at both ends of each move stays until a refresh re-reads it.

The `address` verb avoids this with a narrower hook. After confirming both
ends it calls `short_address_moved(from, to)`. The component then moves the
group entry, forgets the level profile at both addresses, logs that YAML
entities still name the old address, and requests a refresh. A restore move is
confirmed more strictly than an `address` move, because it also checks the
identification number at the destination, so it meets that hook's contract.

Fix: call `short_address_moved()` after each confirmed gear move, in plan
order, and drop the publish at the end of the apply. Calling it move by move
mirrors the bus, because the plan only moves a unit onto an address the bus
has already shown vacated. One side effect is that the hook's YAML warning also
fires for staging hops, which pass through addresses no entity names. Device
moves need nothing, because the integration caches no device address (see
`dali_shell.h`, beside the hooks).

## A device-side source sides with Beckhoff on both Part 103 encodings — found 2026-09-29

Supersedes the source table and the proposed bus check in *Stack review
follow-up* → *Part 103 addressing encodings: what the sources say*; that entry
stays as written. The bus-timing findings from the same reading are the next
entry. Nothing in the code changed, and nothing touched a bus.

Three sources were read against the open items in `current_status.md`:

- **TI MSPM0 SDK 2.11.00.07**, DALI middleware, in `_local/` and not tracked.
  `source/ti/dali/dali_103/` is a Part 103:2014 control device with Part
  303:2017 occupancy on top; `dali_102/` is Part 102:2014 gear with Part 207.
  It is the first *device-side* implementation this project has read —
  Beckhoff, `esp_dali`, Tasmota and python-dali are controllers or their
  documentation — so it is the first source that shows how a device decodes
  what a controller sends.
- **Espressif `esp_dali` v1.1.0** (2026-06-10), the current `components/dali`
  of `esp-iot-solution`, read from GitHub. It is where this project's Part 103
  values came from.
- **Silicon Labs AN1220** rev 0.3, a DALI-1 physical-layer note for the EFR32.
  Nothing on Part 103 or DALI-2; it is used only in the next entry.

### How far TI can be read

It is a demonstration stack, and its defects decide what it is evidence for:

- INITIALISE's address filter in `DALI_103_initialise()` returns early only
  when the parameter is `0x7F` and the device has an address. Any other
  parameter — `0x00`, or an address the device does not hold — opens the
  window.
- Instance-number addressing never matches: `DALI_ControlDevice_InstCheck()`
  returns `instMask << InstByte` with `instMask` still 0.
- Device-group addressing ANDs the membership mask with the group *number*.
- Event messages check neither quiescent mode nor the instance's event
  priority; they go out with whatever settle time the last transmission set.
- The Part 102 side answers `COMPARE` and QUERY MISSING SHORT ADDRESS with
  `0x00` for NO instead of staying silent, and its `INITIALISE` ignores its
  parameter.

So TI is evidence for opcodes, encodings and intent — what its authors meant a
device to do — not for edge behaviour, and never for conformance.

### The two encodings

**INITIALISE (device).** The cases `DALI_103_initialise()` distinguishes are
Beckhoff's: `0xFF` for every device, `0x7F` for devices whose short address is
MASK, and otherwise the parameter compared with the device's own raw short
address. The logic combining them is wrong, as above, but the cases are not in
doubt. Under them `0x00` selects d0.

**SET SHORT ADDRESS (device, `0x14`).** `DALI_103_setShortAddr()` sets MASK
when DTR0 is `0xFF`, stores DTR0 as it stands when it is below `0x40`, and
otherwise keeps the old address. The same SDK decodes the Part 102 command the
other way: `DALI_setShortAddress()` in `dali_102/dali_target_command.c` accepts
DTR0 only when `(DTR0 & 0x81) == 0x01` and stores `DTR0 >> 1`. One team, two
parts, two encodings on purpose — the argument Beckhoff's two INITIALISE pages
made, now from device firmware. Under TI's decoding this project's
`(M << 1) | 1` puts a device on d(2M+1) for M < 32 and is ignored for M ≥ 32,
as *Stack review follow-up* predicted.

PROGRAM SHORT ADDRESS, VERIFY SHORT ADDRESS and the QUERY SHORT ADDRESS reply
are raw in TI, which is what this project already sends and decodes. VERIFY is
answered only by a device in its initialisation state, which is what makes it
the probe for the bus check below.

**`esp_dali` v1.1.0** still sends `0x00` for unaddressed devices;
`dali_103_commission()` comments "0xFF selects all input devices; 0x00 selects
devices without short address". It defines device `0x14`, "[2x] Set input
device short address from DTR0", and never calls it. No source this project
has read ever gave `(a << 1) | 1` for the device command: that came from the
Part 102 analogy alone.

These two tables supersede the one in *Stack review follow-up*.

| INITIALISE (device) | What it is | No short address | One device | All |
|---|---|---|---|---|
| Beckhoff `FB_DALI103Initialise` | controller library | `0x7F` | `0x00`–`0x3F` | `0xFF` |
| TI `DALI_103_initialise()` | device firmware | `0x7F` | raw address | `0xFF` |
| Espressif `esp_dali` v1.1.0 | controller | `0x00` | — | `0xFF` |
| Tasmota `xdrv_75_dali.ino` | controller | `0xFF` | — | `0x7F` |

Tasmota still decides nothing, for the reason the earlier entry gives.

| Device SET SHORT ADDRESS | DTR0 encoding |
|---|---|
| TI `DALI_103_setShortAddr()` | raw `0`–`63`; `0xFF` clears; anything else ignored |
| Tasmota | raw: `0x14 // REPEAT - DTR0 0..63` |
| Beckhoff | raw, by inference from `shortAddress` `0…63, 255` |
| `esp_dali` v1.1.0 | opcode only; no encoding stated or used |
| this project | `(a << 1) \| 1`, from no source |

### TI's own bug changes the bus check

The check proposed on 2026-09-25 — INITIALISE `0x00` twice, VERIFY SHORT
ADDRESS 0, TERMINATE, with a YES meaning `0x00` selected the Steinel — has a
second explanation for a YES: a device that ignores INITIALISE's parameter
answers the same way, and TI's firmware is one. Its filter rejects only `0x7F`
on an addressed device, so the `0x7F` arm the earlier entry added would not
expose it either. What separates the two readings is an address nothing holds.
The revised check adds that arm and a positive control, confirms every
TERMINATE with a second VERIFY, and changes no address. It runs under
`quiescent on all` so that a0's own events cannot cost it a reply; see the next
entry.

```text
discover                  # the Steinel at d0, 4 instances; d63 empty
quiescent on all
special terminate         # close any Part 102 window
raw C10000 len=24         # TERMINATE (device): close any Part 103 window
raw C10900 len=24 wait    # VERIFY SHORT ADDRESS 0: baseline, expect timeout

# four arms, parameter PP = FF, 3F, 00, 7F, in that order
raw2 C101PP len=24        # INITIALISE (device) PP, sent twice
raw C10900 len=24 wait    # VERIFY 0: an FF reply = selected, timeout = not
raw C10000 len=24         # TERMINATE (device)
raw C10900 len=24 wait    # expect timeout: the window is closed

special terminate
quiescent off all
```

| `FF` | `3F` | `00` | `7F` | Reading |
|---|---|---|---|---|
| YES | — | YES | — | `0x00` selects d0, as Beckhoff and TI say; the constant becomes `0x7F` |
| YES | — | — | — | `0x00` does not select an addressed device; "unaddressed" is still unproven, since that needs an unaddressed device |
| YES | YES | any | any | The Steinel ignores the parameter: the other arms prove nothing, and neither value keeps an addressed device out |
| YES | — | any | YES | `0x7F` selected an addressed device, against both sources: stop and look |
| — | any | any | any | The probe is not getting through: repeat, and stop if `FF` stays silent |

`—` is a timeout. Undecodable activity on a VERIFY is inconclusive, since at
most one device should be answering. Run the four arms twice: one lost reply
must not decide a row. The INITIALISE frames are gated as commissioning
frames, so the TCP shell needs `allow_commissioning: true`; the native serial
CLI sends them as they are.

**SET SHORT ADDRESS can be settled on the same visit, before any code
changes**, at the cost of moving the Steinel off d0 for a minute.
`address d0 set d2` on the current firmware loads DTR0 = 5. A device that reads
DTR0 raw goes to d5, one that reads `(a << 1) | 1` goes to d2, and the verb's
own read-back shows which did not happen.

```text
discover                  # d2 and d5 must be empty in device space
backup save               # so 'restore plan' can find the unit by identity
quiescent on all
address d0 set d2         # loads device DTR0 = 5, reads both ends back
raw 05FE35 len=24 wait    # QUERY NUMBER OF INSTANCES at d2
raw 0BFE35 len=24 wait    # ... and at d5

# back from d5, if that is where it went; the verb would load 1, i.e. d1
dtrcheck 5 0 0            # device DTR0 = 0, read back at d5
raw2 0BFE14 len=24        # SET SHORT ADDRESS at d5, sent twice
raw 01FE35 len=24 wait    # 4 instances at d0 again

quiescent off all
```

| After `address d0 set d2` the Steinel answers at | Reading |
|---|---|
| d2 — the verb confirms d2 and d0 silent | the device reads `(a << 1) \| 1`; this project's encoding is right for it |
| d5 | raw, as TI, Tasmota and Beckhoff have it |
| d0 — d2 not confirmed, d0 still answers | the write was not taken; neither encoding shown |
| none of these | find it with `discover`, or with `restore plan` by identification number |

Moving it back depends on where it went. From d2, `address d2 set d0` loads
DTR0 = 1 and is correct under that reading. From d5 the verb would load 1 too,
which the raw reading sends to d1, so use the raw frames above. Do not use
`restore apply` to put it back: its device moves load the same `(a << 1) | 1`.

### Opcodes: a second independent source

`dali_protocol.md` said the Part 103 special-command opcodes were transcribed
from `esp_dali` and unverified. TI's device dispatch, `dali_cd_comm.c`, routes
every opcode this project sends to the same command:

- specials `0x00`–`0x0A`, `0x20`, `0x21` and `0x30`–`0x32`, under first byte
  `0xC1`;
- device commands `0x14`, `0x15`, `0x1D`, `0x1E`, `0x35`–`0x38` and `0x3C`;
- instance configuration `0x61`–`0x68`;
- the Part 303 opcodes it implements, `0x20`–`0x24` and `0x2C`–`0x2F`, with
  timer units of 10 s for hold, 1 s for report and 50 ms for deadtime;
- the bit-replicated occupancy value, `0x00`/`0x55`/`0xAA`/`0xFF`;
- all five event-source layouts, bit for bit, with scheme numbers 0–4 matching
  SET EVENT SCHEME;
- the 16 DT6 opcodes its gear side dispatches.

TI has no instance queries (`0x80` and up), no `0x69`/`0x6A`, and nothing from
Part 301 or 304, so those rows keep only their existing sources. It also
dispatches three specials with their own first byte — `0xC5` DIRECT WRITE
MEMORY, `0xC7` DTR1:DTR0 and `0xC9` DTR2:DTR1 — which this stack does not
send.

One `esp_dali` error turned up on the way: its `DALI_103_QUERY_SHORT_ADDRESS`
is `0x3F`, which is QUERY MANUFACTURER SPECIFIC MODE in TI's dispatch, and its
own comment says QUERY SHORT ADDRESS is not a device-level command. Nothing
here uses it.

The Steinel's 30 s occupancy frame from the 2026-09-04 capture, `0x00840C`,
decodes under TI's layout as device 0, instance 1, event information `0x00C`:
movement and occupied clear, bits 2 and 3 set. TI sets bit 3 for a movement
sensor and never sets bit 2, so it does not account for that frame; a typed
Part 303 profile still needs the standard's event table.

### Device-level opcodes this stack lacks

From TI's dispatch, with `esp_dali` agreeing where noted. They are in
`dali_protocol.md`, *Device-level commands*, marked not implemented.

- QUERY DEVICE GROUPS 0–7, 8–15, 16–23 and 24–31: `0x41`–`0x44`, one byte
  each (TI, `esp_dali`).
- ADD TO DEVICE GROUPS 0–15 and 16–31: `0x19` and `0x1A`; REMOVE FROM DEVICE
  GROUPS: `0x1B` and `0x1C`. Send-twice, with the 16-bit mask in DTR2:DTR1,
  DTR1 the low byte (TI only).
- QUERY MISSING SHORT ADDRESS: `0x33` (TI, `esp_dali`). The device counterpart
  of the broadcast query that backs `address <aN> clear`; `address <dN> clear`
  has only silence today.
- QUERY QUIESCENT MODE: `0x40` (TI). QUERY DEVICE STATUS: `0x30` (TI,
  `esp_dali`); its bits are 0 input-device error, 1 quiescent mode, 2 missing
  short address, 3 application active, 4 application-controller error, 5 power
  cycle seen, 6 reset state.

The device-group address byte is `10GGGGG1`, 32 groups.

### What a device RESET clears

TI's `DALI_103_reset()` sets device groups to 0, every instance's groups to
MASK, its event filter to the reset value and its event scheme to 0 — instance
addressing — and resets the random and search addresses. It keeps the short
address, and ignores commands for 300 ms. The Steinel emits in scheme 2,
device/instance (`0x008001`, `0x00840C`); after a RESET its events would carry
instance type and number and no device address, and would stop matching the
Device/Instance events that trigger this integration's sensor polls. Restoring
a reset device therefore needs each instance's configuration — scheme, filter,
priority, instance groups — as well as its device groups and address. These
are TI's reset values; the standard's table has not been checked.

### Quiescent mode

TI ends quiescent mode on its own 15 minutes after the last START QUIESCENT
MODE, and the initialisation state 15 minutes after the last INITIALISE
(`QUIESCENT_MODE_COUNTER` and `INITIALISE_STATE_COUNTER`, both 900 s);
`esp_dali` gives the same 15 minutes for initialisation. On a device that does
this, a release that never lands costs at most 15 minutes of silence. Whether
the Steinel does is not known. QUERY QUIESCENT MODE would let the shell read
each device's state back after a release instead of inferring it.

TI answers `COMPARE` on its initialisation state alone; quiescent mode does not
enter into it. That is one implementation agreeing with what 2k showed for
addressed queries, on the question `commissioning_readme.md` leaves open. Its
events ignore quiescent mode altogether, which is a bug, so it says nothing
about what quiescence silences.

### Documentation corrected alongside

- `dali_protocol.md`. The reply-window paragraph near the top still gave the
  27,000 µs close and 2,000 µs decoded opening that the stack-review fixes made
  28,664 and 3,664. The device-level table listed SET SHORT ADDRESS DTR0 and
  ENABLE WRITE MEMORY as not implemented, and the specials section said only
  TERMINATE was; all are implemented. Cross-Part Interference said the Part 102
  TERMINATE around `commission devices` did not exist; it does. The INITIALISE
  encoding was stated as fact. The file also gains the two memory commands the
  code already sent without a row, WRITE MEMORY LOCATION - NO REPLY (`0x21`)
  and the device READ MEMORY LOCATION (`0x3C`); the device-level rows above; a
  note on what the intervention row can reach; four TX-spacing rows under Bus
  Timing, with the reference stacks' spacing beside them; the DALI-1 argument
  for the frame-end reference from the next entry; and TI and AN1220 as
  sources.
- `current_status.md`: the P0 encoding item and its check, the P0 timing item,
  and the P1 items on the backoff, device groups and the quiescence bracket.
- `dali_commands.md` and `commissioning_readme.md`: the `address d0 set d4`
  example and the clear-then-`commission devices` workflow assumed the
  `esp_dali` encodings, and now say they are unproven. The readme's claim that
  a stray event frame becomes a false YES in a `COMPARE` window is corrected.
- `dali_capability_matrix.md`: the quiescent note allows for the device's own
  timeout, and the `address <dN> clear` note says `commission devices` settles
  it only once the INITIALISE parameter is settled.

## Nothing spaces a forward frame from a received one — found 2026-09-29

Adds to *A candidate mechanism for the retry backoff*, in *Stack review*, and
to *The 2k "late gear" reading was event traffic*; supersedes neither. Read
from source, like the previous entry, and not measured.

### What the references do

- **TI** (`dali_103/dali_timings.h`, `dali_103/dali_gpio_comm.c`). A backward
  frame waits 5.5 ms. A forward frame waits by priority: 13.5, 14.9, 16.3, 17.9
  or 19.5 ms for priorities 1–5. Those are minimums; the "14–21 ms" this log
  has quoted is priorities 2–5 with their maxima. SET EVENT PRIORITY accepts
  2–5, and TI defaults to 4. Both waits run from the stop condition of the last
  frame on the wire, whoever sent it, and the stop condition is a 2 ms timer
  from the last bus-falling edge: 1.2–1.6 ms after a frame's last edge,
  depending on its final bits. A collision is found by comparing each RX
  half-bit with what was sent, then handled by avoidance (stop) or recovery (a
  1.3 ms break, then a retry after 4.3 ms). The receiver accepts a send-twice
  pair whose two stop conditions are 2.4–94 ms apart — looser than this
  scheduler's bracket, which runs from before the first PHY call to after the
  second returns.
- **AN1220**, DALI-1. Forward frames at least 22 Te apart, and at least 22 Te
  after a backward frame; it pads every forward frame with 24 idle half-bits to
  guarantee both. The reply starts 7–22 Te after the forward frame's stop bits,
  and the controller declares no answer if none has started by 22 Te.
- **`esp_dali`**. A 25 ms reply timeout, which its comment derives as "7–22 Te
  + BF frame 22 Te = max ~18.3 ms" plus margin, then a fixed 20 ms after every
  transaction, whether or not anything answered.

### What this stack does

The 22 Te guard is armed from our own TX return only
(`sched_arm_tx_gap(tx_return_us, DALI_FORWARD_INTERFRAME_US)` in
`dali_scheduler.c`); a received frame arms nothing.
`wait_for_bus_idle_before_tx()` wants 2 bit periods, 1.666 ms, of idle, counted
from when it starts polling. RX closes a frame after 1.25 ms without an edge.

So our next forward frame follows a gear reply by about 2.9 ms plus task
latency, and follows an event by about 1.7 ms if a frame was already waiting in
the PHY when the event ended. TI would wait at least 13.5 ms after either,
AN1220 9.17 ms after a reply, and `esp_dali` 20 ms. `dali_protocol.md` already
said the scheduler derives no gap from received frames; these are the numbers.

### The intervened path cannot see a DALI-2 event

`sched_observation_in_reply_window()` accepts an observation only if its first
edge is at least 5.5 ms and its last edge at most 28.664 ms after our frame
end. A 24-bit frame spans 20.4–20.8 ms from first edge to last, so it qualifies
only if it starts 5.5–8.3 ms after our frame, and a DALI-2 device honouring
even priority 1 starts after 13.5 ms. A 16-bit forward frame spans 13.8–14.2 ms
and qualifies if it starts before about 14.9 ms, so a DALI-1 coupler can reach
the path; a DALI-2 event cannot.

Three consequences:

- "Never fired on either bus" is structural, and says nothing about whether
  events land in our reply windows.
- The counter on the intervened path proposed on 2026-09-04 would read zero
  for event traffic. It is still worth having for 16-bit frames.
- An event that starts inside a reply window outlasts it and is attributed to
  nothing: the transaction times out while the event is on the wire, and the
  event is routed as unsolicited once it completes. For `COMPARE` that is a
  NO, which is correct when no device matched. A clean event frame therefore
  cannot become a false YES; a garbled or truncated frame that begins and ends
  inside the window can. `commissioning_readme.md` said a stray event frame
  would do it, and now says this.

### The emitter mechanism, from the device side

The 2026-09-25 candidate was that a frame queued behind an event goes out
~1.7 ms after it, under a 2.4 ms stop condition, and that the emitter is the
unit most exposed. TI's receiver shows how an emitter loses such a frame. It
decodes a capture only when its own TX status is idle — the comment reads
"Decode captured bits only if the signal is received from another device" —
and that status returns to idle only at the stop condition after its own
frame. A frame whose first edge arrives earlier is folded into the capture of
the emitter's own and discarded with it. At 1.7 ms, TI's 2 ms timer leaves a
few tenths of a millisecond of margin; a 2.4 ms timer loses it for some bit
patterns. That fits the query to a0 being the one seen lost on 2026-09-04. Not
measured.

### Whether that explains the backoff depends on a0's event priority

Take a query that went unanswered — to an absent address, or to a present lamp
that lost it — with times from our frame end. a0's pending event starts after
its stop detection (1.2–1.6 ms) plus its priority's settle, and lasts 20.8 ms.
Our timeout is processed about 28.7 ms in, the backoff then holds 11.16 ms, and
the PHY counts its 1.666 ms of idle from when it starts polling. Without the
backoff the retry always goes out 1.7 ms after the event ends. With it,
nominally:

| a0 event priority | Event on the wire | Retry after the event ends |
|---:|---|---|
| 2 | ~16.5–37.3 ms | ~4.2 ms |
| 3 | ~17.9–38.7 ms | ~2.8 ms |
| 4 | ~19.5–40.3 ms | 1.7 ms |
| 5 | ~21.1–41.9 ms | 1.7 ms |

At priority 2 or 3 the backoff outlasts the event and the retry clears a 2.4 ms
stop condition; at 4 or 5 the event outlasts the backoff, and the retry lands
where it did without it. The timeout is counted in whole ticks, so the backoff
can end a millisecond or two either side of nominal: 2 usually clears, 5 never
does, and 3 and 4 depend on where the tick falls. A 2.4 ms stop detection at
a0, rather than TI's, makes every event 0.8 ms later and narrows each margin by
as much. `iquery 0 <instance> event-priority` for instances 0–3 is read-only
and settles which case 2k is in. If the answer is 4 or 5, this mechanism does
not explain 8/8, and the decisive test in the 2026-09-03 entry — the
pre-backoff build under `quiescent on all` — is still the way to close it.

### The frame-end reference, from the DALI-1 side

AN1220 and `esp_dali` put DALI-1's 7–22 Te reply window after the forward
frame's stop bits, which from its last data bit is 11–26 Te, or 4.58–10.83 ms.
DALI-2's 5.5–10.5 ms falls inside that only when measured from the last data
bit. Measured after the stop bits it would reach 12.2 ms from the last data
bit, and a DALI-1 controller that stops listening at 22 Te — AN1220's does —
would miss conformant DALI-2 gear. Backward compatibility therefore argues for
the reading `dali_frame.h` adopted on 2026-09-25. An inference from two
application notes, not a clause of IEC 62386-101.

### `DALI_REPLY_TIMEOUT_MS`

Its comment, under "Confirmed from IEC 62386-101", reads "22 ms spec + 3 ms
margin". AN1220's no-answer point is 22 Te, 9.17 ms after the stop bits, not
22 ms, and `esp_dali` reaches its own 25 ms another way. A DALI-2 reply that
starts at the 10.5 ms limit is complete about 18 ms after the frame end, so
attribution runs about 10 ms past the last conformant reply, into the time when
DALI-2 devices may begin transmitting. Not changed: the comment is code, and
the window's length is a stack decision.

## Stack review follow-up: seven fixes, the Part 103 evidence, and a GPIO ISR-service conflict — 2026-09-25

Supersedes the *Stack review* entry below for the seven findings fixed here;
that entry stays as written. Vectors and builds are in *Verified locally on
2026-09-25 (stack-review fixes)*. None of it has been on a bus.

### What changed, finding by finding

**Occupied addresses read as free through the TCP shell.** All three proposed
parts. `try_claim_bus()` raises the gate, then polls `dali_sched_is_quiescent()`
for up to `BUS_CLAIM_DRAIN_WAIT_MS` (5 s), and lowers the gate and refuses the
claim if the queue has not drained. Every blocking wait that expires — the
shell's single-frame, sequence and reset waits, and the scan task's frame wait —
returns the new `DALI_ERR_WAIT_EXPIRED`. Neither `scan_error_is_absent()` nor
the presence probes read that as absence, because it is neither TIMEOUT nor
MALFORMED. The single-frame wait is sized by
`dali_transport_transaction_timeout_ms()` from the retry budget;
`SHELL_SYNC_WAIT_MS` and `SCAN_SYNC_FRAME_WAIT_MS` are gone.

**`restore apply` confirmation.** `dali_restore_confirm_move()` probes the
destination (gear QUERY STATUS, device QUERY NUMBER OF INSTANCES), then the
source, then reads the 8-byte identification number at the destination in the
move's own space and compares it with the number the plan now carries on each
move. The shell stops at the first move that is not confirmed and says why. One
deviation from the proposal: every move is checked by identity, not only
placements. The plan knows the unit on a staging hop and on a displacement too
(for a displaced unit, the number read from the bus), so there was no reason to
settle for presence there. Not done: re-quiescing for the apply. A lost move is
now reported rather than silent; if one turns up on a bus, the bracket is the
next step.

**Reply-window reference.** The TX ISR stamps `s_tx_frame_end_us` as the first
stop half-bit goes out, and completion copies it to `s_last_tx_end_us`; RX
settle suppression is still armed at completion. The scheduler measures the
reply window and `since_tx_us` from the frame end, but keeps the 22 Te
inter-frame guard and the send-twice check on the TX return, so neither gets
1.664 ms shorter. `DALI_REPLY_WINDOW_OPEN_DECODED_US` is now
`DALI_TX_STOP_BITS_US + DALI_SETTLE_MS` = 3664 and `DALI_REPLY_WINDOW_CLOSE_US`
28664: the same instants as before, expressed from the new reference. Only the
undecodable edge moved, 1.664 ms earlier, to 5.5 ms from the frame end.

The reading of IEC 62386-101 behind it is still unchecked against the text; a
search on 2026-09-25 found no public source quoting the reference point. The
evidence is the bus. From the frame end, the four fast 1k drivers settle in
5.8–7.5 ms and the ceiling drivers in 8.1–9.1 ms, all inside 5.5–10.5 ms. From
after the stop bits, the four answer as early as 4.12 ms, below the minimum.
`dali_frame.h` and `dali_protocol.md` now say this rather than cite the
standard flatly.

**`raw`/`raw2` policy.** As proposed. `dali_cli_raw_frame_is_commissioning()`
covers the 16-bit specials `dali_cli_special_is_commissioning()` names, which
include the gear memory writes, so their raw spelling is gated as `special`
gates them. It also covers SET SHORT ADDRESS on any command address (short,
group, broadcast unaddressed, broadcast), the 24-bit `0xC1` addressing specials
by their middle byte, and device SET SHORT ADDRESS on instance byte `0xFE`.
TERMINATE, COMPARE, VERIFY and the queries pass. The shell checks it through
`DALI_SHELL_ALLOW_COMMISSION`; the console refuses outright.

**ESPHome TX cache safety and `dali_phy_tx()` completion.** `to_code()` adds
`CONFIG_GPTIMER_ISR_CACHE_SAFE` and `CONFIG_GPIO_CTRL_FUNC_IN_IRAM`. The ISR's
other callees were checked in the generated sdkconfig: `esp_timer_get_time()`
is in IRAM (`CONFIG_ESP_TIMER_IN_IRAM`), and `vTaskNotifyGiveFromISR()` stays
there under `CONFIG_FREERTOS_PLACE_FUNCTIONS_INTO_FLASH`, which moves only
non-ISR functions. `dali_phy_tx()` reclaims a DONE state a previous frame left,
drains any stale notification before starting the timer, and loops until the
ISR's state reads `DALI_PHY_TX_DONE` rather than trusting a notification. On
timeout it stops the timer, releases the line, drains the late notice, and
returns `DALI_ERR_TIMING`. It used to return `DALI_ERR_TIMEOUT`, the code upper
layers read as a silent reply window. Not done: the IRAM-safe RX interrupt,
because of the conflict at the end of this entry.

**Events dropped in `SCHED_TX` and `WAIT_SETTLE`.** As proposed.
`sched_route_unsolicited_or_ignore()` hands any 16- or 24-bit event frame to
the subscribers in every scheduler state; the intervening-frame check inside a
live reply window is unchanged. `rx_event_unroutable` is no longer incremented
and stays in `dali_stats_t`, so the struct layout and the `stats` line keep
their shape. The `discover` event note now sums routed, unroutable and
no-subscriber events, since counting only the unroutable bucket would now
report a quiet bus.

**`dali_sched_is_quiescent()` race**, from *Smaller findings*. `SCHED_IDLE`
sets `SCHED_TX` inside the critical section that pops the transaction.

`DaliRestoreMove` was also reordered so its two enums lead. With the
identification number appended after them, the 188-move static plan grew by
2,256 B; reordered, by 1,504 B.

### Part 103 addressing encodings: what the sources say

Not changed. The evidence now points one way on both encodings, but a harmless
bus check settles the first, and addressing constants are a stack change that
waits for a go-ahead.

INITIALISE (device) — three sources, three mappings:

| Source | Devices without a short address | One device, by address | All devices |
|---|---|---|---|
| Beckhoff `Tc3_DALI`, `FB_DALI103Initialise` | `0x7F` | `0x00`–`0x3F` | `0xFF` |
| Espressif `esp_dali` documentation | `0x00` | — | `0xFF` |
| Tasmota `xdrv_75_dali.ino` | `0xFF` | — | `0x7F` |

Beckhoff is the only one that documents all three cases, and its Part 102 page,
`FB_DALI102Initialise`, gives the familiar Part 102 table instead — `0x00` all,
`2#0AAA_AAA1` one address, `0xFF` unaddressed — so the Part 103 table is a
deliberate difference, not a copy. Espressif's `0x00` is where this project's
value came from; under Beckhoff's table it selects d0. Tasmota's values are
swapped against Beckhoff's, but its "all" mode clears every device address
before sending `0x7F`, which works under either table, so its behaviour decides
nothing. python-dali defines the command and documents no parameter values.

If Beckhoff is right, `commission devices` on 2k initialises the Steinel at d0
rather than unaddressed devices, randomises it, and programs it to the first
free address — off d0, so every sensor entity keyed to it goes quiet. The
planned "clear the Steinel, then re-commission it" test would find nothing
instead: once cleared, the Steinel has no address, and `0x00` selects the
device at d0.

Device SET SHORT ADDRESS (DTR0) is fed `(a << 1) | 1`. Tasmota's define reads
`0x14 // REPEAT - DTR0 0..63` and clears by loading MASK. Beckhoff gives the
Part 103 `shortAddress` variable as `0…63, 255` with 255 as MASK, and
`FB_DALI103ProgramShortAddress` as taking `0…63, 255`; no Beckhoff SET SHORT
ADDRESS page turned up to quote, so that half is inference. Raw is the likelier
encoding.
If it is raw, `address dN set dM` writes DTR0 = 2M+1: for M < 32 the unit lands
on d(2M+1) and the verb's read-back reports the failure; for M ≥ 32 the value is
neither 0–63 nor MASK and presumably ignored. `clear` is unaffected: `0xFF`
either way.

The check changes no address: INITIALISE (device) `0x00` twice, VERIFY SHORT
ADDRESS `0`, TERMINATE. A YES means `0x00` selected the Steinel at d0, as
Beckhoff's table says; silence means it did not. Repeating with `0x7F`
(expect silence, the Steinel is addressed) and `0xFF` (expect YES) covers the
rest of the table. Change the SET SHORT ADDRESS encoding only after that, and
prove it with one `address dN set dM`, whose read-back is the test.

### The DALI PHY can disable ESPHome's pin interrupts

`dali_phy_init()` installs the GPIO ISR service with
`gpio_install_isr_service(0)` and accepts `ESP_ERR_INVALID_STATE`, so it works
whoever installs first. ESPHome's `ESP32InternalGPIOPin::attach_interrupt()`
(`esp32/gpio.cpp`, 2026.9.0) does not return the favour. It keeps a static
`isr_service_installed` flag, calls
`gpio_install_isr_service(ESP_INTR_FLAG_LEVEL3)` the first time, and on
anything but `ESP_OK` logs `attach_interrupt(): call to
gpio_install_isr_service() failed` and returns before `gpio_isr_handler_add()`.
The pin's interrupt type and enable are already set by then, so it interrupts
into a service with no handler for it.

`DaliComponent` and `GPIOBinarySensor` both return `setup_priority::HARDWARE`,
and ESPHome orders setup with a stable insertion sort, so registration order
decides. When the DALI component goes first, a `gpio` binary sensor never
updates: on ESP32 it is interrupt-driven by default (the schema falls back to
polling only for expander pins, ESP8266 GPIO16, and shared pins) and disables
its loop between interrupts. Anything else attaching a pin interrupt after
DALI's setup fails the same way. Neither tracked config has one, and this is
read from source, not reproduced. `use_interrupt: false` on the sensor is the
workaround.

The fix also decides the IRAM-safe RX item, so the options:

1. Install the RX handler after ESPHome's setup has run. ESPHome then always
   owns the service and DALI takes its accepted `ESP_ERR_INVALID_STATE` path.
   RX stays masked during flash writes, as it is today.
2. Attach RX through ESPHome's pin API. Same service, same limitation, but no
   ordering hazard by construction.
3. Upstream: have ESPHome accept an installed service. DALI could then keep
   installing first and choose `ESP_INTR_FLAG_IRAM` for everyone, which obliges
   every handler on the service, ESPHome's included, to be IRAM-safe.

## Stack review: faults where the code meets what the host suites stand in for — found 2026-09-25

A fresh read of the whole stack at `7f26fef` (`v2.0.0` plus the sample-config
pin bump), looking for bugs, edge cases, and claims in `current_status.md` that
no longer hold. No code changed and nothing touched a bus.

The core modules held up under a close read: the scheduler, the restore
planner, the commissioning walk, light write arbitration (including its
interleavings with stale readings), the snapshot codec, the CLI parsers, and
Part 103 event decoding. The findings cluster where the code meets something a
host test can only imitate: the IEC timing reference, the ESP-IDF interrupt
configuration, the blocking shell transport, other bus masters, and the network.
Nothing below is hardware-verified. Where a finding rests on my reading of an
IEC text rather than on the code, it says so and says what would settle it.

### Occupied addresses can read as free through the TCP shell

Three facts combine:

- `DaliComponent::try_claim_bus()` only raises the gate. It does not wait for
  work already queued by the refresh pump, sensor polls or light writes to
  drain. The button scan's task does (`scan_wait_for_quiescent_scheduler()`);
  none of the eight claimed shell workflows does.
- `shell_sched_sync_impl()` waits `SHELL_SYNC_WAIT_MS` = 200 ms for a single
  frame, whatever its retry budget and whatever is queued ahead of it.
- When that wait expires it returns `DALI_ERR_TIMEOUT`, the code the scheduler
  uses for a silent reply window.

QUERY STATUS to a present address answers in ~35 ms, so 165 ms of queued work
ahead of it is enough. That is not rare: `release_bus()` requests a full refresh
pass at the end of every claimed workflow, and every sensor poll that fell due
during the claim is admitted in the same loop pass (due timestamps do not
advance while paused). The next verb an operator types after `discover` is the
likeliest moment. A device-type enumeration is ~200 ms on its own. On 2k, four
Steinel sensor polls plus one refresh item is more.

When the wait expires on an occupied address, `shell_address_presence()` maps it
to `ABSENT`. `address aN set aM` then writes onto an occupied `aM`, and a
`commission` pre-scan offers an occupied address as free — a0 first, since it
is probed first. Native UART builds are unaffected: nothing else enqueues there.

Fix, in order of value:

1. Drain in `try_claim_bus()`: after raising the gate, wait (bounded, as the
   scan task does) for `dali_sched_is_quiescent()`, and refuse the claim if the
   queue does not drain. One change covers every claimed workflow.
2. Give an expired completion wait its own error, so no caller can read "we
   stopped waiting" as "the bus was silent". Presence probes and
   `scan_error_is_absent()` then treat it as unknown.
3. Size the single-frame wait from its retry budget, the way
   `dali_transport_sequence_timeout_ms()` sizes sequences.

### `restore apply` does not confirm a move before the next one depends on it

`shell_restore_apply_move()` reports transmission. A send-twice SET SHORT
ADDRESS pair that a unit silently discards reads as `OK`, and the loop moves on.
Another master can corrupt the pair and nothing here can detect a collision. In
a cycle, a staging hop that did not land is followed by the placement onto the
address it was meant to vacate. That puts two units on one address, from the
verb whose header says it never does. Quiescence is released at the end of the
planning scan, so control-device events are flowing during the apply.

Fix: after each move, probe `to` present and `from` silent, exactly as `address
set` does, and stop on anything else. For a placement, also compare the Bank 0
identification number at `to` with the snapshot entry. Consider re-quiescing for
the apply. The status file's "convergent on re-run" holds only once this is in.

### The reply window is measured from after the stop bits

`dali_phy_tx_isr()` stamps `s_last_tx_end_us` when `s_tx_half_bit_idx` reaches
the total, one half-bit after the last *stop* half-bit went out: 4 half-bits,
1.664 ms after the last data bit ended. Every attribution edge is relative to
that stamp.

My reading of IEC 62386-101:2014 is that the 5.5–10.5 ms forward-to-backward
settling time runs from the end of the forward frame's last bit, with the stop
condition inside it. That needs confirming against the standard text. If it
holds:

- `DALI_REPLY_WINDOW_OPEN_US` opens 7.16 ms after the frame, not 5.5 ms.
  Undecodable activity from conformant gear that starts between the two is
  counted `rx_undecodable_ignored`, and the window times out. That covers a
  COMPARE collision (read as NO), a contested QUERY STATUS (read as absent, so
  free), and VERIFY's MULTIPLE. The decoded edge is unaffected.
- The 1k figures were measured from the same stamp (*1k bus: gear that replies
  just before the attribution window opens*, below). 4.12–7.4 ms after "TX bus
  release" is 5.8–9.1 ms after the last data bit, inside the standard's range.
  The "non-conformant" conclusion there, and in the comment on
  `DALI_REPLY_WINDOW_OPEN_DECODED_US`, is probably a reference-point artefact.
  Those four drivers are exactly the ones whose collisions the undecodable edge
  discards.

Fix: stamp the frame end in the ISR when the first stop half-bit goes out (the
bus is released there), measure both open edges from it with their current
values, and add 1.664 ms to the close so the effective deadline is unchanged.
Leave the settle suppression where it is. Update the scheduler vectors and both
comments. Check on 1k with a narrow capture of a two-unit COMPARE.

### Part 103 addressing encodings are unverified and look wrong

`dali_protocol.md` already says the Part 103 special opcodes were "transcribed
from Espressif's `esp_dali` and are not verified against the standard text or on
a bus". Two parameter encodings built on them need checking before the P0
hardware session that plans to use them:

- `DALI_DEVICE_INITIALISE_UNADDRESSED_PARAM` is `0x00`. My understanding of IEC
  62386-103 is that INITIALISE (device) takes a raw short address (0–63 selects
  that device), `0x7F` selects devices without a short address, and `0xFF` all.
  If so, `commission devices` on 2k initialises the Steinel at d0, randomises
  it, and programs it to the first free device address. Every sensor entity
  keyed to address 0 goes quiet. The planned "clear the Steinel, then
  re-commission it" would find nothing, because `0x00` would then select a
  device that no longer exists.
- `DALI_CMD_DEVICE_SET_SHORT_ADDRESS_DTR0` is fed `(a << 1) | 1`. Part 103
  PROGRAM SHORT ADDRESS is raw (the project's notes agree), and I would expect
  SET SHORT ADDRESS (DTR0) in the same part to be raw too; the comment's reason,
  "because it reads DTR0", does not decide an encoding. If it is raw, `address
  dN set dM` lands at 2M+1, or is ignored for M ≥ 32, and a device-space
  `restore apply` misplaces units. `clear` is unaffected: 0xFF means none either
  way.

Fix: settle both from the standard text, cross-checked against an independent
implementation such as python-dali rather than `esp_dali` again. A
non-destructive bus check settles the first: on 2k, send INITIALISE (device)
`0x00` twice, VERIFY SHORT ADDRESS `0`, then TERMINATE. A YES from the Steinel
means `0x00` selected d0.

### `raw` and `raw2` bypass the commissioning policy

The console refuses the commissioning specials and SET SHORT ADDRESS,
explicitly "so the gate cannot be walked around by choosing the other
spelling". The shell's `special`, `config`, `address` and `restore apply` honour
`DALI_SHELL_ALLOW_COMMISSION`. But `raw2 A500 len=16` followed by `raw2 A700
len=16` (INITIALISE all, RANDOMISE) goes through on both. The TCP port is
unauthenticated, and `allow_commissioning: false` is the default.

Fix: one shared classifier in `dali_cli.c`, `dali_cli_raw_frame_is_commissioning()`,
covering:

- the 16-bit specials `dali_cli_special_is_commissioning()` names;
- addressed SET SHORT ADDRESS (odd address byte, opcode 0x80);
- the 24-bit Part 103 addressing specials (0xC1 0x01..0x08);
- device SET SHORT ADDRESS (instance 0xFE, opcode 0x14).

Refuse through the policy in `cmd_raw()` and in `console_raw_()`, and give the
classifier host vectors.

### The TX bit clock is not cache-safe in ESPHome builds

The native `sdkconfig.defaults` sets `CONFIG_GPTIMER_ISR_CACHE_SAFE`,
`CONFIG_GPIO_CTRL_FUNC_IN_IRAM` and related options.
`esphome/components/dali/__init__.py` sets no sdkconfig options at all. Both
generated ESPHome sdkconfigs on disk have `GPTIMER_ISR_CACHE_SAFE` and
`GPIO_CTRL_FUNC_IN_IRAM` unset. The RX handler goes through
`gpio_install_isr_service(0)`, without `ESP_INTR_FLAG_IRAM`, in both builds.

A non-IRAM interrupt is masked while the flash cache is off, which ESPHome does
for every NVS commit: light restore state, the group map, the address backup. A
commit during a transmission holds the bus at whatever half-bit it was on. The
frame is corrupted on the wire and still counted in `tx_frames_ok`, and RX edges
during a commit are lost. If the stall also trips the `dali_phy_tx()` timeout
at the wrong moment, a late DONE notification is left pending. The next
`ulTaskNotifyTake()` then returns at once and stops that frame before its start
bit, and it too is reported sent.

Fix:

- Call `add_idf_sdkconfig_option()` for `CONFIG_GPTIMER_ISR_CACHE_SAFE` and
  `CONFIG_GPIO_CTRL_FUNC_IN_IRAM` in `to_code()`.
- Register the RX interrupt as IRAM-safe, checking what happens when another
  component installs the shared ISR service first.
- In `dali_phy_tx()`, drain notifications before starting and after a timeout,
  and require `s_tx_state == DALI_PHY_TX_DONE` before reporting success.

Bench check: stream frames while forcing preference writes, and compare
`tx_frames_ok` against a capture.

### Events decoded while the scheduler is in `SCHED_TX` or `WAIT_SETTLE` are dropped

*Ignored events arrive in our gaps*, below, reads `rx_event_unroutable` as a
counter that overstates collisions. It is also lost data, outside walks too:
`sched_route_unsolicited_or_ignore()` gives such a frame to no subscriber, so
dispatch and poll-on-event never see it.

There is a deterministic path. With an event on the wire, a newly queued
frame's `dali_phy_tx()` busy-waits for it to end and then transmits.
`dali_phy_rx_process()` cannot run meanwhile, so the event completes only after
our TX, with the scheduler in `WAIT_SETTLE`. So any event that overlaps the
start of a locally queued frame is dropped. For headless dispatch, that is a
button press that does nothing.

Fix: route unsolicited 16/24-bit frames in every state, and keep the
intervening-frame invalidation for frames inside the active reply window. The
fan-out's contract (no blocking, no re-entry) already holds in any state, and
enqueueing from a subscriber is only a queue push. Host vector: an event
delivered in `SCHED_TX` and in `WAIT_SETTLE` reaches the subscribers.

### A candidate mechanism for the retry backoff

This adds to the collision reading in *Ignored events arrive in our gaps*
rather than replacing it.

`wait_for_bus_idle_before_tx()` wants 2 bit periods (1.67 ms) of idle, and the
scheduler's 22 Te spacing counts only from our own transmissions. So when a
control-device event ends while a frame is queued, that frame starts ~1.7 ms
later. That is under the 2.4 ms a DALI-2 receiver needs to see a stop
condition, and far under any multi-master forward-frame settling time. A
receiver that discards the frame produces a silent timeout.

The unit most exposed is the emitter, which has just finished transmitting:
a0, whose own QUERY NUMBER OF INSTANCES went missing on 2026-09-04. A retry
fired the instant the window closes (27 ms, longer than the Steinel's 14–21 ms
priority settling) tends to find the next event in progress and repeat the
pattern. The backoff breaks that phase.

Test: have the RX ISR keep the last edge time (it already has the timestamp),
count transmissions started less than 2.4 ms after it, and correlate that with
lost replies to present gear. If it tracks, require at least 2.4 ms since the
last observed edge — better, a proper settling time after another master's
forward frame — and re-measure without the backoff.

### Smaller findings

- `DaliComponent::load_address_backup()` calls `backup_pref_.load()` on the
  shell task. ESPHome 2026.9's `ESP32PreferenceBackend::load()` walks the
  unlocked `s_pending_save` vector, which `save()` (a `push_back`) and `sync()`
  mutate on the loop task. That is a data race with a reallocation in it. Load
  the blob once in `setup()` and serve `load_address_backup()` from
  `s_address_backup` only.
- `DaliShellServer` never sets `SO_SNDTIMEO`. A client that stops reading
  without closing, such as a laptop asleep mid-`discover`, blocks `send()`
  inside the workflow. The bus gate stays raised, and quiescence or an open
  INITIALISE window may stay in force, until lwIP gives up minutes later. The
  idle timeout is only checked between lines. Set a send timeout of a few
  seconds, treat `EAGAIN` as peer lost, and consider `SO_KEEPALIVE`.
- The 33rd light, 17th sensor and 33rd dispatch rule are dropped by
  `register_light()`, `register_input_sensor()` and `add_dispatch_entry()` with
  only a boot-time log line. An unregistered light never receives a level
  profile, so it can never transmit. Validate the counts in the schema, and size
  the light registry for 64 + 16 + 1.
- `discovery_scan_walk()` aborts the whole walk on any per-address error other
  than TIMEOUT, MALFORMED or RX_ACTIVITY. One `INTERVENED` from a coupler's
  button press ends a 45 s scan. Retry the address once; if the error persists,
  record the address as unreadable and reserved, and carry on.
- `restore_find_spare()` can stage or displace onto an address the backup
  records for a unit that is currently missing. If that unit is only unpowered,
  it comes back to a contested address. Prefer spares outside
  `dali_snapshot_used_mask()`.
- The `v2.0.0` tag's `dali-starter.yaml` and README pin `v1.3.0`; `7f26fef`
  moved them after tagging. Make the pin bump part of the release-prep commit,
  and have `release-packaging.yml` assert that a tag's starter config pins that
  tag.
- ESPHome 2026.9 pins `loopTask` to core 1 (`esp32/core.cpp`), the core
  `dali_worker_core()` gives the DALI, scan and shell tasks. Every "Core 0" note
  in the component, and the rationale in `dali_core_affinity.h`, is wrong.
  Synchronization is unaffected, since spinlocks and atomics work on one core.
  But the DALI task's busy-waits (1.67 ms per frame, 33 ms per attempt on a
  stuck bus) run at priority 10 on the loop's core. Correct the comments, and
  let the idle check use the ISR's last-edge time instead of polling.
- The TCP shell's single-frame verbs (`status`, `query`, `raw`, `config` and
  others) do not observe the scan gate, so they interleave with a button scan.
  The P0 item's "new scheduler client outside `DaliComponent`" already exists.
- `dali_sched_run()` pops under the lock but sets `SCHED_TX` after releasing
  it, so `dali_sched_is_quiescent()` can report quiescent while a popped
  transaction is about to transmit. Set the state inside the same critical
  section.
- `dali_rb_clear()` zeroes both indices. In the native build the ISRs run on
  core 0 (installed from `app_main`) and the DALI task on core 1, so a push in
  flight during `reset` can leave `head` far ahead of `tail`. Clear from the
  consumer side only, by setting `tail = head`.
- `dali_shell.h` exports `DALI_SHELL_CAPTURE_MAX` 64 and the switch-mapping and
  sensor-cache limits at 16. `dali_shell.c` uses private values of 128, 32 and
  64, and never reads the public ones.
- HA brightness maps linearly onto light output and ignores ESPHome's
  `gamma_correct` (default 2.8). A DALI light therefore sits much brighter at
  mid-slider than any other ESPHome light, and the dimmer half of the arc power
  range lives in the bottom few percent of the slider. This is a decision to
  make on purpose, not a bug.
- `devmem write` is not policy-gated, although the Part 102 memory-write
  specials are.
- The sensor poll sequence gives QUERY INPUT VALUE no retry, although
  restarting the latch is safe.
- A `backup import` blob carries no checksum, so a mistyped hex digit can
  decode as a plausible snapshot.
- `trace on` on the native CLI writes to UART0 from the DALI task. Once the
  1 KB TX buffer fills, it blocks reply handling.

### Status claims corrected

- `main` is `v2.0.0` plus `7f26fef`, not the tag itself.
- The ESPHome version the schema and compile were checked against is 2026.9.0.
  One "Not yet verified" line still said 2026.8.1.
- "The Home Assistant text surface blocks raw commissioning primitives": it
  blocks the `special` and `config` spellings, but `raw` and `raw2` are open.
- The restore's "convergent on re-run" depends on each move landing, which the
  executor does not check.

Checked and still accurate: 31/31 host suites pass; light write arbitration; the
scan gate for every component-owned producer; `discover`'s silent enumeration
failure; no addressing fault reaching Home Assistant; console `OK` meaning
queued.

## `restore` treated a contested address as free — found 2026-09-04

Found while adding `address <aN> clear`, in the module that had the strongest
claim not to have this bug. `dali_restore.h` opens by saying the plan exists so
that nothing is ever moved onto an address another unit still holds, "the
contested-address fault that nothing on the bus can undo remotely". The planner
could create exactly that.

`restore_collect_bus()` skipped every inventory entry that was not `present`.
A contested address is deliberately not `present` — the scan records
`has_undecodable_activity` and leaves the entry absent, because something
answered but nothing could be read from it. So a contested address entered the
planner's occupancy model as free, on all three routes to an address:

- as a **placement target**, if a backup entry recorded a unit there;
- as a **staging address**, borrowed to break a cycle;
- as a **displacement address**, to park a unit the backup has never seen.

The third is the worst, because it is the one the planner picks on its own
initiative. A restore run to tidy a scrambled bus could take a working,
identifiable unit and park it on top of two units already fighting over one
address — turning a two-unit collision into a three-unit one, and doing it to a
unit that had nothing to do with the fault.

`dali_commissioning.c` and `dali_device_commissioning.c` both already got this
right; their free-address masks reserve on `has_undecodable_activity` with a
comment saying why. The restore planner was written against `present` alone and
never revisited when the contested classification was added.

**Fixed** by collecting contested addresses as `reserved` rather than skipping
them, and folding `reserved` into both `occupied` (which every free-address
decision reads) and `immovable` (so a blocked move is reported rather than
stalling until the loop limit calls the plan incomplete). Each space reads its
own flag, so a contested `d7` still leaves gear `a7` movable.

Blocked moves report a new `DALI_RESTORE_CONFLICT_TARGET_CONTESTED` rather than
`TARGET_OCCUPIED`. The distinction is not cosmetic: `target occupied` sends an
operator to look up what is sitting on the address, and the answer here is that
nothing addressable is — the remedy is `address <aN> clear`, then
`commission unaddressed`, then plan again, which is the sequence the `clear`
work exists to make possible.

Seven host vectors in `test_restore_plan.c`, and `replay_and_assert_safe()` —
the helper that replays a plan and asserts no move ever lands on an occupied
address — now seeds contested addresses as occupied, which it did not before. It
would have waved this bug through. Six of the seven fail with the occupancy fold
disabled; the seventh is the over-reservation guard and passes either way, which
is the point of it.

Still unproven on a bus, for the reason everything contested is: no genuine
two-unit collision has been driven through a scan, so the input to all of this —
`has_undecodable_activity` being set by real overlapping replies — is asserted
from the standard rather than observed.

## Ignored events arrive in our gaps, not on our frames — found 2026-09-04

Retires the decisive test proposed at the end of the entry below, and re-reads
the counter that test leaned on. Neither entry below is edited.

**`TX retries` cannot see reply loss.** The test offered below assumed the
counter mostly reflects frames that had to be re-sent because something went
wrong. It does not. `sched_retry_active_step()` increments it on every reply
timeout, and a 64-address walk times out on every address where nobody lives.
`DALI_DISCOVERY_QUERY_RETRIES_LEFT` is 1, so each failing query is two attempts,
two timeouts and one retry — and the measured deltas are exactly that: 132
retries against 264 timeouts, on a **fully quiesced** walk. The predicted floor
is 59 absent addresses x 2 probes (QUERY STATUS, then QUERY NUMBER OF INSTANCES)
x 1 retry = 118; the remaining ~14 are enrichment and instance probes on the
five present devices. There is no headroom in the counter for a collision
signal, on either bus.

Two side facts worth keeping. Every one of those 132 retries pays
`DALI_REPLY_TIMEOUT_BACKOFF_US`, so ~1.5 s of each walk is backoff alone,
against 6.6 s of reply waiting (264 x 25 ms). And a reply killed by the
intervened path below increments nothing at all, so it is indistinguishable
from silence in `stats`.

**`rx_event_unroutable` does not mean the event hit us.** `SCHED_TX` is not just
the frame: the state returns early while `sched_tx_guard_active()` holds, so the
scheduler sits in TX through the whole inter-frame guard — 9.17 ms normally,
11.16 ms after a retry backoff — and then through the blocking PHY call.
`sched_can_route_unsolicited_event()` admits only `SCHED_IDLE` and
`SCHED_WAIT_REPLY`, so an event arriving during that guard is counted unroutable
even though the bus was idle and nothing collided. A sizeable share of a walk is
spent in a state that classifies events this way, most of it genuinely quiet
wire — the exact fraction is not known, since a 29 s walk is far longer than its
264 attempts account for and the surplus may be `SCHED_IDLE` between
transactions, which routes. The counter name is accurate; the scan note's
"arrived mid-walk" framing is what invites the wrong reading.

**An event that really did land in a reply window would abort the scan.** When a
foreign forward frame arrives inside the window, `s_reply_intervened` is set,
the transaction finishes `DALI_ERR_INTERVENED`, and `scan_error_is_absent()`
does not list that error — so the scan returns it and prints `Scan ERR
intervened` rather than quietly losing one address. That has never been seen, on
any walk, on either bus. The control devices are staying out of the
backward-frame slot, which is what Part 101 requires of them, and emitting into
our gaps instead. The 36 events of the 2026-09-04 walk interfered with nothing.

**The emitter is a metronome, and the walk's 36 is unexplained by it.** An idle
`capture` on 2026-09-04 (111 s, 40 events) settles what a0 actually sends:
device 0 / instance 0 emits `0x008001` every **3.000 s**, with 37 intervals all
between 2998 and 3004 ms and `event_information` fixed at 1; device 0 /
instance 1 emits `0x00840C` every 30.01 s, also with a constant payload. Both
are timers, not value reports — the lux entity reads 0.64 and never moves while
the frames keep coming. So occupancy has nothing to do with the count, which is
why "nobody was moving" and "36 events" were never in conflict. Home Assistant
sees none of this: its recorder stores only value changes.

That capture also puts 40 events over 111 s = **0.36 events/s**, matching to two
figures the 0.36/s derived independently from lifetime counters (3553 routed
plus 242 unroutable over ~2 h 56 m of uptime). The baseline is solid.

**A walk is 29 s, so the excess is real and it is about 3x.** Timed on
2026-09-04, two consecutive walks, 33 events noted on each. In 29 s the two
timers can emit at most ~10.6 frames — 9.7 lux at 3.000 s plus one occupancy at
30.01 s. The note counts only `rx_event_unroutable`, which is a *subset* of the
frames received, so 33 is a floor on how many event frames reached the wire:
**at least 3.2x the idle emission rate**, and the true multiple is higher by
whatever fraction arrived while the scheduler was idle and got routed instead.
No assumption about where the walk spends its time is needed for that bound,
which is why it is worth stating this way.

The reading that fits: a multi-master control device that keeps losing its slot
to a dense walk detects the collision and retransmits, so each timer tick
reaches the wire as three or more frames. It predicts the count scales with walk
density rather than with occupancy — and the two 29 s walks noting 33 apiece,
against 36 for a walk on the same build the same evening, is the stability that
prediction wants. It is also consistent with `Malformed frames` staying at 2
throughout: retried frames arrive intact, whereas frames aborted mid-collision
would not.

**The same session lost a query to a present device, and the code says which
one.** On the first of the two walks, a0 was detected as
`input-device(4 instances)` — so QUERY NUMBER OF INSTANCES was answered during
the walk — but the follow-up `dali_discovery_query_input_device()` failed and no
`00: 4 input instance(s) enumerated` line printed. The second walk, run
immediately after, enumerated it.

Enumeration is not one frame. It is QUERY NUMBER OF INSTANCES, then five queries
per instance — instance type, enabled, resolution, instance status, instance
error — so a0 costs **21 device-addressed queries** and a1 costs six. Of those,
**only the first can fail the call**: `query_instance_u8()` results are recorded
per instance in `instance_type_errors[]` and skipped, and the function still
returns `DALI_OK`. So the missing line means QUERY NUMBER OF INSTANCES was lost,
both attempts of its one-retry budget — the same command, to the same device,
that had answered seconds earlier in the same walk.

This is the missing-lamp failure in miniature and on the *current* build. That
it struck a0 — the emitter itself, the one device whose own event frames contend
with its own reply window — is the strongest circumstantial support the
collision reading has.

It also exposes a shell defect, independent of any of this: that failure is
silent. The enumeration loop only prints on `DALI_OK` and has no else branch, so
the operator sees a device line claiming four instances, no enumeration line,
and no error.

**A cheaper test than the pre-backoff build.** Run `discover` repeatedly on 2k
and count how often a0's enumeration line is missing; then repeat under
`quiescent on all`. If event traffic is losing queries to present devices, the
failure rate should go to zero under quiescence. That measures event-induced
query loss directly, on the build that is already flashed.

**What this does not settle.** The backoff's mechanism is untouched. The
intervened path cannot be it, since it aborts scans rather than dropping
addresses and has never fired. The collision reading in the entry below stands
as the leading candidate, with one addition: the backoff also hands the bus
11 ms of guaranteed idle per retry, which is the slot a deferring control device
needs to drain, so it may reduce that device's own retransmissions as well as
spacing ours.

**Two smaller notes on method.** `sched_trace()` fires before classification, so
unroutable events do reach `capture` as raw `rx` records — but the ring holds
128 records and a walk emits several hundred traces, so capture idle rather than
across a walk to see what the emitter sends. And bracket each walk with `stats`
on *both* sides: the 2026-09-04 session bracketed only the quiesced walk, which
is why its unquiesced deltas are unrecoverable.

**Worth adding to the firmware.** A counter on the `s_reply_intervened` path. It
is the one reply-loss mode that increments nothing today.

## The 2k "late gear" reading was event traffic — settled 2026-09-03, 22:20

Supersedes the *mechanism* conclusion of the 2026-08-13 2k diagnosis, and closes
the doubt left open at the end of *The scan's unattributed-RX note is a motion
detector* below. Neither entry is edited; both stand as they were written.

The 2026-08-13 diagnosis read ~25 `rx_ignored_outside_reply` per scan on 2k
against exactly 0 on 1k as gear answering past `DALI_REPLY_TIMEOUT_MS`, and
re-armed the retry guard with `DALI_REPLY_TIMEOUT_BACKOFF_US` on the strength of
it. The counter conflated four facts, so the reading was never separable from
three others. It is separable now.

Measured on `b64f81f` (see the verification entry of the same timestamp): three
unquiesced 64-address walks on 2k, **`rx_reply_late` = 0 on all three**. Not
"near zero" — the note that prints whenever early or late is nonzero never
printed, on any run. No control gear on the 2k bus answers past the 25 ms
window. The 2k-versus-1k split that carried the whole argument was the Steinel
at a0 emitting on four instances, which is what the 14-17 events per walk are,
and which 1k has nothing to produce.

**The fix is not in question; the story about it is.** The backoff's effect was
measured directly and independently on 2026-08-13: 8/8 scans on 2k found all
five lamps afterwards, against 2/8 before. That number stands. What cannot
stand is the explanation attached to it in the comment on
`DALI_REPLY_TIMEOUT_BACKOFF_US` in `dali_frame.h` and on
`sched_retry_active_step()` in `dali_scheduler.c`, both of which describe gear
"that answers a shade later than the timeout" still driving the bus when the
retry goes out. Nothing on this bus answers late, so the retransmission was
landing on something else.

Leading candidate, offered as inference and not as measurement: the collision
is with a Steinel event frame, and it happens twice. A 24-bit event frame is
~20.8 ms on the wire (25 bit periods at 833 µs), the walk is back-to-back TX for
minutes, and the sensor emits asynchronously on four instances. An event that begins after the TX idle guard
has been checked corrupts the forward frame mid-flight; the gear never decodes a
query, so it never replies, and the 25 ms window expires as a timeout rather
than as a late answer. Pre-fix, the retry then went out the instant the window
shut — still inside the same event burst — and died the same way, and
`scan_error_is_absent()` folded the second timeout into "absent". The backoff's
11 Te plus settle happens to clear the burst as well as it clears a straggler,
which would make it the right fix for the wrong reason.

The objection to that story, kept here so it is not re-derived: the scheduler
does not transmit onto an already-active frame, since it waits for bus idle
first. The collision therefore has to be an event *starting* during our forward
frame or reply window, not one already in progress. That is possible on an
asynchronous emitter and is consistent with the frequency, but it is narrower
than "the bus is busy".

**Decisive test, if this is worth closing properly.** Build the pre-backoff ref,
and run repeated scans on 2k under `quiescent on all`. If the missing-lamp rate
collapses from ~25% to zero with the backoff absent, event collision is
confirmed as the mechanism and the comments can be rewritten with evidence
behind them. If lamps still go missing under quiescence, the cause is something
neither entry has named yet. Until one of those runs, the honest statement is
that the backoff works and nobody knows why.

## The scan's unattributed-RX note is a motion detector — found 2026-09-03

Every `discover` on the 2k bus carried `note: N RX observation(s) fell outside
active reply attribution`, with N running 11 to 39 across the session. The note
advises inspecting timing if a known device is missing, which sends the reader
after a PHY fault. There is no PHY fault. N is a readout of whether a person is
standing in the corridor.

The mechanism is `sched_route_unsolicited_or_ignore()`. An unsolicited event
frame is routed only in `SCHED_IDLE` or `SCHED_WAIT_REPLY`
(`sched_can_route_unsolicited_event()`); anything arriving in `SCHED_TX` falls
through to `g_dali_stats.rx_ignored_outside_reply++`. A 64-address walk is
back-to-back TX for minutes, and the Steinel at a0 emits on four instances
throughout, so a large fraction of its events land in the window that counts
them as ignored.

Two independent confirmations, which is why this is recorded as settled rather
than as a theory:

- The one scan of the session run under `quiescent on all` printed **no note at
  all**. It returned on the next scan after `quiescent off all`. Silencing
  control-device events silences the counter.
- Home Assistant's recorder for the same wall-clock window:
  `sensor.2k_koridor_dali_2k_zone_2_occupancy` changed state 31 times between
  19:55 and 20:13 local, cycling `Present` / `Present + Moving` / `Unoccupied`
  every 10 to 30 seconds, with lux updating 18 times alongside. The operator
  confirms being in the room; the sensor was tracking them. The scans with the
  lowest counts (14, 16, 11) fall in the part of the session where the recorder
  shows `Unoccupied` stretches at 20:04:23, 20:10:03 and 20:11:51. The shell log
  carries no timestamps, so this is a consistent shape rather than a proof of
  alignment.

The operational consequence is worse than misleading copy. Commissioning
*requires* a human in the room — `identify` is useless unless someone is
watching the lamp blink, and it was run five times in this session. So the note
is loudest exactly when the operator is doing the work it interrupts, and
quietest when nobody is present to read it. It is anti-correlated with the fault
it claims to report.

**This counter has now been used to diagnose three different faults on two
buses, and it cannot tell them apart.** `sched_is_unsolicited_event_frame()`
accepts only 16- and 24-bit frames, so an 8-bit backward frame — a gear reply —
is never routable and always lands in `rx_ignored_outside_reply`. Four distinct
facts share the number:

1. **Early** replies from gear settling faster than the 5.5 ms window open. The
   2026-08-25 1k investigation in this file reads the deltas 58/77/113 as
   exactly this, correctly.
2. **Late** replies from gear answering past `DALI_REPLY_TIMEOUT_MS`. The
   2026-08-13 2k diagnosis reads ~25 per scan as this, and fixed the retry
   backoff on the strength of it.
3. Event frames arriving outside `SCHED_IDLE`/`SCHED_WAIT_REPLY` — this entry.
4. Undecodable observations outside a reply window, the only case the note's
   own wording describes.

The 2026-08-13 reading is the one now in question. Its discriminator was that
2k showed ~25 per scan while 1k showed exactly 0 — but 2k has a Steinel
emitting on four instances and 1k has none, which explains the same split
without any slow gear. `quiescent on all` silences control-device events and
does nothing whatsoever to gear reply timing, so a count that falls to zero
under quiescent cannot have been late gear replies. On 2026-09-03 it fell to
zero. That is a single scan and wants repeating before the 2026-08-13
conclusion is called wrong, but it is the right experiment and it points the
other way.

Note this does **not** touch the backoff fix itself, whose effect was measured
directly and independently: 8/8 scans on 2k found all five lamps afterwards
against 2/8 before. The fix works. What is in doubt is the mechanism story told
about why, and the doubt exists only because the counter conflates the
candidates.

Two fixes, both worth taking:

- Split the counter, four ways or at least three: early in-window-miss, late
  post-timeout, unroutable event, undecodable. Only the first two are timing
  signals and they point in opposite directions. Until they are separate
  numbers, every future investigation that reaches for this counter inherits
  the same ambiguity — and three already have. **Done 2026-09-03**, seven ways
  rather than three; see the unreleased-changes entry below for the buckets and
  what the scan prints now. Host-covered, mutation-checked, and not yet on a
  bus.
- Assert quiescent for the duration of a scan and release it after. The scan
  already knows which addresses are input devices — it enumerates their
  instances in the same function that prints the note. Two constraints on any
  implementation: the release must cover every exit path including the cancelled
  and errored scans, or the bus is left deaf to events; and `find switches` must
  never do it, since listening for events is that verb's entire purpose.
  **Done 2026-09-03**, both constraints kept and both covered by vectors; see
  the unreleased-changes entry below. Note the order this leaves behind: the
  bracket removes exactly the traffic the split counters were built to measure,
  so `b64f81f` — split counters, no bracket — is the only build that can still
  observe the "before" arm on the 2k bus.

## `restore` cannot stage a unit the backup has never seen — found 2026-09-03

The 2026-09-03 session ended with the operator hand-executing, in three
commands, the exact cycle-staging algorithm `dali_restore.c` implements:

    address a4 set a6      (stage the blocker out of the way)
    address a5 set a4      (recorded unit to its recorded address)
    address a6 set a5

`restore apply` would not have done this. The blocker at a4 was a driver that
had been unpowered during every previous `backup save`, so it appears in no
snapshot. `restore_match_unit()` files it as `DALI_RESTORE_CONFLICT_UNKNOWN_UNIT`
and returns NULL, at which point the caller marks its address **immovable**. The
move the operator wanted is then dropped by the blocked-move loop as
`DALI_RESTORE_CONFLICT_TARGET_OCCUPIED`. The plan comes back with zero moves and
two conflicts, and the operator is sent back to doing it by hand — which is what
happened.

The header comment justifies the immovable treatment as "a restore reverts
addressing, it does not retire units nobody recorded." That reasoning is sound
and should be kept. But staging an unrecorded unit through a *free* address is
not retiring it: it ends up somewhere reachable, addressed, and discoverable,
and the operator can then decide what it is. a6 was free for the whole session.

Proposed change: when a recorded unit's target is held by an `UNKNOWN_UNIT` and
the space has a free address, plan a staging hop for the unknown unit rather
than dropping the move. Keep the current immovable behaviour when the space is
full — there, refusing is genuinely the only safe answer — and keep it for
`UNIDENTIFIED` units, which cannot be moved safely because nothing can confirm
where they went. The distinction that matters is readable identity, not
membership in the snapshot.

This is the difference between a restore that converges after a mixed
commissioning accident and one that hands the problem back.

**Done 2026-09-04**, both constraints kept and both covered by vectors; see the
unreleased-changes entry below. One thing the proposal did not anticipate: the
displacement and the cycle hop compete for the same free address and do not
spend it the same way, so the planner has to break cycles first. Detecting that
required distinguishing a real cycle from a chain ending at a displaceable unit,
which the old "pick the first stalled move" victim search could not do.

## `address` cannot un-assign — found 2026-09-03

Faced with two units contesting a4, the operator reached for
`address a4 set none`, then `address a4 set`, and got usage text both times. The
CLI spec fixes the verb at three required tokens, and every arm requires a
parseable target argument.

The fallback used was `config-dtr0 a4 set-short-address-dtr0 255`, which is
correct DALI and did the right thing — both contesting units took the broadcast
and dropped their address, leaving them to be re-commissioned cleanly. But it
printed a bare `OK`. `config` cannot read back, and against a contested address
nothing can: that is the definition of the state. The shell had `a4: contested`
in its inventory from two commands earlier and said nothing about it.

Wanted: an `address <aN> clear` arm that owns this properly — refuses or warns
when the subject is contested in the current inventory, sends the DTR0 255
sequence atomically as `address set` already does, and verifies afterwards that
the address went silent. Clearing an address is a normal step in resolving a
collision, and it is the one address operation with no typed verb.

## No addressing fault reaches Home Assistant — found 2026-09-03

Cross-checking the 2026-09-03 session against the HA recorder turned up a gap
that the shell log alone could not show.
`sensor.2k_koridor_dali_2k_bus_status` read `OK` at 19:00 and never changed —
through the contested a4, a broadcast address wipe, INITIALISE, randomise, a
full commissioning walk, and four re-addressings. One state record for the
entire window.

That sensor is not lying. `CONF_BUS_FAULT` is documented in the component schema
as `"OK"` at boot and `"Bus stuck: N"` when the bus idle timeout fires. It is a
PHY-level liveness signal and it reported correctly.

The gap is that there is **no HA-visible signal for an addressing fault at
all**. Two fixtures sharing a short address is the one failure nothing on the
bus can undo remotely; the shell detects it, names the address, and prints the
remedy — and none of that can reach Home Assistant. Had the collision happened
while nobody was attached to the shell, nothing would have reported it. The
scan already computes `inventory->undecodable_count` and the per-address
`has_undecodable_activity` flags, so the data exists on the device at the right
moment and simply has nowhere to go.

A related, smaller instance of the same shape: `light.dali_2k_dali_group_0` has
a single state record for the whole session and never went `unavailable`. As a
robustness result that is good — the integration rode out a hostile
commissioning session without flapping. But between the commissioning walk and
the operator's `address a5 remove g0`, the freshly repowered driver came up with
`groups=[0]`, so for that stretch the g0 light entity was commanding an extra
fixture. `inventory_changed` fired on every scan; group membership is not part
of what it surfaces.

Wanted: an addressing-health text sensor fed from the scan result — a second
one, or a widened `bus_fault` reporting `"Contested: a4"` — so the fault class
that actually matters is visible from Home Assistant. Group membership changes
reaching the integration is the same fix one layer along, and is what would let
a group light entity know its own membership changed underneath it.

## Hybrid units get no pairing model — decided 2026-09-03

One physical unit can be both control gear and a control device, holding two
independent short addresses in two independent address spaces. The Steinel
sensors on the 2k bus are exactly this. The question was whether the software
should record that the two halves belong to one box, warn when a walk moves one
without the other, or try to keep the two numbers equal.

**Decision: none of that. No pairing model, and nothing is owed here.** The
entry it replaces in `current_status.md` framed this as a gap; it is not one.

Nothing in the stack needs the relationship:

- **Backup and restore** already match each space against its own Bank 0.
  Reading the two spaces on the 2k bus produced *different* GTINs and different
  identification numbers from the same physical unit — recorded in the
  `DaliDiscoveryDeviceInfo::device_identity` comment — so there is no reliable
  key to pair on even if something wanted to. A pairing table would have to be
  built from numeric coincidence, which is precisely what is not evidence.
- **Free-address accounting** keeps the two spaces separate, which is correct
  and must stay that way. Gear at numeric address 7 and a control device at
  numeric address 7 are different units, and reserving one because of the other
  would refuse addresses that are free.
- **Groups, scenes, and every control operation** are gear-space only.
- **Commissioning** is per-space by construction: the Part 102 walk touches gear
  addresses, the Part 103 walk touches device addresses, and neither can move
  the other's.

The real cross-part coupling is a *protocol* one, not an addressing one: a
control device sitting in its own addressing state can answer a Part 102
COMPARE, and control gear in an open initialise window can act on Part 103
specials, because 0xC1 is both the Part 102 ENABLE DEVICE TYPE opcode and the
first byte of every Part 103 special frame. That is handled by the TERMINATE
brackets in both walks and by quiescent-mode bracketing in the gear walk. A
pairing model would not have helped with any of it.

What the decision does cost, and is accepted: removing a unit from a site frees
its gear address and leaves the device address orphaned, with nothing connecting
the two for whoever cleans up. `discover` shows the orphan; an operator joins
them by hand. That is an operational annoyance, not a correctness defect.

One thing did come out of the review as a genuine defect, and was fixed rather
than filed: a contested *device* address was invisible at any number where
control gear answered. `dali_discovery_scan()` probes the device space only when
the gear query reports absent, so the enrichment path — the one a hybrid unit
takes — dropped `DALI_ERR_RX_ACTIVITY` from the instance-count query on the
floor. Two control devices sharing a device short address were therefore
unreportable in exactly the installation where hybrids are common.
`discovery_enrich_device()` now records it, guarded so that it never overwrites a
good device-space reading already in hand.


## 1k bus: gear that replies just before the attribution window opens

Recorded 2026-08-25 from three `discover` runs, a `capture export`, and the
group seed sweep. Sixteen control gear; four of them answer unreliably, and the
split follows the fixture type rather than the address.

| Group | Entity | Gear | Behaviour |
|---|---|---|---|
| 0, 2, 6 | `... siin` (ceiling) | a2-a12, a14 | Answer everything, every run: `LED`, v4, `groups=[N]` |
| 3 | Elutuba ledriba | a13 | Was intermittent; **fixed** by the decoded-frame window, polls via a13 |
| 7 | Köök ledriba | a15 | Was intermittent; **fixed**, polls via a15 |
| 4 | Söögituba ledriba | a1 | Was intermittent; **fixed**, polls via a1 |
| 5 | Väike koridor | a0 | **Still failing.** Answers status, version and actual level; never answers device type or groups, in any run |

Every unreliable address is a LED-strip driver or the corridor fixture; every
solid one is a ceiling fixture on a v4 DT6 driver. **They are intermittent, not
mute**: run 3 read all sixteen, including the group membership of a13 and a15
that the first two runs missed entirely. An earlier reading of this table as
"answers commands but not queries" was wrong, and so was the conclusion drawn
from it that those groups were empty.

**Root cause, from two narrow captures of `query a13 groups-0-7`.** The device
is not intermittent in any useful sense: it replies correctly every time, and the
controller discards most of those replies.

```text
tx 0x1BC0           rx 0x08  since_tx_us 12742   rejected
tx 0x1BC0 (retry)   rx 0x08  since_tx_us 12936   rejected  -> "timeout"
tx 0x1BC0           rx 0x08  since_tx_us 13120   accepted  -> "0x08"
```

`sched_observation_in_reply_window()` tests the observation's **first** edge
against `DALI_REPLY_WINDOW_OPEN_US` (5500 us), while the `since_tx_us` in a
trace or capture record is its **last** edge. A backward frame spans nine bit
periods, 7500 us, which the data confirms independently: the accept/reject
boundary lies between 12936 and 13120, so the span is 12936..13120 minus 5500,
i.e. 7436-7620. Converting each observation to its first edge gives 5242 us and
5436 us for the two rejected replies against 5620 us for the accepted one.

**a13 settles in roughly 5.24-5.62 ms, straddling the 5.5 ms window open.**
The ceiling drivers settle at 6.4-7.0 ms and clear it every time, which is why
the failure follows fixture type rather than address. IEC 62386-101 gives 5.5 ms
as the *minimum* settling time, so this gear is marginally out of spec — fast by
up to 5% — and the controller enforces that minimum strictly enough to make four
of sixteen fixtures unreadable.

This also explains the `rx_ignored_outside_reply` deltas the scan reports (58,
77, then 113 across three runs). They are these early replies being discarded,
counted once per attempt including retries. Not noise, and not a trailing
artefact of the backward frame; an earlier note in this file said both and was
wrong.

**The bus is otherwise healthy and electrically quiet.** Replies that do land
arrive 6.4-7.4 ms after TX bus release, dead centre of the 5.5-10.5 ms range with
its 7 ms nominal, and the 27 ms close is nowhere near being approached. A capture
holding the tail of a scan across addresses 38 through 63 — twenty-six
consecutive empty addresses, each probed as both control gear and Part 103
control device — contains zero RX records. No noise, no ringing on an idle line.

Consequences worth holding:

- Retries do not help, and cannot: the gear is not randomly failing, it is
  sitting on a threshold with roughly 200 us of jitter, so most attempts fall the
  same side of it. This is why the group seed sweep's per-sequence retries did
  not rescue it, and why two `discover` runs disagreed.
- Those four group entities have unreliable state readback. How much of their
  Home Assistant history is bus-confirmed and how much is optimistic command
  state cannot be separated after the fact.
- `capture` holds `SHELL_CAPTURE_MAX` = 128 records against a `discover` that
  generates roughly 1900, so a full scan can never be captured — only its tail.
  Characterising one device needs a narrow capture around a single query. Both
  captures that settled this were six records long.

**Remedy, applied 2026-08-25: a second open edge for decoded frames.**
`DALI_REPLY_WINDOW_OPEN_DECODED_US` now applies to an observation that decoded as
a complete 8-bit backward frame; `DALI_REPLY_WINDOW_OPEN_US` (5500 us, the
standard's minimum) still applies to everything else. It is derived from
`DALI_SETTLE_MS` (2000 us) rather than chosen — see below for why a hand-picked
margin does not survive contact with this bus.
`sched_observation_in_reply_window()` and
`sched_observation_can_match_active_reply()` take the distinction as a parameter,
and only the decoded-backward-frame branch of
`dali_sched_notify_rx_observation()` passes it.

The asymmetry is where the safety lives. The strict edge exists to stop
undecodable activity being read as a reply, because COMPARE maps qualified
activity to YES and so invents gear that is not there — the one error a
commissioning walk must not make. A fully decoded backward frame arriving while
a query is outstanding carries no such ambiguity: our own 16-bit transmission
cannot decode as one, ringing cannot, and another master's forward frame is
caught by the intervening-frame branch. What is left is the PHY's RX self-echo
suppression, which is exactly `DALI_SETTLE_MS`.

It was first set to a hand-picked 4500 us, and a0 overtook it within the hour —
see below. Deriving it means there is no margin left to chase.

Two host vectors in `test/test_scheduler.c` pin both halves: a decoded frame at
the measured 5242 us is accepted with no `rx_ignored_outside_reply`, and
malformed activity at the same 5242 us is still rejected and still times out.
`test_timestamped_phy_callback_rejects_early_and_late_backward_frames` moved to
the decoded edge, since that is the boundary that now applies to it. All 26
suites pass; `dali_scheduler.c` compiles clean against the ESP-IDF flag set.

**Hardware result, same day: three of the four fixed.** The seed sweep's
unseeded mask went from `0x00B8` to `0x0020` — group 5 alone — and the refresh
now polls group 3 via a13, group 4 via a1 and group 7 via a15, all three of which
had never had a bus-confirmed reading. Home Assistant published real states for
them off that readback. The sweep summary read
`walked 64 address(es), 15 answered, 49 silent`.

**a0 is the one holdout, and it does not look like the same fault.** The bus has
16 devices in 64 addresses, so 49 silent is 48 empty addresses plus exactly one
device; the six group representatives plus nine other gear account for the 15
that answered, which leaves a0. It is not intermittent in the way the strip
drivers were: across three `discover` runs it has answered QUERY STATUS, QUERY
VERSION and QUERY ACTUAL LEVEL every time it was present, and answered QUERY
DEVICE TYPE and QUERY GROUPS never — including the run where a13 and a15 both
reported their groups. A selective failure by opcode is a different shape from a
settling time sitting on a threshold.

**Resolved by a six-record capture, and it was neither candidate cleanly.** With
`status a0` and `query a0 groups-0-7` in the same capture:

```text
tx 0x0190  rx 0x00  since_tx_us 11756   settling 4.26 ms   rejected
tx 0x0190  rx 0x00  since_tx_us 11622   settling 4.12 ms   rejected -> "timeout"
tx 0x01C0  rx 0x20  since_tx_us 13348   settling 5.85 ms   accepted -> "0x20"
```

`0x20` is bit 5: **a0 is in group 5**, the entity is correctly configured, and
the group is not empty. The never-on history was a red herring. A later
`query a0 device-type` returned `6`, so it is DT6 as expected, and that is the
third opcode it had "never" answered.

So the apparent selectivity by opcode was coincidence. a0's settling time varies
from 4.12 to 5.85 ms on the same device between consecutive queries, straddling
whatever edge is set — which is what made the failures look like they followed
the command rather than the clock. At 4.12 ms it is 25% faster than the
standard's minimum. This is what moved `DALI_REPLY_WINDOW_OPEN_DECODED_US` from
a chosen 4500 us to the derived `DALI_SETTLE_MS`; any fixed margin is one sloppy
driver away from being overtaken.

Not yet re-run on the bus with the derived edge — and it may not need to be for
this installation. On the 4500 us build all seven groups now read from the bus:
group 0 via a5, 2 via a4, 3 via a13, 4 via a1, 5 via a0, 6 via a2, 7 via a15,
with no `query_address` anywhere in the YAML. a0 answered on that build too;
its 4.12 ms samples would still be rejected there, so the derived edge is about
making it dependable rather than possible.

That boot ran no seed sweep, correctly: the membership had been restored from
flash. Which is itself evidence the window change worked, because
`dali_discovery_inventory_has_complete_group_data()` returns false if any present
control gear lacks group data, and `set_group_membership_snapshot()` refuses an
incomplete snapshot. Before the change no `discover` on this bus could ever be
complete — a0, a1, a13 or a15 were always missing some — so nothing was ever
persisted and the sweep armed every boot. One complete run afterwards persisted
a verified map and the sweep has had nothing to do since. The cold-start seed is
a fallback this node has now outgrown, which is the intended shape.

A consequence for verification: the sweep will not re-run here without a flash
erase, so the "16 answered" reading is not obtainable on this node. The verified
map supersedes it anyway.

## Equal random address and mixed-device commissioning — the 2026-08-26 audit

The ordered plan as it stood when the work was scoped. Steps marked *Done* were
closed between 2026-08-26 and 2026-09-03; the design reasoning is kept because
it is what the guards in `dali_commissioning.*` and `dali_device_commissioning.*`
encode, and it is expensive to re-derive. Open items from it live in
`current_status.md` under P0, not here.

Audited 2026-08-26. What follows was the ordered plan, with the first step
already done at the time of writing.

*Equal random address.* Two gear sharing a 24-bit random value are selected,
programmed, verified, and withdrawn as one. The run ends one of two ways
depending on how the two backward frames happen to overlap: they decode, and
the run reports success with one assignment missing and two gear on one short
address; or they collide, and `dali_commissioning_verify_from_sequence()`
propagates `DALI_ERR_RX_ACTIVITY` so the run aborts with an undiagnosed bus
error *after* the duplicate has been programmed. `test_commissioning.c`'s
`test_rx_activity_means_yes_only_for_compare` pins that propagation
deliberately.

1. **Post-scan verification. Done 2026-08-26** — see the verification entry
   above. Turns the silent-success failure into a visible one with no protocol
   change. Still open within it: the failed-run path returns before any
   post-scan, which is where a collision is most likely.
2. **Detection at VERIFY. Done 2026-08-26** — see the verification entry
   above. `RX_ACTIVITY` on the VERIFY step is now `VERIFY_MULTIPLE` rather than
   an error.
3. **Recovery. Done 2026-08-26**, and simpler than the nested per-address
   INITIALISE window sketched for it. PROGRAM SHORT ADDRESS `0xFF` plus
   WITHDRAW leaves the pair unaddressed and out of the search, the address
   unconsumed, and the run continuing — so a re-run picks them up with fresh
   random addresses. The nested window remains available if in-run placement
   is ever wanted instead of asking for a second run; it is an optimisation
   now, not a requirement.
4. **Reporting. Done 2026-08-26** — `duplicate_count`,
   `duplicate_random_addresses`, `duplicate_recovery_failed`, and a progress
   event, surfaced live and in the summary on both the success and failure
   paths.
5. **Host vectors. Done 2026-08-26** — three added, three updated, mutation-
   checked.

What remains on this half: **hardware**. Nothing in it has met a bus, and the
underlying `RX_ACTIVITY` classification still has no physical collision
capture behind it — the same HIL debt the COMPARE work carries. Until then the
single-unaddressed-device operating envelope stands, and the failed-run path
still returns before the post-scan.

*Mixed device — Part 102 gear and Part 103 control devices on one bus.* Six
distinct gaps, only one of which quiescence touches.

1. **Cross-part TERMINATE bracketing. Done 2026-08-26** — see the
   verification entry above. `DALI_CMD_FRAME_24BIT_SPECIAL`,
   `DALI_CMD_DEVICE_TERMINATE`, `dali_build_device_special()`, and a
   three-send bracket around the gear walk. Host vectors only.
2. **Quiescence does not close that path. Documented 2026-08-26**, and item 1
   is what closes it. Quiescent mode suppresses a device's own bus activity —
   event frames. It does not stop the device entering addressing state on an
   INITIALISE it observed, nor answering a COMPARE it was addressed with.
3. **There is no control-device commissioning surface at all.** No device
   INITIALISE / RANDOMISE / COMPARE / SEARCHADDRH-M-L / PROGRAM SHORT ADDRESS /
   VERIFY / WITHDRAW in `DaliCommandId`, no device-space counterpart to
   `dali_commissioning`, no verb. A bus of new sensors cannot be addressed by
   this tool — that is a Cockpit job today. Project-sized, and the largest of
   the six. The encoding half is no longer part of the cost: item 1 added
   `DALI_CMD_FRAME_24BIT_SPECIAL` and `dali_build_device_special()`, which is
   generic over the command table rather than specific to TERMINATE, so each
   further device special command is a table row. What is owed is the opcode
   set, the walk, a device-space `used_mask`, and the verb.
4. **The interference is symmetric.** `0xC1` is Part 102 ENABLE DEVICE TYPE and
   the Part 103 special-command address byte, so gear in an open Part 102
   initialise window can act on the Part 103 special frames a device run emits.
   Whenever item 3 is built it must bracket with a Part 102 TERMINATE for the
   same reason — design the guard once, in both directions.
5. **Discovery's device-space blind spot. Done 2026-08-26** — the Part 103
   instance probe records `DALI_ERR_RX_ACTIVITY` as
   `has_undecodable_device_activity` and counts it in
   `undecodable_device_count` instead of dropping it as "absent". Reported as
   `dN: contested` by both `discover` surfaces. Deliberately reserves nothing:
   `dali_commissioning_used_mask_from_inventory()` stays gear-only, because the
   spaces are independent. Item 3 still needs a device-space `used_mask`, but
   there is now something to build one from.
6. **Hybrid units have no pairing model.** One physical device can be both
   control gear and control device, with two independent short addresses. The
   gear walk can move its gear address without touching its device address,
   nothing records that they belong together, and nothing warns. Relevant to
   the Steinel units specifically; see "Observed Steinel instance layout".


Since this audit: item 3 was built (`dali_device_commissioning.c/.h`, the
`commission devices` verb, `dali_device_commissioning_used_mask_from_inventory()`,
and `test_device_commissioning.c`, commit `2ac99da`) and item 4 with it — the
options struct carries `terminate_control_gear` as the mirror of
`terminate_control_devices`. Host vectors only; none of it has met a bus.

---

# Unreleased API and operator-visible changes

Moved to `CHANGELOG.md`, under *Unreleased: v3.0.0*, on 2026-10-02.
Everything listed here since `v2.0.0` is there, grouped by kind rather than by
date, with a verification label per item.

New changes go into that section as they land. At the next tag it is checked
against the tree and renamed, rather than emptied out of this file afterwards.
The lesson that prompted the move, and the rest of the release checklist, are
in `todo.md`, under *Release process*.
