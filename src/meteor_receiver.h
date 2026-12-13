#pragma once

#include "app_config.h"
#include "gpredict_tracker.h"
#include "safe_file_source.h"
#include "spectrum_waterfall.h"

#include "core/pipeline.h"
#include "core/live_pipeline.h"
#include "common/dsp_source_sink/dsp_sample_source.h"
#include "common/dsp/block.h"
#include "common/dsp/path/splitter.h"
#include "common/dsp/fft/fft_pan.h"
#include "common/dsp/utils/freq_shift.h"
#include "common/widgets/image_view.h"
#include "libs/ctpl/ctpl_stl.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace meteortrack
{
    struct PipelineTelemetry
    {
        bool running = false;
        bool finalizing = false;
        bool offline_running = false;
        std::string active_pipeline_name;
        std::string status_text = "Idle";

        // Demodulator stage
        bool has_snr = false;
        float snr_db = 0.0f;
        float peak_snr_db = 0.0f;
        float demod_freq_hz = 0.0f;

        // Viterbi / FEC / Deframer stage
        bool has_viterbi = false;
        std::string viterbi_state = "NOSYNC";
        float viterbi_ber = 0.5f;

        bool has_deframer = false;
        std::string deframer_state = "NOSYNC";

        bool has_rs = false;
        int rs_errors[4] = {-1, -1, -1, -1};
        int rs_count = 0;

        uint64_t total_cadus = 0;
        std::string raw_stats_summary;

        // Real carrier-locked, OQPSK-aligned, clock-recovered symbols from SatDump PSKDemodModule
        bool has_demod_constellation = false;
        std::vector<complex_t> demod_constellation;
        std::vector<int8_t> demod_soft_bits;

        // Real-time Processing & Image Generation Progress (Offline Baseband & CADU -> PNG)
        bool processing_active = false;
        float processing_progress = 0.0f; // 0.0 .. 1.0
        int processing_stage = 0;
        int processing_total_stages = 2;
        std::string processing_stage_label;
        std::string processing_detail;
        double processing_elapsed_sec = 0.0;
        int generated_png_count = 0;
        int expected_png_count = 19;
    };

    struct DecodedProduct
    {
        std::string name;
        std::string display_name;
        std::string category;
        std::string full_path;
        int priority = 0;
        bool is_primary = false; // clean curated Earth photo (221, 124, MCIR, MSA, main channels)
    };

    // Real-time toggleable single-pole IIR IQ DC spike remover + NaN/Inf/chunk-size guard.
    // Runs right after SDR / FileSource so:
    //  1) The RTL-SDR center DC spike is removed across Spectrum, Waterfall, I/Q tap & Demodulator.
    //  2) Any non-finite/corrupt float produced during WAV FileSource seek or EOF wrap is zeroed
    //     before it can corrupt MMClockRecoveryBlock and crash PSKDemodModule::process().
    //  3) Large blocks are safely chunked to <= 4096 samples so PSKDemodModule's sym_buffer never overflows.
    class DCBlockerBlock : public dsp::Block<complex_t, complex_t>
    {
    public:
        DCBlockerBlock(std::shared_ptr<dsp::stream<complex_t>> input, bool enabled = true, float alpha = 0.0005f)
            : dsp::Block<complex_t, complex_t>(input), enabled_(enabled), alpha_(alpha)
        {
        }

        void set_enabled(bool en) { enabled_.store(en); }
        bool is_enabled() const { return enabled_.load(); }

    private:
        static inline float sanitizeSample(float v)
        {
            if (!std::isfinite(v) || v > 10.0f || v < -10.0f)
                return 0.0f;
            return v;
        }

        void work() override
        {
            constexpr int MAX_CHUNK = 4096;
            while (should_run)
            {
                int n = input_stream->read();
                if (n < 0)
                    break;
                if (n == 0)
                {
                    input_stream->flush();
                    continue;
                }

                const bool en = enabled_.load();
                const float a = alpha_;
                const float oma = 1.0f - a;
                float acc_r = std::isfinite(acc_r_) ? acc_r_ : 0.0f;
                float acc_i = std::isfinite(acc_i_) ? acc_i_ : 0.0f;

                int offset = 0;
                bool stopped = false;
                while (offset < n && should_run)
                {
                    int chunk = std::min(MAX_CHUNK, n - offset);
                    if (en)
                    {
                        for (int i = 0; i < chunk; ++i)
                        {
                            float xr = sanitizeSample(input_stream->readBuf[offset + i].real);
                            float xi = sanitizeSample(input_stream->readBuf[offset + i].imag);
                            acc_r = acc_r * oma + xr * a;
                            acc_i = acc_i * oma + xi * a;
                            output_stream->writeBuf[i].real = xr - acc_r;
                            output_stream->writeBuf[i].imag = xi - acc_i;
                        }
                    }
                    else
                    {
                        for (int i = 0; i < chunk; ++i)
                        {
                            output_stream->writeBuf[i].real = sanitizeSample(input_stream->readBuf[offset + i].real);
                            output_stream->writeBuf[i].imag = sanitizeSample(input_stream->readBuf[offset + i].imag);
                        }
                    }

                    if (!output_stream->swap(chunk))
                    {
                        stopped = true;
                        break;
                    }
                    offset += chunk;
                }

                acc_r_ = std::isfinite(acc_r) ? acc_r : 0.0f;
                acc_i_ = std::isfinite(acc_i) ? acc_i : 0.0f;
                input_stream->flush();
                if (stopped)
                    break;
            }
        }

        std::atomic<bool> enabled_{true};
        float alpha_ = 0.0005f;
        float acc_r_ = 0.0f;
        float acc_i_ = 0.0f;
    };

    class MeteorReceiver
    {
    public:
        MeteorReceiver();
        ~MeteorReceiver();

        // Initialize SatDump core, plugins (meteor_support, rtlsdr_sdr_support, etc.), and pipelines
        bool initialize(const std::string &satdump_root, bool headless = false);
        bool isInitialized() const { return initialized_; }

        // SDR Device discovery & control
        void refreshDevices();
        const std::vector<dsp::SourceDescriptor> &getDevices() const { return devices_; }
        int getSelectedDeviceIndex() const { return selected_device_idx_; }
        bool selectDevice(int index, const AppConfig &cfg);
        bool isFileSourceSelected() const { return safe_file_source_ != nullptr; }
        std::shared_ptr<SafeFileSource> getFileSource() const { return safe_file_source_; }
        void drawSourceControlUI();

        bool startSource(const AppConfig &cfg);
        void stopSource();
        bool isSourceRunning() const { return source_running_.load(); }
        uint64_t getCurrentSamplerate() const;
        uint64_t getCurrentHwFrequency() const { return current_hw_freq_hz_; }

        // Gpredict Doppler mitigation
        void applyDoppler(const SatState &sat_state, const AppConfig &cfg);
        double getAppliedNcoShiftHz() const { return applied_nco_shift_hz_.load(); }
        double getTargetRxFreqHz() const { return target_rx_freq_hz_.load(); }
        double getEffectiveRxFreqHz() const { return effective_rx_freq_hz_.load(); }
        uint64_t getHwRetuneCount() const { return hw_retune_count_.load(); }

        // Live SatDump Meteor pipeline
        bool startLivePipeline(const AppConfig &cfg, std::string &err_out);
        void stopLivePipeline();
        bool isPipelineRunning() const { return pipeline_running_.load(); }
        bool isFinalizingProducts() const { return finalizing_products_.load(); }

        // Offline baseband file processing through SatDump Meteor pipeline
        bool startOfflineBaseband(const std::string &baseband_path,
                                  const std::string &baseband_type,
                                  uint64_t samplerate,
                                  const AppConfig &cfg,
                                  std::string &err_out);
        bool isOfflineRunning() const { return offline_running_.load(); }

        // UI widgets & telemetry (called on UI thread)
        void updateSpectrumSettings(const AppConfig &cfg);
        void retuneNominalFrequency(const AppConfig &cfg);
        void setDCBlockEnabled(bool enable);
        bool drawFFT(ImVec2 size, double &clicked_freq_hz);
        void drawWaterfall(ImVec2 size);
        void drawColormapLegend(ImVec2 size);
        void setSpectrumSpanHz(double span_hz);
        void setPeakHold(bool enable);
        bool getPeakHold() const;
        void drawPipelineModuleUIs();
        PipelineTelemetry getTelemetry();

        // Decoded Meteor image products gallery
        void scanProductsDirectory(const std::string &dir_path);
        bool decodeCaduDirectory(const std::string &dir_path, const AppConfig &cfg);
        const std::vector<DecodedProduct> &getProducts() const { return products_; }
        int getSelectedProductIndex() const { return selected_product_idx_; }
        bool selectProduct(int index);
        void getSelectedImageSize(int &w, int &h) const { w = selected_img_w_; h = selected_img_h_; }
        void drawSelectedProduct(ImVec2 size);
        std::string getLastOutputDirectory() const;
        std::vector<std::string> getRecentLogs(size_t max_lines = 40) const;

        // Live IQ callback for Communications Pipeline Visualizer (Eye Diagram, I/Q, Constellation)
        void setIQTappedCallback(std::function<void(const complex_t *, int, double, double)> cb);

        // Exposed for automated testing
        static bool hasMeteorPipelinesLoaded();

    private:
        void initVisualWidgets(const AppConfig &cfg);
        void parseModuleStatsLocked(const nlohmann::json &stats_json, PipelineTelemetry &tel);
        void updateProcessingProgress();
        void appendLog(const std::string &msg);
        nlohmann::json buildPipelineParameters(const AppConfig &cfg, uint64_t samplerate) const;
        void runCaduToProductsAsync(satdump::Pipeline pipeline,
                                    std::string cadu_file,
                                    std::string out_dir,
                                    nlohmann::json params);

        bool initialized_ = false;
        bool headless_ = false;
        std::string satdump_root_;

        // Thread pool for SatDump LivePipeline
        ctpl::thread_pool thread_pool_{8};

        // SDR source & DSP chain
        std::vector<dsp::SourceDescriptor> devices_;
        int selected_device_idx_ = -1;
        std::shared_ptr<dsp::DSPSampleSource> source_;
        std::shared_ptr<SafeFileSource> safe_file_source_;
        bool eof_auto_stopped_ = false;
        double eof_detected_time_ = 0.0;
        std::shared_ptr<DCBlockerBlock> dc_blocker_;
        std::shared_ptr<dsp::SplitterBlock> splitter_;
        std::shared_ptr<dsp::FFTPanBlock> fft_pan_;
        std::mutex doppler_mtx_;
        std::shared_ptr<dsp::FreqShiftBlock> doppler_shifter_;

        std::atomic<bool> source_running_{false};
        std::atomic<bool> pipeline_running_{false};
        std::atomic<bool> finalizing_products_{false};
        std::atomic<bool> offline_running_{false};

        uint64_t current_hw_freq_hz_ = 137900000;
        std::atomic<double> applied_nco_shift_hz_{0.0};
        std::atomic<double> target_rx_freq_hz_{137900000.0};
        std::atomic<double> effective_rx_freq_hz_{137900000.0};
        std::atomic<uint64_t> hw_retune_count_{0};

        // Processing progress tracker (for Offline Baseband & CADU -> PNG progress bars)
        std::mutex prog_mtx_;
        double processing_start_unix_ = 0.0;
        double last_prog_scan_unix_ = 0.0;
        std::string processing_out_dir_;
        uint64_t processing_input_bytes_ = 0;
        bool processing_is_offline_ = false;
        int processing_expected_pngs_ = 19;
        int processing_peak_stage_ = 0;

        // SatDump live & offline pipelines
        std::mutex pipeline_mtx_;
        std::unique_ptr<satdump::LivePipeline> live_pipeline_;
        satdump::Pipeline active_pipeline_;
        nlohmann::json active_pipeline_params_;
        std::string active_output_dir_;

        std::shared_ptr<std::vector<std::shared_ptr<ProcessingModule>>> offline_modules_;
        std::shared_ptr<std::mutex> offline_modules_mtx_;
        std::thread finalize_thread_;
        std::thread offline_thread_;
        std::thread iq_tap_thread_;
        std::atomic<bool> iq_tap_running_{false};
        std::mutex iq_cb_mtx_;
        std::function<void(const complex_t *, int, double, double)> iq_tap_cb_;

        // Synced zoomable Spectrum & Waterfall widget
        static constexpr int MAX_FFT_SIZE = 16384;
        std::unique_ptr<SpectrumWaterfallWidget> spec_wf_;
        int current_fft_size_ = 2048;
        int current_fft_rate_ = 25;
        double last_stats_poll_ = 0.0;

        // Product gallery & viewer
        std::mutex products_mtx_;
        std::vector<DecodedProduct> products_;
        int selected_product_idx_ = -1;
        int selected_img_w_ = 0;
        int selected_img_h_ = 0;
        std::unique_ptr<ImageViewWidget> image_view_;
        std::string last_output_dir_;
        bool pending_product_rescan_ = false;
        std::string pending_rescan_dir_;

        // Telemetry & activity log
        mutable std::mutex log_mtx_;
        std::vector<std::string> logs_;
        std::mutex tel_mtx_;
        PipelineTelemetry telemetry_;
    };
}
