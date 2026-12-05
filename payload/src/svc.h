// The speaker service: starts the injected ShellUI audio service from the ELF embedded
// in this payload. Returns 1 up, 0 sent but silent, -1 unreachable.
#pragma once

int svc_start(void);
// 1 if the service answered a PING within wait_ms.
int svc_alive(int wait_ms);
// Size of the embedded service ELF in bytes.
int svc_size(void);
