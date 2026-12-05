/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The playback of the AudioServer on Genode: stereo at 48 kHz into the Play sessions of the component (GenodePlay.h).

#include <AK/Atomic.h>
#include <AudioServer/GenodePlay.h>
#include <AudioServer/PlatformAudio.h>
#include <LibAudio/PlaybackStream.h>

namespace Audio {

class PlaybackStreamGenode final : public PlaybackStream {
public:
    static constexpr u32 sample_rate = 48000;
    static constexpr u32 period_frames = sample_rate / 100; // 10 ms

    static ErrorOr<NonnullRefPtr<PlaybackStreamGenode>> create(OutputState state, AudioDataRequestCallback callback)
    {
        auto stream = TRY(adopt_nonnull_ref_or_enomem(new (nothrow) PlaybackStreamGenode(move(callback))));
        stream->m_output = GenodePlay::create_output(sample_rate, period_frames, fill, stream.ptr());
        if (!stream->m_output)
            return Error::from_string_literal("No audio output configured (<audio/>)");
        if (state == OutputState::Playing)
            GenodePlay::start(*stream->m_output);
        return stream;
    }

    virtual ~PlaybackStreamGenode() override { GenodePlay::destroy(m_output); }

    virtual SampleSpecification sample_specification() const override { return SampleSpecification(sample_rate, ChannelMap::stereo()); }

    virtual NonnullRefPtr<Core::ThreadedPromise<void>> resume() override
    {
        GenodePlay::start(*m_output);
        return resolved();
    }

    // The output keeps no more than a period of its own, which is played out before it stops.
    virtual NonnullRefPtr<Core::ThreadedPromise<void>> drain_buffer_and_suspend() override
    {
        GenodePlay::stop(*m_output);
        return resolved();
    }

    virtual NonnullRefPtr<Core::ThreadedPromise<void>> discard_buffer_and_suspend() override
    {
        GenodePlay::stop(*m_output);
        return resolved();
    }

    // The output asks for data every period.
    virtual void notify_data_available() override { }

    virtual NonnullRefPtr<Core::ThreadedPromise<void>> set_volume(double volume) override
    {
        m_volume.store(static_cast<float>(volume));
        return resolved();
    }

private:
    explicit PlaybackStreamGenode(AudioDataRequestCallback callback)
        : m_callback(move(callback))
    {
    }

    static NonnullRefPtr<Core::ThreadedPromise<void>> resolved()
    {
        auto promise = Core::ThreadedPromise<void>::create();
        promise->resolve();
        return promise;
    }

    // On the output's thread
    static unsigned fill(void* context, float* frames, unsigned count, unsigned latency_frames)
    {
        auto& stream = *static_cast<PlaybackStreamGenode*>(context);
        auto starts_playing_at = MonotonicTime::now() + AK::Duration::from_time_units(latency_frames, 1, sample_rate);
        auto filled = stream.m_callback(Span<float> { frames, count * 2 }, starts_playing_at);
        float const volume = stream.m_volume.load();
        if (volume != 1.0f) {
            for (size_t i = 0; i < filled.size(); i++)
                frames[i] *= volume;
        }
        return static_cast<unsigned>(filled.size() / 2);
    }

    AudioDataRequestCallback m_callback;
    GenodePlay::Output* m_output { nullptr };
    Atomic<float> m_volume { 1.0f };
};

NonnullRefPtr<PlaybackStream::CreatePromise> create_platform_playback_stream(OutputState state, u32, PlaybackStream::AudioDataRequestCallback callback)
{
    auto promise = PlaybackStream::CreatePromise::construct();
    auto stream = PlaybackStreamGenode::create(state, move(callback));
    if (stream.is_error())
        promise->reject(stream.release_error());
    else
        promise->resolve(stream.release_value());
    return promise;
}

}
