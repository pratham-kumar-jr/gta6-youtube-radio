; One-shot name capture for the Custom station, 179 B.
; Site 0x1F6B340 (names-table lookup) is pointed here. The first time the game
; looks up S_CAP_HASH we take the text object out of rax, stash it, and write
; our station name into its string. Any other hash goes to VI-Patch's names
; cave 2 so a VI-Patch Custom station still shows its own name.
;
; Layout mirrors GTA6-FM's proven cave (its helper sat at +0xA6 of 179 B); only
; the addresses move, so that a VI-Patch-free bss gap can be used.
BITS 64
%include "addrs.inc"
ORG G_CAP_CAVE
%define B(a) [rel $$ + ((a) - G_CAP_CAVE)]

entry:
    cmp     esi, S_CAP_HASH
    jz      .ours
    jmp     S_CAP_MISS                  ; not ours: VI-Patch's names cave 2

.ours:
    sub     rsp, 8
    call    .probe
    add     rsp, 8
    inc     dword B(G_CAP_RES + 8)      ; hits
    mov     B(G_CAP_RES), rax
    test    rax, rax
    jz      .ret                        ; nothing captured: no pushes to undo
    push    rcx
    push    rdx
    xor     ecx, ecx
.snapobj:                               ; copy 0x30 bytes of the text object
    mov     rdx, [rax + rcx]
    push    rax
    lea     rax, B(G_CAP_RES + 0x10)
    mov     [rax + rcx], rdx
    pop     rax
    add     ecx, 8
    cmp     ecx, 0x30
    jc      .snapobj
    mov     rdx, [rax]
    xor     ecx, ecx
.snapstr:                               ; copy 0x40 bytes at its string pointer
    push    rax
    mov     rax, [rdx + rcx]
    push    rdx
    lea     rdx, B(G_CAP_RES + 0x40)
    mov     [rdx + rcx], rax
    pop     rdx
    pop     rax
    add     ecx, 8
    cmp     ecx, 0x40
    jc      .snapstr
    lea     rcx, B(S_CAP_VT)
    cmp     [rax], rcx                  ; vtable check: really the text object?
    jnz     .done
    mov     rdx, [rax + 8]
    test    rdx, rdx
    jz      .done
    xor     ecx, ecx
.lenchk:
    cmp     byte [rdx + rcx], 0
    jz      .done
    inc     ecx
    cmp     ecx, 7                      ; room for "Custom\0"
    jc      .lenchk
    mov     dword [rdx], 0x74737543     ; "Cust"
    mov     word  [rdx + 4], 0x6d6f     ; "om"
    mov     byte  [rdx + 6], 0
    inc     dword B(G_CAP_RES + 0xC)    ; writes
.done:
    pop     rdx
    pop     rcx
.ret:
    ret

.probe:                                 ; call the original site body, framed as it expects
    push    rbp
    mov     rbp, rsp
    push    r15
    push    r14
    jmp     S_CAP_BACK
