# Ready-to-flash firmware

`generator_CAN.hex` is built from commit eb88247 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). Confirmed on
the board on 2026-12-23 with its own receiver (all bit rates), not yet with
BusAnalizerII.

sha256: `97214029eaff79d0efa58a9f28e107b4da1e4e8ca1c08f619d659affc1c4ce44`

Flash it with a J-Link on connector X1:

```text
JLinkExe -device STM32H750VB -if SWD -speed 4000 -autoconnect 1
loadfile generator_CAN.hex
r
g
exit
```

Build and replace this file whenever the generator sources change.
