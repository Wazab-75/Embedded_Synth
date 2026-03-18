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
This table reflects the **Worst-Case Execution Time (WCET)** derived from empirical testing in an isolated diagnostic environment. Utilization ($U_i$) is calculated as the ratio of Total Execution Time to the Task Period.

| Task | Period ($T_i$) | Execs/period | WCET/exec ($C_i$) | Total $C_i$ | Util ($U_i$) | Notes |
|------|-------------|-------------|-----------------|----------|-----------|-------|
| Audio ISR | 45.45 us | 1 | **19.78 us** | 19.78 us | **0.4352** | [1] |
| Key Scan | 20,000 us | 1 | **218.62 us** | 218.62 us | **0.0109** | [2] |
| CAN Decode | 25,200 us | 36 | **9.84 us** | 354.24 us | **0.0141** | [3] |
| CAN Transmit | 60,000 us | 36 | 5.00 us | 180.00 us | **0.0030** | [4] |
| Display | 100,000 us | 1 | **15,602.31 us** | 15,602.31 us | **0.1560** | [5] |
| **Total** | | | | | **0.6192** | |

1. **Audio ISR**: Worst-case scenario (24 oscillators + multi-tap reverb). Measured via iterative hardware timing.
2. **Key Scan**: 20 ms period. Measured by forcing a worst-case path involving 12 simultaneous key-state changes and CAN message generations.
3. **CAN Decode**: Measured by saturating the incoming queue with a 36-message burst to verify the maximum overhead of state updates and mutex locks.
4. **CAN Transmit**: Theoretical estimate for atomic peripheral write and semaphore overhead.
5. **Display**: 100 ms period. Dominated by I2C transfer. Measured during peak Simon Game rendering.

## 3. Schedulability Proof

The **Liu & Layland** sufficient condition for 5 tasks under Rate-Monotonic Scheduling is:

$$U \le 5 \times (2^{1/5} - 1) \approx 0.743$$

**$U_{total} = 0.6192 < 0.743$**

As the total system utilization is strictly below the sufficient bound, the system is analytically guaranteed to be schedulable under worst-case conditions. The processor maintains an idle margin of approximately **38.08%**. The high-priority `scanKeysTask` (RTOS 2) successfully preempts the `displayUpdateTask` (RTOS 1), preventing the 15.6 ms display execution from causing audible jitter or input lag.annot miss its deadline. Without preemption, the display task (16.2 ms WCET) would block the key scan, causing audible glitching. The RTOS scheduler prevents this: `scanKeysTask` (priority 2) preempts `displayUpdateTask` (priority 1).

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
