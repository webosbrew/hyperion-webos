#include "rate_check.h"

bool rate_check_frame(rate_check_t* this, uint64_t now, double source_fps, int wanted_fps)
{
    const int source = (int)(source_fps + 0.5);
    const int wanted = wanted_fps > 0 ? wanted_fps : 60;

    if (source != this->source) {
        this->source = source;
        this->attempts = 0;
        this->frames = 0;
    }
    if (source <= 0) {
        return false;
    }
    // Paused, or capture was off: that says nothing about the rate.
    if (this->frames == 0 || now - this->last > 300000) {
        this->start = now;
        this->frames = 0;
    }
    this->last = now;
    this->frames++;
    if (now - this->start < RATE_CHECK_WINDOW) {
        return false;
    }

    const double rate = (this->frames - 1) * 1000000.0 / (now - this->start);
    const int divider = source / wanted > 1 ? source / wanted : 1;
    const double expected = (double)source / divider;
    this->frames = 0;

    if (rate > expected * 0.75 && rate < expected * 1.35) {
        this->attempts = 0;
        return false;
    }
    if (this->attempts >= RATE_CHECK_ATTEMPTS) {
        return false;
    }
    this->attempts++;
    return true;
}
