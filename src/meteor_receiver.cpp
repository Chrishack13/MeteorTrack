#include "meteor_receiver.h"

#include "init.h"
#include "logger.h"
#include "resources.h"
#include "satdump_vars.h"
#include "core/config.h"
#include "core/plugin.h"
#include "core/style.h"
#include "common/colormaps.h"
#include "common/image/io.h"
#include "modules/ccsds/module_ccsds_conv_concat_decoder.h"
#include "imgui/imgui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;

namespace meteortrack
{
    namespace
    {
        std::string makeTimestampString()
        {
            auto now = std::chrono::system_clock::now();
            std::time_t t = std::chrono::system_clock::to_time_t(now);
            std::tm tm_utc{};
            gmtime_s(&tm_utc, &t);
            std::ostringstream oss;
            oss << std::put_time(&tm_utc, "%Y%m%d_%H%M%S");
            return oss.str();
        }

        std::string toLowerCopy(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        int scoreProductPriority(const std::string &rel_path, bool &is_primary_out, std::string &pretty_name_out)
        {
            std::string lo = toLowerCopy(rel_path);
            bool filled = (lo.find("filled") != std::string::npos);
            bool corrected = (lo.find("corrected") != std::string::npos);
            bool has_map = (lo.find("_map") != std::string::npos);

            is_primary_out = false;
            int score = 10;

            if (lo.find("221") != std::string::npos)
            {
                score = 200 + (corrected ? 40 : 0) + (has_map ? 15 : 0) - (filled ? 5 : 0);
                is_primary_out = corrected && !filled;
                pretty_name_out = std::string("RGB 221 False Color") + (corrected ? " (Corrected)" : "") + (has_map ? " + Map" : "") + (filled ? " [Filled]" : "");
            }
            else if (lo.find("124") != std::string::npos)
            {
                score = 190 + (corrected ? 40 : 0) + (has_map ? 15 : 0) - (filled ? 5 : 0);
                is_primary_out = corrected && !filled;
                pretty_name_out = std::string("RGB 124 False Color") + (corrected ? " (Corrected)" : "") + (has_map ? " + Map" : "") + (filled ? " [Filled]" : "");
            }
            else if (lo.find("mcir") != std::string::npos)
            {
                score = 180 + (corrected ? 40 : 0) + (has_map ? 20 : 0) - (filled ? 5 : 0);
                is_primary_out = corrected && !filled;
                pretty_name_out = std::string("MCIR IR Composite") + (corrected ? " (Corrected)" : "") + (has_map ? " + Map" : "") + (filled ? " [Filled]" : "");
            }
            else if (lo.find("msa") != std::string::npos)
            {
                score = 170 + (corrected ? 40 : 0) + (has_map ? 20 : 0) - (filled ? 5 : 0);
                is_primary_out = corrected && !filled;
                pretty_name_out = std::string("MSA Composite") + (corrected ? " (Corrected)" : "") + (has_map ? " + Map" : "") + (filled ? " [Filled]" : "");
            }
            else if (lo.find("shortwave") != std::string::npos || lo.find("thermal") != std::string::npos)
            {
                score = 140 + (corrected ? 30 : 0) + (has_map ? 10 : 0) - (filled ? 5 : 0);
                is_primary_out = corrected && !has_map && !filled;
                pretty_name_out = std::string("Thermal / Shortwave IR") + (corrected ? " (Corrected)" : "") + (has_map ? " + Map" : "") + (filled ? " [Filled]" : "");
            }
            else if (lo.find("msu-mr-") != std::string::npos)
            {
                score = 110 - (filled ? 10 : 0);
                is_primary_out = !filled;
                pretty_name_out = fs::path(rel_path).stem().string() + (filled ? " [Filled]" : " (Channel)");
            }
            else
            {
                score = 50 + (corrected ? 20 : 0);
                pretty_name_out = fs::path(rel_path).filename().string();
            }
            return score;
        }
        // Protected-member accessors for SatDump's live PSKDemodModule & CCSDSConvConcatDecoderModule
        // (lets MeteorTrack display SatDump's exact carrier-locked 4-dot OQPSK/QPSK symbols, soft bits,
        // per-block RS(255,223) error counts, and live deframer state with zero extra DSP overhead).
        struct CcsdsModuleInspector : public ccsds::CCSDSConvConcatDecoderModule
        {
            static void extract(const ProcessingModule *base, PipelineTelemetry &tel)
            {
                const auto *m = static_cast<const CcsdsModuleInspector *>(base);
                if (!m)
                    return;

                // Exact Viterbi lock
                tel.has_viterbi = true;
                tel.viterbi_ber = m->viterbi_ber;
                tel.viterbi_state = (m->viterbi_lock != 0) ? "SYNCED" : "NOSYNC";

                // Exact CCSDS Deframer state
                if (m->deframer)
                {
                    tel.has_deframer = true;
                    int st = m->deframer->getState();
                    if (st == m->deframer->STATE_SYNCED)
                        tel.deframer_state = "SYNCED";
                    else if (st == m->deframer->STATE_SYNCING)
                        tel.deframer_state = "SYNCING";
                    else
                        tel.deframer_state = "NOSYNC";
                }

                // Exact per-interleaver Reed-Solomon RS(255,223) error counts (0..16 corrected, -1 = fail)
                if (m->d_rs_interleaving_depth > 0 && m->d_rs_interleaving_depth <= 10)
                {
                    tel.has_rs = true;
                    tel.rs_count = std::min(4, m->d_rs_interleaving_depth);
                    for (int i = 0; i < tel.rs_count; ++i)
                        tel.rs_errors[i] = m->errors[i];
                }

                // Exact carrier-locked, OQPSK-aligned, clock-recovered soft symbols from PSKDemodModule!
                if (m->soft_buffer && m->d_buffer_size >= 64)
                {
                    int max_pairs = std::min(300, m->d_buffer_size / 2);
                    int step = std::max(1, (m->d_buffer_size / 2) / max_pairs);
                    tel.demod_constellation.clear();
                    tel.demod_constellation.reserve(max_pairs);
                    tel.demod_soft_bits.clear();
                    tel.demod_soft_bits.reserve(96);

                    bool any_nonzero = false;
                    for (int p = 0; p < max_pairs && (p * step * 2 + 1) < m->d_buffer_size; ++p)
                    {
                        int idx = p * step * 2;
                        int8_t si = m->soft_buffer[idx];
                        int8_t sq = m->soft_buffer[idx + 1];
                        if (si != 0 || sq != 0)
                            any_nonzero = true;
                        tel.demod_constellation.emplace_back(static_cast<float>(si) / 127.0f,
                                                             static_cast<float>(sq) / 127.0f);
                        if (tel.demod_soft_bits.size() < 96)
                        {
                            tel.demod_soft_bits.push_back(si);
                            tel.demod_soft_bits.push_back(sq);
                        }
                    }
                    tel.has_demod_constellation = any_nonzero;
                }
            }
        };
    }

    MeteorReceiver::MeteorReceiver()
    {
        offline_modules_ = std::make_shared<std::vector<std::shared_ptr<ProcessingModule>>>();
        offline_modules_mtx_ = std::make_shared<std::mutex>();
    }

    MeteorReceiver::~MeteorReceiver()
    {
        stopLivePipeline();
        stopSource();
        if (finalize_thread_.joinable())
            finalize_thread_.join();
        if (offline_thread_.joinable())
            offline_thread_.join();
    }

    void MeteorReceiver::appendLog(const std::string &msg)
    {
        std::lock_guard<std::mutex> lock(log_mtx_);
        auto now = std::chrono::system_clock::now();
        std::time_t t = std::chrono::system_clock::to_time_t(now);
        std::tm tm_loc{};
        localtime_s(&tm_loc, &t);
        std::ostringstream oss;
        oss << "[" << std::put_time(&tm_loc, "%H:%M:%S") << "] " << msg;
        logs_.push_back(oss.str());
        if (logs_.size() > 300)
            logs_.erase(logs_.begin());
    }

    std::vector<std::string> MeteorReceiver::getRecentLogs(size_t max_lines) const
    {
        std::lock_guard<std::mutex> lock(log_mtx_);
        if (logs_.size() <= max_lines)
            return logs_;
        return std::vector<std::string>(logs_.end() - max_lines, logs_.end());
    }

    bool MeteorReceiver::initialize(const std::string &satdump_root, bool headless)
    {
        if (initialized_)
            return true;

        satdump_root_ = satdump_root;
        headless_ = headless;

        try
        {
            initLogger();
            setConsoleLevel(slog::LOG_INFO);

            // Point SatDump to its installed share/ and lib/ directories so all
            // Meteor pipelines, plugins (meteor_support, rtlsdr_sdr_support, etc.),
            // LUTs, and map resources load directly from SatDump!
            std::string share_dir = satdump_root + "/share/satdump/";
            std::string lib_dir = satdump_root + "/lib/satdump/";
            fs::create_directories("satdump_user");
            satdump::user_path = fs::absolute("satdump_user").generic_string();
            satdump::RESPATH = share_dir;
            satdump::LIBPATH = lib_dir;
            satdump::tle_do_update_on_init = false;

            satdump::initSatdump(!headless);
            completeLoggerInit();

            // Ensure SDR sources are registered
            if (dsp::dsp_sources_registry.empty())
                dsp::registerAllSources();

            if (!headless)
            {
                AppConfig defaults;
                initVisualWidgets(defaults);
            }

            refreshDevices();
            // Auto-open a physical RTL-SDR if connected so gain/LNA/Bias-T controls appear right away
            if (!headless && !devices_.empty() && devices_[0].source_type == "rtlsdr")
            {
                AppConfig defaults;
                defaults.load();
                selectDevice(0, defaults);
            }
            initialized_ = true;
            appendLog("SatDump core & Meteor plugins initialized from: " + satdump_root);
            return true;
        }
        catch (const std::exception &e)
        {
            appendLog(std::string("SatDump initialization error: ") + e.what());
            return false;
        }
        catch (...)
        {
            appendLog("SatDump initialization failed with unknown exception");
            return false;
        }
    }

    bool MeteorReceiver::hasMeteorPipelinesLoaded()
    {
        const char *ids[] = {"meteor_m2_lrpt", "meteor_m2-x_lrpt", "meteor_m2-x_lrpt_80k", "meteor_hrpt"};
        for (const char *id : ids)
        {
            if (!satdump::getPipelineFromName(id).has_value())
                return false;
        }
        return true;
    }

    void MeteorReceiver::initVisualWidgets(const AppConfig &cfg)
    {
        if (headless_)
            return;

        spec_wf_ = std::make_unique<SpectrumWaterfallWidget>(MAX_FFT_SIZE, 220);
        spec_wf_->setRangeDb(cfg.fft_min_db, cfg.fft_max_db);
        spec_wf_->setColormap(cfg.colormap_index);
        double dc_off = (cfg.use_dc_offset && cfg.doppler_mode == DopplerMode::BasebandNCO) ? cfg.dc_offset_hz : 0.0;
        current_hw_freq_hz_ = static_cast<uint64_t>(std::max(100000.0, cfg.nominal_freq_hz - dc_off));
        spec_wf_->setCenterFrequency(static_cast<double>(current_hw_freq_hz_), static_cast<double>(cfg.samplerate));

        image_view_ = std::make_unique<ImageViewWidget>();
    }

    void MeteorReceiver::refreshDevices()
    {
        if (!initialized_ && dsp::dsp_sources_registry.empty())
            return;

        auto all = dsp::getAllAvailableSources(false);

        // Sort so RTL-SDR devices appear first, followed by other hardware SDRs, then File source
        std::stable_sort(all.begin(), all.end(), [](const dsp::SourceDescriptor &a, const dsp::SourceDescriptor &b) {
            auto rank = [](const dsp::SourceDescriptor &d) {
                if (d.source_type == "rtlsdr") return 0;
                if (d.source_type == "rtltcp") return 1;
                if (d.source_type == "file") return 3;
                return 2;
            };
            return rank(a) < rank(b);
        });

        devices_ = std::move(all);
        if (!devices_.empty() && (selected_device_idx_ < 0 || selected_device_idx_ >= static_cast<int>(devices_.size())))
        {
            selected_device_idx_ = 0;
        }

        appendLog("Discovered " + std::to_string(devices_.size()) + " SDR source(s)");
    }

    bool MeteorReceiver::selectDevice(int index, const AppConfig &cfg)
    {
        if (index < 0 || index >= static_cast<int>(devices_.size()))
            return false;

        if (source_running_)
            stopSource();

        try
        {
            selected_device_idx_ = index;
            if (devices_[index].source_type == "file")
            {
                safe_file_source_ = std::make_shared<SafeFileSource>(devices_[index]);
                source_ = safe_file_source_;
            }
            else
            {
                safe_file_source_.reset();
                source_ = dsp::getSourceFromDescriptor(devices_[index]);
            }
            if (!source_)
            {
                appendLog("Failed to instantiate source: " + devices_[index].name);
                return false;
            }
            eof_auto_stopped_ = false;
            eof_detected_time_ = 0.0;
            source_->open();
            uint64_t hw_freq = static_cast<uint64_t>(std::max(100000.0,
                cfg.nominal_freq_hz - (cfg.use_dc_offset && cfg.doppler_mode == DopplerMode::BasebandNCO ? cfg.dc_offset_hz : 0.0)));
            source_->set_frequency(hw_freq);
            current_hw_freq_hz_ = hw_freq;
            source_->set_samplerate(cfg.samplerate);
            appendLog("Opened SDR source: " + devices_[index].name + " (" + devices_[index].source_type + ")");
            return true;
        }
        catch (const std::exception &e)
        {
            appendLog(std::string("Error opening SDR device: ") + e.what());
            source_.reset();
            return false;
        }
    }

    void MeteorReceiver::drawSourceControlUI()
    {
        if (source_)
        {
            source_->drawControlUI();
        }
        else
        {
            ImGui::TextDisabled("Select an RTL-SDR or File source above.");
        }
    }

    uint64_t MeteorReceiver::getCurrentSamplerate() const
    {
        if (source_)
        {
            uint64_t sr = source_->get_samplerate();
            if (sr > 0)
                return sr;
        }
        return 1024000;
    }

    void MeteorReceiver::setIQTappedCallback(std::function<void(const complex_t *, int, double, double)> cb)
    {
        std::lock_guard<std::mutex> lock(iq_cb_mtx_);
        iq_tap_cb_ = std::move(cb);
    }

    bool MeteorReceiver::startSource(const AppConfig &cfg)
    {
        if (source_running_)
            return true;

        if (!source_)
        {
            if (selected_device_idx_ >= 0 && selected_device_idx_ < static_cast<int>(devices_.size()))
            {
                if (!selectDevice(selected_device_idx_, cfg))
                    return false;
            }
            else
            {
                appendLog("No SDR source selected.");
                return false;
            }
        }

        try
        {
            double dc_off = (cfg.use_dc_offset && cfg.doppler_mode == DopplerMode::BasebandNCO) ? cfg.dc_offset_hz : 0.0;
            uint64_t hw_freq = static_cast<uint64_t>(std::max(100000.0, cfg.nominal_freq_hz - dc_off));
            source_->set_frequency(hw_freq);
            current_hw_freq_hz_ = hw_freq;

            uint64_t sr = source_->get_samplerate();
            if (sr == 0)
            {
                source_->set_samplerate(cfg.samplerate);
                sr = source_->get_samplerate();
                if (sr == 0) sr = cfg.samplerate;
            }

            source_->start();

            // Place live IQ DC blocker right at the SDR output so the center DC spike is
            // eliminated from Spectrum, Waterfall, I/Q tap, Eye Diagram, AND Meteor demodulator!
            dc_blocker_ = std::make_shared<DCBlockerBlock>(source_->output_stream, cfg.dc_block, 0.0005f);
            splitter_ = std::make_shared<dsp::SplitterBlock>(dc_blocker_->output_stream);
            splitter_->set_main_enabled(false);
            splitter_->add_output("fft");
            splitter_->add_output("meteor");
            splitter_->add_output("viz");
            splitter_->set_enabled("fft", true);
            splitter_->set_enabled("meteor", false);
            splitter_->set_enabled("viz", true);

            // Real-time FFT spectrum + waterfall branch
            fft_pan_ = std::make_shared<dsp::FFTPanBlock>(splitter_->get_output("fft"));
            current_fft_size_ = std::clamp(cfg.fft_size, 1024, MAX_FFT_SIZE);
            current_fft_rate_ = std::clamp(cfg.fft_rate, 5, 60);
            fft_pan_->set_fft_settings(current_fft_size_, sr, current_fft_rate_);
            fft_pan_->avg_num = 6.0f;

            fft_pan_->on_fft = [this](float *values) {
                if (!values || !spec_wf_)
                    return;
                spec_wf_->pushFFT(values, current_fft_size_);
            };

            if (spec_wf_)
            {
                spec_wf_->clear();
                spec_wf_->setCenterFrequency(static_cast<double>(current_hw_freq_hz_), static_cast<double>(sr));
            }

            // Keep Doppler NCO shift tracked (doppler_shifter_ is created fresh when live reception starts
            // so it always binds to the freshly reset SplitterBlock "meteor" stream with zero deadlock!)
            applied_nco_shift_hz_.store(-dc_off);

            dc_blocker_->start();
            splitter_->start();
            fft_pan_->start();

            // Lightweight non-blocking IQ tap thread for live I/Q waveform & Eye Diagram
            auto viz_stream = splitter_->get_output("viz");
            iq_tap_running_.store(true);
            if (iq_tap_thread_.joinable())
                iq_tap_thread_.join();
            iq_tap_thread_ = std::thread([this, viz_stream, sr]() {
                auto last_emit = std::chrono::steady_clock::now();
                while (iq_tap_running_.load())
                {
                    int n = viz_stream->read();
                    if (n <= 0)
                        break;
                    auto now = std::chrono::steady_clock::now();
                    if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_emit).count() >= 45)
                    {
                        last_emit = now;
                        std::function<void(const complex_t *, int, double, double)> cb;
                        {
                            std::lock_guard<std::mutex> lk(iq_cb_mtx_);
                            cb = iq_tap_cb_;
                        }
                        if (cb)
                            cb(viz_stream->readBuf, n, static_cast<double>(sr), applied_nco_shift_hz_.load());
                    }
                    viz_stream->flush();
                }
            });

            source_running_.store(true);
            appendLog("Started SDR stream @ " + std::to_string(sr / 1000) + " kSPS, HW LO = " +
                      std::to_string(hw_freq / 1e6) + " MHz");
            return true;
        }
        catch (const std::exception &e)
        {
            appendLog(std::string("Failed to start SDR stream: ") + e.what());
            stopSource();
            return false;
        }
    }

    void MeteorReceiver::stopSource()
    {
        if (pipeline_running_)
            stopLivePipeline();

        if (!source_running_ && !splitter_)
            return;

        source_running_.store(false);
        iq_tap_running_.store(false);

        try
        {
            if (source_)
                source_->stop();
            if (dc_blocker_)
                dc_blocker_->stop();
            if (splitter_)
            {
                auto vs = splitter_->get_output("viz");
                if (vs) vs->stopReader();
                splitter_->stop();
            }
            if (iq_tap_thread_.joinable())
                iq_tap_thread_.join();
            if (fft_pan_)
                fft_pan_->stop();
            {
                std::lock_guard<std::mutex> dlk(doppler_mtx_);
                if (doppler_shifter_)
                {
                    doppler_shifter_->stop();
                    doppler_shifter_.reset();
                }
            }
        }
        catch (...)
        {
        }

        fft_pan_.reset();
        splitter_.reset();
        dc_blocker_.reset();
        appendLog("Stopped SDR stream");
    }

    void MeteorReceiver::setDCBlockEnabled(bool enable)
    {
        if (dc_blocker_)
            dc_blocker_->set_enabled(enable);
    }

    void MeteorReceiver::retuneNominalFrequency(const AppConfig &cfg)
    {
        double dc_off = (cfg.use_dc_offset && cfg.doppler_mode == DopplerMode::BasebandNCO) ? cfg.dc_offset_hz : 0.0;
        uint64_t new_hw = static_cast<uint64_t>(std::max(100000.0, cfg.nominal_freq_hz - dc_off));
        current_hw_freq_hz_ = new_hw;
        if (source_)
        {
            try
            {
                source_->set_frequency(new_hw);
            }
            catch (...)
            {
            }
        }
        if (spec_wf_)
        {
            uint64_t sr = source_running_ ? getCurrentSamplerate() : cfg.samplerate;
            spec_wf_->setCenterFrequency(static_cast<double>(new_hw), static_cast<double>(sr));
        }
    }

    void MeteorReceiver::applyDoppler(const SatState &sat_state, const AppConfig &cfg)
    {
        double doppler_hz = sat_state.valid ? sat_state.doppler_shift_hz : 0.0;
        double target_rx = cfg.nominal_freq_hz + doppler_hz;
        target_rx_freq_hz_.store(target_rx);

        // Effective RX frequency actually being received right now
        double effective_rx = (cfg.doppler_mode == DopplerMode::Disabled) ? cfg.nominal_freq_hz : target_rx;
        effective_rx_freq_hz_.store(effective_rx);

        const auto *preset = findMeteorPipelinePreset(cfg.selected_pipeline);
        double passband_bw = preset ? (static_cast<double>(preset->symbolrate) * 1.5) : 108000.0;

        if (!source_running_)
        {
            // Keep spectrum center & active tuner display synced with Doppler mode even before Start SDR
            if (cfg.doppler_mode == DopplerMode::HardwareRetune)
            {
                current_hw_freq_hz_ = static_cast<uint64_t>(std::max(100000.0, std::round(target_rx)));
                applied_nco_shift_hz_.store(0.0);
            }
            else if (cfg.doppler_mode == DopplerMode::BasebandNCO)
            {
                double dc_off = cfg.use_dc_offset ? cfg.dc_offset_hz : 0.0;
                current_hw_freq_hz_ = static_cast<uint64_t>(std::max(100000.0, cfg.nominal_freq_hz - dc_off));
                applied_nco_shift_hz_.store(-(target_rx - static_cast<double>(current_hw_freq_hz_)));
            }
            else
            {
                current_hw_freq_hz_ = static_cast<uint64_t>(std::max(100000.0, cfg.nominal_freq_hz));
                applied_nco_shift_hz_.store(0.0);
            }
        }

        if (spec_wf_)
        {
            uint64_t sr = source_running_ ? getCurrentSamplerate() : cfg.samplerate;
            spec_wf_->setCenterFrequency(static_cast<double>(current_hw_freq_hz_), static_cast<double>(sr));
            spec_wf_->setMeteorMarkers(cfg.nominal_freq_hz, effective_rx, passband_bw);
        }

        if (!source_running_ || !source_)
            return;

        uint64_t sr = getCurrentSamplerate();

        if (cfg.doppler_mode == DopplerMode::BasebandNCO)
        {
            double f_bb = target_rx - static_cast<double>(current_hw_freq_hz_);
            double nco_shift = -f_bb;

            // If user tuned far away (e.g. switched 137.9 MHz -> 137.1 MHz), retune HW LO cleanly!
            double max_shift = 0.35 * static_cast<double>(sr);
            if (std::abs(nco_shift) > max_shift)
            {
                double dc_off = cfg.use_dc_offset ? cfg.dc_offset_hz : 0.0;
                uint64_t new_hw = static_cast<uint64_t>(std::max(100000.0, cfg.nominal_freq_hz - dc_off));
                source_->set_frequency(new_hw);
                current_hw_freq_hz_ = new_hw;
                hw_retune_count_.fetch_add(1);
                if (spec_wf_)
                    spec_wf_->setCenterFrequency(static_cast<double>(new_hw), static_cast<double>(sr));
                f_bb = target_rx - static_cast<double>(current_hw_freq_hz_);
                nco_shift = -f_bb;
            }

            {
                std::lock_guard<std::mutex> dlk(doppler_mtx_);
                if (doppler_shifter_)
                    doppler_shifter_->set_freq(static_cast<double>(sr), nco_shift);
            }
            applied_nco_shift_hz_.store(nco_shift);
        }
        else if (cfg.doppler_mode == DopplerMode::HardwareRetune)
        {
            {
                std::lock_guard<std::mutex> dlk(doppler_mtx_);
                if (doppler_shifter_)
                    doppler_shifter_->set_freq(static_cast<double>(sr), 0.0);
            }
            applied_nco_shift_hz_.store(0.0);

            if (std::abs(target_rx - static_cast<double>(current_hw_freq_hz_)) >= std::max(5.0, cfg.hw_retune_step_hz))
            {
                uint64_t new_hw = static_cast<uint64_t>(std::max(100000.0, std::round(target_rx)));
                source_->set_frequency(new_hw);
                current_hw_freq_hz_ = new_hw;
                hw_retune_count_.fetch_add(1);
                if (spec_wf_)
                    spec_wf_->setCenterFrequency(static_cast<double>(new_hw), static_cast<double>(sr));
            }
            effective_rx_freq_hz_.store(static_cast<double>(current_hw_freq_hz_));
        }
        else
        {
            double dc_off = cfg.use_dc_offset ? (cfg.nominal_freq_hz - static_cast<double>(current_hw_freq_hz_)) : 0.0;
            if (std::abs(dc_off) > 0.35 * static_cast<double>(sr))
            {
                uint64_t new_hw = static_cast<uint64_t>(std::max(100000.0, cfg.nominal_freq_hz));
                source_->set_frequency(new_hw);
                current_hw_freq_hz_ = new_hw;
                dc_off = 0.0;
            }
            double nco_shift = -dc_off;
            {
                std::lock_guard<std::mutex> dlk(doppler_mtx_);
                if (doppler_shifter_)
                    doppler_shifter_->set_freq(static_cast<double>(sr), nco_shift);
            }
            applied_nco_shift_hz_.store(nco_shift);
        }
    }

    nlohmann::json MeteorReceiver::buildPipelineParameters(const AppConfig &cfg, uint64_t samplerate) const
    {
        nlohmann::json params = nlohmann::json::object();
        params["samplerate"] = samplerate;
        params["baseband_format"] = "f32";
        params["satellite_number"] = cfg.satellite_number_override;
        params["rs_usecheck"] = cfg.rs_usecheck;
        params["fill_missing"] = cfg.fill_missing;
        params["finish_processing"] = true;
        params["dc_block"] = false;
        params["iq_swap"] = false;
        return params;
    }

    bool MeteorReceiver::startLivePipeline(const AppConfig &cfg, std::string &err_out)
    {
        if (pipeline_running_)
            return true;

        if (!source_running_)
        {
            if (!startSource(cfg))
            {
                err_out = "Could not start SDR source";
                return false;
            }
        }

        auto pipe_opt = satdump::getPipelineFromName(cfg.selected_pipeline);
        if (!pipe_opt.has_value())
        {
            err_out = "SatDump pipeline not found: " + cfg.selected_pipeline;
            appendLog(err_out);
            return false;
        }

        try
        {
            std::string out_dir = cfg.output_root + "/" + makeTimestampString() + "_" + cfg.selected_pipeline;
            fs::create_directories(out_dir);

            uint64_t sr = getCurrentSamplerate();
            nlohmann::json params = buildPipelineParameters(cfg, sr);

            std::lock_guard<std::mutex> lock(pipeline_mtx_);
            active_pipeline_ = pipe_opt.value();
            active_pipeline_params_ = params;
            active_output_dir_ = out_dir;
            last_output_dir_ = out_dir;

            live_pipeline_ = std::make_unique<satdump::LivePipeline>(active_pipeline_, params, out_dir);

            // CRITICAL: Reset "meteor" output FIRST, then bind a FRESH FreqShiftBlock directly to that
            // new stream, start both FreqShiftBlock and LivePipeline so consumers are actively draining,
            // and ONLY THEN enable SplitterBlock's "meteor" output (prevents stream-swap deadlock!).
            splitter_->set_enabled("meteor", false);
            splitter_->reset_output("meteor");
            auto meteor_stream = splitter_->get_output("meteor");
            double init_shift = applied_nco_shift_hz_.load();

            std::shared_ptr<dsp::stream<complex_t>> pipeline_in;
            {
                std::lock_guard<std::mutex> dlk(doppler_mtx_);
                doppler_shifter_ = std::make_shared<dsp::FreqShiftBlock>(meteor_stream, static_cast<double>(sr), init_shift);
                doppler_shifter_->start();
                pipeline_in = doppler_shifter_->output_stream;
            }

            if (safe_file_source_ && safe_file_source_->isEofReached())
            {
                safe_file_source_->requestRestart();
            }
            eof_auto_stopped_ = false;
            eof_detected_time_ = 0.0;

            live_pipeline_->start(pipeline_in, thread_pool_, false);
            splitter_->set_enabled("meteor", true);

            pipeline_running_.store(true);
            {
                std::lock_guard<std::mutex> tl(tel_mtx_);
                telemetry_ = PipelineTelemetry{};
                telemetry_.running = true;
                telemetry_.active_pipeline_name = active_pipeline_.readable_name;
                telemetry_.status_text = "Live Demodulating & Decoding (" + active_pipeline_.readable_name + ")";
            }

            appendLog("Started SatDump live pipeline: " + active_pipeline_.readable_name + " -> " + out_dir);
            return true;
        }
        catch (const std::exception &e)
        {
            err_out = std::string("Failed to start SatDump pipeline: ") + e.what();
            appendLog(err_out);
            if (splitter_)
                splitter_->set_enabled("meteor", false);
            return false;
        }
    }

    void MeteorReceiver::stopLivePipeline()
    {
        if (!pipeline_running_)
            return;

        pipeline_running_.store(false);

        satdump::Pipeline finished_pipeline;
        nlohmann::json finished_params;
        std::string finished_dir;
        std::string cadu_file;

        {
            std::lock_guard<std::mutex> lock(pipeline_mtx_);
            if (splitter_)
                splitter_->set_enabled("meteor", false);

            // CRITICAL: Stop LivePipeline FIRST so PSKDemodModule sets input_active=false and joins
            // cleanly BEFORE doppler_shifter_ tears down its output_stream (prevents use-after-free
            // crash at PSKDemodModule::process + 0x4F0BA5!).
            if (live_pipeline_)
            {
                try
                {
                    live_pipeline_->stop();
                    auto outs = live_pipeline_->getOutputFiles();
                    if (!outs.empty())
                        cadu_file = outs[0];
                }
                catch (const std::exception &e)
                {
                    appendLog(std::string("Warning stopping live pipeline: ") + e.what());
                }
                live_pipeline_.reset();
            }

            {
                std::lock_guard<std::mutex> dlk(doppler_mtx_);
                if (doppler_shifter_)
                {
                    try { doppler_shifter_->stop(); } catch (...) {}
                    doppler_shifter_.reset();
                }
            }

            finished_pipeline = active_pipeline_;
            finished_params = active_pipeline_params_;
            finished_dir = active_output_dir_;
        }

        appendLog("Stopped live pipeline.");

        // Automatically run SatDump's CADU -> MSU-MR products & RGB composite generation!
        if (!cadu_file.empty() && fs::exists(cadu_file) && fs::file_size(cadu_file) > 0)
        {
            appendLog("Generating Meteor MSU-MR image products & composites from CADU...");
            runCaduToProductsAsync(finished_pipeline, cadu_file, finished_dir, finished_params);
        }
        else
        {
            std::lock_guard<std::mutex> tl(tel_mtx_);
            telemetry_.running = false;
            telemetry_.status_text = "Stopped (no CADU frames captured)";
            pending_rescan_dir_ = finished_dir;
            pending_product_rescan_ = true;
        }
    }

    void MeteorReceiver::runCaduToProductsAsync(satdump::Pipeline pipeline,
                                                std::string cadu_file,
                                                std::string out_dir,
                                                nlohmann::json params)
    {
        if (finalize_thread_.joinable())
            finalize_thread_.join();

        finalizing_products_.store(true);
        {
            std::lock_guard<std::mutex> plk(prog_mtx_);
            processing_start_unix_ = GpredictTracker::nowUnixSeconds();
            last_prog_scan_unix_ = 0.0;
            processing_out_dir_ = out_dir;
            std::error_code ec;
            processing_input_bytes_ = fs::file_size(cadu_file, ec);
            if (ec) processing_input_bytes_ = 0;
            processing_is_offline_ = false;
            processing_expected_pngs_ = (params.contains("fill_missing") && params["fill_missing"].is_boolean() && params["fill_missing"].get<bool>()) ? 38 : 19;
            processing_peak_stage_ = 1;
        }
        {
            std::lock_guard<std::mutex> tl(tel_mtx_);
            telemetry_.running = false;
            telemetry_.finalizing = true;
            telemetry_.processing_active = true;
            telemetry_.processing_progress = 0.05f;
            telemetry_.processing_stage = 1;
            telemetry_.processing_total_stages = 2;
            telemetry_.processing_stage_label = "Stage 1/2: Decoding MSU-MR Channels from CADU...";
            telemetry_.processing_detail = fs::path(cadu_file).filename().string();
            telemetry_.processing_elapsed_sec = 0.0;
            telemetry_.generated_png_count = 0;
            telemetry_.expected_png_count = processing_expected_pngs_;
            telemetry_.status_text = "Decoding MSU-MR imagery & generating RGB composites...";
        }

        finalize_thread_ = std::thread([this, pipeline, cadu_file, out_dir, params]() mutable {
            try
            {
                pipeline.run(cadu_file, out_dir, params, "cadu", true, offline_modules_, offline_modules_mtx_);
                appendLog("Meteor MSU-MR product & composite generation complete: " + out_dir);
            }
            catch (const std::exception &e)
            {
                appendLog(std::string("Error generating Meteor products: ") + e.what());
            }

            finalizing_products_.store(false);
            {
                std::lock_guard<std::mutex> tl(tel_mtx_);
                telemetry_.finalizing = false;
                telemetry_.processing_active = false;
                telemetry_.processing_progress = 1.0f;
                telemetry_.processing_stage_label = "Complete";
                telemetry_.status_text = "Products Ready";
            }
            {
                std::lock_guard<std::mutex> pl(products_mtx_);
                pending_rescan_dir_ = out_dir;
                pending_product_rescan_ = true;
            }
        });
    }

    bool MeteorReceiver::startOfflineBaseband(const std::string &baseband_path,
                                              const std::string &baseband_type,
                                              uint64_t samplerate,
                                              const AppConfig &cfg,
                                              std::string &err_out)
    {
        if (offline_running_ || finalizing_products_)
        {
            err_out = "Offline processing is already running";
            return false;
        }
        if (!fs::exists(baseband_path))
        {
            err_out = "Baseband file does not exist: " + baseband_path;
            return false;
        }

        auto pipe_opt = satdump::getPipelineFromName(cfg.selected_pipeline);
        if (!pipe_opt.has_value())
        {
            err_out = "Pipeline not found: " + cfg.selected_pipeline;
            return false;
        }

        if (offline_thread_.joinable())
            offline_thread_.join();

        std::string out_dir = cfg.output_root + "/" + makeTimestampString() + "_offline_" + cfg.selected_pipeline;
        fs::create_directories(out_dir);
        last_output_dir_ = out_dir;

        nlohmann::json params = buildPipelineParameters(cfg, samplerate);
        params["baseband_format"] = baseband_type;

        satdump::Pipeline pipe = pipe_opt.value();
        offline_running_.store(true);
        {
            std::lock_guard<std::mutex> plk(prog_mtx_);
            processing_start_unix_ = GpredictTracker::nowUnixSeconds();
            last_prog_scan_unix_ = 0.0;
            processing_out_dir_ = out_dir;
            std::error_code ec;
            processing_input_bytes_ = fs::file_size(baseband_path, ec);
            if (ec) processing_input_bytes_ = 0;
            processing_is_offline_ = true;
            processing_expected_pngs_ = cfg.fill_missing ? 38 : 19;
            processing_peak_stage_ = 1;
        }
        {
            std::lock_guard<std::mutex> tl(tel_mtx_);
            telemetry_ = PipelineTelemetry{};
            telemetry_.offline_running = true;
            telemetry_.processing_active = true;
            telemetry_.processing_progress = 0.02f;
            telemetry_.processing_stage = 1;
            telemetry_.processing_total_stages = 4;
            telemetry_.processing_stage_label = "Stage 1/4: Demodulating Baseband IQ...";
            telemetry_.processing_detail = fs::path(baseband_path).filename().string();
            telemetry_.processing_elapsed_sec = 0.0;
            telemetry_.generated_png_count = 0;
            telemetry_.expected_png_count = processing_expected_pngs_;
            telemetry_.active_pipeline_name = pipe.readable_name;
            telemetry_.status_text = "Processing Offline Baseband: " + fs::path(baseband_path).filename().string();
        }
        appendLog("Starting offline SatDump Meteor pipeline on " + baseband_path);

        offline_thread_ = std::thread([this, pipe, baseband_path, out_dir, params]() mutable {
            try
            {
                pipe.run(baseband_path, out_dir, params, "baseband", true, offline_modules_, offline_modules_mtx_);
                appendLog("Offline Meteor decoding finished -> " + out_dir);
            }
            catch (const std::exception &e)
            {
                appendLog(std::string("Offline processing error: ") + e.what());
            }

            offline_running_.store(false);
            {
                std::lock_guard<std::mutex> tl(tel_mtx_);
                telemetry_.offline_running = false;
                telemetry_.processing_active = false;
                telemetry_.processing_progress = 1.0f;
                telemetry_.processing_stage_label = "Complete";
                telemetry_.status_text = "Offline Decoding Complete";
            }
            {
                std::lock_guard<std::mutex> pl(products_mtx_);
                pending_rescan_dir_ = out_dir;
                pending_product_rescan_ = true;
            }
        });

        return true;
    }

    void MeteorReceiver::updateProcessingProgress()
    {
        double now = GpredictTracker::nowUnixSeconds();
        std::string out_dir;
        double start_t = 0.0;
        bool is_offline = false;
        int expected_pngs = 19;
        uint64_t in_bytes = 0;

        {
            std::lock_guard<std::mutex> plk(prog_mtx_);
            if ((now - last_prog_scan_unix_) < 0.20)
                return;
            last_prog_scan_unix_ = now;
            out_dir = processing_out_dir_;
            start_t = processing_start_unix_;
            is_offline = processing_is_offline_;
            expected_pngs = std::max(1, processing_expected_pngs_);
            in_bytes = processing_input_bytes_;
        }

        double elapsed = std::max(0.0, now - start_t);

        // Inspect active SatDump ProcessingModule(s)
        std::string active_mod_id;
        float mod_reported_prog = -1.0f;
        uint64_t mod_cadus = 0;
        {
            std::lock_guard<std::mutex> ol(*offline_modules_mtx_);
            for (const auto &m : *offline_modules_)
            {
                if (!m) continue;
                active_mod_id = m->getIDM();
                if (m->module_stats.is_object())
                {
                    if (m->module_stats.contains("progress") && m->module_stats["progress"].is_number())
                        mod_reported_prog = m->module_stats["progress"].get<float>();
                    if (m->module_stats.contains("total_cadus") && m->module_stats["total_cadus"].is_number_unsigned())
                        mod_cadus = m->module_stats["total_cadus"].get<uint64_t>();
                }
            }
        }

        // Count generated PNGs and inspect intermediate .soft / .cadu files in out_dir
        int png_count = 0;
        uint64_t soft_bytes = 0;
        uint64_t cadu_bytes = 0;
        std::string newest_png;
        fs::file_time_type newest_time{};
        bool has_newest = false;

        if (!out_dir.empty() && fs::exists(out_dir))
        {
            try
            {
                for (const auto &entry : fs::recursive_directory_iterator(out_dir))
                {
                    if (!entry.is_regular_file())
                        continue;
                    std::string ext = toLowerCopy(entry.path().extension().string());
                    if (ext == ".png")
                    {
                        png_count++;
                        std::error_code ec;
                        auto ft = entry.last_write_time(ec);
                        if (!ec && (!has_newest || ft > newest_time))
                        {
                            newest_time = ft;
                            newest_png = entry.path().filename().string();
                            has_newest = true;
                        }
                    }
                    else if (ext == ".soft")
                    {
                        std::error_code ec;
                        soft_bytes += entry.file_size(ec);
                    }
                    else if (ext == ".cadu")
                    {
                        std::error_code ec;
                        cadu_bytes += entry.file_size(ec);
                    }
                }
            }
            catch (...)
            {
            }
        }

        std::string mod_lo = toLowerCopy(active_mod_id);
        int stage = 1;
        int total_stages = is_offline ? 4 : 2;
        float progress = 0.05f;
        std::string stage_label;
        std::string detail;

        if (is_offline)
        {
            if (mod_lo.find("demod") != std::string::npos)
            {
                stage = 1;
                stage_label = "Stage 1/4: Demodulating Baseband IQ (QPSK/OQPSK)...";
                float sub = (mod_reported_prog >= 0.0f && mod_reported_prog <= 1.0f)
                            ? mod_reported_prog
                            : static_cast<float>(std::min(0.95, 1.0 - std::exp(-elapsed / 12.0)));
                progress = 0.02f + 0.30f * sub;
                detail = (soft_bytes > 0)
                         ? ("Writing symbols (" + std::to_string(soft_bytes / (1024 * 1024)) + " MB)")
                         : "Running SatDump psk_demod...";
            }
            else if (mod_lo.find("ccsds") != std::string::npos || mod_lo.find("decoder") != std::string::npos)
            {
                stage = 2;
                stage_label = "Stage 2/4: Viterbi + NRZ-M + Reed-Solomon FEC...";
                float sub = (mod_reported_prog >= 0.0f && mod_reported_prog <= 1.0f)
                            ? mod_reported_prog
                            : static_cast<float>(std::min(0.95, 1.0 - std::exp(-elapsed / 10.0)));
                progress = 0.34f + 0.22f * sub;
                if (mod_cadus > 0)
                    detail = "Decoded " + std::to_string(mod_cadus) + " CADU frames";
                else if (cadu_bytes > 0)
                    detail = "CADU stream: " + std::to_string(cadu_bytes / 1024) + " KB";
                else
                    detail = "Correcting errors & deframing CADUs...";
            }
            else if (mod_lo.find("msumr") != std::string::npos || mod_lo.find("meteor") != std::string::npos)
            {
                stage = 3;
                stage_label = "Stage 3/4: Decoding MSU-MR Image Channels...";
                float sub = std::min(1.0f, static_cast<float>(png_count) / 4.0f);
                progress = 0.56f + 0.14f * std::max(sub, static_cast<float>(std::min(0.85, elapsed / 15.0)));
                detail = (png_count > 0)
                         ? ("Decoded " + std::to_string(png_count) + " channel image(s)...")
                         : "Decompressing MSU-MR JPEG/MCU scanlines...";
            }
            else
            {
                // Stage 4: process_products (RGB 221, 124, MCIR, MSA, Map Overlays)
                int peak = 1;
                {
                    std::lock_guard<std::mutex> plk(prog_mtx_);
                    peak = processing_peak_stage_;
                }
                if (png_count > 0 || peak >= 3 || cadu_bytes > 0)
                {
                    stage = 4;
                    stage_label = "Stage 4/4: Building RGB Composites & Map Overlays...";
                    float frac = std::clamp(static_cast<float>(png_count) / static_cast<float>(expected_pngs), 0.0f, 0.98f);
                    progress = 0.70f + 0.28f * frac;
                    detail = std::to_string(png_count) + " / ~" + std::to_string(expected_pngs) + " PNGs";
                    if (!newest_png.empty())
                        detail += "  (" + newest_png + ")";
                }
                else
                {
                    stage = std::max(1, peak);
                    stage_label = "Stage " + std::to_string(stage) + "/4: Running SatDump Meteor Pipeline...";
                    progress = std::min(0.65f, 0.05f + static_cast<float>(elapsed * 0.02));
                    detail = in_bytes > 0 ? ("Input: " + std::to_string(in_bytes / (1024 * 1024)) + " MB") : "Processing...";
                }
            }
        }
        else
        {
            // Post-pass / WAV-EOF CADU -> MSU-MR PNG generation (2 stages)
            if (mod_lo.find("msumr") != std::string::npos || mod_lo.find("meteor") != std::string::npos || (png_count < 3 && elapsed < 4.0))
            {
                stage = 1;
                stage_label = "Stage 1/2: Decoding MSU-MR Channels from CADU...";
                float sub = std::min(0.95f, static_cast<float>(png_count) / 3.0f);
                progress = 0.06f + 0.28f * std::max(sub, static_cast<float>(std::min(0.85, elapsed / 6.0)));
                detail = (png_count > 0)
                         ? ("Saved " + std::to_string(png_count) + " raw channel(s)...")
                         : ("Reading CADU (" + std::to_string(in_bytes / 1024) + " KB)...");
            }
            else
            {
                stage = 2;
                stage_label = "Stage 2/2: Generating RGB Composites & Map Overlays...";
                float frac = std::clamp(static_cast<float>(png_count) / static_cast<float>(expected_pngs), 0.0f, 0.98f);
                progress = 0.34f + 0.64f * frac;
                detail = std::to_string(png_count) + " / ~" + std::to_string(expected_pngs) + " PNGs";
                if (!newest_png.empty())
                    detail += "  (" + newest_png + ")";
            }
        }

        {
            std::lock_guard<std::mutex> plk(prog_mtx_);
            if (stage > processing_peak_stage_)
                processing_peak_stage_ = stage;
        }

        {
            std::lock_guard<std::mutex> tl(tel_mtx_);
            telemetry_.processing_active = true;
            // Monotonic progress so bar never jumps backward
            telemetry_.processing_progress = std::max(telemetry_.processing_progress, std::clamp(progress, 0.02f, 0.99f));
            telemetry_.processing_stage = stage;
            telemetry_.processing_total_stages = total_stages;
            telemetry_.processing_stage_label = stage_label;
            telemetry_.processing_detail = detail;
            telemetry_.processing_elapsed_sec = elapsed;
            telemetry_.generated_png_count = png_count;
            telemetry_.expected_png_count = expected_pngs;
            telemetry_.status_text = stage_label;
        }
    }

    void MeteorReceiver::updateSpectrumSettings(const AppConfig &cfg)
    {
        if (spec_wf_)
        {
            spec_wf_->setRangeDb(cfg.fft_min_db, cfg.fft_max_db);
            spec_wf_->setColormap(cfg.colormap_index);
            uint64_t sr = source_running_ ? getCurrentSamplerate() : cfg.samplerate;
            spec_wf_->setCenterFrequency(static_cast<double>(current_hw_freq_hz_), static_cast<double>(sr));
        }

        // Auto-finalize live Meteor pipeline cleanly when SafeFileSource finishes playing (100% EOF)
        if (safe_file_source_ && source_running_ && !safe_file_source_->isLoopPlayback())
        {
            if (safe_file_source_->isEofReached())
            {
                if (pipeline_running_ && !eof_auto_stopped_)
                {
                    double now = GpredictTracker::nowUnixSeconds();
                    if (eof_detected_time_ <= 0.0)
                    {
                        eof_detected_time_ = now;
                    }
                    else if ((now - eof_detected_time_) >= 0.15)
                    {
                        eof_auto_stopped_ = true;
                        appendLog("Baseband file reached end (100%) — finalizing CADU & generating Meteor PNG photos...");
                        stopLivePipeline();
                    }
                }
            }
            else
            {
                eof_auto_stopped_ = false;
                eof_detected_time_ = 0.0;
            }
        }

        if (offline_running_ || finalizing_products_)
            updateProcessingProgress();

        // Handle deferred product gallery refresh on UI thread (safe for OpenGL texture updates)
        std::string rescan_dir;
        {
            std::lock_guard<std::mutex> pl(products_mtx_);
            if (pending_product_rescan_)
            {
                rescan_dir = pending_rescan_dir_;
                pending_product_rescan_ = false;
            }
        }
        if (!rescan_dir.empty())
            scanProductsDirectory(rescan_dir);
    }

    bool MeteorReceiver::drawFFT(ImVec2 size, double &clicked_freq_hz)
    {
        if (!spec_wf_)
            return false;
        return spec_wf_->drawSpectrum(size, clicked_freq_hz);
    }

    void MeteorReceiver::drawWaterfall(ImVec2 size)
    {
        if (!spec_wf_)
            return;
        spec_wf_->drawWaterfall(size);
    }

    void MeteorReceiver::drawColormapLegend(ImVec2 size)
    {
        if (spec_wf_)
            spec_wf_->drawColormapLegend(size);
    }

    void MeteorReceiver::setSpectrumSpanHz(double span_hz)
    {
        if (spec_wf_)
            spec_wf_->setZoomSpanHz(span_hz);
    }

    void MeteorReceiver::setPeakHold(bool enable)
    {
        if (spec_wf_)
            spec_wf_->peak_hold = enable;
    }

    bool MeteorReceiver::getPeakHold() const
    {
        return spec_wf_ ? spec_wf_->peak_hold : false;
    }

    void MeteorReceiver::drawPipelineModuleUIs()
    {
        // Live SatDump pipeline modules (Demodulator constellation + SNR + Viterbi + RS + Deframer)
        if (pipeline_running_)
        {
            std::lock_guard<std::mutex> lock(pipeline_mtx_);
            if (live_pipeline_ && !live_pipeline_->modules.empty())
            {
                int n = static_cast<int>(live_pipeline_->modules.size());
                float avail_w = ImGui::GetContentRegionAvail().x;
                float card_w = (avail_w - 8.0f * (n - 1)) / static_cast<float>(n);

                for (int i = 0; i < n; ++i)
                {
                    if (i > 0)
                        ImGui::SameLine(0.0f, 8.0f);
                    std::string child_id = "LiveMod_" + std::to_string(i);
                    ImGui::BeginChild(child_id.c_str(), ImVec2(card_w, 0), true);
                    live_pipeline_->modules[i]->drawUI(false);
                    ImGui::EndChild();
                }
                return;
            }
        }

        // Offline / Finalizing SatDump modules (live progress during CADU->MSU-MR or baseband decode)
        if (offline_running_ || finalizing_products_)
        {
            std::lock_guard<std::mutex> lock(*offline_modules_mtx_);
            if (!offline_modules_->empty())
            {
                int n = static_cast<int>(offline_modules_->size());
                float avail_w = ImGui::GetContentRegionAvail().x;
                float card_w = (avail_w - 8.0f * (n - 1)) / static_cast<float>(n);
                for (int i = 0; i < n; ++i)
                {
                    if (i > 0)
                        ImGui::SameLine(0.0f, 8.0f);
                    std::string child_id = "OffMod_" + std::to_string(i);
                    ImGui::BeginChild(child_id.c_str(), ImVec2(card_w, 0), true);
                    (*offline_modules_)[i]->drawUI(false);
                    ImGui::EndChild();
                }
                return;
            }
        }

        // Idle visual pipeline flow diagram
        ImGui::TextColored(ImVec4(0.55f, 0.78f, 1.0f, 1.0f), "SatDump Meteor DSP & Error Correction Pipeline Ready");
        ImGui::Spacing();
        ImGui::TextWrapped(
            "Signal Path:  RTL-SDR IQ  -->  Gpredict SGP4 Doppler NCO (Zero PLL Lock-Loss)  -->  "
            "SatDump psk_demod (QPSK 72k / OQPSK 72k / OQPSK 80k)  -->  "
            "Viterbi + Differential/NRZ-M + CCSDS Deframer + Reed-Solomon(255,223)  -->  "
            "MSU-MR Image & RGB Composite Processor.");
        ImGui::Spacing();
        ImGui::TextDisabled("Press 'Start Reception' for live RTL-SDR decoding, or 'Process Baseband...' for an IQ recording.");
    }

    void MeteorReceiver::parseModuleStatsLocked(const nlohmann::json &stats_json, PipelineTelemetry &tel)
    {
        if (!stats_json.is_object())
            return;

        for (auto it = stats_json.begin(); it != stats_json.end(); ++it)
        {
            const auto &v = it.value();
            if (!v.is_object())
                continue;

            if (v.contains("snr") && v["snr"].is_number())
            {
                tel.has_snr = true;
                tel.snr_db = v["snr"].get<float>();
            }
            if (v.contains("peak_snr") && v["peak_snr"].is_number())
                tel.peak_snr_db = v["peak_snr"].get<float>();
            if (v.contains("freq") && v["freq"].is_number())
                tel.demod_freq_hz = v["freq"].get<float>();

            if (v.contains("viterbi_ber") && v["viterbi_ber"].is_number())
            {
                tel.has_viterbi = true;
                tel.viterbi_ber = v["viterbi_ber"].get<float>();
            }
            if (v.contains("viterbi_lock"))
            {
                tel.has_viterbi = true;
                bool locked = false;
                if (v["viterbi_lock"].is_boolean())
                    locked = v["viterbi_lock"].get<bool>();
                else if (v["viterbi_lock"].is_number())
                    locked = (v["viterbi_lock"].get<int>() != 0);
                tel.viterbi_state = locked ? "SYNCED" : "NOSYNC";
            }
            else if (v.contains("viterbi_state") && v["viterbi_state"].is_string())
            {
                tel.has_viterbi = true;
                tel.viterbi_state = v["viterbi_state"].get<std::string>();
            }

            if (v.contains("deframer_lock"))
            {
                tel.has_deframer = true;
                bool locked = false;
                if (v["deframer_lock"].is_boolean())
                    locked = v["deframer_lock"].get<bool>();
                else if (v["deframer_lock"].is_number())
                    locked = (v["deframer_lock"].get<int>() != 0);
                tel.deframer_state = locked ? "SYNCED" : "NOSYNC";
            }
            else if (v.contains("deframer_state") && v["deframer_state"].is_string())
            {
                tel.has_deframer = true;
                tel.deframer_state = v["deframer_state"].get<std::string>();
            }

            if (v.contains("rs_avg"))
            {
                if (v["rs_avg"].is_array())
                {
                    tel.has_rs = true;
                    tel.rs_count = std::min(4, static_cast<int>(v["rs_avg"].size()));
                    for (int i = 0; i < tel.rs_count; ++i)
                        if (v["rs_avg"][i].is_number())
                            tel.rs_errors[i] = static_cast<int>(std::lround(v["rs_avg"][i].get<double>()));
                }
                else if (v["rs_avg"].is_number())
                {
                    tel.has_rs = true;
                    int avg_e = static_cast<int>(std::lround(v["rs_avg"].get<double>()));
                    tel.rs_count = 4;
                    for (int i = 0; i < 4; ++i)
                        tel.rs_errors[i] = avg_e;
                }
            }
            if (v.contains("total_cadus") && v["total_cadus"].is_number_unsigned())
                tel.total_cadus = v["total_cadus"].get<uint64_t>();
        }
    }

    PipelineTelemetry MeteorReceiver::getTelemetry()
    {
        if (pipeline_running_)
        {
            double now = GpredictTracker::nowUnixSeconds();
            if ((now - last_stats_poll_) >= 0.08)
            {
                last_stats_poll_ = now;
                std::lock_guard<std::mutex> pl(pipeline_mtx_);
                if (live_pipeline_)
                {
                    live_pipeline_->updateModuleStats();
                    std::lock_guard<std::mutex> tl(tel_mtx_);
                    parseModuleStatsLocked(live_pipeline_->stats, telemetry_);

                    // Extract exact live 4-dot constellation, soft bits, per-block RS errors, and deframer state
                    telemetry_.has_demod_constellation = false;
                    for (const auto &mod : live_pipeline_->modules)
                    {
                        if (!mod) continue;
                        std::string id = mod->getIDM();
                        if (id == "ccsds_conv_concat_decoder")
                            CcsdsModuleInspector::extract(mod.get(), telemetry_);
                    }

                    // Live CADU count from the active output .cadu file (1024 bytes per Meteor CCSDS CADU)
                    if (!active_output_dir_.empty() && !active_pipeline_.name.empty())
                    {
                        std::error_code ec;
                        fs::path cadu_p = fs::path(active_output_dir_) / (active_pipeline_.name + ".cadu");
                        uint64_t sz = fs::file_size(cadu_p, ec);
                        if (!ec && sz > 0)
                            telemetry_.total_cadus = sz / 1024ULL;
                    }
                    return telemetry_;
                }
            }
        }
        else if (offline_running_)
        {
            double now = GpredictTracker::nowUnixSeconds();
            if ((now - last_stats_poll_) >= 0.10)
            {
                last_stats_poll_ = now;
                std::lock_guard<std::mutex> ol(*offline_modules_mtx_);
                nlohmann::json combined = nlohmann::json::object();
                for (size_t i = 0; i < offline_modules_->size(); ++i)
                    combined[std::to_string(i)] = (*offline_modules_)[i]->module_stats;
                std::lock_guard<std::mutex> tl(tel_mtx_);
                parseModuleStatsLocked(combined, telemetry_);
                return telemetry_;
            }
        }
        std::lock_guard<std::mutex> tl(tel_mtx_);
        return telemetry_;
    }

    void MeteorReceiver::scanProductsDirectory(const std::string &dir_path)
    {
        if (dir_path.empty() || !fs::exists(dir_path))
            return;

        std::vector<DecodedProduct> found;
        try
        {
            for (const auto &entry : fs::recursive_directory_iterator(dir_path))
            {
                if (!entry.is_regular_file())
                    continue;
                std::string ext = toLowerCopy(entry.path().extension().string());
                if (ext != ".png" && ext != ".jpg" && ext != ".jpeg")
                    continue;

                std::string rel = fs::relative(entry.path(), dir_path).generic_string();
                DecodedProduct p;
                p.full_path = entry.path().string();
                p.name = entry.path().filename().string();
                p.category = entry.path().parent_path().filename().string();
                p.priority = scoreProductPriority(rel, p.is_primary, p.display_name);
                found.push_back(std::move(p));
            }
        }
        catch (...)
        {
        }

        std::sort(found.begin(), found.end(), [](const DecodedProduct &a, const DecodedProduct &b) {
            if (a.priority != b.priority)
                return a.priority > b.priority;
            return a.name < b.name;
        });

        // Ensure at least a few items are marked primary if none matched standard names
        bool any_primary = false;
        for (const auto &p : found)
            if (p.is_primary) { any_primary = true; break; }
        if (!any_primary)
        {
            for (size_t i = 0; i < std::min<size_t>(6, found.size()); ++i)
                found[i].is_primary = true;
        }

        {
            std::lock_guard<std::mutex> lock(products_mtx_);
            products_ = std::move(found);
            last_output_dir_ = dir_path;
            selected_product_idx_ = -1;
        }

        if (!products_.empty())
        {
            selectProduct(0);
            appendLog("Loaded " + std::to_string(products_.size()) + " decoded Meteor image product(s)");
        }
    }

    bool MeteorReceiver::decodeCaduDirectory(const std::string &dir_path, const AppConfig &cfg)
    {
        if (dir_path.empty() || !fs::exists(dir_path) || finalizing_products_ || offline_running_)
            return false;

        std::string cadu_file;
        std::string detected_pipe = cfg.selected_pipeline;
        try
        {
            for (const auto &entry : fs::directory_iterator(dir_path))
            {
                if (entry.is_regular_file() && toLowerCopy(entry.path().extension().string()) == ".cadu" && entry.file_size() > 0)
                {
                    cadu_file = entry.path().string();
                    std::string stem = entry.path().stem().string();
                    if (satdump::getPipelineFromName(stem).has_value())
                        detected_pipe = stem;
                    break;
                }
            }
        }
        catch (...)
        {
            return false;
        }

        if (cadu_file.empty())
            return false;

        auto pipe_opt = satdump::getPipelineFromName(detected_pipe);
        if (!pipe_opt.has_value())
            return false;

        appendLog("Found CADU without PNGs -> running SatDump MSU-MR decoder on " + fs::path(cadu_file).filename().string());
        nlohmann::json params = buildPipelineParameters(cfg, cfg.samplerate);
        runCaduToProductsAsync(pipe_opt.value(), cadu_file, dir_path, params);
        return true;
    }

    bool MeteorReceiver::selectProduct(int index)
    {
        std::string path;
        {
            std::lock_guard<std::mutex> lock(products_mtx_);
            if (index < 0 || index >= static_cast<int>(products_.size()))
                return false;
            selected_product_idx_ = index;
            path = products_[index].full_path;
        }

        if (headless_ || !image_view_)
            return true;

        try
        {
            image::Image img;
            image::load_img(img, path);
            if (img.size() > 0)
            {
                selected_img_w_ = static_cast<int>(img.width());
                selected_img_h_ = static_cast<int>(img.height());
                image_view_->update(img);
                return true;
            }
        }
        catch (const std::exception &e)
        {
            appendLog(std::string("Failed to load image ") + path + ": " + e.what());
        }
        return false;
    }

    void MeteorReceiver::drawSelectedProduct(ImVec2 size)
    {
        if (image_view_ && selected_product_idx_ >= 0)
        {
            image_view_->draw(size);
        }
        else
        {
            ImGui::BeginChild("EmptyProd", size, true);
            ImGui::Spacing();
            ImGui::TextDisabled("No decoded Meteor image loaded yet.");
            ImGui::Spacing();
            ImGui::TextWrapped("Decoded MSU-MR imagery and SatDump RGB composites (221, 321, 124, MCIR, MSA, Filled) will appear here automatically after a live pass or offline baseband decode.");
            ImGui::EndChild();
        }
    }

    std::string MeteorReceiver::getLastOutputDirectory() const
    {
        return last_output_dir_;
    }
}
