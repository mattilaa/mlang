#include <stdint.h>
#include <stdlib.h>

float* __mlang_std_radio_alloc_f32(int64_t count)
{
    if(count <= 0 || (uint64_t)count > SIZE_MAX / sizeof(float))
        return NULL;
    return calloc((size_t)count, sizeof(float));
}

void __mlang_std_radio_release_f32(float* buffer)
{
    free(buffer);
}
