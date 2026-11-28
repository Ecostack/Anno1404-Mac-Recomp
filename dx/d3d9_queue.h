// Runs Direct3D calls that need no answer on a thread of their own, in order.
// See d3d9_queue.cpp. A queued call cannot report an error: the guest sees
// S_OK, so it is for games that do not probe with invalid arguments.
#pragma once
#include <stdint.h>

// [game] d3d9_deferred turns it on at startup and RECOMP_D3D9_DEFERRED=0 or 1
// overrides that; off, it costs one test per import.
void d3d9_queue_init();
void d3d9_queue_enable();
// Returns once every queued call has run. Any other Direct3D call does this
// first, so nothing outside this file sees a call out of order.
void d3d9_queue_drain();
// Calls that have gone through the queue so far.
uint64_t d3d9_queue_deferred();
