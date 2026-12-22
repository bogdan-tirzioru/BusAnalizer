# Ready-to-flash firmware

`generator_CAN.hex` is built from commit 2ef9ee5 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). Not yet confirmed on the board.

sha256: `b6d61ce92a63cfef4249eef69bd7c97bade7570e09dd2004a13d5fa810c573a1`

Flash it with a J-Link on connector X1:

```text
JLinkExe -device STM32H750VB -if SWD -speed 4000 -autoconnect 1
loadfile generator_CAN.hex
r
g
exit
```

Build and replace this file whenever the generator sources change.
