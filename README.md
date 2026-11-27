# BusAnalizer (BA1)

STM32H750-based dual-channel CAN / CAN FD bus analyzer. On Linux the board
enumerates as a `gs_usb` device, so it works with SocketCAN tools
(`candump`, `cansend`, `python-can`, ...).

The successor project with HyperRAM, microSD and USB High-Speed is
[BusAnalizerII](https://github.com/bogdan-tirzioru/BusAnalizerII).

## Repository layout

| Path | Contents |
| --- | --- |
| [`USB_test/`](USB_test/) | Active analyzer firmware (STM32CubeIDE project, `gs_usb`, two FDCAN channels). See its [README](USB_test/README.md). Jenkins build target. |
| [`generator_CAN/`](generator_CAN/) | CAN traffic generator firmware used for load and integrity tests. See [README](generator_CAN/README.md) and [USAGE](generator_CAN/USAGE.md). |
| [`Firmware/`](Firmware/) | Earlier firmware. |
| [`BusWinAppl/`](BusWinAppl/) | Windows host application. |
| [`cpp_examples/`](cpp_examples/) | C++ host examples. |
| [`scripts/`](scripts/) | `start_can.sh` (bring up SocketCAN interfaces) and `jlink-remote.sh` (remote J-Link GDB server). |
| [`factory/`](factory/), [`tracking/`](tracking/), [`research/`](research/), [`AN/`](AN/) | Production files, tracking notes, research and application notes. |
| [`Jenkinsfile`](Jenkinsfile) | Headless STM32CubeIDE 1.11.0 build of `USB_test` (Debug); archives ELF/HEX/BIN, size and SHA-256. |

## Firmware features (USB_test)

- Two CAN channels exposed through `gs_usb`, with frames tagged by channel.
- Pipelined USB IN transfers, TX FIFO preload and CAN FIFO draining interleaved
  with USB service to keep up with bus load.
- Per-channel diagnostics, reset on `gs_usb` start; detailed performance statistics.
- Non-blocking logging: USART1 with DMA, optional SWO/ITM.

## Quick start (Linux)

1. Build `USB_test` in STM32CubeIDE (Debug) or via Jenkins, and flash it over SWD.
2. Connect the board over USB and check it appears: `ip link show type can`.
3. Bring the interfaces up with `scripts/start_can.sh` (review the bitrates in the
   script first), then capture with `candump -ta any`.
4. For load tests, flash `generator_CAN` on a second board and follow its USAGE guide.

## Notes

- The ST USB library package (`en.stsw-stm32102.zip`, STSW-STM32102) is no longer
  stored in the repository; download it from st.com if needed.
- `.gitignore` excludes build outputs, Windows shell crash dumps and vendor archives.
