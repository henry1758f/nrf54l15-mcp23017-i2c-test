# nRF54L15DK MCP23017 I2C Test

Zephyr/Nordic Connect SDK application for testing MCP23017 I2C GPIO expanders on the nRF54L15 DK.

The application scans MCP23017 devices, logs detected addresses, and includes a latency test mode that measures the time from an I2C output command to a GPIO interrupt observed by the MCU.

## Features

- Scans all MCP23017 I2C addresses from `0x20` to `0x27`.
- Reads `IODIRA`, `IODIRB`, and `IOCON` as a basic presence check.
- `BUTTON0` toggles continuous scan mode.
- `BUTTON1` toggles latency test mode.
- Latency test repeatedly drives MCP23017 `A0` and `B0` and measures interrupt response time.
- Key test parameters are configured with `#define` values in `src/main.c`.

MCP23017 does not provide a dedicated `WHO_AM_I` register, so this project uses readable configuration registers as the presence check.

## Hardware

Required:

- nRF54L15 DK
- One or more MCP23017 devices
- Pull-up resistors on SDA and SCL, unless already present on the MCP23017 module

Default wiring:

| Signal | nRF54L15 DK pin | Notes |
| --- | --- | --- |
| I2C SCL | `P1.11` | Configured as `i2c21` SCL |
| I2C SDA | `P1.12` | Configured as `i2c21` SDA |
| Latency input | `P1.06` | Connect to the MCP23017 output under test |
| GND | GND | Common ground required |
| VCC | Match module voltage | Use a voltage compatible with the DK I/O level |

By default, latency mode measures MCP23017 `A0`, so connect `A0` from the measured MCP23017 to `P1.06`.

Note: `P1.06` is also part of the board default UART20 pinctrl as RTS. If hardware flow control or external wiring uses RTS, choose another GPIO and update `boards/nrf54l15dk_nrf54l15_cpuapp.overlay`.

## MCP23017 Addresses

MCP23017 supports eight I2C addresses:

| A2 | A1 | A0 | Address |
| --- | --- | --- | --- |
| 0 | 0 | 0 | `0x20` |
| 0 | 0 | 1 | `0x21` |
| 0 | 1 | 0 | `0x22` |
| 0 | 1 | 1 | `0x23` |
| 1 | 0 | 0 | `0x24` |
| 1 | 0 | 1 | `0x25` |
| 1 | 1 | 0 | `0x26` |
| 1 | 1 | 1 | `0x27` |

## Configuration

The main test settings are near the top of `src/main.c`.

```c
#define LATENCY_ADDR_MASK 0xff
#define LATENCY_MEASURE_ADDR 0x20
#define LATENCY_MEASURE_PORT MCP23017_PORT_A
#define LATENCY_OUTPUT_MASK BIT(0)
#define LATENCY_CYCLE_INTERVAL_MS 10
#define LATENCY_IRQ_TIMEOUT_US 10000
```

`LATENCY_ADDR_MASK` selects which addresses are included in the latency polling loop. Bit 0 maps to `0x20`, bit 1 maps to `0x21`, and so on.

Examples:

- Only `0x20`: `0x01`
- Only `0x24`: `0x10`
- `0x20` and `0x24`: `0x11`
- All addresses: `0xff`

To measure `B0` instead of `A0`, change:

```c
#define LATENCY_MEASURE_PORT MCP23017_PORT_B
```

Then connect the measured MCP23017 `B0` pin to the latency input GPIO.

## Operation

On boot, the firmware performs one scan of `0x20` to `0x27`.

Runtime controls:

| Button | Action |
| --- | --- |
| `BUTTON0` | Start or stop continuous scan mode |
| `BUTTON1` | Start or stop latency test mode |

Example scan log:

```text
Scanning MCP23017 address range 0x20-0x27 on i2c@c7000
0x20: online, IODIRA=0xff IODIRB=0xff IOCON=0x00
0x24: online, IODIRA=0xff IODIRB=0xff IOCON=0x00
Scan complete: 2 MCP23017 device(s) online
```

Example latency log:

```text
Latency 0x20 A0: 12345 ns (1580 cycles)
```

## Build

Open an nRF Connect SDK terminal, then run:

```sh
west build -p always -b nrf54l15dk/nrf54l15/cpuapp .
```

## Flash

```sh
west flash
```

The generated merged image is also available at:

```text
build/merged.hex
```

## Project Structure

```text
.
├── boards/
│   └── nrf54l15dk_nrf54l15_cpuapp.overlay
├── src/
│   └── main.c
├── CMakeLists.txt
├── prj.conf
├── sample.yaml
└── README.md
```

## License

Copyright (c) 2026 henry1758f.

Licensed under Apache-2.0. See `LICENSE`.
