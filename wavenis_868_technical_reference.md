# Wavenis 868 MHz / Coronis Water-Meter Protocol  
## Consolidated Technical Reference: Known Behaviour, Host Protocol, Application Protocol, and Remaining Unknowns

**Prepared for:** reverse-engineering and implementing communication with an Elster/Honeywell TPR11/7-class Wavenis water-meter endpoint using non-Coronis 868 MHz radio hardware.

**Status:** evidence-based working reference, not an official Wavenis specification.

**Scope exclusions:** this document deliberately excludes Bluetooth/Wibree comparisons and firmware-upgrade/OTA-management features. It necessarily discusses the Wavenis radio link itself because that is the subject being implemented.

---

## 1. Purpose

Wavenis was a proprietary low-power radio architecture developed by Coronis Systems and later associated with Elster/Honeywell products. The publicly available material is fragmented:

- product datasheets describe capabilities but not the bitstream;
- WaveCard/WavePort manuals describe the host interface and radio behaviour but hide the physical implementation;
- application-profile documents describe meter commands and payloads;
- JWaveLib implements the host-side protocol and some Coronis sensor profiles;
- secondary sources claim additional PHY details that are not confirmed in the primary documents.

This document separates:

1. **Confirmed information** directly supported by a Coronis, Elster, Honeywell, Webdyn, or source-code document.
2. **Strong inferences** formed by combining multiple primary sources.
3. **Product-profile-specific information** that is valid for a particular Coronis endpoint but may not apply byte-for-byte to the TPR11/7.
4. **Secondary claims** that are plausible but not sufficiently verified.
5. **Missing information** required to implement Wavenis directly on a generic radio.

---

## 2. Confidence notation

| Marker | Meaning |
|---|---|
| **Confirmed** | Explicitly stated in a primary product manual, application specification, datasheet, or source code. |
| **Strong inference** | Not stated for the exact TPR11/7, but independently supported by compatible primary sources. |
| **Profile-specific** | Confirmed for another Coronis/Elster endpoint profile; useful, but not automatically transferable. |
| **Secondary claim** | Found only in a survey or third-party technical overview. Must be verified experimentally. |
| **Unknown** | No public source inspected gives enough information to implement it reliably. |

---

## 3. High-level conclusion

The public documents provide most of the system above the proprietary Wavenis baseband:

```text
Meter application commands and payloads       substantially known
Coronis host-to-WavePort serial protocol       known
Address width and partial address structure    known
Wake-up timing and exchange behaviour          substantially known
Radio mode selection                           known at profile-ID level
General PHY techniques                         known

Exact RF bitstream and FHSS implementation     not known
```

A WavePort/WaveCard performs the missing lower layers:

```text
Host application
    ↓
Coronis HCI / serial protocol
    ↓
WavePort or WaveCard
    ↓
Wavenis PHY + MAC + wake-up + FHSS + coding
    ↓
Remote meter endpoint
```

JWaveLib does **not** replace the WavePort radio. It communicates with a WavePort over serial and implements meter/application behaviour above it.

For a generic receiver or transceiver, the remaining work is therefore not primarily discovering meter commands. The main unresolved work is recreating the proprietary Wavenis radio/baseband pipeline.

---

# Part I — Target Product and General Wavenis Characteristics

## 4. Honeywell/Elster TPR11/7 product facts

The TPR11/7 technical datasheet identifies the radio module as a Wavenis endpoint with the following properties:

| Property | Published value |
|---|---|
| Protocol | Wavenis |
| Frequency technology | FHSS |
| Number of radio channels | 15 |
| Band | 868 MHz ISM |
| Direction | Bidirectional |
| Transmission power | 25 mW |
| Range | Up to 600 m, dependent on conditions |
| Rate | Up to 9.6 kbit/s |
| Battery life | Up to 15 years at 25 °C |
| Protection | IP68 |

The module supports:

- an initial meter value;
- a pulse value;
- 24 normal stored values;
- an extended memory of 2,100 values;
- monthly, weekly, daily, and freely configured logging intervals;
- battery, cable-break, pipe-burst, backflow, and manipulation alarms;
- day/night and weekend time-management functions.

**Confidence:** Confirmed for the TPR11/7.  
**Source:** [S1].

### 4.1 Important implication

The TPR11/7 datasheet confirms the exact regional radio family but does not give:

- the 15 centre frequencies;
- the channel order;
- the frequency deviation;
- the preamble or sync word;
- the raw frame;
- the FEC or interleaver;
- the application-command layout.

It is a capability and product-behaviour datasheet, not a radio specification.

---

## 5. Likely Wavenis PHY profile

The WavePort manual lists opaque physical-layer configuration values:

| Communication mode | PHY configuration |
|---|---:|
| 433 MHz FHSS, 9,600 baud | `0x00A1` |
| 868 MHz single channel, 4,800 baud | `0x0012` |
| 868 MHz single channel alarm band, 4,800 baud | `0x0094` |
| 868 MHz selectable single channel, 9,600 baud | `0x00A2` |
| **868 MHz FHSS, 9,600 baud** | **`0x00A3`** |
| 868 MHz FHSS, 19,200 baud | `0x00B3` |
| 869 MHz 500 mW band | `0x00B6` |
| 915 MHz FHSS, 19,200 baud | `0x00B9` |

The TPR11/7 is documented as 868 MHz, FHSS, and up to 9.6 kbit/s. Therefore:

> **The TPR11/7 most likely corresponds to Wavenis PHY configuration `0x00A3`.**

This is a **strong inference**, not a direct statement in the TPR11/7 datasheet.

**Sources:** [S1], [S3].

### 5.1 “Baud” versus useful throughput

The WavePort documentation calls the profile “9600 baud,” while the Honeywell datasheet says “up to 9.6 kbit/s.” Public material does not resolve whether:

- 9,600 is the uncoded symbol rate;
- 9,600 is the coded bit rate;
- 9,600 is an approximate application rate;
- line coding changes the relationship between bit and symbol rate.

For implementation, treat **9,600 symbols/s as a starting hypothesis**, not a final measured value.

---

## 6. General Wavenis radio features

A technical text describing the Wavenis RF ASIC says the family supports:

- 433, 868, and 915 MHz;
- approximately 2.4 to 100 kbit/s, with roughly 10 kbit/s described as typical;
- GFSK;
- FHSS;
- forward-error correction;
- data interleaving;
- automatic frequency control;
- point-to-point, broadcast, polling, and repeater operation.

It also describes the lower Wavenis implementation as an RF ASIC/baseband and protocol stack exposed through an HCI interface.

**Confidence:** Confirmed for the general Wavenis architecture, not every parameter for the TPR11/7.  
**Source:** [S2].

### 6.1 Architectural implication

The WavePort is not merely a conventional transparent FSK modem. It hides substantial protocol behaviour:

```text
Wake-up generation and detection
Frequency hopping
Radio synchronization
Physical framing
Forward-error correction
Interleaving
Acknowledgement handling
Polling synchronization
Relay handling
Possibly whitening/scrambling
Possibly integrity checking
```

This explains why the public host manuals expose opaque values such as `0x00A3` instead of radio-register settings.

---

# Part II — Addressing and Radio Mode Selection

## 7. Six-byte Wavenis radio address

Coronis host/application material consistently uses a **six-byte radio address**, represented as:

- 12 hexadecimal digits; or
- a 15-digit decimal/barcode form.

Example:

```text
Hex address: 01 1A 0A 30 AA A0
Text form:   011A0A30AAA0
```

JWaveLib places six address bytes before the application command in the data supplied to the WavePort.

**Confidence:** Confirmed.  
**Sources:** [S5], [S8], [S10].

---

## 8. Address field structure

An Elster/Coronis RTM application document describes the 48-bit address as:

```text
bits 47..40   Test-bench identifier       8 bits
bits 39..32   Product identifier          8 bits
bits 31..24   Year of production          8 bits
bits 23..20   Wavenis physical layer      4 bits
bits 19..0    Product serial number       20 bits
```

Example address:

```text
41 16 06 60 00 01
         └─ high nibble of byte 4 = PHY identifier 6
```

The manual also describes converting a decimal product serial form into the six-byte hexadecimal address.

**Confidence:** Confirmed for the Elster AMCO RTM family; likely indicative of wider Coronis addressing.  
**Source:** [S6].

### 8.1 Known limitation

The public documents do not map the four-bit address PHY field to the 16-bit WavePort PHY configurations.

Unknown mapping example:

```text
address PHY nibble  ?  →  WavePort PHYCONFIG 0x00A3
```

The WavePort does confirm that an endpoint indicates its transmission mode in its address. When automatic mode selection is enabled, the WavePort analyses the target address and switches its own communication mode accordingly.

**Confidence:** Confirmed that mode information is in the address; mapping unknown.  
**Source:** [S3].

---

# Part III — Wake-Up, Timing, and Exchange Behaviour

## 9. Endpoint duty cycling

Wavenis endpoints do not need to remain in continuous RF receive mode.

The WavePort manual defines:

### `AWAKENING_PERIOD` — parameter `0x00`

- expressed in multiples of 100 ms;
- default `0x0A`, meaning 1 second;
- value `0` means nearly continuous reception, approximately every 20 ms.

This is the receiver’s periodic RF activity-check interval.

**Confidence:** Confirmed.  
**Source:** [S3].

---

## 10. Long and short wake-up procedures

When transmitting a frame, the sender first performs a radio wake-up procedure. The manual describes the wake-up preamble only as a **succession of binary symbols**.

Two wake-up types exist.

### 10.1 Long wake-up

Used when sending a request to a sleeping remote module.

Default:

```text
1,100 ms
```

The manual recommends:

```text
long wake-up duration ≈ remote awakening period + 100 ms
```

For a remote module checking once per second:

```text
1,000 ms receiver interval + 100 ms margin = 1,100 ms
```

This prevents the complete wake-up transmission from falling between two receiver checks.

### 10.2 Short wake-up

Used only for the response to a point-to-point request.

Fixed duration:

```text
50 ms
```

It cannot be changed.

### 10.3 Receiver processing after wake-up detection

Once a receiver detects the wake-up procedure, it:

1. starts a timeout while waiting for a synchronization word;
2. validates the wake-up preamble;
3. remains ready for the actual synchronized data frame if validation succeeds.

The exact symbol pattern and synchronization word are not disclosed.

**Confidence:** Confirmed.  
**Source:** [S3].

---

## 11. Likely point-to-point transaction timeline

A normal active read is likely to resemble:

```text
Reader/transmitter
    ├─ Long wake-up: normally ~1.1 s
    ├─ Synchronization sequence
    ├─ Addressed request
    └─ Switch rapidly to receive

Remote meter
    ├─ Optional/normal RF acknowledgement
    ├─ Process request
    ├─ Short wake-up: 50 ms
    ├─ Synchronization sequence
    └─ Application response
```

The application response can then be returned by the WavePort to its host as `RECEIVED_FRAME` (`0x30`).

The exact ordering of the RF acknowledgement relative to the application response is not fully specified at bit/frame level, but the host manual distinguishes:

- failure to receive the RF acknowledgement;
- failure to receive the application response.

**Confidence:** Strong inference from confirmed host behaviour.

---

## 12. Radio acknowledgement and retries

The WavePort supports a radio acknowledgement mechanism controlled by `RADIO_ACKNOWLEDGE`.

When enabled:

- failure to receive an acknowledgement causes the request to be retransmitted;
- the manual states that the request is resent three times before reporting an error.

When disabled:

- the WavePort waits for `RADIO_USER_TIMEOUT` before reporting a response failure.

### `RADIO_USER_TIMEOUT`

Default:

```text
2 seconds
```

Timeout start:

- with radio ACK enabled: starts after request acknowledgement;
- with radio ACK disabled: starts immediately after request transmission.

The host receives separate error causes:

```text
0x01  RF acknowledgement not received
0x02  RF application response not received
```

**Confidence:** Confirmed.  
**Source:** [S3].

---

## 13. Polling mode

Wavenis supports a synchronized polling mode in addition to ordinary point-to-point requests.

### 13.1 Polling route

A `POLLING_ROUTE` table contains addresses of endpoints to query.

### 13.2 Non-selective polling

The older WaveCard manual states:

- all modules within range are synchronized by the transmitter;
- a short wake-up is sent every `POLLING_TIME`;
- only the endpoints selected for interrogation respond;
- endpoints are returned to their normal wake-up period after polling.

### 13.3 Selective polling

Selective polling adds a group number. A module responds only if:

- it belongs to the requested group; and
- its address is in `POLLING_ROUTE`.

### 13.4 Polling timing

`POLLING_TIME` defaults to one second.

After sending a polling frame, the transmitter waits for the full polling interval before advancing to the next endpoint. Even if the response arrives early, the next request is delayed until the slot boundary for synchronization reasons.

Polling is exposed through:

```text
0x26  REQ_SEND_POLLING
0x32  RECEIVED_FRAME_POLLING
```

The target addresses are held in the polling-route configuration rather than repeated in each polling request payload.

**Confidence:** Confirmed.  
**Sources:** [S4], [S3].

---

## 14. Broadcast and unsolicited messages

The host protocol supports:

```text
0x28  REQ_SEND_BROADCAST
0x2A  REQ_SEND_BROADCAST_MESSAGE
0x34  RECEIVED_BROADCAST_RESPONSE
0x38  RECEIVED_BROADCAST_FRAME
0x24  REQ_SEND_BROADCAST_RESPONSE
```

A broadcast request may target a group or all endpoints. Responses are delivered individually to the host.

**Confidence:** Confirmed for the WavePort/WaveCard protocol.  
**Source:** [S3].

---

## 15. Alarms

The Webdyn Wavenis gateway accepts asynchronous alarm messages from modules and acknowledges them to the sender.

The TPR11/7 datasheet lists alarms such as:

- low battery;
- cable break;
- pipe burst;
- backflow;
- manipulation/tamper.

Therefore, a receive-only implementation may observe alarms even when it cannot initiate a normal meter read.

**Confidence:** Confirmed capability; actual enabled alarm configuration is deployment-specific.  
**Sources:** [S1], [S5].

---

## 16. Periodic automatic transmission (“pseudo bubble-up”)

The Elster AMCO RTM profile supports a periodic automatic-transmission mechanism called **pseudo bubble-up**.

Configurable parameters include:

```text
0x68  Start hour/minute/second
0x69  Transmission interval
0x6A  Application-command buffer
0x6B  Maximum cancellation timeout
```

Supported automatic commands include:

```text
0x01  Current reading
0x03  Daily consumption profile
0x06  Time-of-use buckets
0x07  Datalogging table
```

The interval encoding supports time units ranging from minutes to days.

**Confidence:** Confirmed for the Elster AMCO RTM profile. It is not proof that every TPR11/7 is configured for automatic transmission.  
**Source:** [S6].

### 16.1 Receiver-only implication

Before implementing transmission, passively monitor the full relevant band for an extended period. A TPR11/7 deployment may:

- transmit only when polled;
- emit alarms;
- periodically emit readings;
- transmit when a utility reader is present;
- use a mixture of these modes.

---

# Part IV — Coronis Host-to-WavePort Protocol

## 17. What JWaveLib actually implements

JWaveLib is Java middleware for communicating with Coronis sensors through Coronis WavePort products. Its examples:

1. open a serial WavePort;
2. create a `WaveFlow` object with a six-byte address;
3. call methods such as `getCurrentValue()` and `getDailyData()`.

It does not implement raw GFSK demodulation, frequency hopping, FEC, interleaving, or the wake-up waveform.

**Confidence:** Confirmed from the repository.  
**Source:** [S8].

---

## 18. Physical host link

The JWaveLib serial implementation configures:

```text
Interface:     asynchronous RS-232 or TTL
Baud rate:    9,600
Data bits:    8
Stop bits:    1
Parity:       none
Flow control: none
```

This is the host-to-WavePort link, not the radio symbol rate.

**Confidence:** Confirmed.  
**Source:** [S12].

---

## 19. Serial frame format

JWaveLib constructs WavePort frames as:

```text
FF 02 LEN CMD DATA... CRC_LO CRC_HI 03
```

Fields:

| Field | Size | Meaning |
|---|---:|---|
| `SYN` | 1 | `0xFF` |
| `STX` | 1 | `0x02` |
| `LEN` | 1 | Length from `LEN` through the two CRC bytes |
| `CMD` | 1 | WavePort command |
| `DATA` | variable | Command payload |
| `CRC_LO` | 1 | CRC low byte |
| `CRC_HI` | 1 | CRC high byte |
| `ETX` | 1 | `0x03` |

For `N` data bytes:

```text
LEN = N + 4
```

because the CRC input consists of:

```text
LEN + CMD + N data bytes
```

and `LEN` also counts the two CRC bytes.

**Confidence:** Confirmed from code.  
**Source:** [S9].

---

## 20. Serial CRC

JWaveLib implements the Coronis host-frame CRC as:

```text
Initial value: 0x0000
Polynomial:    0x8408
Processing:    reflected / least-significant-bit first
Final XOR:     none shown
Byte order:    low byte first, then high byte
CRC input:     LEN, CMD, DATA...
```

Pseudo-code:

```text
crc = 0

for byte in message:
    crc ^= byte

    repeat 8 times:
        if crc bit 0 is set:
            crc = (crc >> 1) XOR 0x8408
        else:
            crc = crc >> 1
```

This CRC applies to the serial/HCI frame. It must **not** be assumed to be the Wavenis radio-frame integrity check.

**Confidence:** Confirmed from source code.  
**Sources:** [S9], [S11].

---

## 21. Important WavePort commands

### 21.1 Link control

| Command | Meaning |
|---:|---|
| `0x06` | ACK |
| `0x15` | NAK |
| `0x00` | Error |

### 21.2 Radio exchange

| Command | Direction/use |
|---:|---|
| `0x20` | `REQ_SEND_FRAME`: send addressed frame and wait for response |
| `0x21` | `RES_SEND_FRAME`: WavePort transmission status |
| `0x22` | `REQ_SEND_MESSAGE`: addressed message without waiting for response |
| `0x24` | response to a received broadcast |
| `0x26` | polling request |
| `0x28` | broadcast request |
| `0x2A` | broadcast message without waiting for response |
| `0x30` | received point-to-point frame |
| `0x31` | reception/exchange error |
| `0x32` | polling response |
| `0x34` | broadcast response |
| `0x35` | relayed received frame |
| `0x36` | received multiframe |
| `0x37` | exchange-complete/status frame |
| `0x38` | received broadcast frame |

### 21.3 Radio-board configuration

| Command pair | Meaning |
|---|---|
| `0x40` / `0x41` | write internal radio parameter |
| `0x50` / `0x51` | read internal radio parameter |
| `0x42` / `0x43` | change UART baud |
| `0x44` / `0x45` | change TX power |
| `0x60` / `0x61` | select channel |
| `0x62` / `0x63` | read channel |
| `0x64` / `0x65` | select PHY configuration |
| `0x66` / `0x67` | read PHY configuration |
| `0x68` / `0x69` | read remote RSSI |
| `0x6A` / `0x6B` | read local RSSI |
| `0xA0` / `0xA1` | WavePort firmware version |
| `0xB0` | test mode |

**Confidence:** Confirmed.  
**Sources:** [S3], [S9].

---

## 22. Point-to-point host exchange

A host sends:

```text
CMD  = 0x20
DATA = target address[6] + application payload
```

Example logical payload:

```text
01 23 45 67 89 AB 01
└──── target address ────┘ └ current-reading command
```

The WavePort then produces:

1. low-level serial acknowledgement as required;
2. `RES_SEND_FRAME` (`0x21`) with success/error;
3. `RECEIVED_FRAME` (`0x30`) containing:
   - the six-byte transmitter address;
   - the received application data.

The application must not mistake `RES_SEND_FRAME` for the meter response. It only confirms the radio board’s handling/transmission status.

**Confidence:** Confirmed.  
**Sources:** [S3], [S8], [S9].

---

## 23. Application payload limit and relays

Maximum point-to-point application data:

```text
152 bytes
```

Relay mode reduces capacity:

```text
max = 152 - (2 + 6 × repeater count)
```

Result:

| Repeaters | Maximum application bytes |
|---:|---:|
| 0 | 152 |
| 1 | 144 |
| 2 | 138 |
| 3 | 132 |

This reduction is evidence that relay metadata is inserted into the hidden radio frame.

**Confidence:** Confirmed.  
**Source:** [S3].

---

## 24. Test mode

WavePort/WaveCard command `0xB0` supports:

| Value | Mode |
|---:|---|
| `0x00` | Continuous receive |
| `0x01` | Continuous transmit without modulation |
| `0x02` | Continuous transmit with modulation |
| `0x03` | Standby |

A real 868 MHz WaveCard in test mode would be an extremely useful reference instrument.

Potential measurements:

- RF centre frequency or frequencies;
- occupied bandwidth;
- FSK deviation;
- oscillator error;
- whether modulated test mode hops;
- repeated modulation pattern;
- receiver sensitivity experiments.

The manual does not specify the modulated test pattern.

**Confidence:** Confirmed.  
**Sources:** [S3], [S4].

---

## 25. Single-channel selection does not reveal FHSS channels

The host API includes channel-selection commands, but the manual ties selectable channel numbers to the single-channel 9,600-baud profile (`0x00A2`).

It does not expose:

- the 15-channel table for `0x00A3`;
- the active FHSS hop;
- the hop order;
- the dwell sequence.

Therefore, reading or writing the WavePort “channel” is not a direct way to recover the `0x00A3` hopping plan.

---

# Part V — Meter Application Protocol

## 26. Application-message boundary

The Webdyn gateway’s raw command demonstrates that the application payload begins with the Wavenis application command and that the destination address is supplied separately.

Example:

```text
Address:  01 1A 0A 30 AA A0
Request:  10 01 20 01
Response: 90 01 20 01 06
```

The gateway says the raw data is inserted into a Wavenis `REQ_SEND_FRAME`.

This is valuable known plaintext.

Interpretation:

```text
10        Read parameter(s)
01        Number of requested parameters
20        Parameter ID
01        Requested/expected parameter length
```

Response:

```text
90        Read-parameter acknowledgement
01        Number of returned parameters
20        Parameter ID
01        Parameter length
06        Parameter value
```

**Confidence:** Confirmed for the Webdyn-supported Coronis module command profile.  
**Source:** [S5].

---

## 27. JWaveLib application commands

JWaveLib defines:

| Request | Response | Meaning |
|---:|---:|---|
| `0x01` | `0x81` | Current probe/counter value |
| `0x03` | `0x83` | Standard datalog |
| `0x06` | `0x86` | Extended datalog for generic datalogging modules |
| `0x09` | `0x89` | Extended WaveFlow datalog |
| `0x12` | `0x92` | Read date/time |
| `0x13` | `0x93` | Set date/time |
| `0x20` | `0xA0` | Read module type |
| `0x28` | `0xA8` | Read module firmware |
| `0x10` | `0x90` | Read sensor parameter(s) |
| `0x11` | `0x91` | Write sensor parameter(s) |
| `0x0A` | `0x8A` | Reset/reconfigure datalogging |

**Confidence:** Confirmed from the open-source implementation.  
**Source:** [S10].

---

## 28. Elster AMCO RTM application commands

The newer/different RTM profile defines:

| Request | Response | Meaning |
|---:|---:|---|
| `0x01` | `0x81` | Current reading |
| `0x02` | `0x82` | Program current register |
| `0x03` | `0x83` | Daily consumption profile |
| `0x04` | `0x84` | Leakage event table |
| `0x06` | `0x86` | Time-of-use buckets |
| `0x07` | `0x87` | Datalogging table |
| `0x0A` | `0x8A` | Configure alarm route |
| `0x0B` | `0x8B` | Read encoder internal data |
| `0x0C` | `0x8C` | Detect encoder model |
| `0x18` | `0x98` | Read parameter(s) |
| `0x19` | `0x99` | Write parameter(s) |

**Confidence:** Confirmed for the Elster AMCO RTM profile.  
**Source:** [S6].

---

## 29. Critical warning: command-profile differences

Do not combine all discovered application commands into one universal table.

Examples of differences:

### Parameter access

```text
JWaveLib / Webdyn example:   0x10 → 0x90, 0x11 → 0x91
Elster AMCO RTM:             0x18 → 0x98, 0x19 → 0x99
```

### Extended/datalog access

```text
JWaveLib WaveFlow:           0x09 → 0x89
Elster AMCO RTM:             0x07 → 0x87
```

This indicates product generation or profile differences.

For a TPR11/7:

- `0x01 → 0x81` is strongly supported across families;
- `0x03 → 0x83` is strongly supported;
- parameter and extended-log commands must be verified against the actual endpoint.

---

## 30. Current-reading payload: legacy one-counter WaveFlow

JWaveLib’s `WaveFlow` parser assumes:

```text
offset 0..5    module radio address
offset 6       response command 0x81
offset 7       profile/status byte
offset 8       profile/status byte
offset 9..12   four-byte counter, MSB first
```

The parser starts the counter three bytes after the end of the six-byte ID:

```text
reading = data[9] << 24
        | data[10] << 16
        | data[11] << 8
        | data[12]
```

JWaveLib labels the result as `m3`, but the source does not perform a pulse-factor or decimal scaling calculation in this method. Therefore, treat the value as a **32-bit unsigned index** until correlated with the mechanical meter and configured pulse value.

**Confidence:** Confirmed for JWaveLib’s supported one-counter WaveFlow profile.  
**Source:** [S13].

---

## 31. Current-reading payload: Elster AMCO RTM profile

The RTM profile defines a richer response:

```text
0x81
23-byte generic header
4-byte current reading per pulse port, MSB first
```

For four pulse ports:

```text
total response length = 40 bytes
```

For two encoder ports:

```text
total response length = 32 bytes
```

A missing/invalid reading may use a sentinel such as:

```text
0x7FFFFFFF
```

**Confidence:** Confirmed for the Elster AMCO RTM profile, not necessarily TPR11/7.  
**Source:** [S6].

### 31.1 Why this matters

A parser must identify the endpoint profile before assuming where the four-byte reading begins.

Possible layouts already observed:

```text
Legacy WaveFlow:
0x81 + two status bytes + reading

Elster AMCO RTM:
0x81 + 23-byte generic header + reading(s)
```

---

## 32. Standard datalog: JWaveLib WaveFlow

JWaveLib documents a standard datalog response as:

```text
6-byte module ID
0x83
1-byte functional mode
1-byte application status
48 bytes probe/input A
48 bytes probe/input B
6-byte timestamp
1-byte measurement-frequency encoding
```

It reads 24 four-byte values from the first 96-byte data area and derives timestamps backwards from the final timestamp and measurement frequency.

The implementation primarily supports a one-counter WaveFlow despite the generic two-area layout.

**Confidence:** Confirmed for the implementation, but exact endpoint compatibility must be tested.  
**Source:** [S13].

---

## 33. Extended datalog: JWaveLib WaveFlow

Request:

```text
6-byte address
0x09
1-byte requested index mask
2-byte number of measurements, MSB first
2-byte starting index, MSB first
```

For a one-counter WaveFlow, the requested index mask is `0x01`.

A starting index of `0x0000` means to begin from the most recent entry.

**Confidence:** Confirmed from code.  
**Source:** [S10].

---

## 34. Datalog table: Elster AMCO RTM

Request:

```text
0x07
1-byte port mask
2-byte expected readings per port, MSB first
2-byte offset
```

Port-mask low bits correspond to ports A through D.

If the response is too large for one radio frame, the endpoint automatically uses Coronis multiframe transmission.

First response frame:

```text
0x87
23-byte generic header
7-byte datalog parameters
7-byte timestamp for most recent returned reading
1-byte decreasing frame counter
variable data
```

Following frames:

```text
0x87
1-byte decreasing frame counter
variable data
```

Only the most recent returned log is directly timestamped; earlier timestamps must be reconstructed from the logging configuration and record order.

**Confidence:** Confirmed for the Elster AMCO RTM profile.  
**Source:** [S6].

---

## 35. Daily profile: Elster AMCO RTM

Request:

```text
0x03
```

Response begins:

```text
0x83
23-byte generic header
7-byte timestamp of last logged reading
7-byte datalogging-parameter area
current-reading area
selected historical reading area
```

Response length depends on port count:

| Ports | Total length |
|---:|---:|
| 1 | 62 bytes |
| 2 | 86 bytes |
| 3 | 110 bytes |
| 4 | 134 bytes |

The profile returns the current readings plus selected historical positions. The document warns that it represents daily information correctly only when hourly datalogging is configured.

**Confidence:** Confirmed for the Elster AMCO RTM profile.  
**Source:** [S6].

---

## 36. Date/time and datalog interval encoding

JWaveLib expects a date/time structure containing fields such as:

```text
day
month
year offset from 2000
day of week
hour
minute
```

Its datalog-period byte uses:

```text
bits 7..2  measurement-period multiplier
bits 1..0  time unit
```

JWaveLib interprets units as:

```text
00  1 minute
01  5 minutes
10  15 minutes
11  30 minutes
```

The Elster AMCO pseudo-bubble-up interval uses a similar high-six-bit multiplier but different unit meanings:

```text
00  minute
01  hour
1x  day
```

This reinforces that interval-byte interpretation is parameter-specific and must not be reused blindly.

---

## 37. Application status and alarms

The RTM profile’s application-status byte includes product-specific flags such as:

- low battery;
- tamper;
- leakage;
- encoder communication failure;
- encoder misread;
- backflow.

The exact bit allocation differs between pulse and encoder profiles.

The TPR11/7 advertises a related but not necessarily identical alarm set. A decoder should preserve unknown status bytes rather than discard them.

**Confidence:** Confirmed at family level; exact TPR bit layout unknown.  
**Sources:** [S1], [S6].

---

# Part VI — Encryption and Security Evidence

## 38. AES status

A third-party Wavenis overview claims:

```text
Security: 128-bit AES
```

No inspected primary TPR11/7, WavePort, JWaveLib, or Webdyn Wavenis configuration document requires an AES key for ordinary WaveFlow communication.

The Webdyn document explicitly discusses keying/encryption for Wireless M-Bus while its Wavenis module configuration includes address, type, repeaters, data mode, input count, and schedule but no Wavenis key.

Conclusion:

- AES appears to have been a possible Wavenis-family capability.
- There is no public evidence inspected that the target TPR11/7 deployment encrypts its normal application payload.
- Lack of a visible key setting is not mathematical proof that no factory key or lower-layer security exists.
- First attempt decoding without AES.
- Only introduce AES as a hypothesis after correct demodulation, synchronization, FEC, and integrity validation still produce high-entropy payloads.

**Confidence:** AES capability is a secondary claim; AES use on the target is unknown.  
**Sources:** [S5], [S7].

---

# Part VII — Secondary PHY Claims and Starting Hypotheses

## 39. BCH(31,21)

A third-party overview states:

```text
Forward error correction: BCH(31,21)
```

This would imply:

```text
21 information bits → 31 coded bits
code rate = 21/31 ≈ 0.6774
overhead ≈ 47.6%
```

A conventional binary BCH(31,21) code is commonly associated with two-bit correction, but the public Wavenis primary documents inspected do not specify:

- the generator polynomial;
- bit ordering;
- systematic versus non-systematic encoding;
- shortening/puncturing;
- codeword alignment;
- which fields are protected;
- whether soft decisions are expected.

Treat BCH(31,21) as a **high-value experimental hypothesis**, not a confirmed implementation fact.

### 39.1 Experimental test

After obtaining repeatable raw bits:

1. try both bit polarities;
2. try all possible 31-bit alignments;
3. try bit reversal within bytes and codewords;
4. account for possible deinterleaving before syndrome tests;
5. test candidate primitive/generator polynomials;
6. look for a sharp increase in valid syndromes at one alignment.

**Confidence:** Secondary claim.  
**Source:** [S7].

---

## 40. 50 kHz bandwidth

The same secondary overview states:

```text
Bandwidth: 50 kHz
```

It does not define whether this means:

- channel spacing;
- occupied bandwidth;
- 20 dB bandwidth;
- receiver filter bandwidth;
- nominal channel width.

If it is approximately occupied bandwidth, a rough Carson-rule estimate for 9.6 ksymbols/s is:

```text
BW ≈ 2 × (deviation + symbol rate)

50 kHz ≈ 2 × (deviation + 9.6 kHz)

deviation ≈ 15.4 kHz
```

Therefore a provisional measurement hypothesis is:

```text
symbol rate: approximately 9.6 ksymbols/s
deviation:   approximately ±15 kHz
occupied BW: approximately 50 kHz
```

Do not program a narrow receiver solely from this estimate. Initial acquisition should use a wider filter and then measure actual deviation and occupied bandwidth from IQ data.

**Confidence:** Secondary claim plus engineering estimate.  
**Source:** [S7].

---

## 41. Synchronous and asynchronous MAC claim

A user-provided survey excerpt describes:

- synchronous operation using a combination of CSMA and TDMA/random slots;
- asynchronous operation using CSMA/CA.

The primary WaveCard documentation does independently confirm synchronized polling, group polling, timing slots, broadcast, and asynchronous alarm-like behaviour, but it does not provide enough detail to reproduce the survey’s MAC algorithms.

Treat the survey description as conceptual context only.

---

# Part VIII — What Is Still Missing

## 42. Exact 868 MHz FHSS channel table

**Known:**

```text
15 channels
868 MHz ISM region
profile likely 0x00A3
```

**Candidate (bench-observed, this project, not yet independently confirmed):**

A 15-channel, 100 kHz-spaced grid, 867.569-868.969 MHz, derived from RSSI-burst
locations found with the `hunt`/`scan` instrument in this repo:

| Channel | Candidate frequency |
| ------: | -------------------: |
| 0 | 867.569 MHz |
| 1 | 867.669 MHz |
| 2 | 867.769 MHz |
| 3 | 867.869 MHz |
| 4 | 867.969 MHz |
| 5 | 868.069 MHz |
| 6 | 868.169 MHz |
| 7 | 868.269 MHz |
| 8 | 868.369 MHz |
| 9 | 868.469 MHz |
| 10 | 868.569 MHz |
| 11 | 868.669 MHz |
| 12 | 868.769 MHz |
| 13 | 868.869 MHz |
| 14 | 868.969 MHz |

**Confidence:** Secondary claim (own bench measurement, not cross-checked
against a reference WavePort). Consistent with the confirmed "15 channels,
868 MHz ISM" fact above and with the 50 kHz occupied-bandwidth secondary claim
(§40) at 100 kHz spacing. Still unconfirmed:

- whether these are the true synthesizer centre frequencies or offset by a
  fixed error (check `freqErr` reported at burst end - reference the
  `capture`/`hunt` FREQEST read in `wavenis_radio.cpp`);
- channel spacing at the edges of the band (only 15 channels observed inside
  this span - no evidence yet on whether the plan continues outside it);
- whether all products/power classes (25 mW vs 500 mW) share this table.

**Missing:**

- occupied bandwidth relative to spacing;
- band-edge handling;
- whether all products use the same table;
- whether 25 mW and 500 mW products use different tables.

Without these values, a narrowband receiver cannot know where to tune with
certainty - the table above is the current best working hypothesis for that.

---

## 43. Hopping sequence and timing

Missing details include:

- hop-order generation;
- initial channel selection;
- whether the sequence is global, address-derived, session-derived, or pseudo-random;
- whether wake-up symbols hop;
- whether synchronization occurs on every hop;
- whether one packet spans multiple channels;
- whether request and response use the same channel;
- whether retries advance to another channel;
- hop dwell time;
- guard time;
- channel-set synchronization;
- interaction with carrier sensing.

The term “fast FHSS” in secondary literature is not enough to implement it.

---

## 44. Exact GFSK parameters

Missing:

- exact symbol rate;
- mark/space frequency deviation;
- Gaussian filter BT product;
- modulation index;
- occupied bandwidth definition;
- receiver bandwidth;
- AFC loop behaviour;
- frequency-error tolerance;
- discriminator polarity;
- ramp-up/ramp-down timing;
- power-amplifier shaping.

General GFSK support does not uniquely determine these values.

---

## 45. Wake-up binary-symbol pattern

Known:

- long wake-up is normally 1.1 s;
- short wake-up is 50 ms;
- it is a succession of binary symbols;
- the receiver validates several wake-up symbols;
- sync follows wake-up.

Missing:

- symbol pattern;
- symbol period;
- whether pattern is alternating `1010...`, repeated bytes, a PN sequence, or another code;
- whether it is whitened or FEC-coded;
- whether it hops;
- required number of valid symbols;
- tolerance and correlation rules;
- transition from wake-up to sync;
- whether long and short wake-ups differ only by duration.

This is one of the largest blockers to active transmission.

---

## 46. Synchronization word

Missing:

- exact sync value;
- length;
- bit order;
- polarity;
- Hamming-distance tolerance;
- whether sync depends on PHY configuration;
- whether request, response, polling, and broadcast use the same sync;
- whether a length/type field immediately follows it.

Without sync, packet boundaries cannot be reliably established.

---

## 47. Line coding and bit order

Unknown:

- raw NRZ versus Manchester/differential Manchester;
- data inversion;
- bit order within bytes;
- byte order for non-application fields;
- differential encoding;
- run-length constraints;
- symbol mapping to upper/lower GFSK tone.

Application values being MSB first does not prove radio bits are emitted MSB first.

---

## 48. Whitening or scrambling

Unknown:

- whether whitening exists;
- LFSR polynomial;
- initial state;
- seed source;
- reset location;
- fields excluded from whitening;
- order relative to FEC/interleaving;
- whether seed varies by address/channel/frame counter.

A whitened frame will not visibly contain the meter address or known command bytes.

---

## 49. Interleaver

Known only at feature level.

Missing:

- block size;
- matrix dimensions;
- bit versus symbol interleaving;
- permutation;
- handling of incomplete blocks;
- whether header and payload use different blocks;
- order relative to whitening and FEC;
- per-profile variations.

Until deinterleaving is correct, BCH or CRC testing may fail even if the raw bits are otherwise valid.

---

## 50. FEC details

General Wavenis descriptions confirm FEC. BCH(31,21) is only a secondary claim.

Missing:

- exact code;
- generator polynomial;
- parity construction;
- bit ordering;
- shortening;
- puncturing;
- codeword synchronization;
- protected fields;
- error-detection versus correction policy;
- hard versus soft-decision decoding;
- use of separate codes for header and payload.

---

## 51. Radio-frame structure

The WavePort adds hidden radio metadata around the application payload.

Likely categories, inferred from capabilities:

```text
frame/exchange type
source address
destination address or group
sequence or transaction identifier
relay count and relay addresses
timeout information
polling/group information
application length
application payload
integrity field
```

Evidence for hidden metadata includes:

- relay addresses reducing maximum payload;
- timeout information being carried to the final repeater;
- separate point-to-point, message, polling, broadcast, and relay modes;
- source address returned by `RECEIVED_FRAME`.

The exact field order and sizes remain unknown.

---

## 52. Radio integrity check

The host serial CRC is known, but the radio integrity mechanism is not.

Unknown possibilities:

- same reflected CRC-16;
- a different CRC-16;
- CRC-8/CRC-32;
- FEC parity plus CRC;
- separate header and payload CRCs;
- cryptographic MIC in secured profiles.

A decoded packet should not be considered valid until a repeatable integrity rule is identified.

---

## 53. RF acknowledgement format

Known:

- acknowledgements are optional/configurable;
- missing ACK and missing application response are separate errors;
- retries occur after missing ACK;
- polling does not behave like ordinary PTP ACK exchange.

Missing:

- ACK preamble type;
- sync;
- length;
- address fields;
- sequence matching;
- integrity field;
- response delay;
- channel used;
- whether ACK uses short wake-up;
- whether application responses themselves require ACK.

---

## 54. Carrier-sense and backoff rules

Unknown:

- RSSI threshold;
- clear-channel assessment duration;
- random backoff range;
- retry limit at MAC level versus host level;
- channel-selection interaction;
- special behaviour for broadcast/alarm/pseudo-bubble-up;
- collision handling.

This matters for lawful and battery-safe active transmission.

---

## 55. Mapping from radio-address PHY nibble

Known:

- four address bits identify a Wavenis physical layer;
- WavePort can select its mode from the remote address.

Missing:

- mapping table;
- checksum or validation of address;
- whether the nibble maps directly to a family or a complete `PHYCONFIG`;
- regional/product overrides.

---

## 56. Exact TPR11/7 application profile

Although `0x01 → 0x81` is highly likely, unknown TPR11/7-specific details include:

- exact response length;
- number and meaning of bytes before the index;
- whether a generic header is present;
- unit/scaling;
- pulse multiplier;
- whether reading represents pulses, litres, or a configured engineering unit;
- overflow behaviour;
- sentinel values;
- exact alarm-bit layout;
- exact parameter command family (`0x10/0x11` versus another profile);
- exact extended-datalog command;
- RTC format;
- firmware-dependent variations.

A known response captured through a genuine WavePort would resolve much of this.

---

# Part IX — Implementation Strategy

## 57. First decision: receiver-only or transceiver

### Receiver-only is sufficient only when something transmits

Possible receive-only sources:

- periodic pseudo-bubble-up/current-reading messages;
- alarms;
- traffic caused by an official reader;
- polling by an existing gateway;
- repeaters forwarding traffic.

### Active meter reading requires transmission

To initiate `0x01`, a custom system must reproduce:

```text
long wake-up
FHSS/channel synchronization
radio frame
addressing
radio ACK handling
response reception
possibly response acknowledgement
```

A module sold merely as an “868 MHz receiver” cannot do this. A transceiver is required.

---

## 58. Recommended passive-discovery phase

### 58.1 Use a wideband SDR first

A narrowband radio can monitor only one channel at a time. The target uses 15-channel FHSS, so initial discovery is easier with IQ recording wide enough to capture the active 868 MHz range.

Record:

- several hours without a known reader;
- periods with water usage;
- likely collection times;
- any known utility-reading event;
- at least several seconds before and after a visible long transmission.

### 58.2 Identify RF bursts

Look for:

- a roughly 1.1-second repetitive wake-up region;
- a shorter packet immediately afterward;
- a possible short acknowledgement;
- a response within approximately two seconds;
- a 50 ms wake-up immediately before the response;
- the same exchange repeated on other channels after failure.

### 58.3 Measure

For each burst:

- centre frequency;
- occupied bandwidth;
- tone separation/deviation;
- symbol period;
- duration;
- channel transitions;
- time between request, ACK, and response;
- repeated patterns.

---

## 59. Known-plaintext experiments

The best reverse-engineering setup is a real 868 MHz WaveCard/WavePort plus an SDR.

Useful transmissions:

### 59.1 Read current value

```text
application request: 01
expected response:    81 ...
```

### 59.2 Read application-status parameter

Known Webdyn example:

```text
request:  10 01 20 01
response: 90 01 20 01 06
```

### 59.3 Read type and firmware

JWaveLib profile:

```text
20 → A0
28 → A8
```

### 59.4 Repeated identical frames

Repeatedly send exactly the same request while capturing IQ.

Compare:

- which bits remain fixed;
- which fields change;
- whether channel changes alter whitening;
- whether sequence counters exist;
- whether FEC/parity regions can be isolated.

---

## 60. Suggested decode pipeline

The actual order is unknown, but a working investigation pipeline is:

```text
IQ samples
  ↓
frequency correction / AFC estimate
  ↓
GFSK discriminator
  ↓
symbol timing recovery
  ↓
hard and soft symbol streams
  ↓
wake-up detection
  ↓
sync search
  ↓
packet extraction
  ↓
candidate dewhitening
  ↓
candidate deinterleaving
  ↓
candidate FEC decoding
  ↓
candidate MAC parsing
  ↓
integrity validation
  ↓
application payload
  ↓
WaveFlow / TPR parser
```

The order of dewhitening, deinterleaving, and FEC may differ. Preserve intermediate bitstreams so all orderings can be tested offline.

---

## 61. Validation criteria

Do not declare success based only on a plausible-looking counter.

A reliable decoder should satisfy multiple independent checks:

1. repeatable sync detection;
2. stable packet-length rule;
3. valid integrity check;
4. valid FEC syndromes or correction metrics;
5. correct six-byte source/destination addresses;
6. known application commands (`0x81`, `0x83`, etc.);
7. monotonic or physically plausible meter index;
8. reading changes matching known water usage;
9. repeated frames decode consistently across channels;
10. alarm/status bits behave plausibly;
11. no dependence on manually chosen offsets for each packet.

---

## 62. Porting to an embedded transceiver

After the SDR decoder works:

1. configure GFSK with measured rate, deviation, and filter bandwidth;
2. support all measured hop frequencies;
3. use raw/asynchronous receive mode initially;
4. disable hardware assumptions about:
   - sync;
   - fixed packet length;
   - address filtering;
   - whitening;
   - CRC;
5. capture discriminator/sliced symbols into the MCU;
6. implement synchronization, deinterleaving, FEC, and MAC in software;
7. add active transmission only after passive decoding is stable.

A generic packet engine is unlikely to understand Wavenis directly until the missing frame and coding details are known.

---

## 63. Active-transmission safety

Repeated malformed wake-ups or polling attempts could:

- consume meter battery;
- interfere with authorised collection;
- trigger retries;
- create channel occupancy;
- alter endpoint state if a write command is accidentally accepted.

Use:

- low duty cycle;
- controlled RF power;
- read-only application commands;
- strict retry limits;
- isolated bench tests where possible;
- a reference WavePort before attempting generated frames.

---

# Part X — Current Best Working Model

## 64. Provisional target parameters

| Item | Working value | Confidence |
|---|---|---|
| Product | Honeywell/Elster TPR11/7 | Confirmed |
| Band | 868 MHz ISM | Confirmed |
| Topology | Bidirectional, PTP/polling/relay capable | Confirmed family/product |
| Power | 25 mW | Confirmed |
| FHSS channels | 15 | Confirmed |
| Likely PHY profile | `0x00A3` | Strong inference |
| Nominal rate | 9,600 baud / up to 9.6 kbit/s | Confirmed wording; exact interpretation unknown |
| Modulation | GFSK | Confirmed Wavenis family |
| Long wake-up | 1,100 ms default | Confirmed |
| Endpoint check interval | 1 second default | Confirmed |
| Short response wake-up | 50 ms | Confirmed |
| Response timeout | 2 seconds default | Confirmed |
| Radio ACK | Supported; normally configurable | Confirmed |
| Retry after missing ACK | Three retransmissions stated | Confirmed |
| Address | 6 bytes | Confirmed |
| Current-read request | `0x01` | Strongly confirmed across profiles |
| Current-read response | `0x81` | Strongly confirmed across profiles |
| Counter width | commonly 4-byte MSB-first | Confirmed for compatible profiles |
| Host serial | 9,600 8N1 | Confirmed |
| Host frame CRC | reflected poly `0x8408`, init `0`, low byte first | Confirmed |
| Interleaving | Used by Wavenis | Confirmed family |
| FEC | Used by Wavenis | Confirmed family |
| BCH(31,21) | Candidate | Secondary claim |
| Bandwidth | 50 kHz candidate | Secondary claim |
| Deviation | roughly ±15 kHz candidate | Engineering estimate only |
| AES | possible family capability; target use unproven | Secondary/unknown |
| Channel plan | 15 ch, 100 kHz spacing, 867.569-868.969 MHz (see §42) | Secondary claim (own bench measurement) |

---

## 65. Remaining blockers ranked by impact

### Blocker 1 — FHSS plan

```text
channel frequencies (candidate found, see §42) + hop sequence + timing
```

Channel centre frequencies now have a bench-observed candidate (§42); hop
order and dwell/hop timing are still unknown. Without the latter, a
narrowband implementation still cannot reliably follow one exchange across
hops - it can only catch whichever channel a burst happens to land on
(exactly what `hunt` does today).

### Blocker 2 — Wake-up and sync symbols

```text
binary wake-up pattern + sync word
```

Without them, active polling and robust frame detection are impossible.

### Blocker 3 — FEC/interleaver/whitening

```text
exact transforms and ordering
```

Without them, demodulated symbols may never become recognizable application bytes.

### Blocker 4 — Radio MAC and integrity structure

```text
header + addressing + length + ACK + CRC
```

Without this, generated frames cannot be transmitted safely and decoded frames cannot be validated.

### Blocker 5 — Exact TPR11/7 payload profile

```text
status/header layout + scaling + log format
```

This can be solved relatively quickly after a valid application payload is recovered.

---

# Part XI — Most Productive Next Evidence

## 66. Highest-value artefacts

In descending order:

1. **IQ capture of a known 868 MHz WavePort request and meter response.**
2. **A used 868 MHz WaveCard/WavePort**, even temporarily.
3. **WaveCard test-mode captures** in continuous unmodulated and modulated transmit.
4. **Serial capture between an official host and WavePort**, paired with simultaneous RF IQ.
5. **Multiple captures of identical known application requests** across different channels.
6. **A raw received `0x30` frame for the TPR11/7**, to settle its application layout.
7. **A public Wavenis ASIC/stack technical manual or firmware image.**
8. **Primary documentation for the 868 MHz `0x00A3` PHY.**

---

## 67. Final assessment

The upper protocol is no longer the principal mystery.

Known well enough to implement now:

```text
WavePort serial framing and CRC
WavePort command flow
Six-byte endpoint addressing
Current-value command pair
Several datalog and parameter profiles
Wake-up durations
ACK/retry/timeout behaviour
Polling and broadcast host semantics
```

Not yet known well enough:

```text
868 MHz channel plan
hopping algorithm
wake-up bit pattern
sync word
exact GFSK settings
line coding
whitening
interleaver
FEC implementation
radio-frame structure
radio integrity check
ACK frame
exact TPR11/7 response profile
```

The fastest route is to obtain one controlled reference transaction and capture both sides:

```text
known serial/HCI bytes
          +
simultaneous wideband RF IQ
```

That creates the known plaintext and timing reference needed to solve the remaining proprietary baseband layers.

---

# Sources

[S1]: https://prod-edam.honeywell.com/content/dam/honeywell-edam/pmt/hps/products/sme/water/digital-metering/probes---pulsers/pr6-pr7/Falcon-D-1404e-2019-1.pdf "Honeywell/Elster Falcon TPR11/7 technical datasheet"

[S2]: https://beckassets.blob.core.windows.net/product/readingsample/368080/9781848002029_excerpt_001.pdf "Problem Solving for Wireless Sensor Networks — Wavenis RF architecture excerpt"

[S3]: https://fcc.report/FCC-ID/S28-WPOCF/1201605.pdf "Coronis WaveCard/WavePort CF User Manual"

[S4]: https://fcc.report/FCC-ID/S28WPO/523527.pdf "Older Coronis WaveCard User Handbook"

[S5]: https://www.webdyn.com/wp-content/uploads/2021/05/WebdynRF-Wavenis_User-Manual_V2.0_EN.pdf "WebdynRF Wavenis Gateway Specification v2.0"

[S6]: https://fcc.report/FCC-ID/S28-EVO/877545.pdf "Coronis/Elster AMCO RTM Applicative PFS"

[S7]: https://www.rfwireless-world.com/terminology/wavenis-technology-features-applications "RF Wireless World Wavenis overview — secondary source"

[S8]: https://github.com/dpinte/jwavelib/blob/7ccc9ce1144f4fcfe3cf0db9365d8904315f3bf2/doc/jwavelib/source/introduction.rst "JWaveLib introduction"

[S9]: https://github.com/dpinte/jwavelib/blob/7ccc9ce1144f4fcfe3cf0db9365d8904315f3bf2/jwavelib/com/coronis/frames/CoronisFrame.java "JWaveLib Coronis host-frame implementation"

[S10]: https://github.com/dpinte/jwavelib/blob/7ccc9ce1144f4fcfe3cf0db9365d8904315f3bf2/jwavelib/com/coronis/modules/Message.java "JWaveLib application-message commands"

[S11]: https://github.com/dpinte/jwavelib/blob/7ccc9ce1144f4fcfe3cf0db9365d8904315f3bf2/jwavelib/com/coronis/CoronisLib.java "JWaveLib Coronis CRC implementation"

[S12]: https://github.com/dpinte/jwavelib/blob/7ccc9ce1144f4fcfe3cf0db9365d8904315f3bf2/jwavelib/com/coronis/modules/platform/RxTxSerialWavePort.java "JWaveLib serial WavePort implementation"

[S13]: https://github.com/dpinte/jwavelib/blob/7ccc9ce1144f4fcfe3cf0db9365d8904315f3bf2/jwavelib/com/coronis/modules/WaveFlow.java "JWaveLib WaveFlow parser"
