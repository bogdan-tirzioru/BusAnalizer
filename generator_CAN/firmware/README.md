# Ready-to-flash firmware

`generator_CAN.hex` is built from commit ecd4d08 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). Not run on the board yet: this
version adds `ecu diag ...`. The version before it (commit ac40be6, in the
history of this file) passed on the board with BusAnalizerII on Windows,
2026-12-26: the generator suites smoke, load and bitrates, and the emulated ECU.

sha256: `479b4e41b974292371dfe6b4ec6ad0a7538128a93196676da6548ee0e8fca459`

Flash it with a J-Link on connector X1 (an ST-Link V2 works too, with
STM32CubeProgrammer):

```text
JLinkExe -device STM32H750VB -if SWD -speed 4000 -autoconnect 1
loadfile generator_CAN.hex
r
g
exit
```

Build and replace this file whenever the generator sources change.
