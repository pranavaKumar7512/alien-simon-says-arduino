# alien-simon-says

NeoPixel Simon-says game on an Arduino Uno R3. Read `../AGENTS.md` (shared rules, graphify second-brain), `README.md` (front page, power gates) and `docs/REFERENCE.md` (authoritative wiring, full command list) before substantial work. Git repo (branch `main`).

## Environment
- Always work inside Orca. The workspace migrated from Herdr to Orca; Herdr is no longer used. Use the `orca` CLI (`%LOCALAPPDATA%\Programs\orca\resources\bin\orca.cmd`) for agent/terminal orchestration, not `herdr`.

## Hardware / firmware summary
- Four 6-pixel WS2812B strips in firmware on red D2, green D12, blue D4, yellow D3 (yellow colour {255,140,0}) (Adafruit NeoPixel 1.15.5).
- DFPlayer (MP3-TF-16P) via SoftwareSerial D10(RX)/D11(TX); Timer1 servo PWM on D9. **Timer1 is reserved for the servo: never `analogWrite` D9/D10.**
- Grove JHD1804 LCD over I2C. Wokwi custom chips in `chips/`.
- Core arduino:avr@1.8.8, DFRobotDFPlayerMini@1.0.6, SIMON@0.1.5, Entropy (pinned git commit).

## Map
- `alien-simon-says/alien-simon-says.ino` — the sketch (nested folder) plus firmware-local headers.
- Root-level `*.h` — host-test copies; **must stay byte-synchronized with the firmware-local copies** in `alien-simon-says/alien-simon-says/`.
- `game_settings.h` — the one file for tuning the game.
- EEPROM layout: `game_count_store.h` bytes 12-15; `score_stats_store.h` 16-47; `first_color_journal.h` from 48. Don't overlap.
- Other headers: `game_sequence.h`, `button_mapping.h`, `servo_celebration_config.h`, `audio_track_config.h`, `motor_*`, `player_led_feedback.h`.
- `diagram.json` (Wokwi) mirrors `../alien-simon-says-build/diagram.json`; keep both in sync.
- `tests/` Python + C host tests; `scripts/build-arduino.sh`, `scripts/run-wokwi-tests.py`; `sdcard/card-mp3/` tracks 1-7 (`sdcard/mp3/` older); `SHA256SUMS`; `wokwi.toml`.
- `bench-tests/` (`lcd-only-test/`, `led-button-test/`, `red-strip-button-test/`) are standalone sketches; pick the right dir before editing. `docs/` holds REFERENCE.md and WIRING.md. Stripboard build plan: separate repo `../alien-simon-says-ki-cad`. `../alien-simon-says-irl/` and `../alien-simon-says-sound-test/` are different projects.

## Commands (run from this dir)
- Tests: `python -m pytest tests -q` (62 tests expected passing)
- Checksums: `sha256sum -c SHA256SUMS`
- Build: `bash scripts/build-arduino.sh`
- Lint diagram: `wokwi-cli lint --warnings-as-errors .`
- Chip: `wokwi-cli chip compile --output chips/<name>.chip.wasm chips/<name>.chip.c`
- C host tests: see docs/REFERENCE.md `gcc -std=c99 ... tests/test_*.c` list (output into `build/`).
- Wokwi scenarios: `python3 scripts/run-wokwi-tests.py --scenario all` (needs `WOKWI_CLI_TOKEN`).

## Conventions
- Second brain: `../second-brain/index.md` (notes: sketch map, bench state, decisions). Update a note when a change makes it wrong.
- Git hooks refresh the graph after commit/merge; for uncommitted changes run `bash scripts/refresh-second-brain.sh`. Never create another `graphify-out`. Don't run `graphify hook install` (these hooks are custom).
- Diagram wire colors (user-chosen standard scheme, 2026-11-23): +5V red #FF0000, GND black #000000, button inputs blue, servo PWM orange, I2C SDA green/SCL yellow, DFPlayer serial purple, speaker grey, motor inputs dark orange, Start LED cyan; wires of the same role share a color. **Strip wires (DIN/VDD/VSS) keep the user's reported physical jumper colors** (tests + README pin them).
- Diagram wire colours now follow the user's physical bench jumpers (synced 2026-11-25), not the 2026-11-23 standard scheme above; strip data now matches the firmware (red D2, green D12, blue D4, yellow D3; synced 2026-11-30), green/blue strip rail holes moved to tn/bp 15 and 13.
- Diagram endpoints are pinned by tests (`test_diagram_breadboard_nets.py`, `test_diagram_led_button_layout.py`); recolor only, don't rewire.
- Changing the diagram's wire count means updating the counts in docs/REFERENCE.md ("Project contents") and docs/WIRING.md.

## Security / safety
- Secrets only in `.env` (git-ignored); never echo `WOKWI_CLI_TOKEN` or read `.env` aloud.
- No power-up approval exists. Follow README physical-power gates before energizing; simulations/notes don't prove hardware state.
- bb2 rail routing for strip/servo loads is scoped to this project only; its rating is unverified. Verify board/rail rating and combined current before powering. Never generalize to the irl or sound-test variants.

## Lab notes — what not to do
- Don't "standardize" NeoPixel strip wire colors in diagram.json (and ../alien-simon-says-build/diagram.json): tests and README pin them to the user's reported physical jumper colors. Recolor other signals only; check tests/README for pinned colors first.
- Haiku herdr agents are blocked from Read/Grep/Edit by the user's `dontAsk` mode (the allow list has no Read/Grep/Edit), so they return "permission denied" and verify nothing. Always launch them with a per-launch allow list: `herdr agent start <name> --kind claude --pane <id> -- --model haiku --allowedTools Read Grep Glob "Bash(grep:*)" "Bash(cmp:*)"`; add `Edit` (and `"Bash(sed:*)"`) only for edit jobs. Test with one Read before fanning out, and don't touch the user's global settings.json to do this. Split panes are narrow and wrap agent output: read it with `herdr agent read <name> --source recent-unwrapped --lines 120 | tr '\n' ' '`.
- Start button is a 3-wire ring-lit button (2 switch wires + 1 light wire; the light shares the common switch wire). The `led-start:C` entry is a `$bb` breadboard lead, not a wire; no resistor. Don't re-add a cathode wire or resistor.
- Changing a track number or AUDIO_MAX_TRACK: pytest does not run the C host tests. Also compile and run tests/test_dfplayer_mock.c (add -Wno-attributes) and tests/test_game_over_audio_config.c, which pin the numbers.

## Worker agents
- User decision 2026-12-03: Orca worker agents, both Claude and Codex, run in bypass permissions (`claude --dangerously-skip-permissions`, `codex --dangerously-bypass-approvals-and-sandbox`). This overrides the global "auto mode" default for this project. `worker-start` has no permission flag: use `orca terminal create --command "<agent cmd>"`, wait for tui-idle, then `worker-start --terminal <handle>`.
- User rule 2026-12-03: give every worker the best-suited model explicitly (Opus: reasoning/verification/review; Sonnet: coding and docs; Haiku: bulk mechanical; Codex: cross-checks). With bypass terminals pass it in the command (`--model <id>` for claude, `-m <id>` for codex).
- User rule 2026-12-03: pick the best-suited agent per worker task and always include Codex workers. Codex runs on the account whose `orca account list --json` workspaceLabel is "Personal (Plus)"; check the label, never guess.
- Picking a Codex account by guess chose a Free one: read `workspaceLabel` in `orca account list --json` first.
- `worker-stop` on a worker in a terminal I created (`terminal create`) returns stop_unknown and leaves it running: close it with `orca terminal close --terminal <h>`.
- Codex workers in a terminal I created could not send worker_done ("Unknown command: orchestration send"); Orca then escalates "stopped without reporting". Read worker-read, verify the diff, and close the terminal yourself.
- User rule 2026-12-03 (latest, overrides the mixed Claude/Codex lines above): use only Codex workers unless the user specifies otherwise; best Codex model per task, Plus account.
- Codex workers can leave the brief unsent in the prompt (start_unknown): press `orca terminal send --terminal <h> --enter`.
