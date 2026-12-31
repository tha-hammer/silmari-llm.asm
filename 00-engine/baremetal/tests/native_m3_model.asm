; The real m3_init (drivers/nvidia_ga10x/ga10x_m3.inc) on a MODEL.DAT in host
; memory, for test_m3_model.py. The GPU calls (m2_*) report success; parsing,
; tokenizer pointers, the weight copy, RoPE and the QMD graph are the real code.
bits 64
default rel
%macro say 1
    lea rdi,[rel %1]
    call puts
%endmacro
%include "build/m2_defs.inc"            ; ga10x_m2.inc's %define lines
%include "net/tcp_layout.inc"

global m3_model_test:function
global m3_encode_test:function
section .text
; int m3_model_test(const void *model, uint64 bytes, const char **last_line)
m3_model_test:
    push rbx
    mov rbx,rdx
    mov [payloads+0],rdi
    mov [payloads+8],rsi
    mov qword [last_line],0
    call m3_init
    mov rcx,[last_line]
    mov [rbx],rcx
    pop rbx
    ret
; int m3_encode_test(const char *text, uint64 bytes, uint32 *tokens, uint64 max)
; the prompt encoder, on the model m3_model_test accepted last
m3_encode_test:
    jmp m3_tok_encode_bpe
%include "drivers/nvidia_ga10x/ga10x_m3.inc"
puts:
    mov [last_line],rdi
    ret
m2_zero:                                ; rdi, rcx = bytes
m2_fill_qmd_base:
    ret
m2_map_pages_4k:
m2_map_pages_2m:
m2_dma_copy:
m2_tlb_invalidate:
m2_wait_u64:
m2_submit_comp:
    mov eax,1
    ret
; the chat loop, not reached from m3_init
emit:
emit_serial_only:
nl:
print_dec:
ui_enter_chat:
read_line_dual:
reboot:
poweroff:
    ud2

section .data
%include "build/m3_data.inc"            ; data.inc's m3_f_one..m3_d_e10
align 256
sass_kernels_start:
k_embed_dequant:
k_rmsnorm:
k_rmsnorm_matvec_q8_0:
k_rmsnorm_matvec_swiglu_q8_0:
k_matvec_q8_0:
k_matvec_q8_0_4w:
k_fused_qk_rope_gqa:
k_argmax_p1:
k_argmax_p2:
    times 256 db 0
M3_SASS_CODE_SIZE equ $ - sass_kernels_start
k_m3_start:
k_m3_dma_w:
k_m3_rope:
k_m3_bake:
k_m3_ready:
k_m3_gpu_err:
k_m3_smoke_prompt:
k_ui_banner1:
k_ui_banner2:
k_ui_you:
k_ui_qwen:
k_ui_stat0:
k_ui_stat1:
k_ui_stat2:
k_ui_stat3:
k_ui_think_on:
k_ui_think_off:
k_ui_help:
k_cmd_clear:
k_cmd_think:
k_cmd_help:
k_cmd_shell:
k_cmd_reboot:
k_cmd_shutdown:
    db 0
k_m3_nomodel: db "no model",0

section .bss
last_line: resq 1
%imacro reserve_align 1
    resb (-($-$$)) & (%1-1)
%endmacro
%include "state.inc"
