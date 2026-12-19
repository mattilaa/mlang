#ifndef MLANG_STD_BYTES_INTERNAL_H
#define MLANG_STD_BYTES_INTERNAL_H

#include <stdint.h>

// Native I/O backends may borrow the storage until the buffer is resized.
// Reserve before writing, then publish only the bytes actually initialized.
int64_t __mlang_std_bytes_len(int64_t handle);
int32_t __mlang_std_bytes_reserve(int64_t handle, int64_t capacity);
unsigned char* __mlang_std_bytes_data(int64_t handle);
int32_t __mlang_std_bytes_set_len(int64_t handle, int64_t length);

#endif
