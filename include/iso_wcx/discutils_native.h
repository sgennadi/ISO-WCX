#pragma once
#include <stdint.h>
// ABI v7: Windows UTF-16 path (explicit code-unit count), caller-owned buffers.
// Read returns zero only if every requested byte was read. On failure discard buffer.
// IDs are opaque, never pointers. Close each successful open exactly once.
// Native AOT DLL MUST remain loaded until process exit (no FreeLibrary).
enum du_result { DU_OK=0, DU_INVALID=1, DU_IO=2, DU_UNSUPPORTED=3, DU_UNKNOWN_HANDLE=4, DU_RANGE=5, DU_NOT_FOUND=6, DU_BUFFER_SMALL=7, DU_BUSY=8, DU_CANCELLED=9 };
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
// Exact byte range of the selected partition; outputs zeroed on failure.
// This reports the DiscUtils enumeration order, not the WCX panel order.
typedef int32_t (__cdecl *du_partition_geometry_fn)(uint64_t,uint32_t,uint64_t*,uint64_t*);
typedef int32_t (__cdecl *du_fs_mount_fn)(uint64_t,uint32_t,uint32_t);
typedef int32_t (__cdecl *du_fs_unmount_fn)(uint64_t);
typedef int32_t (__cdecl *du_fs_list_fn)(uint64_t,const uint16_t*,uint32_t,uint32_t,uint16_t*,uint32_t,uint32_t*);
typedef int32_t (__cdecl *du_fs_file_size_fn)(uint64_t,const uint16_t*,uint32_t,uint64_t*);
typedef int32_t (__cdecl *du_fs_file_read_fn)(uint64_t,const uint16_t*,uint32_t,uint64_t,uint8_t*,uint32_t);

// Experimental out-of-place VHDX edit. Output MUST not exist.
// 1=add/replace file, 2=mkdir, 3=delete file, 4=delete empty directory.
// Payload limit 16 MiB per operation; no ADS, recursive delete, external parents or in-place commit.
typedef int32_t (__cdecl *du_edit_copy_fn)(const uint16_t*,uint32_t,const uint16_t*,uint32_t,
    uint32_t,uint32_t,uint32_t,const uint16_t*,uint32_t,const uint8_t*,uint32_t);

// Streaming add/replace from a locked host file, no per-file ABI length cap.
// Callback synchronous, optional. Return nonzero to abort before publication.
// phase 1=image copy, 2=file write, 3=verify; byte counts are uint64_t.
typedef int32_t (__cdecl *du_progress_fn)(uint32_t,uint64_t,uint64_t,intptr_t);
typedef int32_t (__cdecl *du_edit_copy_file_fn)(const uint16_t*,uint32_t,const uint16_t*,uint32_t,
    uint32_t,uint32_t,const uint16_t*,uint32_t,const uint16_t*,uint32_t,du_progress_fn,intptr_t);

// Ordered batch, unique case-insensitive guest paths, up to 1024 operations.
// PayloadPath is mandatory for add/replace and null for other operations.
// Callback: phase, zero-based op index (UINT32_MAX for clone), operation count,
// byte progress for that operation, user context. Nonzero cancels.
// failed_index is UINT32_MAX on success or a transaction-wide failure.
typedef struct du_batch_operation {
    uint32_t operation, path_chars, payload_chars, reserved;
    const uint16_t* path;
    const uint16_t* payload_path;
} du_batch_operation;
typedef int32_t (__cdecl *du_batch_progress_fn)(uint32_t,uint32_t,uint32_t,uint64_t,uint64_t,intptr_t);
typedef int32_t (__cdecl *du_edit_batch_fn)(const uint16_t*,uint32_t,const uint16_t*,uint32_t,
    uint32_t,uint32_t,const du_batch_operation*,uint32_t,du_batch_progress_fn,intptr_t,uint32_t*);

// Checked batch: caller's complete independently parsed partition table.
// selected is an index into ranges, not the DiscUtils partition order.
// No clone is created until geometry matches on the locked source; it is
// rechecked before filesystem mutation and after final reopen.
typedef struct du_partition_range {
    uint64_t offset;
    uint64_t length;
} du_partition_range;
typedef int32_t (__cdecl *du_edit_batch_checked_fn)(
    const uint16_t*,uint32_t,const uint16_t*,uint32_t,
    uint64_t,uint32_t,const du_partition_range*,uint32_t,uint32_t,uint32_t,
    const du_batch_operation*,uint32_t,du_batch_progress_fn,intptr_t,uint32_t*);
