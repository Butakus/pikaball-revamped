# Network play

How two machines play a match over the network: how a game starts, the protocol, the connection, how the inputs
are synchronised, and how all of it fits in the game loop.

## Contents

- [Overview](#overview)
- [Starting a network game](#starting-a-network-game)
- [Code layout](#code-layout)
- [Wire format](#wire-format)
- [Connection](#connection)
- [Match flow](#match-flow)
- [Input synchronisation](#input-synchronisation)
- [Time diagrams](#time-diagrams)
- [Integration in the game loop](#integration-in-the-game-loop)
- [Limitations and future work](#limitations-and-future-work)

## Overview

Network games use **deterministic lockstep with rollback**:

- Both machines run the full game simulation. Only the players' inputs travel over the network, never the game state.
- A frame of the match is a **tick**, and it needs the inputs of *both* players. If the other player's input hasn't
  arrived, the machine waits for it a little (10 ms), then predicts it and runs the tick anyway. When the real input
  arrives and differs, it goes back and simulates those ticks again (rollback).
- The simulation is deterministic: the physics uses integer math only, and its random numbers come from its own
  generator, seeded with a value both machines share. The same inputs give the same game on both machines.
- What doesn't affect the match can differ between the machines: clouds, waves, music, the stats line (F3).

| Role | What it does |
|---|---|
| **Host** | Listens on a UDP port, accepts the first guest, and chooses the match setup: random seed, input delay, speed, points to win, and the side it plays on. |
| **Guest** | Joins the host and plays on the other side. |

The transport is **UDP**: datagrams can be lost, duplicated or reordered. Instead of a reliable stream like TCP,
every input message carries all the inputs the other machine hasn't acknowledged yet (a GGPO-style window). A lost
message is repaired by the next one, and nothing is retransmitted on a timer.

## Starting a network game

From the main menu, choose **En red**. The network menu is drawn over the main menu:

| Row | Who | Meaning |
|---|---|---|
| Partida | Both | **Crear** hosts a game, **Unirse** joins one. |
| Lado | Host | The side the host plays on. |
| Direccion | Guest | The host's address: `a.b.c.d` or `a.b.c.d:port` (IPv4 only), typed with the keyboard. |
| Empezar | Both | The host starts waiting for a guest, the guest connects. Enter on Direccion also starts. |

- Games hosted from the menu use UDP port **7069** (`net::default_port`, "pi" in ASCII hex), and an address typed
  without a port goes to that port. The host's waiting screen shows its address, with the port only if it isn't
  the default one.
- Menu games use no input delay: rollback hides the latency. The delay may be chosen automatically in the future
  (from the ping, or for internet games).
- If the game can't start (an invalid address, or the port is in use), a message says so.
- Esc goes back: from the network menu to the main menu, and from a network game to the network menu.

The command line starts a network game too, skipping the intro and the menus (handy for testing). A game started
this way goes back to the intro when it ends.

```bash
# Host on the default UDP port (7069), playing on the left, without input delay
pikaball_revamped --host --side left --delay 0

# Join it
pikaball_revamped --join 192.168.1.10

# The same on another port
pikaball_revamped --host 7100
pikaball_revamped --join 192.168.1.10:7100
```

| Option | Who | Meaning |
|---|---|---|
| `--host [port]` | Host | Listen on this UDP port (1–65535, default 7069). |
| `--join <address[:port]>` | Guest | Join the host at this address (name or IPv4) and port (default 7069). |
| `--delay <0-1>` | Host | Input delay in ticks (default 0). See [Input delay](#input-delay). |
| `--side left\|right` | Host | The side the host plays on (default left). |

Either way, the game shows a black screen while it waits for the other machine, and starts the match as soon as
both are connected. The speed and points come from the host's options menu.

## Code layout

The network code is its own library (`pikaball_revamped_net`), in `include/pikaball/net/` and `src/net/`.
Only `UdpTransport` uses Asio, so the rest is tested without sockets.

| Class | File | Role |
|---|---|---|
| Protocol functions | `protocol.hpp` | Encode and decode every message. Pure functions. |
| `UdpTransport` | `udp_transport.hpp` | A non-blocking IPv4 UDP socket (standalone Asio): sends to the peer, receives from anyone, waits for a datagram with a timeout. Also `find_local_address()` and `parse_peer_address()`. |
| `Connection` | `connection.hpp` | Handshake, keep-alive, timeout, Bye, and the ping (Ping/Pong). Owns the match setup. Queues the Input messages it receives. |
| `NetworkSession` | `network_session.hpp` | The inputs of one match: local and remote inputs, input delay, window and ack, predictions, state checks. No sockets. |
| `TimeSync` | `time_sync.hpp` | Measures how far this machine runs ahead of the other one, and how much to slow down. Owned by the session. |
| `NetworkMatch` | `network_match.hpp` | The `Match` of a network game: runs each tick with the session's inputs, keeps snapshots, rolls back after a wrong prediction. No sockets. |
| `Game` | `src/game.cpp` | Drives the connection and the matches from the game loop: network menu (`NetworkMenuView`), waiting, rematch, leave, host settings, messages (`MessageView`). |

The per-tick input of one player is a `SideInput` (`input.hpp`): its `PlayerInput`, a pause toggle, and (host
only) the match settings. The session combines both players' `SideInput` into one `TickInput`, the only input the
synchronised part of the game reads.

## Wire format

All multi-byte values are **little-endian**. Every datagram starts with a 2-byte header:

| Offset | Size | Field | Value |
|---:|---:|---|---|
| 0 | 1 | Protocol id | `0xB0 \| version`: a fixed pattern in the high 4 bits, the protocol version in the low 4 (`1`, so `0xB1`). |
| 1 | 1 | Message type | `1` Hello, `2` Welcome, `3` Bye, `4` Input, `5` Ready, `6` Ping, `7` Pong. |

A datagram with another protocol id (unrelated traffic, another version of the game) or an unknown type is dropped,
so machines with different versions can't connect. The version stays `1` during development, even when the messages
change: both machines must run the same build.

### Hello (guest → host), 2 bytes

Only the header. The guest asks to join.

### Welcome (host → guest), 10 bytes

The host accepts the guest and sends the match setup (`MatchSetup`).

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 2 | Header | Type `2` |
| 2 | 4 | `seed` | Seed of the physics random numbers. New for every guest. |
| 6 | 1 | `input_delay` | Ticks between reading a local input and applying it, 0–1 (`max_input_delay`). |
| 7 | 1 | `speed` | Speed at the start (`SpeedOptionSelection`: 0 slow, 1 medium, 2 fast), 0–3. |
| 8 | 1 | `win_score` | Points to win at the start, 1–15. |
| 9 | 1 | `host_side` | `0` left, `1` right. The guest plays on the other side. |

A Welcome of another size, or with a value out of range, is invalid.

### Bye (either way), 2 bytes

Only the header. The sender is leaving: it quit the game, or its player left the network game.

### Input (either way), 12 + 2·n bytes (+ 8 with a state check)

A window of consecutive inputs of the sender's player, its ack, and its newest state check.

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 2 | Header | Type `4` |
| 2 | 1 | `match` | Number of the match on this connection: `0`, then one more for each rematch (wrapping after 255). Messages of another match are ignored. |
| 3 | 4 | `received` | The ack: the sender holds every input of the *receiver* below this tick. |
| 7 | 4 | `first_tick` | Tick of the first input in the window. |
| 11 | 1 | `count` (n) | Number of inputs, 0–64 (`max_inputs_per_message`). |
| 12 | 2·n | `inputs` | One 16-bit `SideInput` for `first_tick`, `first_tick + 1`, … |
| 12 + 2·n | 4 | `check.ticks` | Optional (see [State checks](#state-checks)): the sender's match after this many ticks… |
| 16 + 2·n | 4 | `check.hash` | …has this `Match::state_hash()`. |

Invalid if `count` is over 64, the size isn't `12 + 2·count` or `20 + 2·count`, or an input is invalid. The largest
message has 148 bytes; on a healthy link it carries 1 or 2 inputs and the check (22–24 bytes).

### Ready (either way), 9 bytes

After a match, the sender's player asked for a rematch. Sent every **100 ms** (see [Match flow](#match-flow)).

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 2 | Header | Type `5` |
| 2 | 1 | `match` | Number of the match to play. |
| 3 | 4 | `seed` | Seed of the new match. Only the host's is used. |
| 7 | 1 | `speed` | Speed at the start of the new match. Only the host's is used. |
| 8 | 1 | `win_score` | Points to win at the start of the new match, 1–15. Only the host's is used. |

### Ping and Pong (either way), 6 bytes each

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| 0 | 2 | Header | Type `6` (Ping) or `7` (Pong) |
| 2 | 4 | `time` | Ping: the sender's clock in microseconds (wrapping every 71 minutes). Pong: the Ping's `time`, echoed. |

See [Ping and keep-alive](#ping-and-keep-alive).

### SideInput, 16 bits

| Bits | Field | Values |
|---|---|---|
| 0–1 | Horizontal direction | `0` none, `1` left, `2` right (`3` invalid) |
| 2–3 | Vertical direction | `0` none, `1` up, `2` down (`3` invalid) |
| 4 | Power hit | `1` pressed on this tick |
| 5 | Pause toggle | `1` pressed on this tick |
| 6 | Settings | `1` in every input of the host (bits 7–12 hold its current settings), `0` in the guest's |
| 7–8 | Speed | `SpeedOptionSelection`. `0` without bit 6. |
| 9–12 | Points to win | 1–15 (`0` invalid). `0` without bit 6. |
| 13–15 | Reserved | Must be `0`, or the input is invalid |

## Connection

`Connection` handles the handshake and the liveness of the link. `update()` reads every waiting datagram and checks
the timeout; the game calls it on every step and whenever a datagram arrives.

```mermaid
stateDiagram-v2
    direction LR
    state Host {
        state "Connected" as Connected_H
        [*] --> Waiting
        Waiting --> Connected_H: valid Hello (new seed)
        Connected_H --> Waiting: Bye, or 5 s silent
    }
    state Guest {
        state "Connected" as Connected_G
        [*] --> Connecting
        Connecting --> Connected_G: Welcome
        Connected_G --> Disconnected: Bye, or 5 s silent
    }
```

| State | Who | Meaning |
|---|---|---|
| `Waiting` | Host | Listening, no guest yet. |
| `Connecting` | Guest | Sending Hello until the host answers. No timeout. |
| `Connected` | Both | Both machines have the match setup. Inputs can be sent. |
| `Disconnected` | Guest | The host left or stopped answering. Final: a new `Connection` is needed. |

### Rules

- **Peer.** A waiting host accepts the first machine that sends a valid Hello, and ignores datagrams from any other
  address. It draws a new seed for each guest.
- **Handshake.** The guest sends Hello every **100 ms** while connecting. The host answers every Hello with a
  Welcome, so a lost Hello or Welcome is repaired by the next Hello. A connected guest ignores Welcomes (a late or
  duplicated one can still arrive).
- **Timeout.** Any valid message from the peer is a sign of life. After **5 s** without one, the connection closes.
- **Bye.** Sent when the program quits or the player leaves. It closes the other side at once; a lost Bye is covered
  by the timeout.
- **Closing.** The host goes back to `Waiting`, ready for a new guest. The guest goes to `Disconnected`. Queued
  inputs, the peer's Ready and the ping are cleared. `disconnect_reason()` tells whether the peer left (Bye) or timed
  out, for the message on the screen.
- **Inputs** are only sent while `Connected`. Received ones are queued, also while the guest is still connecting:
  the host's first inputs can overtake its Welcome.

### Ping and keep-alive

- Once connected, the game sends a Ping every **250 ms** (`send_ping()`), and each machine answers the other's Pings
  with a Pong as soon as it reads them. `ping()` is the median of the last **8** round trips (2 s), so a single late
  one doesn't show. It's shown with F3 and in the log.
- A round trip includes the time until each machine reads the datagram. So the game sends its Pings when it starts
  sleeping between frames, and listens to the socket while it sleeps (see
  [Blocking on the socket](#blocking-on-the-socket)): the Pong is read as soon as it arrives.
- **Keep-alive:** `update()` also sends a Ping if none was sent for **1 s** (the game skips the sleep while
  stalled). So both machines hear from each other at least once per second, also between matches.
- The time is the sender's own clock, echoed back: the clocks of the two machines don't need to agree, and the
  unsigned subtraction is right even when the clock wraps. A round trip over 5 s is dropped.

## Match flow

`Game` drives the matches of a connection. The screens show short messages in Spanish, in a dark box (`MessageView`).

```mermaid
stateDiagram-v2
    direction LR
    NetworkMenu --> NetworkWaiting: Empezar
    NetworkWaiting --> VolleyGame: connected (match 0)
    VolleyGame --> NetworkRematch: the match ends (a confirmed tick), or the matches differ
    NetworkRematch --> VolleyGame: both pressed Enter (match n + 1)
    VolleyGame --> NetworkWaiting: host - the guest left or was lost
    NetworkRematch --> NetworkWaiting: host - the guest left or was lost
    VolleyGame --> NetworkNotice: guest - the host left or was lost
    NetworkRematch --> NetworkNotice: guest - the host left or was lost
    NetworkNotice --> NetworkMenu: after 4 s, or Enter
    NetworkWaiting --> NetworkMenu: Esc
    VolleyGame --> NetworkMenu: Salir (options menu)
    NetworkRematch --> NetworkMenu: Salir (options menu)
```

Games started from the command line go to the intro instead of the network menu.

- **Waiting** (`NetworkWaiting`): the host shows "waiting for another player" and its address and port
  (`find_local_address()`: the interface with the default route; only the port if there is none). The guest shows
  "connecting to" the host. After a guest left, the host also shows why.
- **Rematch** (`NetworkRematch`): the last frame stays on the screen with "Enter: rematch" and "Esc: options".
  Enter sends **Ready** for the next match number every 100 ms and shows "waiting for the rival"; the other player
  sees "the rival asks for a rematch".
  - The host's Ready carries the seed and settings of the new match; the guest's are ignored.
  - The host starts the new match when it has the guest's Ready (or already gets inputs of the new match). The
    guest starts it with the host's Ready. Both keep sending Ready until the other's first input of the new match.
  - Until then, each machine keeps sending the inputs of the finished match every 2.5 ms: the other may still need
    the last ones to confirm the final tick.
- **Leave**: the options menu (Esc) of a network game has a last row, **Salir**. It sends Bye and closes the
  connection (the host stops hosting). The other machine shows "the other player left": the host waits for a new
  guest, the guest shows it for 4 s (`NetworkNotice`). A lost connection shows "the connection was lost".
- **Host settings**: during a match, the host can change the speed and points in the options menu (while paused).
  Every host input carries them (bits 6–12), and `Match::advance` applies them on that input's tick on both machines,
  also while paused. A predicted input keeps the last settings, and a rollback applies them on the right tick. The
  frame rate follows the speed of the match. On the guest, those rows are dimmed and show the host's values. Between
  matches, the host's changes are for the next match. The first ticks of a match (up to the input delay) use the
  settings of the Welcome or of the host's Ready.

## Input synchronisation

`NetworkSession` lives for one match. It holds this machine's inputs (`local_inputs`, scheduled ahead by the input
delay) and the other's (`remote_inputs`, in order, without gaps), both indexed by tick. Each step in a match:

1. `add_local_input()` schedules the keys just read for tick `current_tick + D`.
2. `make_message()` builds the Input message, and the game sends it.
3. The tick runs with `input(tick)` when the remote input is there, or after waiting up to 10 ms for it with a
   prediction. Only with 8 ticks predicted already does the step **stall**: no simulation, no drawing (see
   [Integration in the game loop](#integration-in-the-game-loop)).

`current_input()` places the two inputs on their sides of the field. The pause toggle is the OR of both: either
player can pause, and both machines pause on the same tick.

Only one input is scheduled per tick. If the next tick's input is already scheduled, power hit and pause presses are
kept for the following one, so a short press is never lost. Directions are held keys, read again on the next tick.

### Input delay

An input read at tick `t` is applied at tick `t + D`. The first `D` ticks are idle for both players. While the input
travels, the machine runs the ticks it already has, so a one-way latency up to about `D` ticks causes no wait or
prediction. The price is `D` ticks of input lag (40 ms per tick at medium speed), even on a perfect network.

- `D = 0` (the menu's, and the default): no added lag. Every tick needs the other's input of that same tick, so the
  machine whose frames start first waits a little on every tick (see [the diagram](#delay-0-on-a-lan)).
- `D = 1` (command line only): hides up to a tick of one-way latency, for 40 ms of lag.

`D` is limited to 0–1 (`max_input_delay`, also checked in the Welcome). In LAN tests `D = 0` felt best, and `D = 2`
(80 ms of lag) was too much, even for internet play: rollback handles the latency instead.

### Window and ack

Each Input message carries **every local input the other machine hasn't acknowledged**, oldest first, up to 64,
and our ack (the number of remote inputs we hold).

- The window starts at the last ack received. On a healthy link it holds 1–2 inputs; when messages are lost, it
  grows, and the next message that arrives repairs everything.
- The ack only grows (an old, reordered message doesn't move it back), and is capped at the inputs actually sent.
- The receiver appends only the inputs that continue its list. Inputs it already holds (duplicates, reordered
  messages) are skipped. The window starts at the receiver's ack, so it never leaves a gap.
- With more than 64 unacknowledged inputs, the first 64 are sent, and the rest as soon as the ack moves (only after
  a stall longer than the timeout, which closes the connection anyway).

A message is sent for each new local input (once per tick), and every **2.5 ms** while waiting for the other
machine's input, in case the last one was lost.

### Prediction and rollback

A tick can run as soon as the local input is known, up to `N = 8` ticks past the last remote input
(`max_prediction`: 320 ms at medium speed, enough for WiFi lag spikes). Beyond that, the machine waits, as in plain
lockstep. (`max_prediction = 0` is plain lockstep, used by some tests.)

It first waits up to **10 ms** for the remote input. On a good network it arrives within that time, so nothing is
predicted and nothing jumps: prediction is only for inputs that are really late.

- **Prediction:** the remote player keeps the directions of its last known input. Power hit and pause are predicted
  as not pressed. At the start of a match, the prediction is idle.
- **Checking:** `input(tick)` records each prediction it hands out, and compares it with the real input when it
  arrives. `take_misprediction()` returns the earliest wrong tick.
- **Rollback:** `NetworkMatch` keeps a copy of the `Match` (a few hundred bytes) and the events before every tick
  that can still change (at most `N + 1`). After a wrong prediction, it restores the copy from before that tick and
  runs the ticks again, with the real inputs where they arrived and new predictions for the rest. The screen then
  shows the corrected state: the remote Pikachu (and the ball, if a hit was missed) jumps to where it really is.
- **Confirmed ticks** (`confirmed_ticks()`) have both real inputs and never change. The game-over music and the end
  of the match only happen on a confirmed tick, so both machines end the match after the same tick.
- **Sounds** play when a tick first runs. A sound that only appears after a correction plays late (a few ticks at
  most); one already played isn't repeated; one from a wrong prediction can't be taken back.

Prediction adds nothing to the messages: the window and ack carry everything it needs.

### Time sync

Both machines run at the same frame rate, but they start the match at slightly different instants, and a slow frame
puts a machine behind for good (the frame schedule doesn't catch up). The machine ahead then gets the other's inputs
late, and predicts on most ticks. `TimeSync` keeps the two schedules together, in two parts. Neither adds anything
to the messages.

**Whole ticks:**

- **Margins:** each time it schedules an input, a machine counts the remote inputs it holds beyond the ones it needs
  (`remote − local + D`, negative when predicting). It derives the other machine's margin from that machine's last
  message (`received − (first_tick + count) + D`).
- **Offset:** if this machine is `k` ticks ahead, its margin is about `k` lower and the other's `k` higher. The
  difference, averaged over 32 ticks, gives `2k`; the latency cancels out.
- **Correction:** at least 1 tick ahead, the machine makes its next frames longer (`take_frame_stretch()`, applied
  by `Game`) until it has given back the offset minus half a tick. Each frame is at most 10% longer, 20% when 3 or
  more ticks ahead (after a freeze). The machine behind does nothing.
- **Stalls:** when no new input arrives from the other machine for 3 ticks, the measurement in progress is dropped
  and starts again when its messages come back, so it never mixes the offsets before and after a freeze. A 300 ms
  freeze is corrected in about 3 s.

**Below a tick (fine sync):** the waits for the remote input measure the offset to the millisecond. If the host
runs `d` ms before the guest and a message takes `L` ms, the host waits `d + L` and the guest `L − d` (or nothing).

- **Rule:** if the shortest wait of the last 8 ticks is over **2 ms**, and the other machine had no wait on at least
  one of them, this machine runs too early: its next frame is longer by that wait minus 2 ms, at most 2 ms
  (`record_wait()`).
- **Result:** the machine ahead settles with the other's input arriving about 2 ms after its tick starts: it waits
  2 ms per tick, inside the frame, and nothing is predicted. The shortest of 8 waits ignores jitter.
- **High latency:** when both machines wait on every tick (a few ms each way), moving the schedules can't help, and
  the "other had no wait" condition stops both. From about 5 ms each way, one machine can end up near the 10 ms limit
  and predict now and then (see [Limitations](#limitations-and-future-work)).

When both parts ask for a longer frame, the larger one is used. With `D = 1` the machines rarely wait, so the clock
drift between them (about 0.2% in a test) adds up to a tick every 15–20 s, which the whole-tick part corrects.

### State checks

Both machines must have exactly the same match. A bug, or builds that compute something differently (another
compiler or platform), would make them drift apart silently. The state checks detect it:

- Every 16 confirmed ticks (`check_interval_ticks`), `NetworkMatch` hashes its match (`Match::state_hash()`: FNV-1a
  over every field, including the physics and the random numbers, as 64-bit little-endian values, so it's the same
  on every platform). Predicted ticks aren't hashed: they could still change.
- Every Input message carries the newest check, so a lost one is repaired by the next.
- The session compares the other machine's check with its own of the same tick (it keeps its last 32), and reports
  the first difference (`state_mismatch()`). The difference started at most 16 ticks before.
- **The match ends:** each player would see a different game, so the game ends the match and goes to the rematch
  screen, with "Las partidas no coinciden" (the matches don't match). It's checked at the start of every step, so a
  machine stalled waiting for inputs ends it too. It's logged as an error: `The two machines' matches differ! Found
  by the state check after tick 15 (checked every 16 ticks). The match ends.`
- **The other machine** finds it too: on the rematch screen, the machine that ended the match keeps sending its last
  Input message, with its state checks. The rematch starts a new match from the same state on both machines.

The difference isn't repaired. Repairing it would need the host to send its whole match to the guest, and the guest
to load it and simulate its ticks again; it was left out, as no test has ever shown a difference.

## Time diagrams

Host (H) and guest (G) at medium speed (40 ms per tick). `I(t)` is an Input message whose window ends at tick `t`;
`ack=n` means "I hold your inputs below tick `n`".

### Handshake and match start

The host starts the match when it accepts the guest, and the guest when it gets the Welcome: both at tick 0, from
the same state. Here the first Welcome is lost.

```mermaid
sequenceDiagram
    participant H as Host
    participant G as Guest
    G->>H: Hello
    Note over H: Accept G, new seed<br/>Connected: start match (tick 0)
    H--xG: Welcome (lost)
    H->>G: I(D) ack=D
    Note over G: Queued: not connected yet
    Note over H: Predicts G's inputs, up to 8 ticks
    G->>H: Hello (100 ms later)
    H->>G: Welcome (seed, delay, settings, side)
    Note over G: Connected: start match (tick 0)<br/>Uses the queued input
    G->>H: I(..) ack=D+1
    Note over H: Checks its predictions (rolls back if wrong)
    loop While connected (every 250 ms; at least every 1 s)
        H->>G: Ping
        G->>H: Pong
        G->>H: Ping
        H->>G: Pong
    end
```

### Delay 0 on a LAN

With `D = 0` the input of tick `t` is never there before tick `t` starts. The machine whose frames start first waits
for the other's message on every tick, inside its frame, and wakes up when it arrives; the other finds the input
already there. Both keep exact 40 ms frames.

At the start the schedules can be far apart: the machine ahead waits 10 ms, then predicts. The fine sync then makes
its frames a bit longer, until the other's input arrives about 2 ms into its tick.

```mermaid
sequenceDiagram
    participant H as Host
    participant G as Guest
    Note over H: Tick 0: read keys, send
    H->>G: I(0) ack=0
    Note over H: No G input: wait 10 ms,<br/>predict it, simulate, draw
    Note over G: Tick 0 (15 ms later): read keys, send<br/>Has H(0): simulate, draw
    G->>H: I(0) ack=1
    Note over H: Prediction right: nothing to correct.<br/>The fine sync makes its next frames longer
    Note over H,G: Some ticks later
    Note over H: Tick n: read keys, send, wait
    H->>G: I(n)
    Note over G: Tick n: has H(n): simulate, draw
    G->>H: I(n)
    Note over H: Wakes up after ≈ 2 ms: simulate, draw.<br/>Next frame still 40 ms after this one
```

### A burst of losses

The window grows while the ack doesn't move, and one message that gets through repairs everything. Meanwhile the
guest predicts the host's inputs; it only stalls 8 ticks past the last input it has. A single lost message is the
same, with a window of two.

```mermaid
sequenceDiagram
    participant H as Host
    participant G as Guest
    H--xG: I(12) [12]
    H--xG: I(13) [12, 13]
    H--xG: I(14) [12, 13, 14]
    Note over G: Ticks 12–14 without H's input:<br/>predict them, keep playing
    G->>H: I(..) ack=12
    H->>G: I(15) [12, 13, 14, 15]
    Note over G: Appends 12–15. H changed direction at 13:<br/>back to the snapshot before 13, run 13 and 14 again
    G->>H: I(..) ack=16
    Note over H: The window now starts at 16
```

### Match end and rematch

```mermaid
sequenceDiagram
    participant H as Host
    participant G as Guest
    Note over H,G: Both end the match after the same confirmed tick:<br/>rematch screen, still sending the finished match's inputs
    Note over G: Enter
    G->>H: Ready(1) (every 100 ms)
    Note over H: "The rival asks for a rematch"
    Note over H: Enter: seed and settings of match 1.<br/>Has G's Ready: start match 1
    H->>G: Ready(1, seed, settings)
    H->>G: I(match 1, ...)
    Note over G: Has H's Ready: start match 1
    G->>H: I(match 1, ...)
    Note over H,G: Each stops sending Ready at the other's first input of match 1
```

If a machine crashes or the network fails, the other one ends the match after the 5 s timeout. Until then it
predicts up to 8 ticks, then stalls.

## Integration in the game loop

SDL calls `SDL_AppIterate()` in a loop: one `Game::step()`, then `Game::sleep()` for the rest of the frame
(`get_frame_duration()` minus the time the step took). The frame is 50, 40 or 33 ms depending on the speed; after a
step that gave up waiting for the other machine it's 0, so the next step retries at once.

The synchronised part is the `Match` (`include/pikaball/match.hpp`): physics, score, rounds and pause. It only
changes in `Match::advance()`, from the tick's `TickInput`, and has no views or SDL: the volley view draws each frame
from `Match::frame()`, and the tick's sounds come back as events. A `Match` is a plain value, so a copy is a complete
snapshot. Everything else is local: menus, the stats line, sounds and music, clouds and waves.

```mermaid
flowchart TD
    start(["SDL_AppIterate"]) --> update_net
    subgraph step ["Game::step()"]
        update_net["update_network()<br/>Connection::update: read datagrams,<br/>Hello / keep-alive Ping, timeout"]
        update_net --> state_change{"Connection<br/>state changed?"}
        state_change -- "Connected" --> start_match["start_network_match()"]
        state_change -- "Waiting / Disconnected" --> end_match["end_network_match()"]
        state_change -- "no" --> route
        start_match --> route
        end_match --> route
        route["Queued Input messages<br/>to the NetworkMatch"]
        route --> events["compile_events()<br/>read the keyboard"]
        events --> in_match{"In a<br/>match?"}
        in_match -- "no" --> present
        in_match -- "yes" --> schedule["add_local_input()<br/>for tick + D"]
        schedule --> send{"New input, or<br/>2.5 ms since<br/>last send?"}
        send -- "yes" --> do_send["Send Input message"]
        send -- "no" --> ready
        do_send --> ready{"Remote input<br/>of the tick?"}
        ready -- "yes" --> advance
        ready -- "no, can predict" --> waited_predict{"Waited<br/>10 ms?"}
        waited_predict -- "yes" --> advance
        waited_predict -- "no" --> wait_socket
        ready -- "no, 8 predicted" --> waited{"Waited<br/>2 ms?"}
        waited -- "no" --> wait_socket["Wait on the socket<br/>(wakes up on a datagram),<br/>update_network()"]
        wait_socket --> send
        waited -- "yes" --> stall["Give up: no simulation,<br/>no drawing"]
        advance["NetworkMatch::advance()<br/>roll back if needed, run the tick"]
        advance --> render["Draw Match::frame(),<br/>play the tick's sounds"]
        render --> present["Menus, stats line,<br/>present"]
    end
    stall --> done(["Next step at once"])
    present --> sleep["Game::sleep(): send a Ping if due,<br/>listen to the socket until 2 ms<br/>before the next step, then precise sleep"]
    sleep --> done2(["Next step"])
```

### Waiting inside the step

After sending its input, the step waits for the other machine's input of the tick, blocking on the socket
(`Connection::wait_for_datagram()`), so it wakes up as soon as a datagram arrives.

- **Before predicting** (up to 10 ms): the wait is part of the step's time, so the sleep after it is shorter and
  the next frame starts on time. The tick is drawn a little late, but the frame rate stays exact.
- **With 8 ticks predicted** (up to 2 ms): if the input doesn't come, the step gives up without simulating or
  drawing. The step that finally runs the tick restarts the frame schedule, which puts this machine behind the other
  one: the two stay in step, and there's never a burst of late frames to catch up. The short limit keeps the window
  responsive (SDL reads events between steps); a long stall is many short steps, showing the last frame.

The menu keys read by a step that gives up are kept for the next step that runs. Gameplay presses (power hit,
pause) are kept by the session for the next scheduled input.

### Blocking on the socket

The socket is non-blocking and only used from the main thread: no network threads, no locks. Two things block on
it, and both handle every datagram as soon as it arrives:

- The wait for the other's input inside the step (above).
- `Game::sleep()`, between frames: in a network game it sends a Ping if due, then waits on the socket until 2 ms
  before the next step, handling whatever arrives (Pongs, Pings, inputs). The last 2 ms are a precise sleep, as the
  socket wait can wake up late on some systems. Like GGPO's `ggpo_idle()`, it uses the spare time of the frame.

So a datagram only waits while the step itself runs (1 to 3 ms of the 40 ms frame).

| Moment | Network action |
|---|---|
| Every step, and every datagram while waiting or sleeping | `Connection::update()`: read datagrams, answer Pings. Guest: Hello every 100 ms while connecting. Both: a keep-alive Ping if none for 1 s. |
| Sleep between frames | A Ping every 250 ms. |
| In a match, after reading the keys | The Input window when a new input was scheduled, and every 2.5 ms while waiting. |
| Connected | Start match 0. |
| After a match | The finished match's Input window every 2.5 ms; Ready every 100 ms after Enter, until the other's first input of the new match. |
| Leaving, or quitting | Bye. |

### The log

During a match, the game logs one line per second (debug builds only; release builds only show warnings and errors):

```text
Network: ping 3.1 ms, 25.0 ticks/s (+0 slow motion), waited 25 of 25 (total 48.6 ms, max 2.0 ms, 0 long), 0 rollbacks (0 ticks again, up to 0 predicted), 0.50 ticks ahead (slowed 0.0 ms), 6 checks matched
```

- **Ping:** the median round trip (F3 shows it too).
- **Ticks/s** leaves out the slow motion ticks after a point (5 per second on purpose), counted apart.
- **Waited:** ticks that waited for the other's input, the total and longest wait. With `D = 0` on a LAN, the
  machine ahead waits about 2 ms per tick. A long wait gave up the step.
- **Rollbacks:** corrections, ticks simulated again, and the most ticks predicted at once.
- **Ticks ahead / slowed:** the last whole-tick measurement of the time sync, and the time added to the frames.
- **Checks matched:** state checks that matched since the start of the match. A mismatch is logged apart, as an
  error, also in release builds.

## Limitations and future work

- **Differences end the match.** They aren't repaired (see [State checks](#state-checks)).
- **IPv4 and LAN only.** Internet play behind NAT needs a relay or hole punching (e.g. libdatachannel). Until then,
  the host's router must forward the port.
- **Fixed input delay.** 0 from the menu. It could be chosen automatically from the ping, or for internet games.
- **The fine sync doesn't balance high latencies.** From about 5 ms each way, both machines wait, and one can end up
  near the 10 ms limit and predict now and then (always right in tests). Sending each machine's wait in the messages
  would balance it.
- **No LAN discovery.** The guest types the host's address; a UDP broadcast could find games on the LAN.
