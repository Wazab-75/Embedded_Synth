# StackSynth - Music Synthesiser

Real-time polyphonic music synthesiser running on STM32L432KC (ARM Cortex-M4) with FreeRTOS.

## Core Features

- **Sawtooth wave synthesis** with phase accumulator at 22 kHz sample rate
- **Volume control** with 9 increments via knob 3 rotation
- **Octave selection** (1-8) via knob 0 rotation
- **OLED display** refreshed every 100ms showing note, volume, waveform, octave
- **CAN bus communication** for multi-module stacking (configurable sender/receiver via `#define`)

## Advanced Features

- **Polyphony**: up to 24 simultaneous voices (12 local + 12 remote), mixed with amplitude normalisation
- **Waveform selection**: sawtooth, square and triangle waves (cycle with knob 3 press)
- **Reverb / delay effect**: multi-tap delay line (4 taps at different offsets in a 4096-sample circular buffer), toggled with knob 2 press
- **Multi-module keyboard**: two modules auto-detect via handshake signals and combine into a 24-key piano with shared volume
- **User interface**: 3 display modes (synth dashboard, Simon Says game, autoplay visualiser) with knob-based navigation, animated equaliser bars and progress bar in autoplay mode
- **Simon Says game**: memory game using the 4 rightmost white keys (F, G, A, B), toggled with knob 1 press
- **Autoplay mode**: 3 built-in melodies (Fur Elise, Super Mario, Star Wars), toggled with knob 0 press (hold 1s to exit)
- **Zero-crossing volume transitions** to eliminate audible clicks when changing volume

## Controls

| Knob | Rotation | Press |
|------|----------|-------|
| Knob 0 (left) | Octave select | Autoplay mode |
| Knob 1 | - | Simon Says toggle |
| Knob 2 | - | Reverb toggle |
| Knob 3 (right) | Volume | Waveform cycle |

## Architecture

| Task | Type | Priority | Period |
|------|------|----------|--------|
| `sampleISR` | Hardware interrupt | Highest | 45.45 us (22 kHz) |
| `scanKeysTask` | FreeRTOS thread | 2 | 20 ms |
| `decodeTask` | FreeRTOS thread | 2 | Event-driven |
| `CAN_TX_Task` | FreeRTOS thread | 2 | Event-driven |
| `displayUpdateTask` | FreeRTOS thread | 1 | 100 ms |

Thread safety via `__atomic` operations for ISR-shared data and FreeRTOS mutex for `sysState`.

## File Structure

```
src/
  main.cpp          Core synth logic, tasks, ISR, display
  simon_game.cpp/h  Simon Says game module
  autoplay.cpp/h    Melody autoplay module
```
## Real-Time Analysis

See [Timing_Analysis.md](Timing_Analysis.md) for the full schedulability proof, shared data structures, and deadlock analysis.

## Video Presentation

https://github.com/user-attachments/assets/2ed39519-90dc-4f0f-9298-2017ea131296

