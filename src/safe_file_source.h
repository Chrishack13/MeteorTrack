#pragma once

#include "common/dsp_source_sink/dsp_sample_source.h"
#include "common/dsp/io/baseband_type.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace meteortrack
{
    // Crash-proof, sample-aligned baseband/WAV playback source replacing SatDump v1.2.2's
    // BasebandReader FileSource for live playback.
    //
    // Fixes all SatDump FileSource WAV playback crashes:
    //  1) Parses RIFF WAV / RF64 subchunks accurately (finds exact "data" chunk offset, e.g. byte 44,
    //     or after LIST/auxi/fact chunks) instead of seeking to byte 0 on loop/seek.
    //  2) Sample-aligned thread-safe seeking (Progress slider & Restart 0%) strictly lands on
    //     data_offset + sample_index * sample_bytes and clears ifstream EOF/fail bits first.
    //  3) Chunks reads to <= 4096 complex samples and checks exact gcount() so PSKDemodModule's
    //     sym_buffer never overflows and partial EOF reads never emit garbage floats.
    //  4) Sanitizes any non-finite float samples before pushing downstream.
    //  5) Clean EOF handling (Loop OFF by default): stops at 100% cleanly without crashing and
    //     signals isEofReached() so MeteorReceiver automatically stops the live pipeline and runs
    //     SatDump's CADU -> MSU-MR PNG image & RGB composite generator.
    class SafeFileSource : public dsp::DSPSampleSource
    {
    public:
        explicit SafeFileSource(dsp::SourceDescriptor source);
        ~SafeFileSource();

        // DSPSampleSource overrides
        void open() override;
        void start() override;
        void stop() override;
        void close() override;
        void drawControlUI() override;

        void set_samplerate(uint64_t samplerate) override;
        uint64_t get_samplerate() override;
        void set_settings(nlohmann::json settings) override;
        nlohmann::json get_settings() override;

        // Programmatic control (also used by automated tests & MeteorReceiver)
        bool loadFile(const std::string &path);
        void requestSeekPercent(float pct);
        void requestRestart();
        void setFastPlayback(bool fast) { fast_playback_.store(fast); }
        bool isFastPlayback() const { return fast_playback_.load(); }
        void setLoopPlayback(bool loop) { loop_playback_.store(loop); }
        bool isLoopPlayback() const { return loop_playback_.load(); }
        void setIqSwap(bool swap) { iq_swap_.store(swap); }
        void setBasebandType(dsp::BasebandType t);

        bool isEofReached() const { return eof_reached_.load(); }
        float getProgressPercent() const { return progress_pct_.load(); }
        uint64_t getDataOffsetBytes() const { return data_offset_; }
        uint64_t getTotalSamples() const { return total_samples_; }
        uint64_t getCurrentSample() const { return current_sample_.load(); }
        std::string getFilePath() const;

    private:
        void parseHeaderAndLayoutLocked(const std::string &path);
        void recomputeSampleCountsLocked();
        static uint64_t bytesPerSample(dsp::BasebandTypeEnum fmt);
        void applyPendingSeekLocked();
        int readAlignedChunkLocked(complex_t *dst, int max_samples);
        void runThread();

        static inline float sanitizeFloat(float v)
        {
            if (!std::isfinite(v) || v > 10.0f || v < -10.0f)
                return 0.0f;
            return v;
        }

        mutable std::mutex file_mtx_;
        std::string file_path_;
        std::ifstream input_file_;

        dsp::BasebandType baseband_type_ = dsp::CF_32;
        uint64_t samplerate_ = 1024000;
        uint64_t file_size_ = 0;
        uint64_t data_offset_ = 0;
        uint64_t data_bytes_ = 0;
        uint64_t total_samples_ = 0;
        uint64_t wav_data_limit_ = 0; // 0 = until EOF

        std::atomic<uint64_t> current_sample_{0};
        std::atomic<int64_t> pending_seek_sample_{-1};
        std::atomic<float> progress_pct_{0.0f};
        std::atomic<bool> eof_reached_{false};

        std::atomic<bool> fast_playback_{false};
        std::atomic<bool> loop_playback_{false};
        std::atomic<bool> iq_swap_{false};

        std::atomic<bool> is_open_{false};
        std::atomic<bool> is_started_{false};
        std::atomic<bool> should_run_{false};
        std::thread work_thread_;

        std::chrono::steady_clock::time_point pace_anchor_;
        uint64_t pace_samples_sent_ = 0;
        std::atomic<bool> reset_pacing_{true};

        std::vector<uint8_t> raw_buf_;
        std::string header_info_text_;
    };
}
