/* Embed the freshly built speaker-service ELF in ytradio.elf.

   The service runs in SceShellUI (which owns the console's audio output); the payload
   sends its bytes to the ELF loader at start-up. .incbin keeps it as plain rodata, so
   the payload carries one file and needs nothing on the console's storage.

   Generated from the same Makefile that builds build/ps5/radio_svc.elf. */
    .section .rodata
    .global vr_svc_elf_start
    .global vr_svc_elf_end
    .type   vr_svc_elf_start, @object
    .type   vr_svc_elf_end, @object
    .align  16
vr_svc_elf_start:
    .incbin "build/ps5/radio_svc.elf"
vr_svc_elf_end:
    .previous
