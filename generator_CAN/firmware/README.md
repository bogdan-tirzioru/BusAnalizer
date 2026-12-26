# Ready-to-flash firmware

`generator_CAN.hex` is built from commit ac40be6 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). Confirmed
on the board with BusAnalizerII on Windows, 2026-12-26: the generator suites smoke,
load and bitrates, and the emulated ECU at four bit rates, three runs without a
failure. Not covered: the UART console, and other suites with this version.

sha256: `c799026d2a81567df24ab5ccaf027ca80ceb132fe41ffba26228e45e1bf05877`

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
