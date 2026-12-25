# Ready-to-flash firmware

`generator_CAN.hex` is built from commit 2f59386 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). Not confirmed on the board yet.

sha256: `429104d50cf70b8a9a00d0543f8c4b989e979f5504e5021531ae3e2c131d7e8c`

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
