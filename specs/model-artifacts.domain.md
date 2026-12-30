# Model Artifacts Domain

> **Responsibility:** Turn trained checkpoints into validated weight files, and index weight files so that any engine can map them safely.
> **Confidence:** firm on the write side (`scripts/`); provisional on the read side, because parsing is spread through every engine.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Asmbin header | aggregate root | 128-byte (v1, v2, v4) or 256-byte (v3) header of the project weight format | `shared/constants.inc:71` |
| Layer descriptor | entity | v3 per-layer record of tensor offsets | `scripts/ASMBIN_V3.md` |
| Q4 mask | value object | per-projection bits that say which layers are 4-bit | `scripts/export_weights.py:919` |
| Tokenizer blob | entity | byte map, token offsets, token bytes and merge hash table | `scripts/export_weights.py:489` |
| GGUF tensor view | entity | one indexed tensor of a GGUF file | `00-engine/kernels/sm86/dense/gguf_consts.inc:10` |
| Importance matrix | value object | mean squared input per channel, used to weight the Q4 scale search | `scripts/make_imatrix.py:3` |
| Payload record | value object | 80-byte hand-off record: base, size, hash, parsed flag | `00-engine/baremetal/load/bm_model.inc:4` |

**Implementation locations:** writers in `scripts/export_weights.py`, `scripts/export_gguf_qwen3.py`, `scripts/export_gguf_ternary_bonsai.py`; readers inside `shared/transformer.asm`, `00-engine/kernels/`, `00-engine/runtime/ops/prog.asm`, `00-engine/runtime/cli/gguf.inc`, `00-engine/baremetal/load/` and the bare-metal drivers.

```ebnf
(* 3a: vocabulary *)
AsmbinVersion = "1" | "2" | "3" | "4" ;
GgufVersion = "2" | "3" ;
WeightType = "Q8_0" | "Q4_0" | "Q4_K" | "Q1_0" ;
ParseResult = "ok" | "malformed" | "unsupported" ;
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

    subgraph DOMAIN["Model Artifacts (boundary)"]
        AG1["«aggregate» AsmbinFile"]:::aggregate
        AG2["«aggregate» GgufIndex"]:::aggregate
        IN1(["«in» IN1 ExportModel"]):::iface
        IN2(["«in» IN2 ValidateAsmbin"]):::iface
        IN3(["«in» IN3 ParseGguf"]):::iface
        IN4(["«in» IN4 CheckPayload"]):::iface
        OUT1(["«out» OUT1 BuildTokenizerTables"]):::gap
        OUT2(["«out» OUT2 UploadWeights"]):::gap
    end

    X1["External: Model author (CLI)"]:::external
    X2["External: CPU Inference"]:::external
    X3["External: GPU Inference Engines"]:::external
    X4["External: Bare-Metal Platform"]:::external
    X5["External: Tokenization & Prompting"]:::external
    X6["External: GPU Device Access"]:::external

    X1 -->|calls| IN1 --> AG1
    X2 -->|calls| IN2 --> AG1
    X3 -->|calls| IN3 --> AG2
    X4 -->|calls| IN4 --> AG2
    AG2 --> OUT1 -.->|"called from inside the parser"| X5
    AG2 --> OUT2 -.->|"called from inside the parser file"| X6
    S1[("seven GGUF parsers, six asmbin loaders")]:::gap
    X3 -.->|"own copies"| S1
    X6 -.->|"own copy in driver"| S1
    AG2 -.->|"duplicated index"| S1

    C1{{"C1 · atomic publish"}}:::contract -.governs.-> IN1
    C2{{"C2 · full validation"}}:::contract -.governs.-> IN2
    C3{{"C3 · bounded parse"}}:::contract -.governs.-> IN3
    C4{{"C4 · one validator for all · TARGET"}}:::gap -.governs.-> AG1
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_ExportModel = "export_model" , "(" , checkpointDir , "," , weightType , "," , scaleType , ")" , "->" , ( AsmbinFile | ExportError ) ;   (* scripts/export_weights.py:902 *)
IN2_ValidateAsmbin = "model_check" , "(" , base , "," , size , ")" , "->" , ( "ok" | errorCode ) ;   (* shared/transformer.asm:1110 *)
IN3_ParseGguf = "gg_parse" , "(" , base , "," , size , ")" , "->" , ParseResult ;   (* 00-engine/kernels/sm86/dense/gguf_loader.asm:208, returns 0, -1 or -2 *)
IN4_CheckPayload = "gc_dense or gc_qwen35" , "(" , payloadRecord , ")" , "->" , ( "ok" | "rejected" ) ;   (* 00-engine/baremetal/load/gguf_check.inc:59 *)
OUT1_BuildTokenizerTables = "gg_tokenizer_init" , "(" , ggufIndex , ")" , "->" , ( "ok" | error ) ;   (* 00-engine/kernels/sm86/dense/gguf_loader.asm:15 *)
OUT2_UploadWeights = "gpu_dma_copy" , "(" , dstVa , "," , srcVa , "," , bytes , ")" , "->" , completion ;   (* 00-engine/kernels/sm86/dense/gguf_loader.asm:15 *)

(* 3c: events *)
(* none: this domain publishes and consumes no events today *)

(* 3d: contracts *)
C1 = governs IN1_ExportModel
     ensures output is complete_or_absent
     ensures untied lm_head offset != 0 ;
C2 = governs IN2_ValidateAsmbin
     requires base is mapped
     ensures every section offset + length <= fileSize
     ensures merge result < vocabSize
     ensures token offsets is non_descending ;
C3 = governs IN3_ParseGguf
     requires GgufVersion in ( 2 , 3 )
     ensures every tensor extent <= fileSize ;
(* TARGET: GPU and bare-metal loaders use offsets unchecked and always tie the output head *)
C4 = governs AG1_AsmbinFile
     invariant any loader calls ValidateAsmbin before using an offset
     invariant untied lm_head offset is honoured ;

(* 3e: aggregates *)
AG1_AsmbinFile = AsmbinHeader , [ TokenizerBlob ] , { LayerDescriptor } , { Section } ;
AG2_GgufIndex = GgufVersion , { GgufTensorView } , Metadata ;
```

## 4. Aggregates

### AG1 · AsmbinFile
- **Purpose:** one self-contained model file in the project format.
- **Root / boundary:** the header; every section is reached by an offset in it.
- **Invariants enforced** (no contract holds for the root itself): on the CPU path, `model_check` verifies size, tied or untied head, section bounds, merge results and token offsets (`shared/transformer.asm:1110`).
- **Invariants leaking / unguarded:** the GPU loaders check only magic, version and a minimum size (`00-engine/kernels/sm86/dense/gpu_model.asm:1762`), and the bare-metal loader does the same (`00-engine/baremetal/drivers/nvidia_ga10x/ga10x_m3.inc:676`).
- **Status:** fragmented: one format, six native loaders with different strictness.

### AG2 · GgufIndex
- **Purpose:** a bounds-checked view of a GGUF file.
- **Root / boundary:** the parse context; each parser has its own.
- **Invariants enforced** (no contract holds for the root itself): tensor extents are checked by the full parsers.
- **Invariants leaking / unguarded:** the sidecar parser reads metadata and names without bounds checks (`00-engine/kernels/sm86/qwen35-moe/gguf_qwen35.asm:344`).
- **Status:** fragmented: seven full native parsers.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Asmbin validation | `shared/transformer.asm:1110` | misplaced: format rules live inside the CPU engine | a Model Artifacts reader module |
| Dense GGUF parser | `00-engine/kernels/sm86/dense/gguf_loader.asm`, `00-engine/kernels/sm70/dense/gguf_loader.asm`, `00-engine/kernels/sm86/multi-arch/gguf_loader.asm` | duplicated: 234 to 609 differing lines between forks | one shared parser |
| Tokenizer build inside the parser | `00-engine/kernels/sm86/dense/gguf_loader.asm:15` | misplaced: parse-only users must stub it | Tokenization & Prompting |
| Parser reuse by the boot loader | `00-engine/baremetal/load/gguf_check.inc:4` | correct: reuses the engine parser | unchanged |
| Atomic file publish | `scripts/atomic_output.py` | correct | unchanged |

## 6. Representative flow

Export a checkpoint, then load it on the CPU path.

```mermaid
sequenceDiagram
    autonumber
    participant U as Model author
    participant E as export_weights.py
    participant F as Asmbin file
    participant M as model_init
    participant V as model_check
    participant G as g_ctx
    U->>E: checkpoint and weight type
    E->>E: quantize and build tokenizer blob
    E->>F: atomic rename (persistence)
    M->>F: map file
    M->>V: validate header and sections
    V->>M: ok or error code
    M->>G: publish pointers
```

- **Coupling points:** `model_init` both validates the format and fills the CPU context (`shared/transformer.asm:378`); the op runtime parses the same file twice (`00-engine/runtime/ops/prog.asm:488`, then `gg_parse`).
- **Hidden dependencies:** the `QWEN35`, `Q1_CPU`, `FAST_Q8`, `AVX1` and `SSE2` build flags decide which versions load.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| CPU Inference | direct call and shared struct | this→that | the validator lives in the CPU engine file |
| GPU Inference Engines | direct call, copied source | that→this | three forks of one parser |
| Bare-Metal Platform | direct call, memory hand-off | that→this | payload records |
| Other formats | none | n/a | the kernel surgeon and Zero-App OS define their own formats |

- **Data this domain OWNS:** the asmbin layout, GGUF index structures, quantization choices, importance matrices.
- **Data it only READS (owned elsewhere):** Hugging Face configs, `tokenizer.json`, calibration text.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| Untied v2 files get the wrong output head on GPU: every asmbin load points the head at the embedding | `00-engine/kernels/sm86/dense/gpu_model.asm:2002`, `00-engine/kernels/sm86/multi-arch/gpu_model.asm:1336`, `00-engine/kernels/sm70/dense/gpu_model.asm:1463`; the exporter can write such files, `scripts/export_weights.py:1050` (read from code, not run) | high | Read the head offset, or reject untied files |
| GPU and bare-metal loaders use header offsets without range checks | `00-engine/kernels/sm86/dense/gpu_model.asm:1762`, `00-engine/baremetal/drivers/nvidia_ga10x/ga10x_m3.inc:676` | high | Call one shared validator before use |
| Seven GGUF parsers and six asmbin loaders, with different version support | `00-engine/runtime/ops/prog.asm:488`, `00-engine/runtime/cli/gguf.inc:181`, `00-engine/kernels/gfx1032/qwen4_model.asm:801` | med | Converge on one parser, starting with the three `gg_parse` forks |
| Parsing is tied to the tokenizer and to GPU copy (the red outbound ports) | `00-engine/kernels/sm86/dense/gguf_loader.asm:15` | med | Split index, tokenizer build and upload |
| Sidecar parser has unchecked metadata reads | `00-engine/kernels/sm86/qwen35-moe/gguf_qwen35.asm:344` | med | Reuse the span check from `gg_open` |
| v4 has no format document | `shared/constants.inc:57` | low | Write one next to `scripts/ASMBIN_V3.md` |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Reject untied asmbin files in the GPU loaders until they honour the head offset.
2. Move `model_check` into its own shared source file with no logic change, still linked by the CPU engine.
3. Have the GPU and bare-metal loaders call that validator.
4. Separate tokenizer building and upload from `gg_parse`, so parse-only users need no stubs.
5. Point sm70 and multi-arch at the sm86 dense parser, one at a time, with the existing parser tests.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | parsing stops depending on the tokenizer and GPU |
| Clarifies ownership | pass | one validator owns format rules |
| Reinforces a boundary | pass | engines enter through one reader |
| Avoids spreading legacy | pass | removes forks and adds none |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `shared/transformer.asm`, the three `gpu_model.asm` files, `00-engine/baremetal/drivers/nvidia_ga10x/ga10x_m3.inc`, the GGUF loaders
- **Introduce:** a standalone asmbin validator and a tokenizer-free GGUF index
- **Refactor:** merge the three `gg_parse` forks
- **Debt consciously accepted:** the kernel surgeon and Zero-App OS formats stay separate, because they serve different models
