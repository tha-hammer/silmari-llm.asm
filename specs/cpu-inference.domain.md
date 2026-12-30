# CPU Inference Domain

> **Responsibility:** Run transformer forward passes on a CPU and keep the conversation state that they need.
> **Confidence:** firm.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Model context (g_ctx) | aggregate root | model pointers, buffers and KV state in one struct | `shared/transformer.asm:4110` |
| KV block | entity | 32 positions of key and value cache | `shared/constants.inc` |
| DeltaNet state | entity | recurrent state, cleared at position 0 | `shared/transformer.asm:2135` |
| Weight type | value object | which matrix kernel to use | `shared/matmul.asm:213` |
| Pool job | entity | generation counter and shared chunk cursor | `shared/threads.asm:1009` |
| Context shift | service | drops the oldest turns to make room | `shared/ctxshift.asm:207` |
| Reference model | service | Python forward pass used for comparison | `scripts/verify_ref.py:28` |

**Implementation locations:** `shared/transformer.asm`, `shared/matmul.asm`, `shared/matmul_sse2.asm`, `shared/math.asm`, `shared/threads.asm`, `shared/ctxshift.asm`, `shared/ternary.asm`, `shared/arm64/`, `01-qwen3-inference/`; checked by `scripts/verify_ref.py` and `scripts/test_verify_logits.py`.

```ebnf
(* 3a: vocabulary *)
Position = u64 ;
Logits = { f32 } ;
WeightType = "Q8_0" | "Q4_0" | "Q4_K" | "Q1_0" ;
PrefillBatch = 1 to 32 tokens ;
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

    subgraph DOMAIN["CPU Inference (boundary)"]
        AG1["«aggregate» ModelContext"]:::aggregate
        AG2["«aggregate» ThreadPool"]:::aggregate
        IN1(["«in» IN1 LoadModel"]):::iface
        IN2(["«in» IN2 Prefill"]):::iface
        IN3(["«in» IN3 Forward"]):::iface
        IN4(["«in» IN4 ReserveKv"]):::iface
        IN5(["«in» IN5 ShiftContext"]):::iface
        OUT1(["«out» OUT1 ValidateFile"]):::gap
        OUT2(["«out» OUT2 RunParallel"]):::iface
        OUT3(["«out» OUT3 MapMemory"]):::iface
    end

    X1["External: Host program (CLI or OS kernel)"]:::external
    X2["External: Bare-Metal Platform"]:::external
    X3["External: Model Artifacts"]:::external
    X4["External: GPU Inference Engines"]:::external
    X5["External: Tokenization & Prompting"]:::external

    X1 -->|calls| IN1 --> AG1
    X1 -->|calls| IN2 --> AG1
    X1 -->|calls| IN3 --> AG1
    X2 -->|calls| IN4 --> AG1
    X2 -->|calls| IN5 --> AG1
    AG1 --> OUT1 -.->|"same source file"| X3
    AG2 --> OUT2 -->|"link-time swap"| X2
    AG1 --> OUT3 -->|"link-time swap"| X2
    S1[("g_ctx global struct")]:::gap
    X4 -.->|"writes fields (VIOLATION)"| S1
    X2 -.->|"copies whole struct for sessions"| S1
    X5 -.->|"reads tables"| S1

    C1{{"C1 · validated model"}}:::contract -.governs.-> IN1
    C2{{"C2 · caller checks range"}}:::contract -.governs.-> IN3
    C3{{"C3 · bounded reserve"}}:::contract -.governs.-> IN4
    C4{{"C4 · single job"}}:::contract -.governs.-> AG2
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_LoadModel = "model_init" , "(" , pathOrBase , "," , maxSequence , ")" , "->" , ( "ok" | errorCode ) ;   (* shared/transformer.asm:378 *)
IN2_Prefill = "transformer_prefill" , "(" , tokens , "," , count , "," , startPosition , ")" , "->" , Logits ;   (* shared/transformer.asm:2756 *)
IN3_Forward = "transformer_forward" , "(" , token , "," , position , "," , wantLogits , ")" , "->" , Logits ;   (* shared/transformer.asm:2081 *)
IN4_ReserveKv = "kv_reserve" , "(" , positions , ")" , "->" , ( "ok" | "pool_empty" ) ;   (* shared/transformer.asm:1854 *)
IN5_ShiftContext = "cs_shift" , "(" , chatPosition , "," , need , "," , percent , ")" , "->" , ( newPosition , turnsDropped ) ;   (* shared/ctxshift.asm:207 *)
OUT1_ValidateFile = "model_check" , "(" , base , "," , size , ")" , "->" , ( "ok" | errorCode ) ;   (* shared/transformer.asm:521 *)
OUT2_RunParallel = "tp_run" , "(" , function , "," , count , ")" , "->" , completion ;   (* 02-baremetal-os/smp.asm:867 replaces shared/threads.asm:521 on bare metal *)
OUT3_MapMemory = "sys_mmap_anon" , "(" , bytes , ")" , "->" , ( address | error ) ;   (* 02-baremetal-os/runtime.asm:397 *)

(* 3c: events *)
(* none: this domain publishes and consumes no events today *)

(* 3d: contracts *)
C1 = governs IN1_LoadModel
     ensures shape is supported
     ensures every section is in_bounds ;
C2 = governs IN3_Forward
     requires token < vocabSize
     requires position < maxSequence ;
C3 = governs IN4_ReserveKv
     ensures reserved <= maxSequence
     ensures recycled KvBlock is zeroed ;
C4 = governs AG2_ThreadPool
     invariant active PoolJob count <= 1
     requires job does not start another job ;

(* 3e: aggregates *)
AG1_ModelContext = ModelShape , WeightPointers , { KvBlock } , [ DeltaNetState ] , VocabularyPointers ;
AG2_ThreadPool = PoolJob , { WorkerSlot } ;
```

## 4. Aggregates

### AG1 · ModelContext
- **Purpose:** one loaded model and its conversation memory.
- **Root / boundary:** the global `g_ctx`.
- **Invariants enforced** (no contract holds for the root itself): shape limits are checked once at load; `kv_reserve` clamps to the maximum length (`shared/transformer.asm:1859`).
- **Invariants leaking / unguarded:** `transformer_forward` was not seen to check token or position range; hosts do it (`01-qwen3-inference/main.asm:418`). GPU engines and the OS kernel write the same struct (`02-baremetal-os/kernel.asm:1822`).
- **Status:** aggregate with a leaking boundary: it is a public global.

### AG2 · ThreadPool
- **Purpose:** run one parallel job at a time.
- **Root / boundary:** the `tp_*` globals.
- **Invariants enforced** (C4): workers claim chunks atomically (`shared/threads.asm:285`).
- **Invariants leaking / unguarded:** the rule against nested jobs is only a comment (`shared/threads.asm:517`).
- **Status:** aggregate, with a second implementation in the OS (`02-baremetal-os/smp.asm`).

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Format validation | `shared/transformer.asm:1110` | misplaced: belongs to the file format | Model Artifacts |
| SSE2 kernels | `shared/matmul_sse2.asm` | correct: same symbols, chosen at link time | unchanged |
| Context shift | `shared/ctxshift.asm:207` | correct | unchanged |
| Stop and turn-close rules | `01-qwen3-inference/main.asm:836`, `02-baremetal-os/kernel.asm:1523` | duplicated in hosts | Tokenization & Prompting |
| Arm64 constants | `01-qwen3-inference/arm64/constants.inc` | duplicated by hand | generate from one list |

## 6. Representative flow

A one-shot prompt in the Phase 1 program.

```mermaid
sequenceDiagram
    autonumber
    participant U as User
    participant M as main.asm
    participant I as model_init
    participant T as transformer
    participant P as Thread pool
    participant C as g_ctx KV cache
    U->>M: prompt
    M->>I: map and validate model
    M->>T: transformer_prefill
    T->>P: matmul and attention jobs
    T->>C: store keys and values (persistence)
    T->>M: logits
    M->>T: transformer_forward per token
    M->>U: text
```

- **Coupling points:** hosts read and write `g_ctx` fields directly.
- **Hidden dependencies:** `matmul_set_wq4` is a process-wide switch that must be reset before the output head (`shared/transformer.asm:2660`); `CTX_*` offsets differ between Qwen3 and Qwen3.5 builds.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| Model Artifacts | same source file | this→that | validator embedded here |
| Bare-Metal Platform | link-time symbol swap | both | a clean substitution of threads and memory |
| GPU Inference Engines | shared struct | that→this | GPU engines reuse the layout |
| Tokenization & Prompting | shared struct | both | tables and special ids |

- **Data this domain OWNS:** `g_ctx`, KV cache, DeltaNet state, thread-pool state.
- **Data it only READS (owned elsewhere):** mapped weight files.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| `g_ctx` is written by several domains | `shared/transformer.asm:4110`, `02-baremetal-os/kernel.asm:1822`, `00-engine/kernels/sm86/dense/gpu_model.asm:370` | high | Split it into model, conversation and vocabulary structs |
| File validation is embedded in the engine (the red outbound port) | `shared/transformer.asm:1110` | med | Extract to Model Artifacts |
| Forward pass trusts callers for token and position range | `shared/transformer.asm:2081` | med | Add one check at entry and return an error |
| One-shot mode silently clips long prompts, while chat mode reports an error | `01-qwen3-inference/main.asm:727` | med | Report the same error in both modes |
| Features differ by build: no batched prefill for Qwen3.5 or SSE2 | `shared/transformer.asm:59` | low | Publish a feature table per build |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Report clipped prompts in one-shot mode.
2. Move `model_check` out (shared with the Model Artifacts plan).
3. Group conversation fields in `g_ctx` into one contiguous block, so that sessions copy only that block.
4. Add accessor macros for fields used by hosts, then switch the hosts to them.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | hosts stop depending on raw offsets |
| Clarifies ownership | pass | each struct has one writer |
| Reinforces a boundary | pass | the engine entry points become the only way in |
| Avoids spreading legacy | pass | no new global is added |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `shared/transformer.asm`, `shared/constants.inc`, `01-qwen3-inference/main.asm`, `02-baremetal-os/kernel.asm`
- **Introduce:** a conversation-state struct and accessor macros
- **Refactor:** extract validation
- **Debt consciously accepted:** separate CPU engines in the kernel surgeon and Zero-App OS are left alone
