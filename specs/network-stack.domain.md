# Network Stack Domain

> **Responsibility:** Move Ethernet frames and offer IP services to kernels that have no operating system.
> **Confidence:** firm on purpose; there are two separate implementations.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| NIC row | value object | driver entry: init, link, send, receive, address | `shared/net/nic.asm:30` |
| NIC table | value object | bare-metal driver table with relative offsets | `00-engine/baremetal/hal/net_ops.inc:29` |
| TCP connection | aggregate | 64-byte connection record | `00-engine/baremetal/net/tcp_layout.inc:31` |
| ARP cache | entity | 16 known neighbours | `shared/net/netstack.asm:55` |
| Lease | entity | address, mask, gateway and expiry | `shared/net/dhcp.asm:545` |
| Token transfer | entity | upload or download of a token log | `shared/net/tokxfer.asm:10` |
| Token host | service | receives and serves token logs | `tools/tokhost.py:103` |

**Implementation locations:** `shared/net/`, `shared/pci/`, `00-engine/baremetal/net/`, `00-engine/baremetal/hal/net_ops.inc`, `00-engine/baremetal/drivers/net_e1000/`, `00-engine/baremetal/drivers/net_rtl8168h/`, `02-baremetal-os/net/`, `tools/tokhost.py`; fuzzed by `shared/net/fuzz/fuzz_net.py`.

```ebnf
(* 3a: vocabulary *)
Frame = destination , source , etherType , payload ;
TcpState = "CLOSED" | "SYN_RCVD" | "ESTABLISHED" | "CLOSE_WAIT" | "FIN_WAIT_1" ;
AddressSource = "dhcp" | "static" | "fallback" ;
```

## 2. Interface & Contract Boundary Map

```mermaid
flowchart LR
    classDef aggregate fill:#ffe6cc,stroke:#d79b00,color:#000;
    classDef iface     fill:#dae8fc,stroke:#6c8ebf,color:#000;
    classDef contract  fill:#d5e8d4,stroke:#82b366,color:#000,stroke-dasharray:4 3;
    classDef event     fill:#fff2cc,stroke:#d6b656,color:#000;
    classDef external  fill:#f5f5f5,stroke:#999,color:#666;
    classDef gap       fill:#f8cecc,stroke:#b85450,color:#000,stroke-width:2px;

    subgraph DOMAIN["Network Stack (boundary)"]
        AG1["«aggregate» TcpConnection"]:::aggregate
        AG2["«aggregate» NetworkInterface"]:::aggregate
        IN1(["«in» IN1 InitNetwork"]):::iface
        IN2(["«in» IN2 SendDatagram"]):::iface
        IN3(["«in» IN3 TransferTokens"]):::iface
        IN4(["«in» IN4 PollNetwork"]):::iface
        IN5(["«in» IN5 SendStream"]):::iface
        OUT1(["«out» OUT1 HandleHttp"]):::gap
        OUT2(["«out» OUT2 PciConfig"]):::iface
        OUT3(["«out» OUT3 UsbTransfer"]):::iface
        EV1[/"«event» EV1 RequestReady · TARGET"/]:::gap
    end

    X1["External: Bare-Metal Platform"]:::external
    X2["External: Operator Console & Agent"]:::external
    X3["External: Inference Serving"]:::external

    X1 -->|calls| IN1 --> AG2
    X1 -->|calls| IN2 --> AG2
    X1 -->|calls| IN3 --> AG2
    X2 -->|calls| IN4 --> AG1
    X3 -->|calls| IN5 --> AG1
    AG1 --> OUT1 -.->|"transport calls the application by name"| X3
    AG2 --> OUT2 -->|"calls"| X1
    AG2 --> OUT3 -->|"calls"| X1
    AG1 --> EV1 --> X3
    S1[("two IP stacks, two e1000 drivers")]:::gap
    AG2 -.->|"shared/net copy"| S1
    AG1 -.->|"00-engine copy"| S1

    C1{{"C1 · ordered delivery"}}:::contract -.governs.-> IN5
    C2{{"C2 · bounded transfer"}}:::contract -.governs.-> IN3
    C3{{"C3 · one active card"}}:::contract -.governs.-> AG2
    C4{{"C4 · waiting request is kept · TARGET"}}:::gap -.governs.-> AG1
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_InitNetwork = "net_init" , "(" , address , "," , gateway , "," , mask , "," , clockMhz , ")" , "->" , ( "ok" | error ) ;   (* shared/net/netstack.asm:13 *)
IN2_SendDatagram = "net_udp_send" , "(" , address , "," , port , "," , bytes , ")" , "->" , ( "0" | "-1" ) ;   (* shared/net/netstack.asm:13 *)
IN3_TransferTokens = "tok_store or tok_fetch" , "(" , key , "," , tokens , ")" , "->" , ( count | error ) ;   (* shared/net/tokxfer.asm:191 *)
IN4_PollNetwork = "net_poll" , "(" , ")" , "->" , nothing ;   (* 00-engine/baremetal/net/eth_arp.inc:713 *)
IN5_SendStream = "tcp_send" , "(" , connection , "," , bytes , ")" , "->" , ( "ok" | "lost" ) ;   (* 00-engine/baremetal/net/tcp.inc:722 *)
OUT1_HandleHttp = "http_try_handle" , "(" , connection , ")" , "->" , ( "handled" | "wait" ) ;   (* 00-engine/baremetal/net/tcp.inc:1020 *)
OUT2_PciConfig = "pci_find and pci_read" , "(" , device , ")" , "->" , value ;   (* shared/pci/pci.asm:53 *)
OUT3_UsbTransfer = "xhci driver table" , "(" , endpoint , "," , buffer , ")" , "->" , completion callback ;   (* shared/usb/xhci_drivers_hid.asm *)

(* 3c: events *)
(* TARGET: today transport calls HTTP directly in its poll loop *)
EV1_RequestReady = "RequestReady" , "{" , connection , receivedBytes , "}" ;   (* no source yet *)

(* 3d: contracts *)
C1 = governs IN5_SendStream
     requires TcpState in ( "ESTABLISHED" , "CLOSE_WAIT" )
     ensures unacknowledged data is resent after 250 ms
     ensures connection is closed after 14 resends ;
C2 = governs IN3_TransferTokens
     requires key exists
     ensures partial transfer is an error ;
C3 = governs AG2_NetworkInterface
     invariant active NicRow count <= 1 ;
(* TARGET: after 30 s the timer resets it before dispatch runs *)
C4 = governs AG1_TcpConnection
     invariant a connection with an unread request is not closed for idleness ;

(* 3e: aggregates *)
AG1_TcpConnection = TcpState , Sequence , ReceiveBuffer , TransmitBuffer , LastActivity ;
AG2_NetworkInterface = NicRow , ArpCache , Lease ;
```

## 4. Aggregates

### AG1 · TcpConnection
- **Purpose:** one reliable byte stream (bare-metal engine only).
- **Root / boundary:** the connection record.
- **Invariants enforced** (no contract holds for the root itself): checksum and header length checked, only port 8080, 32 slots (`00-engine/baremetal/net/tcp.inc:401`).
- **Invariants leaking / unguarded:** the timer can close a connection whose request is still waiting (`00-engine/baremetal/net/tcp.inc:976`).
- **Status:** aggregate.

### AG2 · NetworkInterface
- **Purpose:** the active card and its address.
- **Root / boundary:** globals in each stack.
- **Invariants enforced** (C3): only replies addressed to us add neighbours (`shared/net/netstack.asm:296`); fragments are dropped.
- **Invariants leaking / unguarded:** UDP checksums are not verified in the shared stack (`shared/net/netstack.asm:4`).
- **Status:** fragmented: one per stack.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Intel e1000 driver | `shared/net/drivers/e1000.asm`, `00-engine/baremetal/drivers/net_e1000/e1000.inc` | duplicated function, little common text | one driver core |
| DHCP client | `shared/net/dhcp.asm`, `00-engine/baremetal/net/udp_dhcp.inc` | duplicated: only the shared one renews | the shared client |
| HTTP dispatch | `00-engine/baremetal/net/tcp.inc:1003` | misplaced: transport knows the application | a registered handler |
| Packet fuzzing | `shared/net/fuzz/` | correct | extend to driver descriptors |

## 6. Representative flow

A request arriving at the bare-metal engine.

```mermaid
sequenceDiagram
    autonumber
    participant N as Network card
    participant P as net_poll
    participant I as IPv4 and TCP input
    participant T as TCP record
    participant K as net_tcp_tick
    participant H as http_try_handle
    N->>P: frame in ring
    P->>I: dispatch by type
    I->>T: append bytes (persistence in receive buffer)
    P->>K: timers run first
    P->>H: dispatch unread requests
    H->>T: tcp_send response
    T->>N: segments
```

- **Coupling points:** TCP calls HTTP by name; `net_in_infer` blocks dispatch during generation (`00-engine/baremetal/net/eth_arp.inc:724`).
- **Hidden dependencies:** both stacks define `net_init` and `net_poll` with different meanings, so they cannot be linked together.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| Inference Serving | direct call both ways | both | cyclic |
| Bare-Metal Platform | direct call, compile flags | both | `NET` and `TLOG` choose objects |
| Operator Console & Agent | direct call | that→this | poll from the main loop |

- **Data this domain OWNS:** rings, neighbour caches, connections, leases, stored token logs.
- **Data it only READS (owned elsewhere):** PCI configuration, card address, page-table root.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| Two IP stacks and two driver families, so every fix is needed twice (red store) | `shared/net/netstack.asm`, `00-engine/baremetal/net/tcp.inc`, `00-engine/baremetal/drivers/net_e1000/e1000.inc` | high | Share drivers first, then ARP, UDP and DHCP |
| A request that waits over 30 s behind another generation can be reset before it is served (red contract) | `00-engine/baremetal/net/eth_arp.inc:722`, `00-engine/baremetal/net/tcp.inc:976` (read from code, not run) | med | Skip the idle rule when unread request bytes exist |
| Transport calls HTTP by name (red outbound port and event) | `00-engine/baremetal/net/tcp.inc:1020` | med | Register a handler at start-up |
| The bare-metal address lease was not seen to be renewed, and the fallback address is fixed | `00-engine/baremetal/net/udp_dhcp.inc:436` | med | Use the shared client |
| Token logs travel without encryption or authentication | `shared/net/README.md:71`, `tools/tokhost.py:13` | med | Document as trusted-network only, or add a shared key |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Keep connections that hold an unread request.
2. Replace the named HTTP call with a registered handler pointer.
3. Rename the entry points of one stack so that both can be linked in a test.
4. Use the shared DHCP client in the engine.
5. Move one Intel driver core under both tables.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | transport no longer names HTTP |
| Clarifies ownership | pass | one owner per protocol |
| Reinforces a boundary | pass | a handler pointer marks the edge |
| Avoids spreading legacy | pass | shared code replaces copies |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `00-engine/baremetal/net/tcp.inc`, `00-engine/baremetal/net/eth_arp.inc`, `00-engine/baremetal/net/udp_dhcp.inc`, `shared/net/dhcp.asm`
- **Introduce:** a registered request handler
- **Refactor:** share the DHCP client and Intel driver core
- **Debt consciously accepted:** TCP stays only in the engine stack, because Phase 2 does not need it
