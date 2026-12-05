; Radio-off request writer, on the game's main thread.
; Site 0x840F896: mov rdi,[rip+0xE064D50] (7 B) -> back to 0x840F89D.
; We put the vehicle's radio emitter in G_REQP and the request in G_REQV; this
; writes [emitter + 0x200] = value once (1 = on, 2 = off) and clears G_REQP.
; The game's own radio update turns it into emitter +0x3D7. No calls, no heap.
BITS 64
%include "addrs.inc"
ORG G_OFF_CAVE
%define B(a) [rel $$ + ((a) - G_OFF_CAVE)]

entry:
    push    rax
    push    rcx
    inc     dword B(G_CNT)
    mov     rax, B(G_REQP)
    test    rax, rax
    jz      .go
    mov     ecx, B(G_REQV)
    mov     [rax + 0x200], ecx
    mov     qword B(G_REQP), 0
    inc     dword B(G_DONE)
.go:
    pop     rcx
    pop     rax
    mov     rdi, B(S_OFF_RDIP)
    jmp     S_OFF_BACK
