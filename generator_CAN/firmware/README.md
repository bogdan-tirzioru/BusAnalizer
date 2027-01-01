# Ready-to-flash firmware

`generator_CAN.hex` is built from commit f9f7ed3 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). It adds the fixes of the December
review. **Not tried on a board yet.** The version before it (master until January
2027, built from ecd4d08) passed on the board on Linux and Windows, 2026-12-27.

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
