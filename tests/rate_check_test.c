// cc -Iunicapture -o rate_check_test tests/rate_check_test.c unicapture/rate_check.c && ./rate_check_test
#include "rate_check.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static rate_check_t check;
static uint64_t now = 1000000;

// Restarts asked for in `seconds` of frames arriving at `rate`.
static int run(double seconds, double rate, double source, int wanted)
{
    int restarts = 0;
    for (int i = 0; i < seconds * rate; i++) {
        now += (uint64_t)(1000000 / rate);
        restarts += rate_check_frame(&check, now, source, wanted);
    }
    return restarts;
}

int main(void)
{
    // Rates that are as the driver makes them.
    const struct {
        double delivered, source;
        int wanted;
    } fine[] = { { 30, 60, 30 }, { 29.97, 29.97, 30 }, { 23.976, 23.976, 30 }, { 50, 50, 30 }, { 30, 120, 30 }, { 59.94, 59.94, 0 }, { 30, 30, 60 } };
    for (unsigned i = 0; i < sizeof(fine) / sizeof(*fine); i++) {
        memset(&check, 0, sizeof(check));
        assert(run(30, fine[i].delivered, fine[i].source, fine[i].wanted) == 0);
    }

    // 60 fps, then a 30 fps video at half rate: one restart, and it is right.
    memset(&check, 0, sizeof(check));
    assert(run(10, 30, 60, 30) == 0);
    assert(run(2.5, 15, 29.97, 30) == 1);
    assert(run(60, 29.97, 29.97, 30) == 0);
    // Then 60 fps, all of it delivered.
    assert(run(2.5, 60, 60, 30) == 1);
    assert(run(60, 30, 60, 30) == 0);
    // Later it happens again for the same rate.
    assert(run(2.5, 15, 60, 30) == 1);

    // Restarting does not help (a game with a variable rate): it gives up.
    memset(&check, 0, sizeof(check));
    assert(run(120, 18, 60, 30) == RATE_CHECK_ATTEMPTS);

    // No rate known, paused video, single frames now and then.
    memset(&check, 0, sizeof(check));
    assert(run(30, 10, 0, 30) == 0);
    assert(run(60, 2, 30, 30) == 0);

    puts("ok   rate check");
    return 0;
}
