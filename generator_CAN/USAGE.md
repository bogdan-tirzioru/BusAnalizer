# generator_CAN — usage guide

`generator_CAN` turns a BusAnalizer 1 board into a repeatable Classic CAN / CAN FD
traffic source for analyzer stress testing.

For the complete timing tables and implementation details, also see
[`README.md`](README.md). This file is the quick operational workflow used during
BusAnalizer testing.

## Generator architecture

The firmware uses:

- **FDCAN1** — traffic transmitter
- **FDCAN2** — independent receiver / validator and ACK node
- **USART1** — runtime command console at 115200 baud, 8N1
- **USB** — the same console as a USB serial port
- **80 MHz** FDCAN kernel clock

FDCAN1 and FDCAN2 must be connected to the same CAN bus for the normal generator
self-validation setup.

## Default after reset

```text
Mode            : CAN FD + BRS
Nominal bitrate : 1 Mbit/s
Data bitrate    : 5 Mbit/s
Payload         : 64 bytes
CAN ID          : 0x100 standard
Stress          : 100% maximum possible rate
```

Payload bytes 0..3 contain a little-endian monotonically increasing frame counter.
The rest of the payload is deterministic, allowing missing or corrupted frames to
be detected.

## Open the UART console

Example on Linux:

```bash
minicom -D /dev/ttyUSB0 -b 115200
```

Commands below are entered in the generator UART terminal, not in the Linux shell.

Type:

```text
?
```

for the built-in help.

## CAN mode commands

Classic CAN:

```text
can classic 500k
can classic 1m
```

CAN FD + BRS:

```text
can fd 500k 2m
can fd 500k 5m
can fd 1m 2m
can fd 1m 5m
```

Show the active configuration:

```text
can status
```

## Stress control

Enter a number from `0` to `100`:

```text
0
25
50
75
90
100
```

Behavior:

```text
0      pause traffic
1..99  rate-limited traffic
100    maximum possible generator rate; limiter bypassed
```

For 1..99%, the current reference is 4300 frames/s:

```text
target_fps ≈ 4300 × stress / 100
```

Useful points:

| Stress | Approx. frames/s per generator |
| ---: | ---: |
| 25% | 1075 |
| 50% | 2150 |
| 60% | 2580 |
| 70% | 3010 |
| 75% | 3225 |
| 80% | 3440 |
| 90% | 3870 |
| 99% | 4257 |

**Important:** `100%` is not a fixed 4300 frames/s. At 100% the rate limiter is
bypassed and the firmware transmits as fast as the generator can sustain.

## Scenario commands

Besides the stress level, the generator can send exact patterns. The commands
work on the USART1 console and on the USB port, and take effect at once.

When to send:

```text
rate 100              100 frames/s, evenly spaced (1..20000)
gap 20ms              wait 20 ms of idle bus after each frame
gap 1ms 40ms          random idle time from 1 to 40 ms, same sequence every run
burst 10 5ms          10 frames back to back, then 5 ms idle
burst 10 1ms 20ms     the same with a random idle time
count 1000            stop after 1000 frames (0 = no limit)
stop                  pause
start                 begin again at frame 0
```

What to send:

```text
id 123                one 11-bit ID
id 100 1ff            IDs 0x100 to 0x1FF in turn
id 18ff0000           above 7FF: 29-bit ID
id ext 123            29-bit ID with a small value
id mix 100 1ff        each ID as an 11-bit and then as a 29-bit frame
id mix 0 ff 18da0000  the same, 29-bit IDs starting at 0x18DA0000
len 8                 payload bytes: 0-8 12 16 20 24 32 48 64
len 8 32              the lengths from 8 to 32 in turn
len all               every length the bus mode allows
frame brs             CAN FD with bit rate switch (default on an FD bus)
frame fd              CAN FD without bit rate switch
frame classic         classic frames on an FD bus (at most 8 bytes)
frame remote          classic remote frames: no data, `len` is the length asked for
frame mix             FD bus: classic, fd, brs in turn
                      classic bus: data frames and remote frames in turn
esi on                CAN FD frames marked "sender is error passive"
esi mix               without and with that mark in turn (default: esi off)
data count            counter pattern (default)
data random           pseudo random, same values every run
data 00               every byte 00, or any other hex byte
defaults              everything as after reset
```

Bus errors on purpose:

```text
disturb 50            destroy every 50th frame once (frames 49, 99, ...)
disturb 50 20         the same, but only 20 times
disturb off           default
disturb shift 200     start the error 200 ns later, 0 to 1000 (default 0)
```

The generator holds the bus dominant for 8 bits in the middle of the frame, with
the TX pin of FDCAN2. Every node on the bus sees an error, then FDCAN1 sends the
frame again. So a good receiver still gets every frame exactly once. The next
frame waits until the repeated one is through.

`disturb shift` moves the start of the error within a bit, because a receiver
can cope with one moment and not with another. At 1M/5M, BusAnalizerII loses no
frames at 0 or from 300 to 500, but some at 50 to 250. The shift stays until the
next `can ...` or `defaults` command.

Each hit adds 8 to the transmit error counter and each good frame takes 1 off.
From `disturb 9` on the counter stays low. Closer hits first make the generator
error passive, and `disturb 1` drives it bus-off after about 35 frames; it comes
back by itself after 0.1 s and goes on with the same frame. A `can ...` command
clears the error counters, `stop` and `start` don't. Use this only on a
test bus: it disturbs all nodes.

Rules:

- Times need a unit: `us`, `ms` or `s`, up to `60s`. A gap starts when the last
  frame has left the bus. It is never shorter than asked, and up to a few
  tenths of a millisecond longer while the console prints.
- `0..100`, `rate`, `gap` and `burst` resume a paused generator. After a
  finished `count` run only `start` (or a `can` command) does.
- Every `can classic ...` / `can fd ...` command puts the frame settings and
  `count` back to their defaults, so older test scripts behave as before.
- Changing what is sent restarts the frame counter and the statistics at 0.
- With several lengths, types and IDs, the length changes fastest, then the
  type, the `esi mix` mark, 11/29-bit and last the ID: every combination is sent before the pattern repeats.
- Remote frames exist only in classic CAN and carry no data, so no counter
  either. They are checked by the order of ID and length: use an ID range or
  `len all` to see which frame is missing. With a single ID and length only the
  number of frames can be checked.
- Payload bytes 0..3 always hold the frame counter, as many of them as fit.

`can status` adds a line with the current settings:

```text
TRAFFIC state=RUNNING pace=burst:1,gap:20000-20000us count=500 id=std:100-100 len=64-64 frame=brs data=count esi=off disturb=0/0 shift=0ns
```

After the last frame of a `count` run:

```text
GENDONE sent=500 rx=500 seqErr=0 idErr=0 dlcErr=0 hdrErr=0 payErr=0 fifoLost=0 disturbed=0
```

`rx` and the error counters come from FDCAN2, which compares each frame with
what the settings call for.

Example, does the analyzer lose frames after 20 ms of silence?

```text
stop
can fd 1m 5m
gap 20ms
count 500
start
```

The BusAnalizerII rig runs whole lists of such scenarios: see `hil/README.md`
there, profile `can_suite`.

## USB control port

The board's USB connector is a serial port as well (CDC ACM, Full Speed,
product name `BusAnalizer CAN generator`). It takes the same commands as USART1
and shows the same output. Any baud rate setting works.

```bash
minicom -D /dev/serial/by-id/usb-BusAnalizer_BusAnalizer_CAN_generator_*-if00
```

On Windows 10 and 11 it is a COM port, without installing a driver. Firmware from
before 2026-12-26 doesn't work there: the COM port shows code 10.

A program that opens the port begins with an empty line: half a command that the one
before left behind is not carried out. Ctrl+X does the same by hand.

The same connector powers the board. USB 5 V and pin 1 of SV1 are one net, so
do not feed 5 V from the UART adapter while USB is connected.

## Bus-off

After too many bus errors, for example when a cable is moved during traffic, a
CAN controller switches itself off. The generator restarts it after 100 ms,
prints `BUSOFF count=...` and continues with the next frame.

## Single analyzer channel wiring

Use both generator FDCAN channels on one physical bus:

```text
Generator FDCAN1 TX  ----+
                          +---- CAN_H / CAN_L ---- BusAnalizer CAN1 or CAN2
Generator FDCAN2 ACK -----+
```

The analyzer is passive/listen-only and does not provide ACK. FDCAN2 on the
generator provides ACK and independently validates the frames sent by FDCAN1.

Use correct CAN termination at the physical ends of the bus.

## Dual analyzer channel stress test

To drive **two independent BusAnalizer channels simultaneously**, use two generator
boards (or equivalent independent CAN traffic sources):

```text
Generator A FDCAN1 + FDCAN2 ---- Bus A ---- BusAnalizer CAN1
Generator B FDCAN1 + FDCAN2 ---- Bus B ---- BusAnalizer CAN2
```

The two buses must remain electrically independent.

For the current 1M/5M dual-FD test, enter on both generator consoles:

```text
can fd 1m 5m
75
can status
```

At 75% this gives approximately:

```text
Generator A : 3225 frames/s
Generator B : 3225 frames/s
Total input : 6450 frames/s
```

With a 64-byte CAN FD payload this is 412.8 kB/s of CAN application payload.
With the standard 76-byte gs_usb FD record, the analyzer transports about
490.2 kB/s of gs_usb payload.

## Linux analyzer setup for 1M/5M

On the BusAnalizer host PC, from the repository root:

```bash
sudo bash scripts/start_can.sh
```

Then verify:

```bash
ip -details -statistics link show can0
ip -details -statistics link show can1
```

View traffic:

```bash
candump -x can0
```

```bash
candump -x can1
```

## Generator self-check

During a stress test, the generator periodically reports status similar to:

```text
TXQ=... RX=... ADDERR=0 ... C1 TEC=0 REC=0 EP=0 BO=0 ... C2 TEC=0 REC=0 EP=0 BO=0 ...
GENCHK ... seqErr=0 gap=0 back=0 idErr=0 dlcErr=0 hdrErr=0 payErr=0 fifoLost=0 maxFIFO=...
```

A healthy generator should keep these at zero:

```text
ADDERR
TEC
REC
EP
BO
seqErr
gap
back
idErr
dlcErr
hdrErr
payErr
fifoLost
```

`maxFIFO` is informational. `LEC=7` can appear during normal operation; use the
actual error and validation counters above to judge generator health.

## Recommended throughput sweep

For finding the analyzer limit, keep the CAN configuration fixed and change only
the stress percentage on both generators:

```text
50%
60%
70%
75%
80%
90%
100%
```

At each point:

1. Let the rate stabilize.
2. Confirm both generator validation counters stay at zero.
3. Record the BusAnalizer USART diagnostics.
4. Check Linux interface RX/drop statistics.
5. Increase to the next stress point only after the current point is clean.

The analyzer diagnostic fields `drop`, `lost`, `hi`, USB `idle`, USB `gap`, and
`pre` are especially useful for identifying where saturation begins.

## Long capture example

Generator UART:

```text
can fd 1m 5m
75
```

Linux, one channel:

```bash
candump -d -r 8388608 -n 1000000 -l can0
```

Then inspect:

```bash
ip -details -statistics link show can0
```

For dual-channel qualification, run the same validation independently for `can1`.

## Emulated ECU

Instead of a traffic source, the board can be an ECU: it sends messages in
cycles, reacts to received signals and answers a request after a set time. What
it does is a table of commands, so another ECU needs no new firmware. Tests
normally load it from a DBC or ARXML file with the Python package of
BusAnalizerII (`ba2.EmulatedEcu`). By hand, an engine that answers each `0x100`
with `0x200` after 5 ms looks like this:

```text
stop
can fd 1m 2m
ecu clear
ecu msg 0 200 classic 00000000            message 0: ID 0x200, 4 bytes
ecu copy 100 0|16@1+ 0 8|16@1+            speed: copied from the request
ecu set 100 0|16@1+ > 0 0 0|2@1+ 2        state 2 when the speed is above 0
ecu set 100 0|16@1+ = 0 0 0|2@1+ 0        state 0 when it is 0
ecu answer 100 0 5ms                      send message 0 after 5 ms
ecu msg 1 18ff0001 brs 0000000000000000   message 1, CAN FD, 29-bit ID
ecu counter 1 7|16@0+                     counts its messages
ecu cycle 1 100ms                         sent every 100 ms
ecu start
```

```text
ecu clear                       empty table (only while the ECU is stopped)
ecu msg <n> <id> <type> <data>  message 0..15. ID in hex, above 7ff or with an x
                                at the end 29-bit. classic, fd or brs. Data in
                                hex, - for none. Again with the same n: new data
ecu cycle <n> <time>|off        send it in cycles, 1ms to 60s
ecu counter <n> <signal>|off    a signal that goes up by 1 with each message
ecu copy <id> <signal> <n> <signal>
                                when <id> arrives, copy a raw value to message n
ecu set <id> <signal> <op> <value> <n> <signal> <value>
                                when <id> arrives and the signal fits, set a raw
                                value in message n. <op>: = != < <= > >=
ecu answer <id> <n> <time> [<signal> <op> <value>]
                                when <id> arrives [and fits], send message n
                                after this time, 0us to 60s
ecu start | stop                start always begins with the data of the table
ecu status                      counters, also printed once per second
```

Faults, to prove that a test fails when the ECU is faulty:

```text
ecu fault <n> missing [<times>]                 not sent
ecu fault <n> late <time> [<times>]             sent this much later
ecu fault <n> wrong <signal> <value> [<times>]  a wrong raw value
ecu fault <n> off
ecu restart <time>              off the bus for this time, then a new start
```

Diagnostics (UDS on ISO-TP) and variables (XCP), for tests with a tester instead
of signals. They work alone or next to the messages above:

```text
ecu diag ids <request> <answer> classic|fd|brs
                                the two IDs as the tester sees them. Begins with
                                no data, no fault codes and empty memory
ecu diag xcp <request> <answer> variables over XCP, in the same kind of frames
ecu diag data <number> <data> [writable]
                                data identifier (22, 2E), up to 16 with 64 bytes
ecu diag code <code> <status>   fault code (19, 14), up to 32. Status 09 = active
                                and confirmed
ecu diag mem <address> <data>   memory, up to 64 bytes a line
ecu diag fault <service> refuse <code> [<times>]    answers with this error
ecu diag fault <service> silent [<times>]           does not answer
ecu diag fault <service> late <time> [<times>]      asks for time (78), then answers
ecu diag fault <service> slow <time> [<times>]      the same without asking
ecu diag fault off              no more of these
ecu diag ids|xcp|data ...|code ... off
```

- Everything is in hex except the number of times and the time. Data and fault
  codes that the tester writes or clears stay as they are until `ecu diag ids`.
- Services: 10, 11 (100 ms silent), 14, 19 01/02/0A, 22, 23, 27, 28, 2E, 31, 34,
  36, 37, 3E, 85. The longest message is 4095 bytes. No functional requests.
- The key for 27 and for XCP is the seed with each byte XOR 5A.
- Memory: 1 KB at 20000000, 16 KB at 08000000. It is only pretended: an update
  (erase FF00, 34, 36, 37, check 0202 with CRC-32) never touches the firmware of
  this board.
- XCP: reading and writing by polling, calibration page, seed and key. No DAQ.
- An update ends with its session, at service 10 and after 5 s without a request. It
  then begins again with 34. It can be checked after 37.
- `ecu status` shows `requests`, `updates` (complete ones, each counted once) and
  the `session`.

- A signal is written as in a DBC file: `<start>|<bits>@<1 Intel, 0 Motorola><+ or ->`.
  Values are raw and decimal.
- Up to 32 `copy`, `set` and `answer` lines. They run in the order they were
  entered, so an answer carries what the lines before it have set.
- The time of an answer runs from the end of the request. Expect up to a few
  tenths of a millisecond more while the console prints.
- Every command gets one line that begins with `ECU OK` or `ECU invalid`.
- The ECU and the generator never send at the same time. `ecu start` stops the
  generator. Every command that sets up or starts the generator (`can ...`,
  `stop`, `0`, `rate` and so on) ends the ECU. So choose the bit rate first. The
  table is kept until `ecu clear` or the next reset.
- `ecu restart` cuts off a frame that is just being sent, as an ECU does that
  loses its supply. Until it is back, this board acknowledges nothing.
- In the status line, `onBus` counts the ECU's own messages seen by FDCAN2. It
  is `sent` or slightly less when all is well, and more when another node uses
  the same IDs.

## Quick command reference

```text
?                       show generator help
can status              show active CAN configuration and stress state

can classic 500k        Classic CAN, 500 kbit/s, 8-byte payload
can classic 1m          Classic CAN, 1 Mbit/s, 8-byte payload

can fd 500k 2m          FD+BRS, 500k / 2M, 64-byte payload
can fd 500k 5m          FD+BRS, 500k / 5M, 64-byte payload
can fd 1m 2m            FD+BRS, 1M / 2M, 64-byte payload
can fd 1m 5m            FD+BRS, 1M / 5M, 64-byte payload

0                       pause
1..99                   rate-limited stress
100                     maximum possible rate

ecu ...                 emulated ECU instead of the generator, see above
```
