# Broan ERV RS485 Bridge for ESPHome

An ESPHome external component that sits **between** a Broan / VanEE ERV and its wall panel on
the RS485 bus, so the wall panel and Home Assistant can both control the ERV at the same time.

It wraps [nspitko/broan_erv_uart](https://github.com/nspitko/broan_erv_uart) (the `broan`
component that exposes fan mode, speed, CFM, RPM, temperature and filter life to Home Assistant)
without changing it.

> [!WARNING]
> **This project is vibe coded.** It was written with an AI coding assistant, from bus captures of
> one ERV and one wall panel. It works on that one install. It is an
> **example of what you can do with an ESPHome external component**, not a polished, supported
> product. The protocol is reverse engineered and nothing here comes from Broan. Read the code,
> keep the fallback wiring in mind, and use it at your own risk.

## Contents

- [Why a bridge?](#why-a-bridge)
- [Recommended hardware](#recommended-hardware)
- [Wiring](#wiring)
- [Installation](#installation)
- [Configuration](#configuration)
- [How it works](#how-it-works)
- [Troubleshooting](#troubleshooting)
- [Tests](#tests)
- [FAQ](#faq)
- [References](#references)

## Why a bridge?

The usual way to automate a Broan ERV is an ESP32 with one RS485 transceiver on the ERV's
D+/D-/GND terminals. That works when the ESP is the only controller. With the wall panel on the
same wire, one of them loses:

- **The ERV serves one controller.** At power-up it pings address `0x01` until a controller answers,
  then only gives the bus token to that one address. Whoever answers first wins. The other device
  gets no token, and the wall panel shows *communication lost*.
- **The `broan` component uses the panel's address.** It talks as `0x12`, which is the address our
  wall panel uses too. On one wire, two devices with the same address answer the same token and
  their frames collide.

```mermaid
flowchart LR
    subgraph before["Before: one shared wire"]
        direction LR
        E1[ERV<br/>0x10] --- BUS(("RS485<br/>D+ / D-"))
        BUS --- P1[Wall panel<br/>0x12]
        BUS --- C1[ESPHome<br/>0x12]
    end
    subgraph after["After: bridge in the middle"]
        direction LR
        E2[ERV<br/>0x10] ==CH1==> B[ESP32-S3<br/>bridge]
        B ==CH2==> P2[Wall panel<br/>0x12]
        B -. virtual UART .-> C2[broan component<br/>→ Home Assistant]
    end
```

The bridge has two RS485 ports: one to the ERV and one to the wall panel. It forwards the panel's
traffic, and shares the panel's token slot with the `broan` component. The ERV still sees exactly
one controller, and the wall panel still sees an ERV. Neither one knows the bridge is there.

You also get:

- **The panel keeps working while Home Assistant is down.** The bridge passes the panel's traffic
  through on its own.
- **Home Assistant keeps working without the panel.** If the panel is unplugged or dies, the
  `broan` component answers the ERV alone, so the ERV never loses its controller.
- **Diagnostics.** You get frame and error counters per side, and a *Wall panel connected* sensor.

The cost is one more box in the path. If the bridge has no power, the panel can't reach the ERV
until you wire it back directly (see [Troubleshooting](#troubleshooting)).

## Recommended hardware

| Part | Notes |
|---|---|
| [Waveshare ESP32-S3-RS485-2CH](https://www.waveshare.com/esp32-s3-rs485-2ch.htm) | What this was built and tested on. Two **isolated** RS485 channels, ESP32-S3 with 16 MB flash and 8 MB PSRAM, and 7–36 V DC input. Each transceiver's direction (EN) pin sits on a GPIO, which the ESP32's UART drives in hardware RS485 mode, so no timing tricks are needed. |
| 7–36 V DC supply, or USB-C | Powers the board. Check your ERV's manual before you take power from it. |
| Twisted pair cable | For the short run between the ERV terminals and the bridge, e.g. one pair of a Cat5/Cat6 cable for D+/D- and another conductor for GND. |

Other boards work if they have **two** RS485 transceivers on **two** hardware UARTs. For example,
an ESP32 dev board with two MAX3485 or SP3485 modules. If your transceiver has a DE/RE pin, wire
it to a GPIO and set it as `flow_control_pin`. Avoid "auto direction" modules on 38400 baud
half-duplex unless you have tested them. Change the pins in the example YAML to match.

**Pinout of the Waveshare board, as used in the example config:**

| Channel | Goes to | TX | RX | EN (`flow_control_pin`) |
|---|---|---|---|---|
| RS485 CH1 | ERV | GPIO17 | GPIO18 | GPIO21 |
| RS485 CH2 | Wall panel | GPIO15 | GPIO16 | GPIO41 |

Logs go over the board's USB-C port (`USB_SERIAL_JTAG`), which leaves both hardware UARTs free for RS485.

## Wiring

**Turn the ERV off at the breaker before you rewire anything.**

Today the wall panel's data pair (D+/D-) lands on the ERV's control terminal block. Move it to
the bridge's CH2, and run a new pair from the ERV's terminal block to the bridge's CH1. The panel
must **not** stay on the ERV's terminals as well.

Broan labels the pair **D+ / D-**, and Waveshare labels it **A / B**. **D+ is B, and D- is A.**

```
  ERV control terminal block              Waveshare ESP32-S3-RS485-2CH            Wall panel cable
 ┌────────────────────────────┐          ┌──────────────────────────────┐        ┌───────────────┐
 │                            │          │  RS485 CH1        RS485 CH2  │        │               │
 │  D+  ──────────────────────┼──────────┼─► B                B ◄──────┼────────┼── D+          │
 │  D-  ──────────────────────┼──────────┼─► A                A ◄──────┼────────┼── D-          │
 │  GND ──────────────────────┼──────────┼─► GND            GND ◄──────┼────────┼── GND         │
 │                            │          │                              │        │               │
 │  panel power (if any) ─────┼──────────┼──────────────────────────────┼────────┼── panel power │
 │  (keep it wired directly)  │          │  POWER  7-36 V DC   + / -    │        │               │
 └────────────────────────────┘          │  USB-C  (power, logs, flash) │        └───────────────┘
                                         └──────────────────────────────┘
```

- **Data:** only D+/D-/GND go through the bridge. If your wall panel takes its power from the ERV,
  leave those power wires on the ERV and splice them straight through to the panel.
- **Bath timers and other auxiliary controls** use the ERV's 12V / LED / OVR / Gnd terminals,
  not the data pair. Leave them on the ERV. See the [FAQ](#faq).
- **Termination:** with only two devices per channel and short runs, the bus works without
  termination resistors. If your panel run is long and you see frame errors, add a 120 Ω resistor
  across A and B at each end of that run.
- **A/B swapped?** Nothing gets damaged, but that side never decodes a frame. The
  *Bridge ERV frames* or *Bridge panel frames* counter stays at 0 and errors climb. Swap that
  channel's A and B.
- **After wiring:** power the bridge, then **power-cycle the ERV**. The ERV only looks for a
  controller at power-up, and it has to find the bridge (answering for the panel) this time.

## Installation

1. Copy [`broan-erv-bridge.yaml`](broan-erv-bridge.yaml) into your ESPHome config folder.
2. Add the secrets it uses to your `secrets.yaml` (see
   [`secrets.yaml.example`](secrets.yaml.example)):
   `wifi_ssid`, `wifi_password`, `broan_erv_bridge_api_key`, `broan_erv_bridge_ap_password`.
3. Flash it over USB the first time, then wirelessly after that.
4. Wire it in as above and power-cycle the ERV.
5. Add the device in Home Assistant (**Settings → Devices & services → ESPHome**).

The component is pulled straight from this repo:

```yaml
external_components:
  - source:
      type: git
      url: https://github.com/nspitko/broan_erv_uart
      ref: main
    components: [ broan ]
  - source: github://hansaya/Brone-ERV-RS485-Bridge@main
    components: [ broan_bridge ]
```

To pin a known-good version, use a commit hash or tag instead of `@main`.

## Configuration

```yaml
uart:
  - id: erv_bus
    tx_pin: GPIO17
    rx_pin: GPIO18
    flow_control_pin: GPIO21
    baud_rate: 38400
    rx_buffer_size: 2048
  - id: panel_bus
    tx_pin: GPIO15
    rx_pin: GPIO16
    flow_control_pin: GPIO41
    baud_rate: 38400
    rx_buffer_size: 2048

broan_bridge:
  id: bridge
  erv_uart_id: erv_bus        # RS485 port wired to the ERV
  panel_uart_id: panel_bus    # RS485 port wired to the wall panel
  controller_uart:
    id: broan_vuart           # virtual UART the broan component talks through
  panel_address: 0x12         # optional; learned from the panel if left out

broan:
  uart_id: broan_vuart        # the unmodified nspitko component
```

| Option | Default | Meaning |
|---|---|---|
| `erv_uart_id` | required | UART on the ERV side. |
| `panel_uart_id` | required | UART on the wall panel side. Must be a different UART. |
| `controller_uart.id` | required | ID of the virtual UART to give to `broan: uart_id:`. |
| `erv_address` | `0x10` | ERV bus address. |
| `panel_address` | learned | The wall panel's address. If left out, it is learned from the panel's first frame. |
| `controller_address` | `0x12` | The address the `broan` component sends as. The bridge rewrites it to the panel's address. |
| `controller_every` | `2` | The controller gets the token on every Nth grant. The panel gets all the others. |
| `panel_timeout` | `15s` | How long to wait for the panel after boot before answering the ERV alone. |
| `controller_hold_timeout` | `1500ms` | How long the controller may hold the token before the bridge takes it back and gives it to the panel. |
| `log_frames` | `false` | Log every forwarded frame. Useful while commissioning, but too noisy to leave on. |

**Sensors** (`platform: broan_bridge`): `erv_frames`, `panel_frames`, `controller_frames`,
`errors`, `erv_errors`, `panel_errors`.

**Binary sensor:** `panel_connected`.

## How it works

The protocol, as reverse engineered here and by nspitko:

- 38400 baud, 8N1.
- Frame: `01 <target> <sender> 01 <len> <payload…> <checksum> 04`.
  - The checksum is `(-(sum of everything before it) + 1) & 0xFF`.
  - Replies to the panel's reads are about 108 bytes, so don't cap frame length low.
- **Discovery:** at power-up the ERV (`0x10`) sends `02 'Ping'` to `0x01` until a controller
  answers with `03 'Ping'`. It then serves only that controller.
- **Token passing:** a token exchange runs in this order.
  1. The ERV grants the token (`04`).
  2. The controller acks (`05`).
  3. The controller reads (`20`) and writes (`40`), and the ERV answers each one (`21` / `41`).
  4. The controller releases the token (`04`).
  5. The ERV acks the release (`05`).

```mermaid
sequenceDiagram
    participant ERV as ERV (0x10)
    participant BR as Bridge
    participant CT as broan component
    participant PN as Wall panel (0x12)

    ERV->>BR: 04 token grant (to 0x12)
    alt controller's turn (every 2nd grant)
        BR->>CT: grant
        CT->>BR: 05 ack, 20 read / 40 write
        BR->>ERV: forwarded, sender rewritten to 0x12
        ERV->>BR: 21 / 41 replies
        BR->>CT: replies
        CT->>BR: 04 release
        BR->>PN: synthesized 04 grant
        PN->>BR: 05 ack (dropped: the ERV already has one)
    else panel's turn
        BR->>ERV: 05 ack
        BR->>PN: 04 grant
        PN->>BR: 05 ack (dropped)
    end
    PN->>BR: reads / writes
    BR->>ERV: forwarded
    ERV->>BR: replies
    BR->>PN: forwarded
    PN->>BR: 04 release
    BR->>ERV: forwarded
```

- **Whole frames:** the bridge parses and forwards complete frames, never single bytes, so the two
  sides can't interleave mid-frame.
- **Slow panel:** the bridge accepts the ERV's token right away and gives the panel up to 250 ms to
  take its turn. The VTTOUCHW touchscreen can be slow to answer while it redraws.
- **Panel loss:** after 10 missed turns in a row the bridge marks the panel offline and the
  controller has the ERV to itself. The panel only talks when it is handed the token, so the bridge
  keeps offering it a turn every 2 seconds, and it rejoins as soon as it answers.
- **Startup:** for the first `panel_timeout`, everything passes through, so the panel can answer
  the ERV's discovery ping.

## Troubleshooting

- **Wall panel says "communication lost."** Power-cycle the ERV with the bridge running. Check
  that the *Wall panel connected* sensor is on and *Bridge panel frames* is climbing. If the
  panel answers at an address other than `0x12`, remove `panel_address` and let the bridge learn
  it.
- **Frame errors keep climbing on one side.** That side's A/B is probably swapped, or the run
  needs termination. A few errors around boot or replugging are normal.
- **Home Assistant shows values but can't change anything.** Set `log_frames: true` for a minute
  and check that `40` writes go out on the ERV side.
- **The bridge is dead and you need the panel back now.** Move the panel's D+/D-/GND back onto the
  ERV's terminal block and power-cycle the ERV. This is the original wiring.
- **Debugging the raw bus.** `uart: debug:` on a busy channel can starve the ESP32-S3's API
  connection. Use it briefly, and on one channel at a time.

- **Panel buttons do nothing.** Check *Wall panel connected*. While it is on, every setting the
  panel sends shows up in the device log as `Panel writes 40 ...`.

## Tests

[`tests/sim.cpp`](tests/sim.cpp) compiles the real `broan_bridge.cpp` against small ESPHome
stubs. It runs the bridge against a simulated ERV, wall panel and controller, with bytes
delivered at line rate and main-loop stalls of up to 25 ms. The scenarios are panel present, no
panel, panel unplugged mid-run, a panel that is slow to answer, and a panel that goes quiet and
comes back, each with the panel at `0x11` and at `0x12`.

```bash
g++ -std=c++20 -Itests/stub -Icomponents/broan_bridge \
  tests/sim.cpp components/broan_bridge/broan_bridge.cpp -o tests/sim && ./tests/sim
```

CI runs the simulator and `esphome config` on the example YAML for every push.

## FAQ

**Couldn't I just give the ESP a different address on the shared wire?**
Maybe, and it would be simpler. It's untested. Everything seen on the bus says the ERV adopts a
single controller at power-up and only serves that one, so a second address would most likely be
ignored. If you test it, please open an issue with what you find.

**Do Broan bathroom timers and dehumidistats work with the bridge?**
It depends on whether the control is an *auxiliary* control or a *main* control. Broan's
[wall controls spec sheet](https://www.broan-nutone.com/getmedia/a91b1616-4d06-449c-abfa-0c14add1aa99/Spec_Sheet_WallControls_En_Fr.pdf?ext=.pdf)
lists them separately. Both kinds use a 4-wire cable, so the wire count doesn't tell you which
one you have.

| Control | Type | ERV terminals | With the bridge |
|---|---|---|---|
| [VBATHW](https://www.broan-nutone.com/getmedia/2d328a78-e6a7-44a3-9003-b1d699061e06/Installation-Guide-VBATHW.pdf?ext=.pdf) 20/40/60 min timer | Auxiliary | 12V, LED, OVR, Gnd | Works. Leave it on the ERV; the bridge never sees it. |
| [VBATHDW](https://www.broan-nutone.com/getmedia/56dd743f-6733-40f1-af92-3bd262344507/Install-and-User-Guide_VBATHDW_En-Fr-Es-(1).pdf?ext=.pdf) dehumidistat + timer | Auxiliary | 12V, LED, OVR, Gnd | Works. Leave it on the ERV; the bridge never sees it. |
| VBATHBTW Bluetooth timer | Auxiliary (wireless) | None. It pairs with the touchscreen main control. | Not wired, so not affected. |
| [VTDEHUMW](https://www.broan-nutone.com/getmedia/6d8a63f9-d021-436f-be14-f15ee1358161/Installation-Guide-VTDEHUMW.pdf?ext=.pdf) dehumidistat control | **Main** | 12V, **D-, D+**, Gnd | A second main control on RS485. It can't be added next to your existing panel (see below). |

- **Auxiliary controls** signal a boost by pulling the OVR line, not by sending RS485 messages.
  - You can wire several of them in parallel. The LED wire keeps their lights in sync.
  - While one is active, the ERV runs in override. The `broan` component reports the fan mode as
    `ovr`.
- **Main controls** talk RS485 on D+/D-, exactly like the wall panel.
  - The ERV only serves one controller on the bus, so a second main control has the same conflict
    this bridge exists to fix.
  - A main control can *replace* the wall panel on CH2. The bridge learns the panel's address if you
    leave out `panel_address`. That combination is untested.
  - Running two panels at once would need the bridge to share the token between them. It doesn't
    do that today.

**Which ERV models work?**
This was tested on one Broan ERV with its RS485 wall panel. It should work wherever
[nspitko/broan_erv_uart](https://github.com/nspitko/broan_erv_uart) works and a wall panel shares
the bus. See that project's supported models.

**Does it need Home Assistant to run?**
No. The bridge passes the panel's traffic through on its own. Home Assistant just adds control.

## References

- [nspitko/broan_erv_uart](https://github.com/nspitko/broan_erv_uart) is the ESPHome component
  for Broan ERVs that this bridge wraps. All the HA entities come from it.
- [mahmoudhamadeh/vanee-erv-proxy](https://github.com/mahmoudhamadeh/vanee-erv-proxy) is another
  take on the same problem for the VTTOUCHW touchscreen. Its protocol notes supplied the panel
  timings used here.
- [ESPHome external components](https://esphome.io/components/external_components/) explains how
  `github://` sources work.
- [ESPHome UART bus](https://esphome.io/components/uart/) covers `flow_control_pin` (RS485
  half-duplex).
- [syssi/esphome-jk-bms](https://github.com/syssi/esphome-jk-bms) is a good example of a larger
  ESPHome external component repo.
- [Waveshare ESP32-S3-RS485-2CH docs](https://docs.waveshare.com/ESP32-S3-RS485-2CH)

## License

MIT. See [LICENSE](LICENSE). Not affiliated with Broan-NuTone or VanEE.
