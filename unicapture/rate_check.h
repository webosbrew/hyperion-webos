#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Finds a video capture that runs at the wrong rate.
 *
 * vtcapture delivers every Nth frame of the video, and the driver works N out
 * only when capture starts: source rate / wanted rate, rounded down. Started on
 * a 60 fps video it keeps N = 2, so a 30 fps video played next arrives at 15
 * fps. Started on 30 and followed by 60, it arrives at 60. Starting capture
 * again puts it right.
 */
typedef struct {
    int source; // fps of the video the counts below belong to
    int attempts; // restarts for this source that did not help yet
    unsigned frames;
    uint64_t start, last; // us
} rate_check_t;

#define RATE_CHECK_WINDOW 2000000 // us
#define RATE_CHECK_ATTEMPTS 3 // then left alone until the source changes

// Call for every frame delivered. True: restart the capture now.
bool rate_check_frame(rate_check_t* this, uint64_t now, double source_fps, int wanted_fps);
