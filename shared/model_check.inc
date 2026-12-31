; model_check.inc: the .asmbin header check shared by the CPU transformer
; (shared/transformer.asm), the GPU engines and the bare-metal GA10x loader
; (00-engine/kernels/sm86/dense/asmbin_v2_check.inc). Integer code only, no
; section directives; include constants.inc first and put
; model_check_msgs.inc in a read-only data section.
%ifnmacro ALIGN64 1
; Helper macro: align reg up to 64 bytes
%macro ALIGN64 1
    add     %1, 63
    and     %1, -64
%endmacro
%endif

; ----------------------------------------------------------------------------
; const char *model_check(const void *base, uint64 size)
; rdi = mapped .asmbin (magic and version already checked), rsi = file size.
%ifdef QWEN35
; v3: instead of the uniform layer stride, the per-layer descriptor table and
; every tensor extent it references are checked, plus the v3 header fields the
; kernel uses (flags, flags2, rotary dims, token ids, DeltaNet shape).
%endif
; Returns 0 if the engine supports the header's shape and every tensor and
; tokenizer table lies inside the file, else a NUL-terminated "error: ...\n"
; line (model_init then returns -5 and main prints it). All arithmetic is
; 64-bit. Offsets and lengths read from the file are never added before they
; are checked: a length is compared with what is left after its offset.
; ----------------------------------------------------------------------------
model_check:
    push    rbx
    push    r12
    push    r13
    push    r14
    push    r15
    mov     r14, rsi                    ; file size

    lea     rax, [rel me_trunc]
    cmp     [rdi + HDR_FILE_SIZE], r14
    ja      .mc_ret
    mov     edx, [rdi + HDR_FLAGS]
    ; Output projection. Tied: the embedding matrix is the LM head and
    ; off_lm_head must be 0. Untied: off_lm_head locates a [vocab, dim]
    ; lm_head with the embedding's row layout, 64-byte aligned and past the
    ; header; its extent is checked with the other tensors below.
    mov     rcx, [rdi + HDR_OFF_LM_HEAD]
    test    edx, HDR_FLAG_TIED_EMB
    jz      .mc_untied
    lea     rax, [rel me_tiedhead]
    test    rcx, rcx
    jnz     .mc_ret
    jmp     .mc_head
.mc_untied:
    lea     rax, [rel me_nohead]
    test    rcx, rcx
    jz      .mc_ret
    lea     rax, [rel me_lmhead]
    test    ecx, 63
    jnz     .mc_ret
    cmp     rcx, ASMBIN_HEADER_BYTES
    jb      .mc_ret
.mc_head:
    lea     rax, [rel me_qknorm]
    test    edx, HDR_FLAG_QK_NORM
    jz      .mc_ret
    lea     rax, [rel me_ht]
    cmp     dword [rdi + HDR_HT_MASK], MODEL_HT_MASK
    jne     .mc_ret
    ; dim, hidden_dim, n_layers, n_heads, n_kv_heads, head_dim, vocab, max_seq
    lea     rax, [rel me_zero]
    xor     ecx, ecx
.mc_zero:
    cmp     dword [rdi + HDR_DIM + rcx*4], 0
    je      .mc_ret
    inc     ecx
    cmp     ecx, 8
    jb      .mc_zero

    mov     r9d, [rdi + HDR_DIM]
    mov     r10d, [rdi + HDR_HIDDEN_DIM]
    mov     r11d, [rdi + HDR_HEAD_DIM]
    mov     r12d, [rdi + HDR_N_LAYERS]
    lea     rax, [rel me_layers]
    cmp     r12, MODEL_MAX_LAYERS
    ja      .mc_ret
    lea     rax, [rel me_mul32]
    test    r9d, 31
    jnz     .mc_ret
    test    r10d, 31
    jnz     .mc_ret
    lea     rax, [rel me_hd]
    test    r11d, 31
    jnz     .mc_ret
    mov     eax, [rdi + HDR_N_HEADS]
    xor     edx, edx
    div     dword [rdi + HDR_N_KV_HEADS]
    lea     rax, [rel me_gqa]
    test    edx, edx
    jnz     .mc_ret
    mov     ebx, [rdi + HDR_N_HEADS]
    imul    rbx, r11                    ; q_dim (64-bit)
    mov     r13d, [rdi + HDR_N_KV_HEADS]
    imul    r13, r11                    ; kv_dim
    lea     rax, [rel me_maxk]
    cmp     r9, MODEL_MAX_K
    ja      .mc_ret
    cmp     r10, MODEL_MAX_K
    ja      .mc_ret
    cmp     rbx, MODEL_MAX_K
    ja      .mc_ret
    lea     rax, [rel me_vocab]
    mov     edx, [rdi + HDR_VOCAB_SIZE]
    cmp     edx, TOK_THINK_END
    jbe     .mc_ret
    cmp     [rdi + HDR_EOS_1], edx
    jae     .mc_ret
    cmp     [rdi + HDR_EOS_2], edx
    jae     .mc_ret

%ifndef QWEN35
    ; v1/v2 cannot carry Q4 flags (those would lie about row sizes). v4 must
    ; have at least one Q4 flag, fp16 scales, a valid per-projection mask at
    ; offset 120, and Q4 K multiples (64 for Q4_0, 256 for Q4_K; embed Q4 is
    ; always Q4_0). r15d holds the 7-bit mask for the layer-stride walk (0 = all Q8).
    xor     r15d, r15d
    mov     edx, [rdi + HDR_FLAGS]
    test    edx, HDR_FLAG_Q1
    jnz     .mc_q1
    cmp     dword [rdi + HDR_VERSION], ASMBIN_VERSION_V4
    je      .mc_v4
    lea     rax, [rel me_q4flag]
    test    edx, HDR_FLAG_Q4_LAYERS | HDR_FLAG_Q4_EMBED | HDR_FLAG_Q4K
    jnz     .mc_ret
    jmp     .mc_scale
.mc_v4:
    lea     rax, [rel me_q4]
    test    edx, HDR_FLAG_FP16_SCALES
    jz      .mc_ret
    test    edx, HDR_FLAG_Q4_LAYERS | HDR_FLAG_Q4_EMBED
    jz      .mc_ret
    test    edx, HDR_FLAG_Q4K
    jz      .mc_v4mask
    test    edx, HDR_FLAG_Q4_LAYERS
    jz      .mc_ret                     ; Q4_K with no Q4 layers
.mc_v4mask:
    test    edx, HDR_FLAG_Q4_LAYERS
    jz      .mc_v4k
    mov     r15d, [rdi + HDR_Q4_MASK]
    and     r15d, 0x7F
    jnz     .mc_v4grp
    mov     r15d, 0x7F
.mc_v4grp:
    mov     ecx, r15d
    and     ecx, 0x07
    jz      .mc_v4o
    cmp     ecx, 0x07
    jne     .mc_ret
.mc_v4o:
    mov     ecx, r15d
    and     ecx, 0x30
    jz      .mc_v4k
    cmp     ecx, 0x30
    jne     .mc_ret
.mc_v4k:
    ; Q4 inner dimensions must match the block size (power-of-two, so AND)
    mov     esi, 63                     ; K % 64 == 0
    test    edx, HDR_FLAG_Q4K
    jz      .mc_v4kchk
    mov     esi, 255                    ; K % 256 == 0
.mc_v4kchk:
    test    r15d, 0x37                  ; q,k,v,gate,up share K=dim
    jz      .mc_v4ko
    test    r9d, esi
    jnz     .mc_ret
.mc_v4ko:
    test    r15d, 0x08                  ; o_proj K = q_dim
    jz      .mc_v4kd
    test    ebx, esi
    jnz     .mc_ret
.mc_v4kd:
    test    r15d, 0x40                  ; down_proj K = hidden_dim
    jz      .mc_v4ke
    test    r10d, esi
    jnz     .mc_ret
.mc_v4ke:
    test    edx, HDR_FLAG_Q4_EMBED      ; embedding Q4 is always Q4_0 (K % 64)
    jz      .mc_scale
    test    r9d, 63
    jnz     .mc_ret
    ; CTX_Q4_EMBED only applies when the head is tied; an untied head is Q8_0
    test    edx, HDR_FLAG_TIED_EMB
    jnz     .mc_scale
    lea     rax, [rel me_q4embed]
    jmp     .mc_ret

.mc_q1:
    lea     rax, [rel me_q1flags]
    cmp     dword [rdi + HDR_VERSION], ASMBIN_VERSION_V4
    jne     .mc_ret
%ifdef Q1_CPU
    mov     esi, edx
    and     esi, ~HDR_FLAG_TIED_EMB
    cmp     esi, HDR_FLAG_QK_NORM | HDR_FLAG_FP16_SCALES | HDR_FLAG_Q1
    jne     .mc_ret
    cmp     dword [rdi + HDR_Q4_MASK], 0
    jne     .mc_ret
    lea     rax, [rel me_q1k]
    mov     esi, r9d                   ; K is dim, q_dim (o_proj), or hidden_dim (down_proj)
    or      esi, ebx
    or      esi, r10d
    test    esi, Q1_BLOCK_WEIGHTS - 1
    jnz     .mc_ret
    ; The forward pass aligns absolute tensor pointers within each layer.
    lea     rax, [rel me_q1align]
    mov     esi, [rdi + HDR_OFF_LAYERS]
    or      esi, [rdi + HDR_LAYER_STRIDE]
    test    esi, 63
    jnz     .mc_ret
%else
    lea     rax, [rel me_q1build]
    jmp     .mc_ret
%endif
%endif

    ; scale shift: v2 or the fp16 flag -> 4, else 3 (as model_init). v4 is fp16.
.mc_scale:
    mov     ecx, 3
%ifndef QWEN35
    cmp     dword [rdi + HDR_VERSION], ASMBIN_VERSION_V2
    je      .mc_sh4
%endif
    test    dword [rdi + HDR_FLAGS], HDR_FLAG_FP16_SCALES
    jz      .mc_sh
.mc_sh4:
    mov     ecx, 4
.mc_sh:
%ifdef QWEN35
    mov     r8, r9
    shr     r8, cl
    add     r8, r9                      ; r8 = row_stride(dim)
%ifdef TERNARY_Q2
    test    dword [rdi + HDR_FLAGS2], HDR_FLAG2_TERNARY
    jz      .mc_legacy_flags
    lea     rax, [rel me_q2_mode]
    cmp     dword [rdi + HDR_FLAGS], HDR_FLAG_QK_NORM | HDR_FLAG_FP16_SCALES
    jne     .mc_ret
    cmp     dword [rdi + HDR_FLAGS2], HDR_FLAG2_TERNARY | HDR_FLAG2_ATTN_OUT_GATE | HDR_FLAG2_NORMS_1PW_BAKED
    jne     .mc_ret
    lea     rax, [rel me_q2_shape]
    cmp     r12, 64
    ja      .mc_ret
    mov     ecx, r9d
    or      ecx, r10d
    or      ecx, ebx
    test    ecx, 1023
    jnz     .mc_ret
    mov     ecx, [rdi + HDR_N_LIN_V_HEADS]
    shl     rcx, 7                      ; DeltaNet out and attention out share sign width
    cmp     rcx, rbx
    jne     .mc_ret
    mov     r8, r9
    Q2_ROW_BYTES r8
    jmp     .mc_flags_ok
.mc_legacy_flags:
%endif
    ; v3 header fields: no unknown flag bits
    lea     rax, [rel me_flags]
    test    dword [rdi + HDR_FLAGS], ~(HDR_FLAG_TIED_EMB | HDR_FLAG_QK_NORM | HDR_FLAG_FP16_SCALES)
    jnz     .mc_ret
%if FAST_Q8 && !SSE2
    test    dword [rdi + HDR_FLAGS2], ~(HDR_FLAG2_ATTN_OUT_GATE | HDR_FLAG2_NORMS_1PW_BAKED | HDR_FLAG2_EXT_QUANT)
%else
    test    dword [rdi + HDR_FLAGS2], ~(HDR_FLAG2_ATTN_OUT_GATE | HDR_FLAG2_NORMS_1PW_BAKED)  ; no Q4 kernel
%endif
    jnz     .mc_ret
.mc_flags_ok:
    ; rotary dims: 0 (= head_dim) or a multiple of 16 up to head_dim
    lea     rax, [rel me_rot]
    mov     edx, [rdi + HDR_ROT_DIM]
    test    edx, 15
    jnz     .mc_ret
    cmp     rdx, r11
    ja      .mc_ret
    ; chat token ids (0 = built-in Qwen3 id) and the argmax limit within the vocabulary
    lea     rax, [rel me_tokid]
    mov     edx, [rdi + HDR_VOCAB_SIZE]
    cmp     [rdi + HDR_ARGMAX_LIMIT], edx
    ja      .mc_ret
    mov     esi, HDR_TOK_ENDOFTEXT
.mc_tokid:
    cmp     [rdi + rsi], edx
    jae     .mc_ret
    add     esi, 4
    cmp     esi, HDR_TOK_NL2
    jbe     .mc_tokid
    ; DeltaNet dims: all zero (then no DeltaNet layer may appear), or the one
    ; shape the kernel runs: Hv = r * Hk <= 64, Dk == Dv == 128, conv kernel 4
    lea     rax, [rel me_lin]
    mov     edx, [rdi + HDR_N_LIN_K_HEADS]
    or      edx, [rdi + HDR_N_LIN_V_HEADS]
    or      edx, [rdi + HDR_LIN_K_DIM]
    or      edx, [rdi + HDR_LIN_V_DIM]
    or      edx, [rdi + HDR_CONV_K]
    jz      .mc_lin_ok
    mov     ecx, [rdi + HDR_N_LIN_K_HEADS]
    test    ecx, ecx
    jz      .mc_ret
    mov     esi, [rdi + HDR_N_LIN_V_HEADS]
    cmp     esi, 64
    ja      .mc_ret
    mov     eax, esi
    xor     edx, edx
    div     ecx
    lea     rax, [rel me_lin]
    test    edx, edx
    jnz     .mc_ret
    cmp     esi, ecx
    jb      .mc_ret
    cmp     dword [rdi + HDR_LIN_K_DIM], 128
    jne     .mc_ret
    cmp     dword [rdi + HDR_LIN_V_DIM], 128
    jne     .mc_ret
    cmp     dword [rdi + HDR_CONV_K], 4
    jne     .mc_ret
.mc_lin_ok:
%else
    ; one layer, same pointer walk as transformer_forward. r15d bits select
    ; Q4 vs Q8 row stride per projection, unless all are Q1. The sum stays below 2^33.
    lea     rax, [r9 + r11]
    shl     rax, 3                      ; 4 norms: (2*dim + 2*head_dim) * 4
    ALIGN64 rax
    mov     rsi, r9                     ; q_proj [q_dim, dim]
    mov     edx, 1
    call    .mc_rs
    imul    r8, rbx
    add     rax, r8
    ALIGN64 rax
    mov     rsi, r9                     ; k_proj [kv_dim, dim]
    mov     edx, 2
    call    .mc_rs
    imul    r8, r13
    add     rax, r8
    ALIGN64 rax
    mov     rsi, r9                     ; v_proj [kv_dim, dim]
    mov     edx, 4
    call    .mc_rs
    imul    r8, r13
    add     rax, r8
    ALIGN64 rax
    mov     rsi, rbx                    ; o_proj [dim, q_dim]
    mov     edx, 8
    call    .mc_rs
    imul    r8, r9
    add     rax, r8
    ALIGN64 rax
    mov     rsi, r9                     ; gate_proj [hidden, dim]
    mov     edx, 16
    call    .mc_rs
    imul    r8, r10
    add     rax, r8
    ALIGN64 rax
    mov     rsi, r9                     ; up_proj [hidden, dim]
    mov     edx, 32
    call    .mc_rs
    imul    r8, r10
    add     rax, r8
    ALIGN64 rax
    mov     rsi, r10                    ; down_proj [dim, hidden]
    mov     edx, 64
    call    .mc_rs
    imul    r8, r9
    add     rax, r8
    cmp     rax, [rdi + HDR_LAYER_STRIDE]
    lea     rax, [rel me_stride]
    ja      .mc_ret

    ; embed row stride: Q1 for a Q1 model, or Q8 unless HDR_FLAG_Q4_EMBED (tied only)
    mov     rsi, r9
    xor     edx, edx                    ; bit 0 in a zero mask -> Q8 path
    test    dword [rdi + HDR_FLAGS], HDR_FLAG_Q4_EMBED
    jz      .mc_emb_rs
    mov     edx, 1
    push    r15
    mov     r15d, 1                     ; force Q4 stride for the embed row
    call    .mc_rs
    pop     r15
    jmp     .mc_emb_done
.mc_emb_rs:
    call    .mc_rs
.mc_emb_done:
    ; r8 = row_stride(dim) for the embedding / LM head
%endif

    ; every section inside the file: off <= size && len <= size - off
    mov     r15, r14                    ; .mc_in bound = file size
%ifdef QWEN35
%ifdef TERNARY_Q2
    test    dword [rdi + HDR_FLAGS2], HDR_FLAG2_TERNARY
    jz      .mc_signs_ok
    mov     r15, [rdi + HDR_FILE_SIZE]
    lea     rax, [rel me_q2_signs]
    mov     rdx, [rdi + HDR_OFF_SIGNS]
    lea     rsi, [r9 + r10]
    add     rsi, rbx
    call    .mc_in
    add     rdx, rdi
    xor     ecx, ecx
.mc_sign:
    cmp     byte [rdx + rcx], 1
    je      .mc_sign_next
    cmp     byte [rdx + rcx], -1
    jne     .mc_ret
.mc_sign_next:
    inc     rcx
    cmp     rcx, rsi
    jb      .mc_sign
.mc_signs_ok:
%endif
    ; The layer descriptor table, then every tensor each descriptor references.
    ; A Q8_0 or Q2_0 matrix [M, K] takes M * row_stride(K) bytes, which equals
    ; K * row_stride(dim) when M == dim (dim and K are multiples of 32), so every
    ; size below is (rows or K) * r8 (.mc_mat: the Q4_0 stride for Q4_0 slots).
    ; Products use 64-bit registers.
    lea     rax, [rel me_ltab]
    imul    rsi, r12, DESC_STRIDE       ; n_layers <= 255
    mov     rdx, [rdi + HDR_OFF_LAYER_TABLE]
    call    .mc_in
    xor     r12d, r12d                  ; layer index
.mc_layer:
    cmp     r12d, [rdi + HDR_N_LAYERS]
    jae     .mc_layers_ok
    imul    r14, r12, DESC_STRIDE
    add     r14, [rdi + HDR_OFF_LAYER_TABLE]
    add     r14, rdi                    ; descriptor (inside the file, checked above)
%ifdef TERNARY_Q2
    test    dword [rdi + HDR_FLAGS2], HDR_FLAG2_TERNARY
    jz      .mc_type
    lea     rax, [rel me_q2_mask]
    xor     ecx, ecx
    bt      qword [rdi + HDR_LAYER_TYPE_MASK], r12
    setc    cl
    cmp     [r14 + DESC_TYPE], ecx
    jne     .mc_ret
.mc_type:
%endif
    ; weight types: 0 without HDR_FLAG2_EXT_QUANT, else Q8_0 (0) or Q4_0 (1) on slots 2..5,
    ; and Q4_0 needs every K (dim, hidden_dim, q_dim; Hv*Dv is 128-aligned) % 64 == 0
    lea     rax, [rel me_qtype]
    mov     edx, [r14 + DESC_QTYPES]
    test    edx, edx
    jz      .mc_qt_ok
    test    dword [rdi + HDR_FLAGS2], HDR_FLAG2_EXT_QUANT
    jz      .mc_ret
    test    edx, ~0x550                 ; value 1 at bits 4, 6, 8, 10
    jnz     .mc_ret
    mov     ecx, r9d
    or      ecx, r10d
    or      ecx, ebx
    test    ecx, 63
    jnz     .mc_ret
.mc_qt_ok:
    lea     rax, [rel me_lrange]
    lea     rsi, [r9 * 4]               ; in_norm, post_norm f32[dim]
    mov     rdx, [r14 + DSLOT_IN_NORM]
    call    .mc_in
    mov     rdx, [r14 + DSLOT_POST_NORM]
    call    .mc_in
    lea     rsi, [r10 + r10]            ; gate | up: 2 * hidden_dim rows
    mov     edx, 2*4
    call    .mc_mat
    mov     rdx, [r14 + DSLOT_W_GATEUP]
    call    .mc_in
    mov     rsi, r10                    ; down [dim, hidden_dim]
    mov     edx, 2*5
    call    .mc_mat
    mov     rdx, [r14 + DSLOT_W_DOWN]
    call    .mc_in
    mov     edx, [r14 + DESC_TYPE]
    cmp     edx, LAYER_TYPE_FULL_ATTN
    je      .mc_full
    lea     rax, [rel me_ltype]
    cmp     edx, LAYER_TYPE_LINEAR_ATTN
    jne     .mc_ret
    ; DeltaNet: the header's shape was checked above; Hv == 0 means it has none
    lea     rax, [rel me_lin]
    mov     esi, [rdi + HDR_N_LIN_V_HEADS]
    test    esi, esi
    jz      .mc_ret
    lea     rax, [rel me_lrange]
    add     esi, [rdi + HDR_N_LIN_K_HEADS]
    shl     rsi, 8                      ; [qkv | z]: 2*Hk*Dk + 2*Hv*Dv = 256*(Hk+Hv) rows
    mov     edx, 2*2
    call    .mc_mat
    mov     rdx, [r14 + DSLOT_W_PROJ]
    call    .mc_in
    mov     esi, [rdi + HDR_N_LIN_V_HEADS]
    shl     rsi, 7                      ; out_proj [dim, Hv*Dv]
    mov     edx, 2*3
    call    .mc_mat
    mov     rdx, [r14 + DSLOT_W_OUT]
    call    .mc_in
    mov     esi, [rdi + HDR_N_LIN_K_HEADS]
    add     esi, esi
    add     esi, [rdi + HDR_N_LIN_V_HEADS]
    shl     esi, 11                     ; conv_w f32 [4][2*Hk*Dk + Hv*Dv]
    mov     rdx, [r14 + DESC_OFFS + 6*8]
    call    .mc_in
    mov     esi, [rdi + HDR_N_LIN_V_HEADS]
    shl     esi, 2                      ; negExpA, dt_bias f32[Hv]
    mov     rdx, [r14 + DESC_OFFS + 7*8]
    call    .mc_in
    mov     rdx, [r14 + DESC_OFFS + 8*8]
    call    .mc_in
    mov     esi, 128 * 4                ; gnorm_w f32[Dv]
    mov     rdx, [r14 + DESC_OFFS + 9*8]
    call    .mc_in
    mov     esi, [rdi + HDR_N_LIN_V_HEADS]
    imul    rsi, r9
    shl     rsi, 2                      ; W_b, W_a f32 [Hv][dim]
    mov     rdx, [r14 + DESC_OFFS + 10*8]
    call    .mc_in
    mov     rdx, [r14 + DESC_OFFS + 11*8]
    call    .mc_in
    jmp     .mc_next
.mc_full:
    lea     rsi, [rbx + r13*2]          ; q | k | v rows
    test    dword [rdi + HDR_FLAGS2], HDR_FLAG2_ATTN_OUT_GATE
    jz      .mc_nogate
    add     rsi, rbx                    ; + output gate rows
.mc_nogate:
    mov     edx, 2*2
    call    .mc_mat
    mov     rdx, [r14 + DSLOT_W_PROJ]
    call    .mc_in
    mov     rsi, rbx                    ; o_proj [dim, q_dim]
    mov     edx, 2*3
    call    .mc_mat
    mov     rdx, [r14 + DSLOT_W_OUT]
    call    .mc_in
    lea     rsi, [r11 * 4]              ; q_norm, k_norm f32[head_dim]
    mov     rdx, [r14 + DSLOT_Q_NORM]
    call    .mc_in
    mov     rdx, [r14 + DSLOT_K_NORM]
    call    .mc_in
.mc_next:
    inc     r12d
    jmp     .mc_layer
.mc_layers_ok:
    lea     rax, [rel me_range]
%else
    lea     rax, [rel me_range]
    test    qword [rdi + HDR_OFF_LAYERS], 63
    jnz     .mc_ret
    test    qword [rdi + HDR_LAYER_STRIDE], 63
    jnz     .mc_ret
    xor     esi, esi
    mov     rdx, [rdi + HDR_OFF_LAYERS]
    call    .mc_in                      ; rcx = size - off_layers
    mov     rax, rcx
    xor     edx, edx
    div     r12                         ; room per layer (n_layers != 0)
    cmp     [rdi + HDR_LAYER_STRIDE], rax
    lea     rax, [rel me_range]
    ja      .mc_ret
%endif
    mov     esi, [rdi + HDR_VOCAB_SIZE]
    imul    rsi, r8                     ; vocab * row_stride(dim) < 2^32 * 2^15
    mov     rdx, [rdi + HDR_OFF_EMBED]
    call    .mc_in
    mov     rdx, [rdi + HDR_OFF_LM_HEAD]   ; untied lm_head: same size as embed
    test    rdx, rdx                    ; (rsi unchanged by .mc_in)
    jz      .mc_no_lmh
    call    .mc_in
.mc_no_lmh:
    lea     rsi, [r9 * 4]
    mov     rdx, [rdi + HDR_OFF_FINAL_NORM]
    call    .mc_in

    ; Tokenizer section: its fixed header first, then the four tables the
    ; header points to (offsets relative to the section start), bounded by
    ; what is left of the file after the section start.
    lea     rax, [rel me_tokhdr]
    mov     esi, TOK_HEADER_BYTES
    mov     rdx, [rdi + HDR_OFF_TOKENIZER]
    call    .mc_in
    mov     r15, rcx                    ; .mc_within bound = size - off_tokenizer
    lea     r12, [rdi + rdx]            ; tok_base
    lea     rax, [rel me_tok]
    mov     ebx, [rdi + HDR_VOCAB_SIZE]
    mov     esi, TOK_B2T_BYTES
    mov     rdx, [r12 + TOKH_OFF_B2T]
    call    .mc_within
    lea     r13, [r12 + rdx]            ; byte_to_tok[256]
    xor     esi, esi
.mc_b2t:
    cmp     [r13 + rsi*4], ebx
    jae     .mc_ret
    inc     esi
    cmp     esi, 256
    jb      .mc_b2t
    mov     esi, TOK_HT_BYTES
    mov     rdx, [r12 + TOKH_OFF_HT]
    call    .mc_within
    lea     r13, [r12 + rdx]            ; merge hash table
    mov     esi, MODEL_HT_MASK + 1
.mc_ht:
    cmp     dword [r13 + HT_RANK], HT_EMPTY_RANK
    je      .mc_ht_next
    cmp     [r13 + HT_MERGED], ebx
    jae     .mc_ret
.mc_ht_next:
    add     r13, 16
    dec     esi
    jnz     .mc_ht
    lea     rsi, [rbx*4 + 4]            ; uint32 tok_offsets[vocab + 1]
    mov     rdx, [r12 + TOKH_OFF_OFFSETS]
    call    .mc_within
    lea     r13, [r12 + rdx]            ; tok_offsets
    xor     esi, esi
    mov     rdx, [r12 + TOKH_OFF_BYTES]
    call    .mc_within                  ; rcx = room for tok_bytes
    ; tok_offsets must not descend, and the last one (the length of
    ; tok_bytes) must fit: then every token's bytes lie inside the file
    lea     rax, [rel me_tokoffs]
    mov     edx, [r13]
    xor     esi, esi
.mc_offs:
    inc     rsi
    mov     r8d, [r13 + rsi*4]
    cmp     r8d, edx
    jb      .mc_ret
    mov     edx, r8d
    cmp     rsi, rbx
    jb      .mc_offs
    cmp     rdx, rcx
    ja      .mc_ret
    xor     eax, eax
.mc_ret:
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbx
    ret

; rsi = K, edx = one-hot mask bit, r15d = Q4 projection mask, cl = Q8 scale
; shift. Returns r8 = row_stride(K); Q1_0 is selected by the header flag.
.mc_rs:
%ifdef Q1_CPU
    test    dword [rdi + HDR_FLAGS], HDR_FLAG_Q1
    jnz     .mc_rs_q1
%endif
    test    r15d, edx
    jnz     .mc_rs_q4
    mov     r8, rsi
    shr     r8, cl
    add     r8, rsi
    ret
%ifdef Q1_CPU
.mc_rs_q1:
    mov     r8, rsi
    Q1_ROW_BYTES r8
    ret
%endif
.mc_rs_q4:
    mov     r8, rsi
    shr     r8, 1
    shr     rsi, 4
    add     r8, rsi
    ret

%ifdef QWEN35
; rsi = rows (or K when M == dim), edx = 2 * slot, r14 = descriptor. Returns
; rsi = matrix bytes: rsi * row_stride(dim) of the slot's weight type (r8 for
; Q8_0 or Q2_0; Q4_0: dim/2 + dim/16). Clobbers rcx, rdx.
.mc_mat:
    mov     ecx, edx
    mov     edx, [r14 + DESC_QTYPES]
    shr     edx, cl
    test    edx, 3
    jnz     .mc_mat4
    imul    rsi, r8
    ret
.mc_mat4:
    mov     rcx, r9
    shr     rcx, 4
    imul    rcx, rcx, 9
    imul    rsi, rcx
    ret
%endif

; rdx = offset, rsi = length, r15 = bound, rax = error message. Returns with
; rcx = bound - offset if offset <= bound and length <= bound - offset;
; otherwise drops its return address and leaves model_check through .mc_ret
; with rax unchanged. Tokenizer-relative offsets use .mc_within directly.
.mc_in:
%ifdef TERNARY_Q2
    test    dword [rdi + HDR_FLAGS2], HDR_FLAG2_TERNARY
    jz      .mc_within
    cmp     rdx, ASMBIN_V3_HEADER_BYTES
    jb      .mc_out
    test    dl, 63
    jnz     .mc_out
%endif
.mc_within:
    cmp     rdx, r15
    ja      .mc_out
    mov     rcx, r15
    sub     rcx, rdx
    cmp     rsi, rcx
    ja      .mc_out
    ret
.mc_out:
    add     rsp, 8
    jmp     .mc_ret
