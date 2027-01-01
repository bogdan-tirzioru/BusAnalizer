# Ready-to-flash firmware

`generator_CAN.hex` is built from commit f9f7ed3 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). It adds the fixes of the December
review. Passed on the board with BusAnalizerII on Linux, 2027-01-01: the generator
suites, the emulated ECU and its update, the USB console. Not tried on Windows; the
version before it (built from ecd4d08) passed there, 2026-12-27.

sha256: `4975aa22e36f4f25836338cbb93e0e267046fc033a1d049411fb2662cf00e2d4`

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
