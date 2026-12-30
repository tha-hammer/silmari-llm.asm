# Egress Guard (eBPF-Jev) Domain

> **Responsibility:** Track which processes touched secrets, and block their connections to destinations that are not approved.
> **Confidence:** firm; the repository name is Jev, and the domain name here is ours.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Task state | aggregate | secret opens, inherited mark, model memory | `05-ebpf-jev/bpf/ebpf_jev_common.h:17` |
| Weight pack | value object | 21,280-byte integer model | `05-ebpf-jev/bpf/ebpf_jev_common.h:6` |
| Verdict | value object | allow, deny or uncertain deny | `05-ebpf-jev/bpf/ebpf_jev_common.h:38` |
| Protected object | entity | a file by device and inode number | `05-ebpf-jev/bpf/ebpf_jev.bpf.c:250` |
| Floor | rule | marked process plus unapproved destination is always denied | `05-ebpf-jev/bpf/ebpf_jev.bpf.c:285` |
| Parity vectors | service | prove that Python and C arithmetic match | `05-ebpf-jev/ml/parity.py` |

**Implementation locations:** `05-ebpf-jev/bpf/`, `05-ebpf-jev/src/`, `05-ebpf-jev/ml/`, `05-ebpf-jev/testbed/`, `05-ebpf-jev/demo/`; model code in `05-ebpf-jev/ml/fixed_point.py`.

```ebnf
(* 3a: vocabulary *)
Verdict = "ALLOW" | "DENY" | "ABSTAIN_DENY" ;
Mode = "0 off" | "1 rule" | "2 trees" | "3 stateless" | "4 recurrent" ;
Destination = "approved" | "unapproved" ;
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

    subgraph DOMAIN["Egress Guard (eBPF-Jev) (boundary)"]
        AG1["«aggregate» TaskState"]:::aggregate
        AG2["«aggregate» Policy"]:::aggregate
        IN1(["«in» IN1 JudgeConnect"]):::iface
        IN2(["«in» IN2 ObserveOpen"]):::iface
        IN3(["«in» IN3 CopyOnFork"]):::iface
        IN4(["«in» IN4 ConfigureGuard"]):::iface
        IN5(["«in» IN5 SwapWeights"]):::iface
        OUT1(["«out» OUT1 LoadPrograms"]):::iface
        OUT2(["«out» OUT2 TrainModel"]):::iface
        EV1[/"«event» EV1 VerdictEmitted"/]:::event
    end

    X1["External: Linux kernel"]:::external
    X2["External: Security operator"]:::external
    X3["External: PyTorch"]:::external
    X4["External: Warden and demo display"]:::external

    X1 -->|calls| IN1 --> AG1
    X1 -->|calls| IN2 --> AG1
    X1 -->|calls| IN3 --> AG1
    X2 -->|calls| IN4 --> AG2
    X2 -->|calls| IN5 --> AG2
    AG2 --> OUT1 -->|"calls"| X1
    AG2 --> OUT2 -->|"calls"| X3
    AG1 --> EV1 --> X4
    S1[("feature encoding in two languages")]:::gap
    AG1 -.->|"C encoder"| S1
    AG2 -.->|"Python encoder"| S1

    C1{{"C1 · deterministic floor"}}:::contract -.governs.-> IN1
    C2{{"C2 · mark is inherited"}}:::contract -.governs.-> IN3
    C3{{"C3 · checked swap"}}:::contract -.governs.-> IN5
    C4{{"C4 · telemetry only"}}:::contract -.governs.-> EV1
    C5{{"C5 · child groups are covered · TARGET"}}:::gap -.governs.-> AG2
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_JudgeConnect = "lsm/socket_connect" , "(" , socket , "," , address , ")" , "->" , ( "0 allow" | "-1 deny" ) ;   (* 05-ebpf-jev/bpf/ebpf_jev.bpf.c:359 *)
IN2_ObserveOpen = "lsm/file_open" , "(" , file , ")" , "->" , ( "0 allow" | "-1 deny" ) ;   (* 05-ebpf-jev/bpf/ebpf_jev.bpf.c:348 *)
IN3_CopyOnFork = "lsm/task_alloc" , "(" , parent , "," , child , ")" , "->" , ( "0" | "-1" ) ;   (* 05-ebpf-jev/bpf/ebpf_jev.bpf.c:32 *)
IN4_ConfigureGuard = "warden" , "(" , mode , "," , group , "," , protectedFiles , "," , allowedDestinations , ")" , "->" , running guard ;   (* 05-ebpf-jev/src/warden.c:196 *)
IN5_SwapWeights = "warden --reload-weights" , "(" , path , ")" , "->" , ( "ok" | "refused" ) ;   (* 05-ebpf-jev/src/warden.c:168 *)
OUT1_LoadPrograms = "libbpf" , "(" , object , ")" , "->" , status ;   (* 05-ebpf-jev/src/warden.c *)
OUT2_TrainModel = "train_and_eval.py" , "(" , dataset , ")" , "->" , WeightPack ;   (* 05-ebpf-jev/ml/train_and_eval.py:9 *)

(* 3c: events *)
EV1_VerdictEmitted = "VerdictEmitted" , "{" , type , scores , generation , verdict , task , port , "}" ;   (* 05-ebpf-jev/bpf/ebpf_jev_common.h:28, 4 MiB ring buffer *)

(* 3d: contracts *)
C1 = governs IN1_JudgeConnect
     ensures protectedOpenCount > 0 and Destination == "unapproved" gives deny
     invariant model cannot cancel the floor ;
C2 = governs IN3_CopyOnFork
     ensures child mark >= parent mark
     ensures failure denies the fork ;
C3 = governs IN5_SwapWeights
     requires file size == 21280
     requires generation != current generation
     ensures no reader uses the old slot during write ;
C4 = governs EV1_VerdictEmitted
     schema jev_ring_event
     invariant a lost event does not change a Verdict ;
(* TARGET: only the exact group id is matched *)
C5 = governs AG2_Policy
     invariant a process in a child group of a MonitoredGroup is monitored ;

(* 3e: aggregates *)
AG1_TaskState = protectedOpenCount , inheritedMark , execCount , ModelMemory , ModelGeneration ;
AG2_Policy = { ProtectedObject } , { ApprovedDestination } , { MonitoredGroup } , WeightPack ;
```

## 4. Aggregates

### AG1 · TaskState
- **Purpose:** what one process has done.
- **Root / boundary:** per-task kernel storage.
- **Invariants enforced** (no contract holds for the root itself): copied to children, or the fork fails (`05-ebpf-jev/bpf/ebpf_jev.bpf.c:36`); survives model changes.
- **Invariants leaking / unguarded:** none seen: only the kernel programs write it.
- **Status:** aggregate.

### AG2 · Policy
- **Purpose:** what is secret and where data may go.
- **Root / boundary:** kernel maps written by `warden`.
- **Invariants enforced** (no contract holds for the root itself): weight size, magic and shifts are checked, and readers finish before a swap (`05-ebpf-jev/src/warden.c:61`).
- **Invariants leaking / unguarded:** threshold values are not checked.
- **Status:** aggregate.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Verdict and floor | `05-ebpf-jev/bpf/ebpf_jev.bpf.c:285` | correct | unchanged |
| Integer arithmetic | `05-ebpf-jev/bpf/ebpf_jev_common.h:63`, `05-ebpf-jev/ml/fixed_point.py:12` | duplicated on purpose, checked by parity vectors | unchanged |
| Feature encoding | `05-ebpf-jev/bpf/ebpf_jev.bpf.c:239`, `05-ebpf-jev/ml/generate_dataset.py:39` | duplicated and not covered by parity vectors | shared test cases |
| Demo programs | `05-ebpf-jev/demo/pi-swarm/kvm_mux.py`, `05-ebpf-jev/demo/pi-egress/` | duplicated between demos | a common demo module |

## 6. Representative flow

A process reads a secret, starts a child, and the child connects out.

```mermaid
sequenceDiagram
    autonumber
    participant A as Process
    participant O as file_open hook
    participant T as Task state
    participant F as task_alloc hook
    participant C as socket_connect hook
    participant W as Warden
    A->>O: open protected file
    O->>T: count and mark (persistence)
    A->>F: fork
    F->>T: copy to child
    A->>C: connect to unapproved host
    C->>T: read count and mark
    C->>W: verdict event
    C->>A: denied
```

- **Coupling points:** policy and weights reach the kernel only through maps written by `warden`.
- **Hidden dependencies:** tree mode borrows thresholds from the neural weight pack (`05-ebpf-jev/bpf/ebpf_jev.bpf.c:313`); hooks detach when `warden` exits.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| Linux kernel | security hooks | that→this | strong boundary |
| Demo agents | ring-buffer events as JSON lines | this→that | event driven |
| Other domains here | none | n/a | fully separate |

- **Data this domain OWNS:** all kernel maps, weight packs, parity vectors, the synthetic dataset.
- **Data it only READS (owned elsewhere):** kernel task, file and socket records.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| A process moved to a child control group is not monitored (red contract) | `05-ebpf-jev/bpf/ebpf_jev.bpf.c:24` | high | Match ancestors, not only the exact id |
| A protected file replaced by rename gets a new inode and loses protection | `05-ebpf-jev/src/warden.c:84` | med | Watch the path and register the new inode |
| Feature encoding is written twice without a parity check (red store) | `05-ebpf-jev/bpf/ebpf_jev.bpf.c:239`, `05-ebpf-jev/ml/generate_dataset.py:39` | med | Add encoding cases to the parity file |
| Marks between processes need an option that is off by default | `05-ebpf-jev/src/warden.c:196`, `05-ebpf-jev/testbed/demo-guest.sh:13` | med | State this clearly, or turn it on |
| The contract document lists four hooks; the code has five | `05-ebpf-jev/SPEC_CONTRACT.md:8`, `05-ebpf-jev/bpf/ebpf_jev.bpf.c:383` | med | Update the document |
| This area does not appear in CI | `.github/workflows/ci.yml` | med | Run the parity check there |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Correct the hook list in the contract document.
2. Add feature-encoding cases to the parity vectors.
3. Run parity in CI.
4. Check ancestor groups when deciding if a task is monitored.
5. Re-register protected files after a rename.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | training and kernel share test cases |
| Clarifies ownership | pass | `warden` stays the only policy writer |
| Reinforces a boundary | pass | the monitored edge covers child groups |
| Avoids spreading legacy | pass | no new copy of the encoder |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `05-ebpf-jev/bpf/ebpf_jev.bpf.c`, `05-ebpf-jev/src/warden.c`, `05-ebpf-jev/SPEC_CONTRACT.md`, `05-ebpf-jev/ml/parity.py`
- **Introduce:** encoding parity cases and an ancestor check
- **Refactor:** share demo code
- **Debt consciously accepted:** sockets that are not IP stay outside the guard, as designed today
