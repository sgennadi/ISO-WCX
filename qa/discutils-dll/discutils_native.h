#pragma once
#include <stdint.h>
// ABI v2: Windows UTF-16 path (explicit code-unit count), caller-owned buffers.
// Read returns zero only if every requested byte was read. On failure discard buffer.
// IDs are opaque, never pointers. Close each successful open exactly once.
// Native AOT DLL MUST remain loaded until process exit (no FreeLibrary).
enum du_result { DU_OK=0, DU_INVALID=1, DU_IO=2, DU_UNSUPPORTED=3, DU_UNKNOWN_HANDLE=4, DU_RANGE=5, DU_NOT_FOUND=6, DU_BUFFER_SMALL=7, DU_BUSY=8 };
typedef uint32_t (__cdecl *du_abi_version_fn)(void);
typedef int32_t (__cdecl *du_open_read_fn)(const uint16_t*, uint32_t, uint64_t*);
typedef int32_t (__cdecl *du_geometry_fn)(uint64_t, uint64_t*, uint32_t*);
typedef int32_t (__cdecl *du_read_fn)(uint64_t, uint64_t, uint8_t*, uint32_t);
typedef int32_t (__cdecl *du_close_fn)(uint64_t);

// Filesystem selector: 1=NTFS, 2=FAT. Zero-based partition index.
// At most one selected guest filesystem per disk; closing disk releases it.
// Guest paths relative to guest root, backslash separators, no ADS. Empty path=root for list.
// List returns NUL-terminated basenames, directories=0 files / 1 directories.
typedef int32_t (__cdecl *du_partition_count_fn)(uint64_t,uint32_t*);
typedef int32_t (__cdecl *du_fs_mount_fn)(uint64_t,uint32_t,uint32_t);
typedef int32_t (__cdecl *du_fs_unmount_fn)(uint64_t);
typedef int32_t (__cdecl *du_fs_list_fn)(uint64_t,const uint16_t*,uint32_t,uint32_t,uint16_t*,uint32_t,uint32_t*);
typedef int32_t (__cdecl *du_fs_file_size_fn)(uint64_t,const uint16_t*,uint32_t,uint64_t*);
typedef int32_t (__cdecl *du_fs_file_read_fn)(uint64_t,const uint16_t*,uint32_t,uint64_t,uint8_t*,uint32_t);
