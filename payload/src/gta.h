#pragma once
#include <stddef.h>

// 1 if GTA6-FM is running on this console.
int gta_running(void);
// Where gta6fm.elf is on the console, or NULL.
const char *gta_elf_path(void);
// Starts GTA6-FM (if it isn't running) through the console's ELF loader. 0 on success; msg says what happened.
int gta_start(char *msg, size_t mlen);
