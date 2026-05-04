# Custom Reliable UDP Protocol (RUDP)

A high-performance reliable transport protocol built over UDP in C++20. Implements TCP-like reliability (ACKs, retransmission, congestion control) with lower latency by eliminating head-of-line blocking and heavy handshake overhead.

---

## Table of Contents

1. [Software Architecture](#software-architecture)
2. [End-to-End Data Flow](#end-to-end-data-flow)
3. [Component Deep Dive](#component-deep-dive)
4. [Building the Project](#building-the-project)
5. [Running the Applications](#running-the-applications)
6. [Building From Scratch Guide](#building-from-scratch-guide)
7. [Protocol Specification](#protocol-specification)
8. [Testing with Simulated Loss](#testing-with-simulated-loss)

---

## Software Architecture

```
┌────────────────────────────────────────────────────────────────────────────┐
│                          RUDPConnection (State Machine)                     │
│                                                                            │
│  Orchestrates all components. Manages connection lifecycle:                │
│  CLOSED → SYN_SENT/SYN_RECEIVED → ESTABLISHED → FIN_SENT → TERMINATED    │
│                                                                            │
│  ┌──────────────┐  ┌──────────────┐  ┌──────────────┐  ┌──────────────┐  │
│  │  Sliding     │  │    RTT       │  │   Timer      │  │  Congestion  │  │
│  │  Window      │  │  Estimator   │  │   Wheel      │  │  Control     │  │
│  │              │  │              │  │              │  │              │  │
│  │ Tracks       │  │ Smoothed RTT │  │ Hashed wheel │  │ Slow Start   │  │
│  │ unacked pkts │  │ + variance   │  │ for timeouts │  │ + AIMD       │  │
│  │ [base..next] │  │ → RTO calc   │  │ O(1) sched   │  │ + Fast Retx  │  │
│  └──────┬───────┘  └──────┬───────┘  └──────┬───────┘  └──────┬───────┘  │
│         │                  │                  │                  │          │
│         └──────────────────┴──────────────────┴──────────────────┘          │
│                                    │                                        │
└────────────────────────────────────┼────────────────────────────────────────┘
                                     │
                    ┌────────────────┼────────────────┐
                    │                │                │
                    ▼                ▼                ▼
          ┌─────────────┐  ┌──────────────┐  ┌─────────────┐
          │  Protocol   │  │  UDP Socket  │  │  Application│
          │  (ser/deser)│  │  (sendto/    │  │  (read file/│
          │  Wire format│  │   recvfrom)  │  │   write out)│
          └─────────────┘  └──────────────┘  └─────────────┘
```

### Component Interaction Diagram

```
  Sender App                                          Receiver App
  ──────────                                          ────────────
       │                                                    │
       │ send_data(buf, len)                                │
       ▼                                                    │
  ┌──────────────┐                                          │
  │ RUDP Conn    │                                          │
  │  (Sender)    │                                          │
  │              │    UDP: [Hdr|Payload]                     │
  │  Window OK?──┼──────────────────────────────────▶ ┌──────────────┐
  │  Serialize   │                                    │ RUDP Conn    │
  │  Schedule    │    UDP: [ACK]                      │  (Receiver)  │
  │  Timer       │◀──────────────────────────────────┼──In-order?   │
  │              │                                    │  Deliver to  │
  │  On ACK:     │                                    │  Application │
  │  - Cancel tmr│                                    └──────┬───────┘
  │  - Update RTT│                                           │
  │  - Slide win │                                           ▼
  │  - Grow cwnd │                                    data_callback(buf,len)
  └──────────────┘                                           │
                                                             ▼
                                                      Write to file/stdout
```

---

## End-to-End Data Flow

### Connection Establishment (3-Way Handshake)

```
   Sender                              Receiver
     │                                     │
     │  ──── SYN (seq=ISN_S) ──────▶      │
     │         state: SYN_SENT             │ state: SYN_RECEIVED
     │                                     │
     │  ◀── SYN-ACK (seq=ISN_R,           │
     │              ack=ISN_S+1) ──        │
     │         state: ESTABLISHED          │
     │                                     │
     │  ──── ACK (ack=ISN_R+1) ────▶      │
     │                                     │ state: ESTABLISHED
     │                                     │
```

### Data Transfer (Sliding Window)

```
   Sender Window: [base=5, next=8, size=4]
   ─────────────────────────────────────────
   Seq:  | 5 | 6 | 7 | 8 | 9 | 10 | ...
   State:| ✓ | ✓ | ✓ | ? | - |  - | ...
          ─┬─  ─┬─  ─┬─  ─┬─
           │    │    │    └─ Available to send
           └────┴────┴───── Sent, awaiting ACK

   When ACK(8) arrives:
   - Packets 5,6,7 confirmed → removed from unacked map
   - Window slides: base=8
   - Cancel retransmit timers for 5,6,7
   - Measure RTT for non-retransmitted packets
   - Congestion control: on_ack_received() × 3
   - Window opens: can now send seq 8,9,10,11
```

### Retransmission (Timer Wheel)

```
   Timer Wheel (512 slots, 100μs per tick)
   ┌───┬───┬───┬───┬───┬───┬───┬───┬───┐
   │ 0 │ 1 │ 2 │...│cur│...│ N │...│511│
   └───┴───┴───┴───┴─┬─┴───┴─┬─┴───┴───┘
                      │       │
                      │       └─ [seq=7: expires at T+RTO]
                      └─ current slot (advances with time)

   On timeout for seq=7:
   1. Timer fires callback → handle_retransmit(7)
   2. Check retransmit_count < MAX_RETRANSMISSIONS
   3. Congestion control: on_timeout() → cwnd=1, ssthresh=cwnd/2
   4. RTT estimator: on_timeout() → RTO *= 2 (exponential backoff)
   5. Re-serialize and transmit packet
   6. Schedule new timer with backed-off RTO
```

### Congestion Control State Machine

```
                    ┌────────────────┐
          ┌────────│   SLOW START   │────────┐
          │        │  cwnd doubles  │        │
          │        │  each RTT      │        │
          │        └───────┬────────┘        │
          │                │                  │
          │   cwnd >= ssthresh                │ 3 dup ACKs
          │                │                  │
          │                ▼                  ▼
          │   ┌─────────────────────┐  ┌──────────────┐
   timeout│   │ CONGESTION AVOIDANCE│  │FAST RECOVERY │
     │    │   │  cwnd += 1/cwnd     │  │ cwnd=ssth+3  │
     │    │   │  per ACK (linear)   │──│              │
     │    │   └─────────────────────┘  └──────┬───────┘
     │    │                │                   │
     │    │           timeout                  │ New ACK
     │    │                │                   │
     ▼    ▼                ▼                   ▼
   ┌────────────────────────────────────────────────┐
   │  RESET: cwnd=1, ssthresh=cwnd/2, SLOW START   │
   └────────────────────────────────────────────────┘
```

### Connection Teardown

```
   Sender                              Receiver
     │                                     │
     │  ──── FIN (seq=N) ──────────▶      │
     │         state: FIN_SENT             │
     │                                     │
     │  ◀──── ACK (ack=N+1) ──────        │
     │         state: TERMINATED           │ state: TERMINATED
     │                                     │
```

---

## Component Deep Dive

### `protocol.h / protocol.cpp` — Wire Format

| Field | Size | Description |
|-------|------|-------------|
| `seq_num` | 4 bytes | Packet sequence number (network byte order) |
| `ack_num` | 4 bytes | Cumulative ACK (next expected sequence) |
| `flags` | 1 byte | SYN/ACK/FIN/RST/DATA/SACK bitmask |
| `payload_len` | 2 bytes | Payload length following header |

**Key design decisions:**
- 11-byte header is minimal (TCP = 20+ bytes)
- Network byte order (`htonl`/`ntohl`) for interoperability
- `PacketFlags` as a bitmask allows piggybacking (e.g., DATA|ACK)
- `Packet::serialize()`/`deserialize()` handle the wire↔memory conversion

### `rtt_estimator.h / rtt_estimator.cpp` — Adaptive Timeout

Implements RFC 6298 (TCP RTO calculation):

```
SRTT   = 7/8 × SRTT + 1/8 × sample          (α = 1/8)
RTTVAR = 3/4 × RTTVAR + 1/4 × |SRTT - sample|  (β = 1/4)
RTO    = SRTT + 4 × RTTVAR
```

**Key design decisions:**
- Integer arithmetic with shifts (no floating point in hot path)
- Karn's algorithm: don't measure RTT for retransmitted packets (ambiguous)
- Exponential backoff on timeout: `RTO *= 2`
- Clamped to [1ms, 5s] range

### `timer_wheel.h / timer_wheel.cpp` — Efficient Timeout Management

A hashed timing wheel avoids O(n) scans of all pending packets:

| Operation | Complexity |
|-----------|-----------|
| Schedule timer | O(1) |
| Cancel timer | O(slot_size), amortized O(1) |
| Advance/tick | O(expired_in_slot) |

**Key design decisions:**
- 512 slots × 100μs tick = 51.2ms full rotation
- Timers hash to slot by: `(expiry_us / tick_us) % num_slots`
- Swap-and-pop removal for O(1) per-element deletion
- `std::function` callbacks for flexibility (captures `this` pointer)

### `sliding_window.h / sliding_window.cpp` — In-Flight Tracking

```
Window state:
  base_seq_ = 5 (oldest unacked)
  next_seq_ = 9 (next to assign)
  window_size_ = 8 (max in flight)

  unacked_ map: {5: Pkt, 6: Pkt, 7: Pkt, 8: Pkt}
```

**Key design decisions:**
- `std::map<seq, Packet>` for O(log n) lookup by sequence (could use array for O(1) with fixed window)
- Cumulative ACK: `process_ack(8)` removes all packets with seq < 8
- Duplicate ACK counting for fast retransmit detection
- Window size controlled by congestion control module

### `congestion_control.h / congestion_control.cpp` — Flow Management

Three states:
1. **Slow Start**: cwnd += 1 per ACK (exponential growth)
2. **Congestion Avoidance**: cwnd += 1/cwnd per ACK (linear growth)
3. **Fast Recovery**: After 3 dup ACKs, halve window and retransmit

**Key design decisions:**
- Simplified vs TCP: no SACK-based recovery, no PRR
- `ssthresh` starts at MAX_WINDOW_SIZE/2
- Minimum cwnd of INITIAL_WINDOW_SIZE (never go below 4)
- Fast recovery exits immediately on new ACK (Reno-style)

### `rudp_connection.h / rudp_connection.cpp` — The State Machine

Coordinates all components into a coherent protocol:
- **Connection establishment**: 3-way handshake (SYN → SYN-ACK → ACK)
- **Data transfer**: Segments data into MAX_PAYLOAD_SIZE chunks, assigns sequence numbers, transmits within window
- **ACK processing**: Slides window, measures RTT, updates congestion window
- **Retransmission**: Timer-wheel driven, with exponential backoff
- **Shutdown**: FIN/ACK exchange

**Thread safety**: `std::mutex` protects state for multi-threaded use (timer tick on separate thread).

---

## Building the Project

### Prerequisites

- Linux (kernel 4.0+)
- GCC 10+ or Clang 12+ (C++20)
- CMake 3.16+

### Build Commands

```bash
cd project2-rudp

mkdir -p build && cd build

# Debug build (recommended for development)
cmake -DCMAKE_BUILD_TYPE=Debug ..
make -j$(nproc)

# Release build (for benchmarking)
cmake -DCMAKE_BUILD_TYPE=Release ..
make -j$(nproc)

# Binaries produced:
#   build/rudp_sender         — Sends data reliably
#   build/rudp_receiver       — Receives and writes data
#   build/rudp_file_transfer  — End-to-end loopback test with verification
```

---

## Running the Applications

### Basic File Transfer

```bash
# Terminal 1: Start receiver
./rudp_receiver -p 8000 -o received.bin

# Terminal 2: Send a file
./rudp_sender -t 127.0.0.1 -p 8000 -f original.bin

# Verify integrity
md5sum original.bin received.bin
```

### Loopback Test with Simulated Loss

```bash
# Transfer with 5% packet loss simulation
./rudp_file_transfer --loopback testfile.bin --loss 5

# Generate and transfer 10MB of random data with 2% loss
./rudp_file_transfer --generate 10485760 --loss 2

# Add simulated latency (1ms one-way)
./rudp_file_transfer --generate 1048576 --loss 1 --delay 1000
```

### Using tc netem for Real Network Simulation

```bash
# Add 10ms delay + 1% packet loss to loopback
sudo tc qdisc add dev lo root netem delay 10ms loss 1%

# Run transfer
./rudp_receiver -p 8000 -o received.bin &
./rudp_sender -t 127.0.0.1 -p 8000 -f original.bin

# Remove netem rules
sudo tc qdisc del dev lo root

# Verify
md5sum original.bin received.bin
```

---

## Building From Scratch Guide

This section describes the incremental order for building this project yourself, with each phase being independently testable.

### Phase 1: The Wire Protocol (Start Here)

**Why first:** It's pure data transformation — no networking, no state. You can unit test it trivially.

**Steps:**
1. Define `PacketHeader` struct (11 bytes, packed)
2. Define `PacketFlags` enum with bitwise operators
3. Implement `serialize()`: struct → network byte order bytes
4. Implement `deserialize()`: bytes → struct
5. Create factory methods: `make_syn()`, `make_ack()`, `make_data()`

**Test it:**
```cpp
auto pkt = Packet::make_data(42, payload, 100);
auto wire = pkt.serialize();
Packet decoded;
assert(Packet::deserialize(wire.data(), wire.size(), decoded));
assert(decoded.header.seq_num == 42);
assert(decoded.payload.size() == 100);
```

**Concepts learned:**
- Packed structs and alignment
- Network byte order (`htonl`/`ntohl`)
- Binary serialization without frameworks
- Bit manipulation for flags

---

### Phase 2: The RTT Estimator

**Why second:** Self-contained math module. No dependencies. Critical for understanding adaptive timeouts.

**Steps:**
1. Implement the initial sample case (RFC 6298 Section 2.2)
2. Implement subsequent sample updates (Section 2.3)
3. Implement RTO calculation: `SRTT + 4 * RTTVAR`
4. Add `on_timeout()` exponential backoff
5. Add clamping to [MIN_RTO, MAX_RTO]

**Test it:**
```cpp
RttEstimator est;
est.add_sample(10000);  // 10ms
assert(est.srtt_us() == 10000);
assert(est.rto_us() == 10000 + 4*5000);  // 30ms

est.add_sample(12000);
// SRTT = 7/8 * 10000 + 1/8 * 12000 = 10250
// RTTVAR = 3/4 * 5000 + 1/4 * |10000-12000| = 4250
// RTO = 10250 + 4*4250 = 27250
```

**Concepts learned:**
- RFC reading and implementation
- Fixed-point arithmetic with integer shifts
- Why adaptive timeouts matter (too low → spurious retransmits, too high → slow recovery)

---

### Phase 3: The Timer Wheel

**Why third:** An interesting data structure that teaches you about algorithmic efficiency in systems code.

**Steps:**
1. Create the array of slots (vectors of timer entries)
2. Implement `schedule()`: hash expiry time → slot
3. Implement `advance()`: walk slots, fire expired callbacks
4. Implement `cancel()`: remove by ID (swap-and-pop)
5. Test with fake time advancement

**Test it:**
```cpp
TimerWheel wheel;
bool fired = false;
wheel.schedule(1, Microseconds(500), [&](uint32_t) { fired = true; });

// Advance by 300μs → shouldn't fire
wheel.advance(Clock::now() + Microseconds(300));
assert(!fired);

// Advance by 600μs → should fire
wheel.advance(Clock::now() + Microseconds(600));
assert(fired);
```

**Concepts learned:**
- Hashed timing wheels (used in Linux kernel, Kafka, etc.)
- Time-complexity analysis for real-time systems
- Why priority queues (O(log n) insert) are slower than wheels (O(1)) for this use case
- Callback lifetime and capture semantics

---

### Phase 4: The Sliding Window

**Why fourth:** Core protocol logic. Build it before congestion control so you can test with a fixed window.

**Steps:**
1. Implement `packet_sent()`: add to `unacked_` map, advance `next_seq_`
2. Implement `process_ack()`: cumulative acknowledgement, remove packets < ack_num
3. Implement `has_space()`: check `in_flight() < window_size_`
4. Implement duplicate ACK counting
5. Add `mark_retransmitted()` for Karn's algorithm support

**Test it:**
```cpp
SlidingWindow win(4);  // window of 4

auto p1 = Packet::make_data(0, data, 10);
assert(win.packet_sent(p1));  // OK
// ... send 3 more
assert(!win.has_space());     // Window full

auto acked = win.process_ack(2);  // ACK seq 0,1
assert(acked.size() == 2);
assert(win.has_space());      // Window opened
```

**Concepts learned:**
- Sliding window protocols (Go-Back-N vs Selective Repeat)
- Cumulative vs selective acknowledgements
- Why `std::map` is used (ordered iteration for retransmit-all)
- Relationship between window size and throughput

---

### Phase 5: Congestion Control

**Why fifth:** Depends on understanding the sliding window. The congestion window limits how much the sliding window can send.

**Steps:**
1. Implement Slow Start: `cwnd++` per ACK
2. Implement transition: when `cwnd >= ssthresh`, switch to Avoidance
3. Implement Congestion Avoidance: `cwnd += 1/cwnd` per ACK
4. Implement `on_duplicate_acks()`: fast retransmit (halve window)
5. Implement `on_timeout()`: reset to slow start

**Test it:**
```cpp
CongestionControl cc;
assert(cc.state() == CongestionState::SLOW_START);
assert(cc.effective_window() == 4);  // INITIAL

// Simulate 4 ACKs (one RTT in slow start)
for (int i = 0; i < 4; i++) cc.on_ack_received();
assert(cc.effective_window() == 8);  // Doubled

// Simulate timeout
cc.on_timeout();
assert(cc.effective_window() == 4);  // Back to initial
assert(cc.state() == CongestionState::SLOW_START);
```

**Concepts learned:**
- AIMD (Additive Increase, Multiplicative Decrease)
- Why TCP is "unfair" to long-RTT flows
- Fast retransmit vs timeout-based retransmit
- Why cwnd oscillates (sawtooth pattern)

---

### Phase 6: The Connection State Machine

**Why sixth:** Now tie everything together. This is the integration point.

**Steps:**
1. Implement handshake: `connect()` → SYN → SYN-ACK → ACK → ESTABLISHED
2. Implement `send_data()`: segment into chunks, use sliding window
3. Implement `on_packet_received()`: dispatch by flags
4. Implement `handle_ack()`: slide window, measure RTT, update congestion
5. Wire up timer wheel for retransmission
6. Implement `close()`: FIN/ACK exchange

**Test strategy:** Use the loopback test tool with two connections in one process.

**Concepts learned:**
- State machine design patterns
- Event-driven programming (callbacks)
- Integration complexity (coordinating 4 sub-components)
- Thread safety considerations

---

### Phase 7: Applications and Testing

**Final step:** Build the sender, receiver, and test harness.

**Steps:**
1. Implement `rudp_sender`: socket creation, file reading, connection lifecycle
2. Implement `rudp_receiver`: socket binding, connection listening, data writing
3. Implement `rudp_file_transfer`: loopback test with hash verification
4. Add simulated loss channel for testing
5. Profile and optimize

---

## Protocol Specification

### Header Format (11 bytes)

```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                       Sequence Number                         |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    Acknowledgement Number                     |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|    Flags      |         Payload Length         |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

### Flags Byte

| Bit | Name | Meaning |
|-----|------|---------|
| 0 | SYN | Connection initiation |
| 1 | ACK | Acknowledgement |
| 2 | FIN | Connection termination |
| 3 | RST | Reset (abort) |
| 4 | DATA | Contains payload |
| 5 | SACK | Selective acknowledgement (future) |

### Connection States

| State | Description | Transitions |
|-------|-------------|-------------|
| CLOSED | Initial state | → SYN_SENT (connect) |
| SYN_SENT | Sent SYN | → ESTABLISHED (recv SYN-ACK) |
| SYN_RECEIVED | Got SYN, sent SYN-ACK | → ESTABLISHED (recv ACK/DATA) |
| ESTABLISHED | Data transfer active | → FIN_SENT (close) |
| FIN_SENT | Sent FIN | → TERMINATED (recv ACK) |
| FIN_RECEIVED | Got FIN | → TERMINATED (sent ACK) |
| TERMINATED | Done | — |

---

## Testing with Simulated Loss

### Using the Built-in Loss Simulator

```bash
# No loss (baseline)
./rudp_file_transfer --generate 1048576

# 1% loss (mild)
./rudp_file_transfer --generate 1048576 --loss 1

# 5% loss (moderate — expect retransmissions)
./rudp_file_transfer --generate 1048576 --loss 5

# 10% loss (heavy — tests congestion control aggressively)
./rudp_file_transfer --generate 1048576 --loss 10

# Add latency (simulates WAN)
./rudp_file_transfer --generate 1048576 --loss 2 --delay 5000
```

### Using Linux Traffic Control (tc netem)

```bash
# Add realistic conditions to loopback
sudo tc qdisc add dev lo root netem \
    delay 5ms 2ms distribution normal \
    loss 1% 25% \
    duplicate 0.1% \
    reorder 2% 50%

# Run separate sender/receiver
./rudp_receiver -p 8000 -o received.bin &
./rudp_sender -t 127.0.0.1 -p 8000 -f testdata.bin

# Remove
sudo tc qdisc del dev lo root
```

### Comparing Against TCP

```bash
# Measure TCP RTT under load
ping -c 100 127.0.0.1  # baseline

# Add load + measure
iperf3 -s &  # TCP server
iperf3 -c 127.0.0.1 -t 10  # TCP client with stats

# Compare RUDP
./rudp_file_transfer --generate 104857600 --loss 1
# Look at "Final RTT" in output
```

### Success Criteria Verification

| Criterion | How to Verify |
|-----------|---------------|
| RTT 20% lower than TCP | Compare `rudp_file_transfer` RTT vs `ping` under load with `tc netem` |
| Transfer 1GB with loss | `./rudp_file_transfer --generate 1073741824 --loss 1` → check PASS |
| Recovery < 1ms on LAN | Look at RTO values in stats output on localhost |

---

## Project Structure

```
project2-rudp/
├── CMakeLists.txt              # Build system
├── README.md                   # This documentation
├── include/
│   ├── common.h                # Constants, type aliases, protocol parameters
│   ├── protocol.h              # Wire protocol: header, flags, ser/deser
│   ├── rtt_estimator.h         # RFC 6298 RTT/RTO calculation
│   ├── timer_wheel.h           # Hashed timing wheel
│   ├── sliding_window.h        # Send window with unacked tracking
│   ├── congestion_control.h    # Slow start + AIMD + fast recovery
│   └── rudp_connection.h       # Main state machine
├── src/
│   ├── protocol.cpp            # Serialization/deserialization
│   ├── rtt_estimator.cpp       # RTT estimation logic
│   ├── timer_wheel.cpp         # Timer wheel implementation
│   ├── sliding_window.cpp      # Window management
│   ├── congestion_control.cpp  # Congestion control FSM
│   ├── rudp_connection.cpp     # Connection state machine
│   ├── rudp_sender.cpp         # Sender application (main)
│   └── rudp_receiver.cpp       # Receiver application (main)
└── tools/
    └── file_transfer_test.cpp  # Loopback test with integrity check
```

---

## Key Differences from TCP

| Aspect | TCP | This RUDP |
|--------|-----|-----------|
| Header size | 20+ bytes | 11 bytes |
| Connection setup | 3-way + options | 3-way (minimal) |
| Head-of-line blocking | Yes | No (per-packet) |
| Congestion control | Complex (CUBIC, BBR) | Simplified Reno |
| Selective ACK | Optional (SACK) | Cumulative only (SACK ready) |
| Nagle's algorithm | On by default | Not implemented |
| Flow control | Receiver window | Congestion window only |
| Kernel overhead | Full TCP stack | Minimal (user-space) |

---

## Potential Extensions

1. **Selective ACK (SACK):** Report gaps in received sequence to allow targeted retransmission instead of Go-Back-N
2. **FEC (Forward Error Correction):** Send redundant packets to recover from loss without retransmission
3. **Multi-path:** Send data over multiple UDP sockets simultaneously
4. **Encryption:** Add a lightweight cipher (ChaCha20) to the payload
5. **BBR-style congestion control:** Model-based (bandwidth × RTT) instead of loss-based
