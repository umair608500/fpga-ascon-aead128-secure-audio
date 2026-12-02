# Ascon AEAD on FPGA for Secure Real-Time Audio Communication

![HDL](https://img.shields.io/badge/HDL-SystemVerilog-blue)
![FPGA](https://img.shields.io/badge/FPGA-Zybo%20Z7--10-red)
![Simulation](https://img.shields.io/badge/Simulation-Vivado%20XSim-orange)
![Status](https://img.shields.io/badge/Status-In%20progress-yellow)

A byte-serial, iterative authenticated-encryption core following the **Ascon** permutation
structure, in **SystemVerilog**, built as a Final Year Project (BS Computer Engineering,
COMSATS University Islamabad). Target: a point-to-point encrypted voice link between two
**Zybo Z7-10** boards (capture → encrypt → Ethernet → verify/decrypt → playback), with
**ML-KEM** (NIST FIPS 203) key exchange planned as a later phase.

> **Current state:** the encryption core is implemented and passes a local known-answer
> regression in simulation; synthesis and implementation are complete. **Standard-variant
> conformance (Ascon-AEAD128 / NIST SP 800-232) is NOT yet established** — the present
> top-level uses a 128-bit rate with an 8-round data schedule, and a byte-order / IV audit
> plus an official-KAT re-run are open. See [Known Issues](#13-known-issues-and-audit-status).
> Decryption, the audio codec interface, Ethernet and ML-KEM are not yet implemented.

---

## Table of Contents

1. [Overview](#1-overview)
2. [Why Ascon?](#2-why-ascon)
3. [System Architecture](#3-system-architecture)
4. [Cipher Parameters as Implemented](#4-cipher-parameters-as-implemented)
5. [RTL Architecture](#5-rtl-architecture)
6. [Module Descriptions](#6-module-descriptions)
7. [Top-Level Interface and Usage](#7-top-level-interface-and-usage)
8. [Finite State Machines](#8-finite-state-machines)
9. [Serial Permutation Engine and Timing](#9-serial-permutation-engine-and-timing)
10. [Verification](#10-verification)
11. [FPGA Implementation Results](#11-fpga-implementation-results)
12. [Design Considerations](#12-design-considerations)
13. [Known Issues and Audit Status](#13-known-issues-and-audit-status)
14. [Project Status and Roadmap](#14-project-status-and-roadmap)
15. [Tools and Technologies](#15-tools-and-technologies)
16. [Repository Structure](#16-repository-structure)
17. [Getting Started](#17-getting-started)
18. [References](#18-references)
19. [Team and Acknowledgements](#19-team-and-acknowledgements)

---

## 1. Overview

Real-time audio is latency-sensitive: any noticeable delay ruins the experience. This project
builds the chain for a secure voice link on FPGA:

1. Capture audio on the transmitter board (SSM2603 codec over I²S).
2. Encrypt and authenticate each audio frame in hardware.
3. Send ciphertext + authentication tag to the second board over Ethernet.
4. Verify the tag, decrypt, and play the recovered audio.
5. *(Later phase)* Establish the session key with **ML-KEM** instead of a pre-shared key.

Keeping the cipher in dedicated hardware gives predictable low latency and leaves the
processor free.

### Objectives

- Implement the AEAD encryption/decryption datapath in SystemVerilog and verify it on FPGA.
- Build the real-time audio link and measure end-to-end latency, resource use and audio quality.
- Integrate ML-KEM key establishment with the AEAD core.

---

## 2. Why Ascon?

The project originally planned AES + ECC. After a literature review and a C implementation of
AES, the design moved to a lightweight permutation-based AEAD:

| Concern | AES + ECC (original) | Ascon-style AEAD + ML-KEM (current) |
|---|---|---|
| Hardware cost | Larger area on a small FPGA | Compact permutation-based design |
| Authentication | Needs a mode such as GCM | Built into the AEAD construction |
| Standardisation | Established | Ascon family standardised by NIST for lightweight crypto (SP 800-232) |
| Quantum resistance | ECC key exchange not quantum-safe | ML-KEM (FIPS 203) is the PQC KEM standard |

Note: citing the NIST standard as motivation does **not** imply this core is a conforming
SP 800-232 implementation; see [Known Issues](#13-known-issues-and-audit-status).

---

## 3. System Architecture

Planned end-to-end system (dashed blocks not yet implemented):

```mermaid
flowchart LR
    subgraph TX["Board A: Transmitter (Zybo Z7-10)"]
        MIC["Mic / line-in"] --> CODECA["SSM2603 codec"]
        CODECA -->|"I2S"| ENC["AEAD encrypt"]
        ENC --> ETHA["Ethernet"]
    end
    subgraph RX["Board B: Receiver (Zybo Z7-10)"]
        ETHB["Ethernet"] --> DEC["AEAD decrypt + verify tag"]
        DEC -->|"I2S"| CODECB["SSM2603 codec"]
        CODECB --> HP["Headphones"]
    end
    ETHA -->|"ciphertext + tag"| ETHB
    KEM["ML-KEM key exchange (planned)"] -.-> ENC
    KEM -.-> DEC
    classDef planned stroke-dasharray: 5 5;
    class MIC,CODECA,ETHA,ETHB,CODECB,HP,KEM,DEC planned;
```

**Implemented so far:** the encryption core (`ascon_top` + sub-modules), a C reference model
(source pending publication), and a Vivado XSim verification environment.

---

## 4. Cipher Parameters as Implemented

The core follows the Ascon 320-bit permutation (five 64-bit words) with a byte-serial
substitution layer. **Parameters below describe the current RTL, not a certified variant:**

| Parameter | Value in current RTL |
|---|---|
| State size | 320 bits (five 64-bit words `s[0]`…`s[4]`) |
| Key / Nonce / Tag | 128 bits each |
| Rate / Capacity | 128 bits / 192 bits (two 64-bit words per permutation) |
| Init / finalisation | 12-round schedule (p12) |
| Data processing | 8-round schedule (p8) |
| IV constant | `64'h00001000808c0001` *(under audit — see Known Issues)* |

A 128-bit rate with p8 data rounds corresponds to the **Ascon-128a-style** schedule. The
NIST-standardised **Ascon-AEAD128** uses a 64-bit rate with p6 data rounds; converting to that
configuration is tracked in the roadmap.

**Operation phases (as implemented in `ascon_top`):**

1. **Initialisation:** load IV, key, nonce; run p12; XOR key into `s[3]`, `s[4]`.
2. **Associated data:** absorb 128-bit blocks (two 64-bit words) with p8 between blocks; pad and
   apply a domain-separation bit at the AD/PT boundary.
3. **Plaintext:** XOR words with the rate portion of the state to produce ciphertext, p8 between
   full blocks.
4. **Finalisation:** XOR key into the state, run p12, output the 128-bit tag.

Each permutation round = round-constant addition + 5-bit substitution (byte-serial) + linear
diffusion (per-word rotate/XOR).

---

## 5. RTL Architecture

```mermaid
flowchart TB
    IN["data_in, data_bytes,<br/>data_valid, data_is_ad, data_last"] --> TOP
    KN["start, key_0/1, nonce_0/1"] --> TOP
    subgraph TOP["ascon_top: AEAD controller FSM + 320-bit state"]
        PAD["ascon_padder<br/>partial-word padding"]
        subgraph PERM["ascon_permutation: serial round engine"]
            PS["ascon_pS<br/>S-box, 1 byte-slice per cycle"]
            PL["ascon_pL<br/>linear diffusion, 64-bit words"]
        end
    end
    TOP --> OUT["cipher_out / cipher_valid<br/>tag_out / tag_valid / done"]
```

Message-level control (`ascon_top`) is separated from round-level processing
(`ascon_permutation`). The top module owns the 320-bit state and handshakes with the permutation
via `start`/`done`; the permutation keeps a working copy of the state during a round sequence.

---

## 6. Module Descriptions

| Module | File | Function |
|---|---|---|
| `ascon_top` | `Ascon.srcs/sources_1/new/ascon_top.sv` | AEAD controller: 320-bit state, phase sequencing, I/O handshakes |
| `ascon_permutation` | `Ascon.srcs/sources_1/new/ascon_permutation.sv` | Serial iterative round engine; round constant, byte-serial S-box, linear layer; p12/p8 schedules |
| `ascon_pS` | `Ascon.srcs/sources_1/new/ascon_pS.sv` | Combinational 5-bit S-box on one byte-slice across the five words |
| `ascon_pL` | `Ascon.srcs/sources_1/new/ascon_pL.sv` | Combinational linear diffusion (rotation pairs 19/28, 61/39, 1/6, 10/17, 7/41) |
| `ascon_padder` | `Ascon.srcs/sources_1/new/ascon_padder.sv` | Formats a partial final word (0–8 valid bytes) with the padding byte |

---

## 7. Top-Level Interface and Usage

### Ports of `ascon_top`

| Port | Dir | Width | Description |
|---|---|---|---|
| `clk` | in | 1 | System clock |
| `rst_n` | in | 1 | Asynchronous, active-low reset |
| `start` | in | 1 | Begin a transaction (accepted in `IDLE`) |
| `ready` | out | 1 | High while idle |
| `done` | out | 1 | Pulses when tag available |
| `key_0`, `key_1` | in | 64 each | 128-bit key (stable until `done`) |
| `nonce_0`, `nonce_1` | in | 64 each | 128-bit nonce |
| `data_in` | in | 64 | AD or plaintext word |
| `data_bytes` | in | 4 | Valid bytes in `data_in` (last word) |
| `data_valid` | in | 1 | `data_in` valid |
| `data_is_ad` | in | 1 | 1 = associated data, 0 = plaintext |
| `data_last` | in | 1 | Last word of current data class |
| `data_ready` | out | 1 | Core can accept a word |
| `cipher_out` | out | 64 | Ciphertext word |
| `cipher_valid` | out | 1 | One-cycle pulse per ciphertext word |
| `tag_out` | out | 128 | Authentication tag |
| `tag_valid` | out | 1 | Tag valid |

There is **no decrypt port** in the current RTL; encryption only.

### Typical encryption sequence

1. Apply `key_*`, `nonce_*`; pulse `start` while `ready` high.
2. Send AD words (`data_is_ad=1`, `data_last` on final); skip AD if none.
3. Send plaintext words (`data_is_ad=0`), setting `data_last`/`data_bytes` on the final word.
4. Collect `cipher_out` on `cipher_valid`.
5. Read `tag_out` on `tag_valid`/`done`.

---

## 8. Finite State Machines

### Top-level controller (`ascon_top`)

```mermaid
stateDiagram-v2
    [*] --> IDLE
    IDLE --> INIT_START: start
    INIT_START --> INIT_RUN: launch p12
    INIT_RUN --> AD_WORD0: perm done, XOR key
    AD_WORD0 --> AD_WORD1: AD word, not last
    AD_WORD0 --> AD_START: AD word, last
    AD_WORD0 --> PT_WORD0: no AD, plaintext first
    AD_WORD1 --> AD_START: second AD word
    AD_START --> AD_PERM: launch p8
    AD_PERM --> AD_WORD0: more AD
    AD_PERM --> AD_EXTRA_PAD: full final AD block
    AD_EXTRA_PAD --> AD_PERM: padding block
    AD_PERM --> PT_WORD0: AD finished
    PT_WORD0 --> PT_WORD1: word, not last
    PT_WORD0 --> FINAL_START: last word
    PT_WORD1 --> PT_START: word
    PT_WORD1 --> FINAL_START: last partial word
    PT_START --> PT_PERM: launch p8
    PT_PERM --> PT_WORD0: more plaintext
    PT_PERM --> PT_EXTRA_PAD: full final block
    PT_EXTRA_PAD --> FINAL_START
    FINAL_START --> FINAL_RUN: launch p12
    FINAL_RUN --> DONE: perm done
    DONE --> IDLE
```

The controller handles full/partial final words via `data_bytes`/`data_last`, selects p12 for
init/final and p8 for data, and applies the AD/PT domain-separation bit.

### Permutation engine (`ascon_permutation`)

```mermaid
stateDiagram-v2
    [*] --> S_IDLE
    S_IDLE --> S_PS_SHIFT: start (load state)
    S_PS_SHIFT --> S_PS_SHIFT: byte_cnt < 7
    S_PS_SHIFT --> S_PL_STEP: byte_cnt = 7
    S_PL_STEP --> S_PS_SHIFT: more rounds
    S_PL_STEP --> S_DONE: last round
    S_DONE --> S_IDLE: start low
```

---

## 9. Serial Permutation Engine and Timing

Rather than a full 320-bit S-box layer, the engine processes **one byte-slice of all five words
per clock** and rotates the state by one byte each cycle:

- **Substitution:** 8 clocks/round; round constant injected on the first slice.
- **Linear layer:** 1 clock/round (five 64-bit words in parallel).
- After 8 slices the byte order returns to its starting position.

| Operation | Rounds | Clocks/round | Approx. clocks* |
|---|---|---|---|
| Init / final (p12) | 12 | 9 | ~108 |
| Data block (p8) | 8 | 9 | ~72 |

\* Excludes state-load and handshake overhead; take exact figures from simulation.

**Back-of-envelope throughput (unmeasured):** a 128-bit block ≈ 75–80 clocks →
`128 × f_clk / 80`. At 10 MHz ≈ 16 Mbit/s, above the worst-case audio rate of
2.304 Mbit/s (48 kHz × 24-bit × 2). Real figures will be reported once measured.

---

## 10. Verification

| Level | Method | Status |
|---|---|---|
| C reference model | Implemented; correctness vs official vectors reported in progress report | Source pending publication (`c_reference/`) |
| RTL functional | XSim: `tb_ascon` directed + `tb_kat` regression vs `sim/test_vectors/kat.mem` | Local regression passes |
| **Official NIST LWC KAT** (`LWC_AEAD_KAT_128_128.txt` / 128a) | Re-run of `tb_kat` against regenerated official vectors | **Pending — not yet claimed** |
| Edge cases | Partial-word padding, AD/PT transitions | Covered by local vectors |
| Hardware | Synthesis + implementation on Zybo Z7-10 | Done (see §11) |
| Full system | Two-board audio loopback | Planned |

`kat.mem` provenance is under audit: it must be regenerated directly from the official LWC KAT
files, and the passed-vector count taken from the `tb_kat` log (earlier documents disagree:
1,024 vs 1,065). **No official-conformance claim is made until that log exists.**

### Testbenches

| Testbench | Purpose |
|---|---|
| `Ascon.srcs/sim_1/new/tb_ascon.sv` (`tb_ascon`) | Directed top-level test |
| `Ascon.srcs/sim_1/new/tb_ascon2.sv` (`tb_kat`) | Known-answer regression over `sim/test_vectors/kat.mem` |

---

## 11. FPGA Implementation Results

**Board:** Digilent Zybo Z7-10 (Zynq-7000, XC7Z010). **Tool:** Vivado.

### Post-synthesis (`ascon_top`)

| Resource | `ascon_top` | `ascon_permutation` | Device | Util. |
|---|---|---|---|---|
| Slice LUTs | 1,274 | 938 | 17,600 | ~7.2% |
| Slice registers | 734 | 334 | 35,200 | ~2.1% |
| F7 muxes | 1 | 1 | 8,800 | <1% |
| BRAM / DSP | 0 / 0 | 0 / 0 | – | 0% |

### Post-implementation (progress report, Nov 2026)

| Metric | Value |
|---|---|
| LUTs | 1,424 (8.09%) |
| Flip-flops | 1,067 (3.03%) |
| WNS / WHS / WPWS | +5.521 ns / +0.134 ns / +4.500 ns |
| Failing endpoints | 0 / 2,106 |
| On-chip power | 0.127 W (0.035 dynamic + 0.092 static), medium confidence |

> The high I/O count (527 bonded IOBs / ~70%) when `ascon_top` is synthesised standalone reflects
> its wide 64/128-bit ports, **not** a cost of the core; in the full system these connect to
> internal logic.

---

## 12. Design Considerations

- **Area vs throughput:** one byte-slice per clock makes substitution logic ~1/8 of a fully
  parallel round, trading throughput for a small footprint suited to audio-rate data.
- **Hardware over software:** predictable low latency in the datapath.
- **Data-independent control flow:** fixed clocks per round regardless of data — a starting point
  for constant-time behaviour; formal side-channel evaluation is future work.
- **Handshake interface:** `valid`/`ready` + `start`/`done` wraps easily in AXI-Stream or a codec
  front-end.
- **Key stability:** key reused mid-transaction; hold `key_*` until `done`.
- **Async active-low reset** on all registers.

---

## 13. Known Issues and Audit Status

Open items, in priority order. **Read this before citing any conformance or verification claim.**

1. **Variant/schedule:** current top-level absorbs 128-bit rate blocks with p8 data rounds
   (Ascon-128a-style). Ascon-AEAD128 (SP 800-232) requires 64-bit rate + p6. Conversion tracked in
   roadmap; conformance not established.
2. **Byte-order convention:** padder/serial slice logic place message bytes little-endian within
   each word, while `ascon_pL` applies the spec's big-endian rotations to the same words. These
   conventions are inconsistent; under audit.
3. **IV constant:** `64'h00001000808c0001` matches neither published Ascon-128
   (`0x80400c0600000000`) nor Ascon-128a (`0x80800c0800000000`) IV in the orientation the linear
   layer implies; under audit.
4. **KAT provenance / count:** `kat.mem` must be regenerated from official LWC KAT files; passed
   count to be taken from the `tb_kat` log (documents currently disagree: 1,024 vs 1,065).
5. **Encryption only:** no decryption or tag-verification path in current RTL.
6. **Missing artifacts:** `c_reference/`, `docs/`, `constraints/`, `LICENSE` not yet in the repo.

---

## 14. Project Status and Roadmap

| Task | Status | Target |
|---|---|---|
| AES study + C implementation (ruled out) | ✅ | Aug 2026 |
| Literature review (Ascon, FPGA implementations) | ✅ | Aug 2026 |
| C reference model | ✅ (source pending publication) | Aug 2026 |
| AEAD encryption in SystemVerilog | ✅ | Oct 2026 |
| Local KAT regression + synthesis/implementation | ✅ | Oct–Nov 2026 |
| **Byte-order/IV audit + official-KAT re-run + publish log** | 🔄 | Dec 2026 |
| Variant decision (AEAD128 conversion vs 128a relabel) | 🔄 | Dec 2026 |
| Decryption + tag verification | 🔄 | – |
| Two-board Ethernet link | ⏳ | Jan 2027 |
| Audio codec (I²S) integration | ⏳ | Feb 2027 |
| Functional verification (codec + Ethernet) | ⏳ | Feb 2027 |
| ML-KEM key exchange | ⏳ | Apr 2027 |
| End-to-end system test | ⏳ | Apr 2027 |

---

## 15. Tools and Technologies

| Category | Tool |
|---|---|
| HDL | SystemVerilog |
| Simulation | Vivado XSim |
| FPGA | Digilent Zybo Z7-10 (Zynq-7000) |
| Synthesis/implementation | Vivado |
| Reference model | C |
| Audio codec | SSM2603 (I²S) |
| Crypto (motivation/target) | Ascon family (SP 800-232), ML-KEM (FIPS 203) |
| Version control | Git / GitHub |

---

## 16. Repository Structure

```
fpga-ascon-aead128-secure-audio/
├── Ascon.xpr                      # Vivado project (open this)
├── Ascon.srcs/
│   ├── sources_1/new/             # RTL
│   │   ├── ascon_top.sv
│   │   ├── ascon_permutation.sv
│   │   ├── ascon_pS.sv
│   │   ├── ascon_pL.sv
│   │   └── ascon_padder.sv
│   └── sim_1/new/                 # testbenches
│       ├── tb_ascon.sv
│       └── tb_ascon2.sv           # tb_kat
├── sim/test_vectors/kat.mem       # local KAT set (provenance under audit)
├── .gitignore
└── README.md
```

Planned additions: `c_reference/`, `docs/` (progress report **without** Turnitin cover pages,
XSim KAT log, utilization/timing/power reports), `constraints/`, `LICENSE`.
Vivado-generated folders (`Ascon.cache`, `Ascon.runs`, `Ascon.sim`, …) are intentionally untracked.

---

## 17. Getting Started

### Simulation (Vivado XSim)

1. Open `Ascon.xpr`.
2. Ensure `sim/test_vectors/kat.mem` is added as a simulation source.
3. Set simulation top to `tb_kat` (regression) or `tb_ascon` (directed).
4. Run Behavioral Simulation; check the Tcl console pass/fail summary.

### Synthesis

1. New project targeting Zybo Z7-10 (`xc7z010clg400-1`).
2. Add all files in `Ascon.srcs/sources_1/new/` as design sources.
3. Add constraints and run synthesis/implementation.

---

## 18. References

1. C. Dobraunig, M. Eichlseder, F. Mendel, M. Schläffer, "Ascon v1.2: Lightweight Authenticated
   Encryption and Hashing," *J. Cryptology*, 2021.
2. NIST, "Module-Lattice-Based Key-Encapsulation Mechanism Standard," FIPS 203, 2024.
3. NIST, "Ascon-Based Lightweight Cryptography Standards for Constrained Devices," SP 800-232, 2025.
4. H. Groß et al., "Suit up! Made-to-Measure Hardware Implementations of ASCON," *DSD*, 2015.
5. H. Groß et al., "Ascon hardware implementations and side-channel evaluation," *Microprocessors
   and Microsystems*, 2016.
6. A. R. Alharbi et al., "Evaluating Ascon Hardware on 7-Series FPGA Devices," *IEEE Access*, 2024.
7. M. Mirigaldi et al., "The Quest for Efficient ASCON Implementations," *Chips*, 2025.
8. Digilent, "Zybo Z7 Board Reference Manual," Rev. B, 2018.
9. Ascon team, official C reference + LWC KAT files (GitHub).

---

## 19. Team and Acknowledgements

**Final Year Project, BS Computer Engineering, COMSATS University Islamabad**

- Muhammad Umair Khan ([@umair608500](https://github.com/umair608500))
- Qazi M. Suleman Khalid
- Rohan Kiani

**Supervision:** Dr. Syed Saud Naqvi (Supervisor), Dr. Haroon Ahmed Khan (Co-Supervisor)

---

## License

No `LICENSE` file yet; MIT intended. To be added with the next commit.
