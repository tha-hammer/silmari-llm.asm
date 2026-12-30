# GPU Inference Engines Domain

> **Responsibility:** Turn a model into GPU launches, using hand-encoded kernels per instruction set, and return next tokens.
> **Confidence:** firm; the split between host graph and kernel pack is explicit only in the op runtime.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Kernel pack row | value object | 96-byte rule: abstract op and formats to kernel, registers and argument builder | `00-engine/runtime/ops/ops.inc:174` |
| Op call | value object | one abstract operation, 304 bytes | `00-engine/runtime/ops/ops.inc:89` |
| Tensor record | entity | one loaded weight | `00-engine/runtime/ops/ops.inc:233` |
| Graph record | entity | one recorded launch | `00-engine/runtime/ops/encoders/qmd3.asm:38` |
| Engine state (g_gmod) | aggregate | state of a monolithic engine | `00-engine/kernels/sm86/dense/gpu_model.asm:144` |
| LLM ops table | value object | 11 function pointers from an engine to its host | `00-engine/baremetal/hal/llm_ops.inc:19` |
| Model check | service | compares engine results with a reference | `00-engine/kernels/sm86/dense/verify_gguf.py` |

**Implementation locations:** `00-engine/kernels/` (sm37, sm50, sm70, sm86, sm89, sm120, gfx803, gfx1032, gfx1100, gfx1201) and `00-engine/runtime/ops/`; checked by `00-engine/kernels/sm86/dense/verify_gguf.py`.

```ebnf
(* 3a: vocabulary *)
Isa = "sm37" | "sm50" | "sm70" | "sm86" | "sm89" | "sm120" | "gfx803" | "gfx1032" | "gfx1100" | "gfx1201" ;
KernelPack = { KernelPackRow } ;
Step = "prefill" | "decode" ;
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

    subgraph DOMAIN["GPU Inference Engines (boundary)"]
        AG1["«aggregate» EngineModel"]:::aggregate
        AG2["«aggregate» RecordedGraph"]:::aggregate
        IN1(["«in» IN1 InitEngine"]):::iface
        IN2(["«in» IN2 DecodeToken"]):::iface
        IN3(["«in» IN3 PrefillBatch"]):::iface
        IN4(["«in» IN4 RecordOp"]):::iface
        IN5(["«in» IN5 LlmOps"]):::iface
        OUT1(["«out» OUT1 SubmitLaunch"]):::iface
        OUT2(["«out» OUT2 WaitFence"]):::gap
        OUT3(["«out» OUT3 IndexWeights"]):::iface
        OUT4(["«out» OUT4 EncodePrompt"]):::iface
        OUT5(["«out» OUT5 PlanBatch"]):::iface
    end

    X1["External: Engine main program"]:::external
    X2["External: Op runtime program"]:::external
    X3["External: Operator Console & Agent"]:::external
    X4["External: GPU Device Access"]:::external
    X5["External: Model Artifacts"]:::external
    X6["External: Tokenization & Prompting"]:::external
    X7["External: Inference Serving"]:::external

    X1 -->|calls| IN1 --> AG1
    X1 -->|calls| IN2 --> AG1
    X1 -->|calls| IN3 --> AG1
    X2 -->|calls| IN4 --> AG2
    X3 -->|calls| IN5 --> AG1
    AG1 --> OUT1 -->|"calls"| X4
    AG1 --> OUT2 -.->|"three contracts, one name"| X4
    AG1 --> OUT3 -->|"calls"| X5
    AG1 --> OUT4 -->|"calls"| X6
    AG1 --> OUT5 -->|"links scheduler.o"| X7
    S1[("three forks of the host graph")]:::gap
    AG1 -.->|"dense, multi-arch and sm70 copies"| S1

    C1{{"C1 · bounded decode"}}:::contract -.governs.-> IN2
    C2{{"C2 · row must match"}}:::contract -.governs.-> IN4
    C3{{"C3 · slot limits"}}:::contract -.governs.-> AG2
    C4{{"C4 · pack contract for every ISA · TARGET"}}:::gap -.governs.-> AG1
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_InitEngine = "gpu_model_init" , "(" , path , "," , maxSequence , "," , gpuIndex , ")" , "->" , ( "ok" | negativeStage ) ;   (* 00-engine/kernels/sm86/dense/gpu_model.asm:1687 *)
IN2_DecodeToken = "gpu_forward" , "(" , token , "," , position , "," , wantLogits , ")" , "->" , ( nextToken | "-1" ) ;   (* 00-engine/kernels/sm86/dense/gpu_model.asm:4205 *)
IN3_PrefillBatch = "gpu_prefill_batch" , "(" , ids , "," , count , "," , start , "," , wantLogits , ")" , "->" , ( nextToken | error ) ;   (* 00-engine/kernels/sm86/dense/gpu_model.asm:4327 *)
IN4_RecordOp = "ops_record" , "(" , opCall , ")" , "->" , ( "ok" | "no_matching_row" ) ;   (* 00-engine/runtime/ops/graph.asm:136 *)
IN5_LlmOps = "llm_ops_table" , "(" , encode , "," , prefill , "," , decodeStep , "," , reset , ")" , "->" , token or status ;   (* 00-engine/baremetal/hal/llm_ops.inc:19 *)
OUT1_SubmitLaunch = "gpu_submit_compute" , "(" , pushbuffer , "," , dwords , ")" , "->" , nothing ;   (* 00-engine/kernels/sm86/dense/nvrm.asm:672 *)
OUT2_WaitFence = "gpu_wait_u64" , "(" , semaphore , "," , target , ")" , "->" , meaning differs per copy ;   (* 00-engine/kernels/sm86/dense/nvrm.asm:735 *)
OUT3_IndexWeights = "gg_parse" , "(" , base , "," , size , ")" , "->" , ParseResult ;   (* 00-engine/kernels/sm86/dense/gpu_model.asm:1749 *)
OUT4_EncodePrompt = "gg_encode_prompt" , "(" , prompt , ")" , "->" , EncodeResult ;   (* 00-engine/kernels/sm86/dense/tokenizer_gguf.asm:334 *)
OUT5_PlanBatch = "sb_plan" , "(" , arena , ")" , "->" , { WorkRow } ;   (* 00-engine/kernels/sm86/qwen35-moe/host_slots.inc:560 *)

(* 3c: events *)
(* none: this domain publishes and consumes no events today *)

(* 3d: contracts *)
C1 = governs IN2_DecodeToken
     requires position < maxSequence
     requires token < vocabSize
     ensures KV position advances by 1 ;
C2 = governs IN4_RecordOp
     requires a KernelPackRow matches op and formats
     ensures one GraphRecord is appended ;
C3 = governs AG2_RecordedGraph
     invariant slot count <= MAX_SLOTS
     invariant activation count <= MAX_ACTS ;
(* TARGET: only sm86 has ops_pack.asm; other sets bind kernels by symbol name at each call site *)
C4 = governs AG1_EngineModel
     invariant each Isa exports a KernelPack table ;

(* 3e: aggregates *)
AG1_EngineModel = EngineState , ModelContext , { TensorRecord } , KvCache ;
AG2_RecordedGraph = { GraphRecord } , KernelPack ;
```

## 4. Aggregates

### AG1 · EngineModel
- **Purpose:** one model resident in GPU memory.
- **Root / boundary:** `g_gmod` together with `g_ctx`.
- **Invariants enforced** (no contract holds for the root itself): position and token bounds, launch slot limit (`00-engine/kernels/sm86/dense/gpu_model.asm:4206`).
- **Invariants leaking / unguarded:** the host reads unnamed raw offsets of device and engine structs; the prefill patch table drops entries when full (`00-engine/kernels/sm86/dense/gpu_model.asm:1009`).
- **Status:** fragmented: copied per engine.

### AG2 · RecordedGraph
- **Purpose:** a replayable list of launches for one step.
- **Root / boundary:** the op runtime graph.
- **Invariants enforced** (C3): slot and activation limits (`00-engine/runtime/ops/encoders/qmd3.asm:216`, `00-engine/runtime/ops/graph.asm:69`).
- **Invariants leaking / unguarded:** row order in the pack is a convention: the first match wins.
- **Status:** aggregate: the best-formed boundary in this domain.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Kernel selection | `00-engine/runtime/ops/graph.asm:879` | correct: table driven | unchanged |
| Launch descriptor edits | `00-engine/kernels/sm86/dense/gpu_model.asm:456` | misplaced: hardware format in the engine | the encoder in `00-engine/runtime/ops/encoders/` |
| Host graph | `00-engine/kernels/sm86/dense/gpu_model.asm`, `00-engine/kernels/sm86/multi-arch/gpu_model.asm`, `00-engine/kernels/sm70/dense/gpu_model.asm` | duplicated: multi-arch and sm70 differ by 350 and 522 lines | the op runtime |
| AMD variants | `00-engine/kernels/gfx1100/Makefile:4` | correct: reuse gfx1032 source with a flag | unchanged |

## 6. Representative flow

A decode step in the op runtime.

```mermaid
sequenceDiagram
    autonumber
    participant M as ops main.asm
    participant O as ops_record
    participant S as Pack row select
    participant E as qmd3 encoder
    participant D as Device access
    participant V as GPU memory
    M->>O: abstract op
    O->>S: op and formats
    S->>E: kernel, registers, arguments
    E->>V: write launch descriptors
    M->>E: replay step
    E->>D: submit
    D->>V: kernels run, KV updated (persistence)
    D->>M: fence reached, next token
```

- **Coupling points:** engines edit NVIDIA descriptor fields; the pack calls back into the encoder (`00-engine/kernels/sm86/ops_pack.asm:53`).
- **Hidden dependencies:** pack row order; `SASS_SM120`, `RDNA2` and `QWEN4` flags; the multi-arch build silently prefers local file copies.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| GPU Device Access | link-time symbols | this→that | no shared error contract |
| Inference Serving | links scheduler and wire format | both | qwen35-moe includes both |
| Model Artifacts | direct call | this→that | forked parsers |
| CPU Inference | shared struct layout | this→that | reuses `CTX_*` offsets |

- **Data this domain OWNS:** GPU KV cache, activations, descriptor pools, uploaded weights.
- **Data it only READS (owned elsewhere):** weight files, vocabulary.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| Three fork copies of the host graph, against the project rule | `00-engine/kernels/sm86/multi-arch/gpu_model.asm`, `00-engine/kernels/sm70/dense/gpu_model.asm`, `CONTRIBUTING.md:12` | high | Move models to the op runtime one at a time |
| Only sm86 has an explicit kernel-pack table | `00-engine/kernels/sm86/ops_pack.asm`, `00-engine/runtime/ops/ops.inc:171` | high | Add a pack for sm70 next |
| One wait symbol with three meanings (the red outbound port) | `00-engine/kernels/sm86/dense/nvrm.asm:735`, `00-engine/kernels/sm70/dense/nvrm.asm:674`, `00-engine/kernels/sm50/dense/nvrm_sm50.asm:547` | high | One result contract with a time limit |
| Prefill patch table overflow is silent | `00-engine/kernels/sm86/dense/gpu_model.asm:1009` | med | Return an error and stop recording |
| Host reads unnamed struct offsets | `00-engine/kernels/sm86/dense/main.asm:511`, `00-engine/kernels/gfx1032/gpu_model.asm:73` | med | Add named accessors |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Make patch-table overflow an error.
2. Name the raw offsets that main programs read.
3. Move descriptor edits from the engine into the encoder.
4. Write an sm70 kernel pack and run dense Qwen3 on it in the op runtime.
5. Retire the sm70 host graph when results match, then multi-arch.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | engines stop knowing descriptor formats |
| Clarifies ownership | pass | the pack owns kernels, the graph owns order |
| Reinforces a boundary | pass | the existing pack row becomes the boundary |
| Avoids spreading legacy | pass | no new fork is made |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `00-engine/kernels/sm86/dense/gpu_model.asm`, `00-engine/kernels/sm86/dense/main.asm`, `00-engine/runtime/ops/graph.asm`
- **Introduce:** kernel packs for sm70 and later sets
- **Refactor:** move descriptor logic to encoders
- **Debt consciously accepted:** the hand-tuned qwen35-moe graph stays separate until the op runtime matches its speed
