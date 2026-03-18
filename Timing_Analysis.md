# Timing Analysis

## 1. Task Identification

| Task | Type | Implementation | Initiation Interval |
|------|------|----------------|---------------------|
| `sampleISR` | Interrupt | Hardware timer (TIM1) at 22 kHz | 45.45 us |
| `scanKeysTask` | Thread | FreeRTOS, priority 2 | 20 ms |
| `decodeTask` | Thread | FreeRTOS, priority 2, event-driven | 25.2 ms (36 msgs) |
| `CAN_TX_Task` | Thread | FreeRTOS, priority 2, event-driven | 60 ms (36 msgs) |
| `displayUpdateTask` | Thread | FreeRTOS, priority 1 | 100 ms |
| `CAN_RX_ISR` | Interrupt | CAN peripheral | ~0.7 ms per frame |
| `CAN_TX_ISR` | Interrupt | CAN peripheral | ~0.7 ms per frame |

## 2. Utilisation Table

| Task | Period (Ti) | Execs/period | WCET/exec (Ci) | Total Ci | Util (Ui) | Notes |
|------|-------------|-------------|-----------------|----------|-----------|-------|
| Audio ISR | 45.45 us | 1 | 21.0 us | 21.0 us | 0.4621 | [1] |
| Key Scan | 20,000 us | 1 | 100 us | 100 us | 0.0050 | [2] |
| CAN Decode | 25,200 us | 36 | 5 us | 180 us | 0.0071 | [3] |
| CAN Transmit | 60,000 us | 36 | 5 us | 180 us | 0.0030 | [4] |
| Display | 100,000 us | 1 | 16,238 us | 16,238 us | 0.1624 | [5] |
| **Total** | | | | | **0.6396** | |

1. 22 kHz sample rate. Worst case: 24 oscillators + reverb.
2. 20 ms period. Scans 7 rows, decodes knobs, generates up to 12 CAN messages.
3. Aperiodic; 36-message queue fills in 25.2 ms at minimum CAN frame time (~0.7 ms).
4. Aperiodic; 12 messages per scan iteration, queue of 36 fills in 60 ms.
5. 100 ms period. Dominated by I2C transfer in `u8g2.sendBuffer()`.

## 3. Schedulability Proof

Liu & Layland sufficient condition for 5 tasks under Rate-Monotonic Scheduling:

```
U <= 5 * (2^(1/5) - 1) ≈ 0.743
```

Utotal = 0.6396 < 0.743, so the system is schedulable under worst-case conditions.

The audio ISR runs at hardware interrupt priority above all RTOS tasks and cannot miss its deadline. Without preemption, the display task (16.2 ms WCET) would block the key scan, causing audible glitching. The RTOS scheduler prevents this: `scanKeysTask` (priority 2) preempts `displayUpdateTask` (priority 1).

## 4. Priority Assignment

| Priority | Task | Period |
|----------|------|--------|
| Hardware IRQ | `sampleISR` | 45.45 us |
| Hardware IRQ | `CAN_RX_ISR`, `CAN_TX_ISR` | ~0.7 ms |
| RTOS 2 | `scanKeysTask` | 20 ms |
| RTOS 2 | `decodeTask`, `CAN_TX_Task` | event-driven |
| RTOS 1 | `displayUpdateTask` | 100 ms |

Follows Rate-Monotonic ordering: shorter period = higher priority.

## 5. Shared Data Structures

| Resource | Accessed by | Protection | Why |
|----------|-------------|------------|-----|
| `sysState` (inputs + RX_Message) | scanKeys, display, decode | FreeRTOS mutex | Multi-word struct, needs consistent reads |
| `stepSizeArray[24]` | scanKeys, decode, sampleISR | Per-element `__atomic` ops | 32-bit words; ISR cannot lock a mutex |
| `targetVolume` / `currentVolume` | scanKeys, decode, sampleISR | `__atomic` load/store | ISR-accessed, mutex not possible |
| `msgInQ` | CAN_RX_ISR &rarr; decodeTask | FreeRTOS queue | ISR-safe producer, thread consumer |
| `msgOutQ` | scanKeys &rarr; CAN_TX_Task | FreeRTOS queue | Thread-safe producer/consumer |
| `CAN_TX_Semaphore` | CAN_TX_ISR &rarr; CAN_TX_Task | Counting semaphore (max 3) | Guards 3 HW TX mailbox slots |

All remaining shared flags (`currentWaveform`, `reverbEnabled`, `simonMode`, etc.) are single-word variables protected by `__atomic` load/store, following the same pattern as `targetVolume`.

## 6. Deadlock Analysis

### Blocking dependencies

| Task | Blocks on | Duration |
|------|-----------|----------|
| `scanKeysTask` | `sysState.mutex` | < 10 us |
| `scanKeysTask` | `msgOutQ` (if full) | Transient; drained by CAN_TX_Task |
| `decodeTask` | `msgInQ` (event-driven) | Until message arrives |
| `decodeTask` | `sysState.mutex` | < 5 us |
| `CAN_TX_Task` | `msgOutQ` then `CAN_TX_Semaphore` | Until message + mailbox available |
| `displayUpdateTask` | `sysState.mutex` | < 10 us |

### Deadlock freedom

The system uses one mutex, two queues and one semaphore. Deadlock requires circular resource dependency. This cannot occur because:

- No task holds the mutex while blocking on a queue or semaphore.
- Queues are unidirectional (single writer, single reader).
- `CAN_TX_Task` takes the semaphore only after receiving from the queue, never while holding the mutex.
- `decodeTask` releases the mutex before blocking on `xQueueReceive`, as recommended by the lab specification.

Priority inversion on the mutex is mitigated by FreeRTOS's built-in priority inheritance.
