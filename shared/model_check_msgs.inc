; Messages of model_check (model_check.inc) and model_init.
%ifndef FAST_Q8
%define FAST_Q8 1
%endif
%ifndef AVX1
%define AVX1 0
%endif
%ifndef SSE2
%define SSE2 0
%endif
; model_check messages
me_trunc:  db "error: model file is shorter than its header says (truncated or incomplete copy)", 10, 0
me_short:  db "error: model file is shorter than the 128-byte .asmbin header", 10, 0
me_tiedhead: db "error: model header sets both tied embeddings and an lm_head offset", 10, 0
me_lmhead: db "error: lm_head offset (header off_lm_head) is not 64-byte aligned or points into the header", 10, 0
me_nohead: db "error: model header has neither tied embeddings nor an lm_head", 10, 0
me_qknorm: db "error: model header lacks the QK-norm flag: not a Qwen3 .asmbin", 10, 0
me_ht:     db "error: tokenizer merge table is not 2^19 slots", 10, 0
me_zero:   db "error: model header has a zero dimension", 10, 0
me_layers: db "error: model has more than 255 layers", 10, 0
me_mul32:  db "error: dim and hidden_dim must be multiples of 32", 10, 0
me_hd:     db "error: head_dim must be a multiple of 32", 10, 0
me_gqa:    db "error: n_heads must be a multiple of n_kv_heads", 10, 0
%ifdef QWEN35
me_maxk:   db "error: dim, hidden_dim and n_heads*head_dim must be at most 32768", 10, 0
%else
me_maxk:   db "error: dim, hidden_dim and n_heads*head_dim must be at most 16384", 10, 0
%endif
me_vocab:  db "error: vocab_size is too small for the Qwen3 special tokens", 10, 0
me_stride: db "error: layer_stride is smaller than one layer's tensors", 10, 0
me_range:  db "error: a tensor in the model header lies outside the file", 10, 0
me_tokhdr: db "error: tokenizer section header lies outside the file", 10, 0
me_tok:    db "error: a tokenizer table lies outside the file", 10, 0
me_tokoffs: db "error: tokenizer token offsets descend or run past the token bytes", 10, 0
%ifdef QWEN35
%ifdef TERNARY_Q2
me_q2_mode: db "error: ternary requires flags=6, flags2=11 and cannot set EXT_QUANT", 10, 0
me_q2_shape: db "error: ternary needs 1024-wide blocks, Hv*128 = q_dim and at most 64 layers", 10, 0
me_q2_signs: db "error: invalid ternary sign section (aligned int8 +/-1)", 10, 0
me_q2_mask: db "error: ternary layer descriptor type does not match the mask", 10, 0
%endif
me_short3: db "error: model file is shorter than the 256-byte .asmbin v3 header", 10, 0
me_flags:  db "error: model header has unknown bits in flags or flags2", 10, 0
me_rot:    db "error: rot_dim must be 0 or a multiple of 16 up to head_dim", 10, 0
me_tokid:  db "error: a chat token id or the argmax limit in the v3 header is outside the vocabulary", 10, 0
me_lin:    db "error: DeltaNet layers need Hv = r * Hk <= 64, Dk == Dv == 128 and conv kernel 4", 10, 0
me_ltab:   db "error: layer descriptor table lies outside the file", 10, 0
me_ltype:  db "error: unknown layer type in the descriptor table", 10, 0
me_lrange: db "error: a layer tensor in the descriptor table lies outside the file", 10, 0
me_qtype:  db "error: descriptor weight types need flags2 EXT_QUANT, Q8_0 or Q4_0 on slots 2..5, and K a multiple of 64", 10, 0
%else
me_q4flag: db "error: Q4 flags are not valid on a v1/v2 .asmbin", 10, 0
me_q4:     db "error: Q4 version, mask or block size is invalid", 10, 0
me_q4embed: db "error: Q4 embedding / LM head flag is only valid when embeddings are tied", 10, 0
%if FAST_Q8 == 0
me_q4_fast: db "error: v4 Q4 models require FAST_Q8=1", 10, 0
%elif SSE2
me_q4k_isa: db "error: Q4_K requires the AVX2 build; SSE2 supports Q4_0", 10, 0
%elif AVX1
me_q4k_isa: db "error: Q4_K requires the AVX2 build; AVX1 supports Q4_0", 10, 0
%endif
me_q1flags: db "error: invalid Q1_0 version, flags or Q4 mask (requires v4 with FP16 scales)", 10, 0
%ifdef Q1_CPU
me_q1k:     db "error: Q1_0 requires dim, hidden_dim and n_heads*head_dim to be multiples of 128", 10, 0
me_q1align: db "error: Q1_0 layer offset and stride must be 64-byte aligned", 10, 0
%else
me_q1build: db "error: Q1_0 requires the Linux AVX2 FAST_Q8=1 build", 10, 0
%endif
%endif
