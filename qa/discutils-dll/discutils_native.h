#pragma once
#include <stdint.h>
// ABI v1: Windows UTF-16 path (explicit code-unit count), caller-owned buffers.
// Read returns zero only if every requested byte was read. On failure discard buffer.
// IDs are opaque, never pointers. Close each successful open exactly once.
// Native AOT DLL MUST remain loaded until process exit (no FreeLibrary).
enum du_result { DU_OK=0, DU_INVALID=1, DU_IO=2, DU_UNSUPPORTED=3, DU_UNKNOWN_HANDLE=4, DU_RANGE=5 };
typedef uint32_t (__cdecl *du_abi_version_fn)(void);
typedef int32_t (__cdecl *du_open_read_fn)(const uint16_t*, uint32_t, uint64_t*);
typedef int32_t (__cdecl *du_geometry_fn)(uint64_t, uint64_t*, uint32_t*);
typedef int32_t (__cdecl *du_read_fn)(uint64_t, uint64_t, uint8_t*, uint32_t);
typedef int32_t (__cdecl *du_close_fn)(uint64_t);
