; Silent Custom station: skip the per-station update for our clone while G_ON.
; Site 0x669FC2A: mov rdi,r15 ; call 0x6D8E80 (8 B) -> back to 0x669FC32.
; rax/rdi are dead after the call anyway (the next instruction reloads rax).
BITS 64
%include "addrs.inc"
ORG G_SKIP_CAVE
%define B(a) [rel $$ + ((a) - G_SKIP_CAVE)]

entry:
    mov     rdi, r15
    cmp     dword B(G_ON), 0
    je      .call
    mov     rax, B(G_CLONEP)            ; the station to keep silent (page chosen at run time)
    test    rax, rax
    jz      .call
    cmp     rdi, rax
    jne     .call
    inc     dword B(G_HITS)
    jmp     S_SKIP_BACK
.call:
    call    S_SKIP_UPD
    jmp     S_SKIP_BACK
