#include "utils.h"
#include <time.h>

uint64_t getticks_us()
{
    struct timespec tp;
    clock_gettime(CLOCK_MONOTONIC, &tp);
    // time_t has 32 bits on the TVs, so cast before multiplying.
    return (uint64_t)tp.tv_sec * 1000000 + tp.tv_nsec / 1000;
}
