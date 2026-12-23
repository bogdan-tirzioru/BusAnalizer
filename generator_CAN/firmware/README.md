# Ready-to-flash firmware

`generator_CAN.hex` is built from commit 9204ca3 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). Not yet
confirmed on the board.

sha256: `22368a0990fd1edd1b058bc49442b433cb14dc2bd531f3cd7b5a561573680474`

Flash it with a J-Link on connector X1:

```text
JLinkExe -device STM32H750VB -if SWD -speed 4000 -autoconnect 1
loadfile generator_CAN.hex
r
g
exit
```

Build and replace this file whenever the generator sources change.
