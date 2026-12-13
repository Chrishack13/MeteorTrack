#pragma once

#include "app_config.h"
#include "gpredict_tracker.h"
#include "meteor_receiver.h"
#include "common/dsp/complex.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace meteortrack
{
    struct CommStageSnapshot
    {
        bool active = false;
        std::string modulation = "OQPSK 72k";

        // Stage 1 & 2: RF / Doppler
        double nominal_freq_hz = 137900000.0;
        double doppler_hz = 0.0;
        double nco_shift_hz = 0.0;
        double residual_freq_hz = 0.0;
        bool doppler_locked = true;

        // Stage 3: Demodulation (Eye + Constellation + SNR)
        float snr_db = 0.0f;
        float peak_snr_db = 0.0f;
        float evm_pct = 0.0f;
        std::vector<float> wave_i;
        std::vector<float> wave_q;

        static constexpr int EYE_TRACES = 28;
        static constexpr int EYE_SAMPLES = 32;
        std::array<std::array<float, EYE_SAMPLES>, EYE_TRACES> eye_i{};
        std::array<std::array<float, EYE_SAMPLES>, EYE_TRACES> eye_q{};
        int eye_trace_count = 0;
        std::vector<complex_t> constellation;
        bool constellation_from_demod = false;

        // Stage 4: Soft Bits -> Hard Decisions -> Viterbi K=7 r=1/2 -> Deframer
        std::vector<int8_t> soft_bits;
        std::vector<uint8_t> raw_bits;
        bool has_viterbi = false;
        bool viterbi_locked = false;
        float viterbi_ber = 0.5f;
        bool has_deframer = false;
        bool deframer_locked = false;

        // Stage 5: Reed-Solomon RS(255,223) I=4
        bool has_rs = false;
        int rs_errors[4] = {-1, -1, -1, -1};
        uint64_t total_cadus = 0;

        // History sparklines (last 80 ticks)
        std::vector<float> snr_history;
        std::vector<float> ber_history;
    };

    class CommPipelineVisualizer
    {
    public:
        CommPipelineVisualizer();

        // Feed real live IQ samples from MeteorReceiver (thread-safe)
        void pushLiveIQ(const complex_t *samples, int count, double samplerate, double nco_shift_hz);

        // Update snapshot from real live IQ + real SatDump pipeline telemetry
        void update(const AppConfig &cfg,
                    const SatState &sat_state,
                    const PipelineTelemetry &real_tel,
                    double applied_nco_shift_hz,
                    bool sdr_running,
                    bool pipeline_running,
                    bool offline_running);

        void drawCompactView(float width, float height);
        void drawExpandedPresentationView(float width, float height);

        bool expanded_view = false;
        const CommStageSnapshot &getSnapshot() const { return snap_; }

    private:
        void analyzeRealSignal(const AppConfig &cfg,
                               const SatState &sat_state,
                               const PipelineTelemetry &real_tel,
                               double applied_nco_shift_hz);

        void drawIQWaveformPlot(float width, float height);
        void drawEyeDiagramPlot(float width, float height);
        void drawConstellationPlot(float width, float height);
        void drawBitsAndViterbiPanel(float width, float height);
        void drawReedSolomonAndCaduPanel(float width, float height);

        std::mutex iq_mtx_;
        std::vector<complex_t> live_iq_buf_;
        double live_iq_sr_ = 1024000.0;
        double live_iq_nco_hz_ = 0.0;
        bool has_fresh_iq_ = false;

        double last_tick_time_ = 0.0;
        CommStageSnapshot snap_;
    };
}
