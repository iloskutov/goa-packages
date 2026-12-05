/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The audio output of the browser (Services/AudioServer/GenodePlay.h): the Play sessions "left" and "right", which a
// thread of its own feeds every period, waiting for its timer with a signal receiver of its own.
//
// The frames go through a queue, which starts to play once it holds two periods: the browser has less than a period
// ready in the first periods of a playback, which would leave gaps.

#include <base/attached_rom_dataspace.h>
#include <base/env.h>
#include <base/log.h>
#include <play_session/connection.h>
#include <timer_session/connection.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <AudioServer/GenodePlay.h>

Genode::Env& ladybird_genode_env();

using namespace Genode;

struct GenodePlay::Output {
    Env& env;
    unsigned const rate_hz, period_frames;
    Fill const fill;
    void* const context;

    Play::Connection left { env, "left" }, right { env, "right" };
    Timer::Connection timer { env };
    Signal_receiver receiver {};
    Signal_context timer_context {};
    Play::Time_window time_window {};

    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    bool playing { false }, exit { false };
    pthread_t thread {};

    static constexpr unsigned QUEUE_PERIODS = 4, START_PERIODS = 2;
    float* frames;         // a period, as it is played
    float* queue;          // the frames to play, from its start
    unsigned queued { 0 }; // frames in the queue
    bool started { false };

    Output(Env& env, unsigned rate_hz, unsigned period_frames, Fill fill, void* context)
        : env(env)
        , rate_hz(rate_hz)
        , period_frames(period_frames)
        , fill(fill)
        , context(context)
        , frames(static_cast<float*>(calloc(period_frames * 2, sizeof(float))))
        , queue(static_cast<float*>(calloc(period_frames * QUEUE_PERIODS * 2, sizeof(float))))
    {
        timer.sigh(receiver.manage(timer_context));
        timer.trigger_periodic(period_us());
        pthread_create(&thread, nullptr, entry, this);
    }

    ~Output()
    {
        pthread_mutex_lock(&mutex);
        exit = true;
        pthread_mutex_unlock(&mutex);
        pthread_join(thread, nullptr);
        left.stop();
        right.stop();
        receiver.dissolve(timer_context);
        free(frames);
        free(queue);
    }

    Output(Output const&) = delete;
    Output& operator=(Output const&) = delete;

    uint64_t period_us() const { return uint64_t(period_frames) * 1000000 / rate_hz; }

    static void* entry(void* argument)
    {
        static_cast<Output*>(argument)->run();
        return nullptr;
    }

    void run()
    {
        for (;;) {
            receiver.wait_for_signal();

            pthread_mutex_lock(&mutex);
            bool const done = exit, now_playing = playing;
            pthread_mutex_unlock(&mutex);
            if (done)
                return;

            // A suspended output plays silence: the mixer learns the rate and period of a client from its periods,
            // and a client that stopped and started anew would sound off until the mixer had learned them again.
            ::memset(frames, 0, period_frames * 2 * sizeof(float));
            if (now_playing)
                take_period();
            else
                queued = 0, started = false;

            time_window = left.schedule_and_enqueue(time_window, { unsigned(period_us()) }, [&](auto& submit) {
                for (unsigned i = 0; i < period_frames; i++)
                    submit(frames[i * 2]);
            });
            right.enqueue(time_window, [&](auto& submit) {
                for (unsigned i = 0; i < period_frames; i++)
                    submit(frames[i * 2 + 1]);
            });
        }
    }

    // The next period to play from the queue, which the browser fills up first
    void take_period()
    {
        unsigned const room = period_frames * QUEUE_PERIODS - queued;
        unsigned const wanted = room < period_frames ? room : period_frames;
        queued += fill(context, queue + queued * 2, wanted, queued + period_frames);

        if (!started && queued >= period_frames * START_PERIODS)
            started = true;
        if (!started)
            return;

        // the browser ran short: what is left plays, and the queue fills up anew
        unsigned const n = queued < period_frames ? queued : period_frames;
        ::memcpy(frames, queue, n * 2 * sizeof(float));
        ::memmove(queue, queue + n * 2, (queued - n) * 2 * sizeof(float));
        queued -= n;
        if (!queued)
            started = false;
    }

    void set_playing(bool value)
    {
        pthread_mutex_lock(&mutex);
        playing = value;
        pthread_mutex_unlock(&mutex);
    }
};

GenodePlay::Output* GenodePlay::create_output(unsigned sample_rate_hz, unsigned period_frames, Fill fill, void* context)
{
    Env& env = ladybird_genode_env();
    bool configured = false;
    {
        Attached_rom_dataspace const config { env, "config" };
        configured = config.node().has_sub_node("audio");
    }
    if (!configured)
        return nullptr;
    return new Output(env, sample_rate_hz, period_frames, fill, context);
}

void GenodePlay::start(Output& output) { output.set_playing(true); }
void GenodePlay::stop(Output& output) { output.set_playing(false); }
void GenodePlay::destroy(Output* output) { delete output; }
