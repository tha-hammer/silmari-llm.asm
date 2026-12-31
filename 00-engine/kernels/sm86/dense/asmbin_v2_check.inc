; asmbin_v2_check.inc: accept or refuse a .asmbin v2 file for the GPU engines
; and the bare-metal GA10x loader, before any header field is used.
; Include constants.inc and model_check.inc first; model_check_msgs.inc and
; ASMBIN_V2_MSGS go in read-only data. No section directives: also built with
; -f bin.
;
; const char *asmbin_v2_check(const void *base, uint64 size)
; Returns 0, or an "error: ...\n" line. model_check bounds every section and
; tokenizer table; the rest are the limits gg_parse sets for GGUF, which the
; kernels and the host's fixed buffers rely on.
%define ASMBIN_V2_HEAD_DIM   128
%define ASMBIN_V2_MAX_LAYERS 128        ; GG_MAX_LAYERS
%define ASMBIN_V2_MAX_KV     128
%define ASMBIN_V2_MAX_VOCAB  262144     ; multi-arch/sampling.inc's arrays
asmbin_v2_check:
    lea     rax, [rel me_short]
    cmp     rsi, ASMBIN_HEADER_BYTES
    jb      .ret
    lea     rax, [rel ge_version]
    cmp     dword [rdi + HDR_MAGIC], ASMBIN_MAGIC
    jne     .ret
    cmp     dword [rdi + HDR_VERSION], ASMBIN_VERSION_V2
    jne     .ret
    call    model_check                 ; keeps rdi
    test    rax, rax
    jnz     .ret
    lea     rax, [rel ge_untied]
    test    dword [rdi + HDR_FLAGS], HDR_FLAG_TIED_EMB
    jz      .ret
    ; k_argmax_p1 and the lm_head work on four tokens at a time
    lea     rax, [rel ge_vocab]
    mov     ecx, [rdi + HDR_VOCAB_SIZE]
    cmp     ecx, ASMBIN_V2_MAX_VOCAB
    ja      .ret
    test    ecx, 3
    jnz     .ret
    lea     rax, [rel ge_shape]
    cmp     dword [rdi + HDR_HEAD_DIM], ASMBIN_V2_HEAD_DIM
    jne     .ret
    cmp     dword [rdi + HDR_N_LAYERS], ASMBIN_V2_MAX_LAYERS
    ja      .ret
    cmp     dword [rdi + HDR_N_KV_HEADS], ASMBIN_V2_MAX_KV
    ja      .ret
    mov     ecx, [rdi + HDR_DIM]
    or      ecx, [rdi + HDR_HIDDEN_DIM]
    test    ecx, 127
    jnz     .ret
    ; off_embed..end of file is what goes to VRAM: nothing may precede it
    lea     rax, [rel ge_order]
    mov     rcx, [rdi + HDR_OFF_EMBED]
    cmp     [rdi + HDR_OFF_LAYERS], rcx
    jb      .ret
    cmp     [rdi + HDR_OFF_FINAL_NORM], rcx
    jb      .ret
    or      rcx, [rdi + HDR_OFF_FINAL_NORM]
    test    ecx, 63
    jnz     .ret
    xor     eax, eax
.ret:
    ret

%macro ASMBIN_V2_MSGS 0
ge_version: db "error: not a GGUF file or a .asmbin v2 (FP16 scales) file", 10, 0
ge_untied:  db "error: this engine does not run .asmbin files with an untied lm_head; use the GGUF", 10, 0
ge_vocab:   db "error: vocab_size must be a multiple of 4, at most 262144", 10, 0
ge_shape:   db "error: head_dim must be 128, dim and hidden_dim multiples of 128, at most 128 layers and 128 KV heads", 10, 0
ge_order:   db "error: layers and final norm must follow the embedding, 64-byte aligned", 10, 0
%endmacro
