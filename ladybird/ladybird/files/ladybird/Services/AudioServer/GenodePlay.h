/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// The audio output of the browser on Genode: two Play sessions, "left" and "right", fed on a thread of their own every
// period (UI/Genode/PlayOutput.cpp). Neither Genode's nor Ladybird's types cross it.

namespace GenodePlay {

struct Output;

// Fills up to 'count' interleaved stereo frames, called on the output's thread, which plays them after the frames it
// holds now ('latency_frames'). Returns the frames it filled.
using Fill = unsigned (*)(void* context, float* frames, unsigned count, unsigned latency_frames);

// Nothing if the component's config has no '<audio/>' node, which routes Play sessions
Output* create_output(unsigned sample_rate_hz, unsigned period_frames, Fill, void* context);
void start(Output&);
void stop(Output&);
void destroy(Output*);

}
