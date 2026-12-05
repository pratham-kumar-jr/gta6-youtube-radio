; ---------------------------------------------------------------------------
; ytradio fused build: GTA VI address map (PPSA38500 01.002.001 / 01.002.002)
;
; Every address below is inside a range that VI-Patch's src/caves.map reports as
; FREE (python3 check_caves.py --report), so the fused payload and a separately
; installed VI-Patch payload do not overwrite each other.
;
;   text free 0x8F6B3B1..0x8F6B700  847 B   <- our three code caves (287 B)
;   bss  free 0xE7C56D0..0xE7C6000 2352 B   <- our state + capture + name buffer
;
; The cloned station object does NOT go in a VI-Patch-free bss gap: 0x670 for
; the station plus 0x400 for its asset copy needs 2672 contiguous bytes, and the
; largest free gap is 2352 B. Instead it moves between two pages, chosen at run
; time:
;   0xE7C6000  the usual place (what GTA6-FM and VI-Patch both use)
;   0xE7C3000  used when VI-Patch's own "Custom radio" holds 0xE7C6000; that
;              page is below VI-Patch's bss range (0xE7C54E8..), so it is free
; The caves never hardcode the clone: they read G_CLONEP, because cave text
; cannot be rewritten without re-patching the hook sites.
; ---------------------------------------------------------------------------

%define G_OFF_CAVE   0x8F6B3C0   ; radio-off request writer   63 B
%define G_SKIP_CAVE  0x8F6B400   ; silent-update skip         45 B
%define G_CAP_CAVE   0x8F6B500   ; one-shot name capture     179 B

%define G_STATE      0xE7C5700   ; request/state words       0x40
%define G_REQP       (G_STATE + 0x00)   ; u64 emitter (0 = nothing to do)
%define G_REQV       (G_STATE + 0x08)   ; u32 value for emitter +0x200
%define G_DONE       (G_STATE + 0x0C)   ; u32 requests written
%define G_CNT        (G_STATE + 0x10)   ; u32 frames (alive check)
%define G_CLONEP     (G_STATE + 0x18)   ; u64 the station we must keep silent
%define G_ON         (G_STATE + 0x20)   ; u32 1 = skip that station's update
%define G_HITS       (G_STATE + 0x24)   ; u32 skipped updates
%define G_CAP_RES    0xE7C5780   ; capture result (ptr, hits) 0x80
%define G_NAME_BUF   0xE7C5900   ; persistent "now playing" text, 128 B

%define G_CLONE      0xE7C6000   ; station object, default page (see above)
%define G_CLONE_ALT  0xE7C3000   ; station object when VI-Patch holds G_CLONE

; game code sites (unchanged from GTA6-FM / VI-Patch)
%define S_OFF_SITE   0x840F896   ; mov rdi,[rip+..]  (pad manager update)
%define S_OFF_BACK   0x840F89D
%define S_OFF_RDIP   0xE064D50
%define S_SKIP_SITE  0x669FC2A   ; mov rdi,r15 ; call 0x6D8E80 (station loop)
%define S_SKIP_BACK  0x669FC32
%define S_SKIP_UPD   0x6D8E80
%define S_CAP_SITE   0x1F6B340
%define S_CAP_BACK   0x1F6B348
%define S_CAP_MISS   0x8F6B880   ; VI-Patch's names cave 2 (chained mode)
%define S_CAP_VT     0xA3B7D20   ; text object vtable address
%define S_CAP_HASH   0xFD094486  ; station whose name we capture
