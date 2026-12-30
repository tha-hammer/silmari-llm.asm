# Inference Serving Domain

> **Responsibility:** Accept OpenAI-style requests, queue and batch them, drive one engine, and return JSON or a token stream.
> **Confidence:** firm on Linux; provisional on bare metal, where serving is mixed with the network and console code.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Client | aggregate | one connection slot with a state from 1 to 8 | `00-engine/runtime/http-server/server.asm:18` |
| Ticket | value object | first-come order number | `00-engine/runtime/http-server/http.inc:137` |
| Engine frame | value object | 16-byte header: kind, length, request id | `00-engine/runtime/http-server/engine_abi.inc:1` |
| Slot | entity | one conversation in a multi-slot engine | `00-engine/runtime/http-server/q4.inc:14` |
| Arena | aggregate | page pool for cached context | `00-engine/runtime/scheduler/scheduler_abi.inc:40` |
| Work row | value object | versioned prefill or decode plan | `00-engine/runtime/scheduler/scheduler_abi.inc:79` |
| Server test | service | drives the server over HTTP | `00-engine/runtime/http-server/test_server.py` |

**Implementation locations:** `00-engine/runtime/http-server/`, `00-engine/runtime/cli/`, `00-engine/runtime/scheduler/`, `00-engine/baremetal/net/http_openai.inc`, `00-engine/baremetal/net/web_ui.inc`; tested by `00-engine/runtime/http-server/test_server.py` and `00-engine/runtime/scheduler/test_reference.py`.

```ebnf
(* 3a: vocabulary *)
Route = "/health" | "/v1/models" | "/metrics" | "/v1/chat/completions" | "/v1/completions" ;
FrameKind = "BEGIN" | "NEXT" | "CANCEL" | "READY" | "TOKEN" | "END" | "ACK" | "ERROR" ;
ScheduleError = "SB_INVALID" | "SB_FULL" | "SB_RANDOM" ;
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

    subgraph DOMAIN["Inference Serving (boundary)"]
        AG1["«aggregate» ClientQueue"]:::aggregate
        AG2["«aggregate» BatchArena"]:::aggregate
        IN1(["«in» IN1 ChatCompletion"]):::iface
        IN2(["«in» IN2 ServeCommand"]):::iface
        IN3(["«in» IN3 PlanBatch"]):::iface
        IN4(["«in» IN4 BareMetalHttp"]):::iface
        OUT1(["«out» OUT1 EngineChild"]):::iface
        OUT2(["«out» OUT2 GenerateInProcess"]):::iface
        OUT3(["«out» OUT3 DecideToolPolicy"]):::gap
        EV1[/"«event» EV1 EngineTokenFrame"/]:::event
        EV2[/"«event» EV2 StreamChunk"/]:::event
    end

    X1["External: API client"]:::external
    X2["External: Operator (CLI)"]:::external
    X3["External: GPU Inference Engines"]:::external
    X4["External: Network Stack"]:::external
    X5["External: Operator Console & Agent"]:::external

    X1 -->|calls| IN1 --> AG1
    X2 -->|calls| IN2 --> AG1
    X3 -->|calls| IN3 --> AG2
    X4 -->|calls| IN4 --> AG1
    AG1 --> OUT1 -->|"two pipes"| X3
    AG1 --> OUT2 -->|"registered callback"| X5
    AG1 --> OUT3 -.->|"agent rule decided here"| X5
    AG1 --> EV1 --> X1
    AG1 --> EV2 --> X1

    C1{{"C1 · request limits"}}:::contract -.governs.-> IN1
    C2{{"C2 · token required"}}:::contract -.governs.-> IN4
    C3{{"C3 · matching reply"}}:::contract -.governs.-> EV1
    C4{{"C4 · fresh plan"}}:::contract -.governs.-> AG2
    C5{{"C5 · network safety · TARGET"}}:::gap -.governs.-> AG1
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_ChatCompletion = "POST /v1/chat/completions" , "(" , messages , "," , maxTokens , "," , stream , ")" , "->" , ( completionJson | tokenStream | httpError ) ;   (* 00-engine/runtime/http-server/http.inc:14 *)
IN2_ServeCommand = "llm-asm serve" , "(" , modelPath , "," , engineFlags , ")" , "->" , runningServer ;   (* 00-engine/runtime/cli/main.asm:446 *)
IN3_PlanBatch = "sb_plan" , "(" , arena , ")" , "->" , ( { WorkRow } | ScheduleError ) ;   (* 00-engine/runtime/scheduler/scheduler_abi.inc:17 *)
IN4_BareMetalHttp = "http_try_handle" , "(" , connection , ")" , "->" , ( "handled" | "wait" ) ;   (* 00-engine/baremetal/net/http_openai.inc:3374 *)
OUT1_EngineChild = "fork and execve" , "(" , enginePath , "," , frames , ")" , "->" , frames ;   (* 00-engine/runtime/http-server/engine.inc:31 *)
OUT2_GenerateInProcess = "http_gen_fn" , "(" , request , "," , stats , ")" , "->" , ( "done" | "stopped" ) ;   (* 00-engine/baremetal/net/http_openai.inc:3014 *)
OUT3_DecideToolPolicy = "http_tools_allowed" , "(" , hasSystemMessage , ")" , "->" , permission ;   (* 00-engine/baremetal/net/http_openai.inc:3216 *)

(* 3c: events *)
EV1_EngineTokenFrame = "EngineTokenFrame" , "{" , kind , length , requestId , bytes , "}" ;   (* 00-engine/runtime/http-server/engine_abi.inc:9 *)
EV2_StreamChunk = "StreamChunk" , "{" , id , deltaText , finishReason , "}" ;   (* 00-engine/runtime/http-server/response.inc:574, ends with [DONE] *)

(* 3d: contracts *)
C1 = governs IN1_ChatCompletion
     requires body size <= 65536
     requires maxTokens in 1 to 2048
     ensures order follows Ticket ;
C2 = governs IN4_BareMetalHttp
     requires bearer token matches boot token
     requires Host == deviceAddress
     ensures one generation at a time ;
C3 = governs EV1_EngineTokenFrame
     schema { kind , length , requestId }
     invariant requestId == active requestId ;
C4 = governs AG2_BatchArena
     requires WorkRow version == Slot version
     invariant pinned Page is not evicted ;
(* TARGET: the Linux server has no authentication and accepts any listen address *)
C5 = governs AG1_ClientQueue
     requires credentials when listen address != loopback ;

(* 3e: aggregates *)
AG1_ClientQueue = { Client } , { Ticket } , [ ActiveRequest ] ;
AG2_BatchArena = { Page } , RadixCache , { WorkRow } , { Slot } ;
```

## 4. Aggregates

### AG1 · ClientQueue
- **Purpose:** fair admission of requests to one engine.
- **Root / boundary:** the server client table.
- **Invariants enforced** (no contract holds for the root itself): 48 clients, 64 KiB bodies, 60 s idle limit; a reply with the wrong request id is fatal (`00-engine/runtime/http-server/engine.inc:332`).
- **Invariants leaking / unguarded:** none seen from outside the process.
- **Status:** aggregate.

### AG2 · BatchArena
- **Purpose:** share cached context between conversations and plan each step.
- **Root / boundary:** the scheduler arena.
- **Invariants enforced** (C4): stale plans are rejected by version (`00-engine/runtime/scheduler/batch.inc:110`); pinned pages are not evicted (`00-engine/runtime/scheduler/radix.inc:133`).
- **Invariants leaking / unguarded:** single ownership is a documented rule, not a check (`00-engine/runtime/scheduler/README.md:27`).
- **Status:** aggregate. Used by the qwen35-moe engine, which links it.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Batch policy | `00-engine/runtime/http-server/q4.inc:232`, `00-engine/runtime/scheduler/batch.inc:27` | duplicated concept: the server grants slots and the engine plans them | the scheduler |
| Prefix caches | `00-engine/runtime/scheduler/radix.inc`, `00-engine/kernels/sm86/qwen35-moe/kv_radix.inc`, `00-engine/kernels/sm86/qwen35-moe/serve_prefix.inc` | duplicated concept: three designs | one cache interface |
| HTTP and JSON | `00-engine/runtime/http-server/`, `00-engine/baremetal/net/http_openai.inc` | duplicated: two servers, different limits | shared request rules |
| Tool permission | `00-engine/baremetal/net/http_openai.inc:3216` | misplaced: agent rule | Operator Console & Agent |

## 6. Representative flow

A streamed chat request on Linux.

```mermaid
sequenceDiagram
    autonumber
    participant C as Client
    participant H as http.inc
    participant Q as schedule_request
    participant E as Engine child
    participant R as response.inc
    participant B as Client buffer
    C->>H: POST chat request
    H->>Q: queue with ticket
    Q->>E: BEGIN frame
    E->>R: TOKEN frame
    R->>B: store chunk (persistence is in memory)
    B->>C: stream chunk
    R->>E: NEXT frame
    E->>R: END frame
    R->>C: [DONE]
```

- **Coupling points:** the engine includes the server frame format (`00-engine/kernels/sm86/qwen35-moe/serve_abi.inc:7`).
- **Hidden dependencies:** the `Q4_HTTP` flag selects a different server from the same source; include order in `00-engine/runtime/http-server/server.asm:862`.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| GPU Inference Engines | process pipes, linked scheduler | both | pipes are a strong boundary |
| Network Stack | direct call | that→this | bare metal only |
| Operator Console & Agent | callback | this→that | bare metal only |
| Tokenization & Prompting | duplicated logic | none | prompt strings are built here |

- **Data this domain OWNS:** connections, tickets, batch arena, response buffers, boot token.
- **Data it only READS (owned elsewhere):** model name, tokens from the engine.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| The Linux server has no authentication, yet it can listen on any address (red contract) | `00-engine/runtime/http-server/server.asm:276`, `SECURITY.md:28` | med | Require a token, or a clear flag, when not on loopback |
| Two HTTP servers with different limits and defaults | `00-engine/runtime/http-server/http.inc:14`, `00-engine/baremetal/net/http_openai.inc:1628` | med | Write one table of API limits and test both against it |
| Remote tool permission is decided in the HTTP file (red outbound port) | `00-engine/baremetal/net/http_openai.inc:3216` | med | Move the decision to the agent |
| Three prefix-cache designs | `00-engine/runtime/scheduler/radix.inc`, `00-engine/kernels/sm86/qwen35-moe/kv_blocks.inc:237` | med | Agree one interface, keep two storage forms if needed |
| The screenshot route is missing from the security table | `00-engine/baremetal/net/http_openai.inc:3710`, `SECURITY.md:19` | low | Add the row |
| READMEs use old directory names | `00-engine/runtime/http-server/README.md:10`, `00-engine/runtime/scheduler/README.md:6` | low | Correct the paths |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Document the screenshot route and correct the README paths.
2. Refuse non-loopback listening without a token or an explicit flag.
3. Write the API limits once and add a test that runs against both servers.
4. Move tool permission to the agent and pass the result in the request record.
5. Describe one prefix-cache interface and make the engine caches follow it.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | HTTP code stops knowing agent rules |
| Clarifies ownership | pass | the agent owns permission, serving owns limits |
| Reinforces a boundary | pass | the frame format stays the engine boundary |
| Avoids spreading legacy | pass | no third HTTP server |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `00-engine/runtime/http-server/server.asm`, `00-engine/baremetal/net/http_openai.inc`, `SECURITY.md`
- **Introduce:** an API limit table and a shared conformance test
- **Refactor:** move tool permission
- **Debt consciously accepted:** two HTTP parsers remain, because one runs without an operating system
