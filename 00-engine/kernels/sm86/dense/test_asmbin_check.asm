; CPU-only shared object around the engines' .asmbin v2 check
; (asmbin_v2_check.inc over shared/model_check.inc), for test_asmbin_loader.py.
bits 64
default rel
%include "constants.inc"
global asmbin_v2_check:function
section .text
%include "model_check.inc"
%include "asmbin_v2_check.inc"
section .rodata
%include "model_check_msgs.inc"
ASMBIN_V2_MSGS
