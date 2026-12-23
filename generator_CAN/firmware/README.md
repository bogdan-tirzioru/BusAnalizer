# Ready-to-flash firmware

`generator_CAN.hex` is built from commit fe2aad4 (Debug settings, `-O0`,
arm-none-eabi-gcc from Ubuntu, not CubeIDE). Confirmed on the
board and with BusAnalizerII on 2026-12-23.

sha256: `31c6983fdae65b7b72e063f12676898f92ffc1c87a05430ef36f911e677a935e`

Flash it with a J-Link on connector X1:

```text
JLinkExe -device STM32H750VB -if SWD -speed 4000 -autoconnect 1
loadfile generator_CAN.hex
r
g
exit
```

Build and replace this file whenever the generator sources change.
