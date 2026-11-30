# Alien Simon Says

![The game hand-wired on stripboard, shown in KiCad 3D](https://raw.githubusercontent.com/pranavaKumar7512/alien-simon-says-kicad/main/out/renders/full-top.png)

A Simon Says memory game for the **Arduino Uno R3**: four six-pixel light strips,
four play buttons, a ring-lit Start button, a 16x2 LCD, spoken and tone cues
from an MP3 module, and a servo and motor that react when you lose.

**Building it by hand?** The stripboard layout, 3D wiring views and step-by-step
guide are in **[alien-simon-says-kicad](https://github.com/pranavaKumar7512/alien-simon-says-kicad)**. The picture above comes from
there. Nothing in either repository has been verified as safe to power.

## How to play

1. Press Start. The four strips show which button belongs to which colour.
2. Watch the colour sequence, then repeat it on the buttons.
3. Each round adds a step. Every third round the button-to-colour map is shuffled.
4. A wrong button, or two at once, ends the game. The LCD keeps your score and the best score.

## Pin map

| Uno pin | Connects to |
|---|---|
| D2, D12, D4, D3 | Red, green, blue, yellow strip data |
| D6, D7, D8, A0 | Play buttons 1-4, left to right (to GND) |
| A1 / A3 | Start button switch / ring light |
| D9 | Servo signal (Timer1: never `analogWrite` D9 or D10) |
| D5 / A2 | Motor driver M1A / M1B |
| D10 / D11 | DFPlayer TX to D10; D11 through 1 k to DFPlayer RX |
| A4 / A5 | LCD SDA / SCL (I2C address 0x3E) |

## Quick start

Needs [Arduino CLI](https://docs.arduino.cc/arduino-cli/installation/), Python 3.8+, GCC and, for simulation,
[Wokwi CLI](https://docs.wokwi.com/wokwi-ci/cli-installation).

```sh
arduino-cli core install arduino:avr@1.8.8
arduino-cli lib install "DFRobotDFPlayerMini@1.0.6" "Adafruit NeoPixel@1.15.5" "SIMON@0.1.5"
ARDUINO_LIBRARY_ENABLE_UNSAFE_INSTALL=true arduino-cli lib install --git-url https://github.com/pmjdebruijn/Arduino-Entropy-Library.git#401537e3d6c413b7812e0aa3323d25b1b754938a

bash scripts/build-arduino.sh              # compile (real board and simulator)
python -m pytest tests -q                  # host tests
sha256sum -c SHA256SUMS                    # audio files
wokwi-cli lint --warnings-as-errors .      # circuit diagram
```

The C host tests, custom-chip builds and randomized simulator runs are listed in
[docs/REFERENCE.md](docs/REFERENCE.md#build-and-run).

## Folders

| Path | What is in it |
|---|---|
| `alien-simon-says/` | The sketch and its headers |
| `alien-simon-says/game_settings.h` | The one file to edit to tune the game |
| `*.h` (top level) | Header copies used by the C host tests; keep in step with the sketch |
| `tests/` | Python and C host tests |
| `scripts/` | Build and simulator test runners |
| `diagram.json`, `wokwi.toml`, `chips/` | Wokwi simulator circuit and custom parts |
| `sdcard/` | Audio files for the SD card (`card-mp3/` is the current set) |
| `bench-tests/` | Small standalone sketches for testing one part at a time |
| `docs/` | [Reference](docs/REFERENCE.md) and [wiring table](docs/WIRING.md) |
| `assets/` | Original sound sample |

## SD card

Copy the files in `sdcard/card-mp3/` into `/mp3/` on a FAT32 card.

| Track | Played when |
|---|---|
| 0001-0004 | A colour cue (red, green, blue, yellow) |
| 0005 | A game starts (countdown) |
| 0006 | You lose |
| 0007 | Every third completed round |

## Tuning

Edit [`alien-simon-says/game_settings.h`](alien-simon-says/game_settings.h), then compile and upload again.
It covers motor power and timing, light brightness, servo travel, volume and game timing. Out-of-range
values stop the compile. The volume default is 30, the maximum: lower it before first sound tests.

## Safety: read before any power

> **Single supply (user-directed, supersedes the "never connect external +5 V to Uno 5V" wording below):** the barrel breakout's 5V now has two wires: one to the `bp` rail (strips, servo, motor driver) and one to the `tp` rail, which feeds the Uno `5V` pin, LCD and DFPlayer (so the Uno 5V pin carries a single wire). Breakout GND stays common with Uno GND via `tn`. Never connect Uno USB or the Uno barrel/VIN while the supply feeds the 5V pin (back-feed). Feeding the 5V pin bypasses the Uno regulator/fuse, so the supply must be regulated 5 V and fused/current-limited and sized for Uno + LCD + DFPlayer + servo + motor + strips. The user reports the breadboard is rated for the load; that is unverified. All other gates below remain open.

> **Power and signal safety gates remain closed:** keep Uno USB and every external source disconnected during wiring and inspection. Never connect the external supply's +5 V to Uno 5V or the Uno barrel jack; keep the external positive path separate, establish only the required common ground/signal reference, and check signal-powered/backfeed paths and the actual power-up/shutdown sequence. Verify exact strip pad labels, signal compatibility/interface, wiring, protection, board/rail ratings, combined strip-plus-servo current, servo supply/signaling, and every other gate in [Power and physical limits](#power-and-physical-limits) before any physical energization. The reports above do not authorize power-up.

## Power and physical limits

Do **not** energize any circuit based on a diagram, user report, host build, or this README. The main Wokwi diagram now matches the build variant's modeled routes but does not independently verify the physical assembly. The user reports that its first breadboard rails were verified for the combined strip-plus-servo load. This remains user-reported only: exact rail/board rating, continuity, aggregate current, branch installation, and component requirements are not independently verified. The report does not authorize energization. No claim is made here that all eight strip power branches are currently connected or disconnected.

1. **Supply and distribution:** identify the actual adapter, barrel breakout, polarity, protection, rail continuity/splits, board and conductor ratings, and combined continuous/peak current for four six-pixel strips plus servo. User-reported rail verification is not an independent rating/current certification. Keep external positive separate from Uno 5V/barrel and USB power. Verify that the current canvas' positive and return rails remain electrically separate and that no unintended path backfeeds Uno or a load.
2. **Strips and data path:** identify each strip's manufacturer/model, marked VDD/VSS/DIN/DOUT pads and orientation, voltage/current limits, signal-level requirements, and any required resistor/level-shifter. Verify each independent data route (firmware: D2 red, D12 green, D4 blue, D3 yellow), actual ground reference, and signal behavior when either side is unpowered. The main Wokwi nets do not verify these physical properties.
3. **Servo:** identify the actual servo/interface and rated supply/current, evaluate FS5106B mechanism/load, horn/linkage clearance, safe travel limits, power-off signal/backfeed behavior, and safe sequencing. Firmware commands 700/1500/2300 microseconds at 0/90/180 degrees; physical game settings are now a 90-degree rest and 0-degree loss position (reversed pulses 1500/2300), formerly 90-degree extend, 0-degree retract, and one-second timing, but mechanism travel/safety is unverified. Wokwi's 180-degree command is simulation-only. Do not widen physical motion settings without separate safe mechanism assessment.
4. **Uno and low-current components:** verify the actual button contacts/orientation, Grove connector and SDA/A4/SCL/A5 mapping, DFPlayer variant/serial levels, aggregate Uno USB budget, microSD requirements, and speaker/module output ratings. Never power physical NeoPixels or servo motor current from Uno USB/5V.
5. **Isolation and sequencing:** never feed external +5 V to Uno +5 V or the Uno barrel jack, especially while USB is attached. Confirm a shared signal ground only where intended, no positive rail crossover, no signal-line backfeed when a supply is off, and safe startup/shutdown order for Uno, strips, and servo using their actual interfaces. Keep USB and every external source disconnected until all applicable checks pass. This document and the user-reported breadboard check are not energization approval.

### Motor gates

Physical gates, all still open: the motor current (up to 2.8 A stall) now runs through the half-breadboard rails: the user reports their professor verified the board for this (no rating figure recorded, not independently checked); still confirm the rail jumpers and combined strips + servo + motor load before power-up; fit a fuse (about 3–5 A) and a 470–1000 µF capacitor at the driver VB+/VB-; measure the shared 5 V / 5 A supply under strips + servo + motor before trusting it; never connect motor VB+ to Uno 5V, USB or Vin, and never use the 9 V battery (FIT0458 is rated 3–7.5 V, 2.8 A stall); D5 and A2 float while the Uno resets or uploads, and no external pull-downs are fitted: with the motor disconnected, power the driver, hold the Uno in reset, and meter M1A/M1B to GND, and add 10 kΩ pull-downs from each input to GND if they do not read near 0 V; first run with the motor disconnected while watching M1A/M1B, then unloaded, then loaded. Do not run full-white strips and the motor together until the current is measured. This section is not energization approval.

The step-by-step breadboard wiring and the physical validation plan are in
[docs/REFERENCE.md](docs/REFERENCE.md#physical-wiring--unpowered-stages).

## Credits

The sound sample at `assets/source-sound-alien1-hq.mp3` is "sound-alien1" by **zippi1**
(<https://freesound.org/people/zippi1/sounds/18027/>), licensed
[CC BY-NC 4.0](https://creativecommons.org/licenses/by-nc/4.0/). It is not used to make the game's tones.
