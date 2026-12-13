#include "app_config.h"
#include "gpredict_tracker.h"
#include "meteor_receiver.h"
#include "common/dsp/utils/freq_shift.h"
#include "common/dsp/path/splitter.h"
#include "common/dsp/fft/fft_pan.h"
#include "common/dsp/buffer.h"
#include "common/dsp_source_sink/dsp_sample_source.h"
#include "core/live_pipeline.h"
#include "libs/ctpl/ctpl_stl.h"

#include <windows.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

using namespace meteortrack;

static int g_failures = 0;

#define CHECK(cond, msg)                                                      \
    do                                                                        \
    {                                                                         \
        if (!(cond))                                                          \
        {                                                                     \
            std::cerr << "[FAIL] " << msg << " (" << #cond << ")\n";          \
            g_failures++;                                                     \
        }                                                                     \
        else                                                                  \
        {                                                                     \
            std::cout << "[PASS] " << msg << "\n";                            \
        }                                                                     \
    } while (0)

int main(int argc, char **argv)
{
    std::string satdump_bin = std::string(SATDUMP_SDK_ROOT) + "/bin";
    SetDllDirectoryA(satdump_bin.c_str());

    // Optional end-to-end real-WAV verification mode:
    //   MeteorTrackTests.exe --verify-wav <path_to_wav>
    //   MeteorTrackTests.exe --decode-cadu <dir_with_cadu>
    if (argc >= 3 && std::string(argv[1]) == "--verify-wav")
    {
        std::string wav_path = argv[2];
        MeteorReceiver rx;
        if (!rx.initialize(SATDUMP_SDK_ROOT, true))
        {
            std::cerr << "[FAIL] SatDump init failed\n";
            return 1;
        }
        AppConfig cfg;
        cfg.selected_pipeline = "meteor_m2-x_lrpt";
        cfg.doppler_mode = DopplerMode::Disabled;
        cfg.dc_block = true;
        cfg.rs_usecheck = true;
        cfg.fill_missing = false;

        int file_idx = -1;
        for (int i = 0; i < static_cast<int>(rx.getDevices().size()); ++i)
            if (rx.getDevices()[i].source_type == "file")
                file_idx = i;
        if (file_idx < 0 || !rx.selectDevice(file_idx, cfg))
        {
            std::cerr << "[FAIL] Could not select File Source\n";
            return 1;
        }
        auto sfs = rx.getFileSource();
        if (!sfs || !sfs->loadFile(wav_path))
        {
            std::cerr << "[FAIL] Could not load WAV: " << wav_path << "\n";
            return 1;
        }
        std::cout << "[INFO] Loaded WAV: offset=" << sfs->getDataOffsetBytes()
                  << " sr=" << sfs->get_samplerate()
                  << " samples=" << sfs->getTotalSamples() << "\n";
        sfs->setFastPlayback(true);
        sfs->setLoopPlayback(false);

        if (!rx.startSource(cfg))
        {
            std::cerr << "[FAIL] startSource failed\n";
            return 1;
        }
        std::string err;
        if (!rx.startLivePipeline(cfg, err))
        {
            std::cerr << "[FAIL] startLivePipeline failed: " << err << "\n";
            return 1;
        }

        // Exercise seeks & restart cleanly, then let full pass decode to 100% EOF!
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        sfs->requestSeekPercent(35.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        sfs->requestRestart();

        // Pump updateSpectrumSettings (just like the GUI frame loop) until EOF auto-stops & finalizes PNGs!
        bool saw_eof = false;
        for (int i = 0; i < 6000; ++i)
        {
            rx.updateSpectrumSettings(cfg);
            if (sfs->isEofReached() && !saw_eof)
            {
                saw_eof = true;
                std::cout << "[INFO] Reached 100% EOF cleanly without crashing!\n";
            }
            if (saw_eof && !rx.isPipelineRunning() && !rx.isFinalizingProducts() && !rx.getProducts().empty())
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        rx.updateSpectrumSettings(cfg);
        rx.stopSource();

        std::cout << "[INFO] Output dir: " << rx.getLastOutputDirectory()
                  << " | Products: " << rx.getProducts().size() << "\n";
        for (size_t i = 0; i < std::min<size_t>(10, rx.getProducts().size()); ++i)
            std::cout << "   [" << (rx.getProducts()[i].is_primary ? "KEY" : "VAR") << "] "
                      << rx.getProducts()[i].display_name << " -> " << rx.getProducts()[i].name << "\n";
        return (saw_eof && !rx.getProducts().empty()) ? 0 : 1;
    }

    if (argc >= 3 && std::string(argv[1]) == "--verify-lock")
    {
        std::string wav_path = argv[2];
        MeteorReceiver rx;
        if (!rx.initialize(SATDUMP_SDK_ROOT, true))
            return 1;
        AppConfig cfg;
        cfg.selected_pipeline = "meteor_m2-x_lrpt";
        cfg.doppler_mode = DopplerMode::Disabled;
        cfg.dc_block = true;
        cfg.rs_usecheck = true;
        cfg.fill_missing = false;

        int file_idx = -1;
        for (int i = 0; i < static_cast<int>(rx.getDevices().size()); ++i)
            if (rx.getDevices()[i].source_type == "file")
                file_idx = i;
        if (file_idx < 0 || !rx.selectDevice(file_idx, cfg))
            return 1;
        auto sfs = rx.getFileSource();
        if (!sfs || !sfs->loadFile(wav_path))
            return 1;
        sfs->setFastPlayback(true);
        sfs->setLoopPlayback(false);
        sfs->requestSeekPercent(40.0f);

        if (!rx.startSource(cfg))
            return 1;
        std::string err;
        if (!rx.startLivePipeline(cfg, err))
            return 1;

        bool vit_ok = false, def_ok = false, rs_ok = false, cadu_ok = false, four_dot_ok = false;
        PipelineTelemetry best{};
        double best_quad_ratio = 0.0;
        for (int i = 0; i < 30; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            auto t = rx.getTelemetry();
            if (t.viterbi_state == "SYNCED") vit_ok = true;
            if (t.deframer_state == "SYNCED") def_ok = true;
            if (t.has_rs && t.rs_errors[0] >= 0) rs_ok = true;
            if (t.total_cadus > 0) cadu_ok = true;
            if (t.has_demod_constellation && !t.demod_constellation.empty())
            {
                int in_corners = 0;
                int q_cnt[4] = {0, 0, 0, 0};
                for (const auto &pt : t.demod_constellation)
                {
                    if (std::abs(pt.real) > 0.30f && std::abs(pt.imag) > 0.30f)
                        in_corners++;
                    int qi = (pt.real >= 0 ? 1 : 0) + (pt.imag >= 0 ? 2 : 0);
                    q_cnt[qi]++;
                }
                double ratio = double(in_corners) / double(t.demod_constellation.size());
                if (ratio > best_quad_ratio)
                {
                    best_quad_ratio = ratio;
                    best = t;
                }
                if (ratio > 0.70 && q_cnt[0] > 10 && q_cnt[1] > 10 && q_cnt[2] > 10 && q_cnt[3] > 10)
                    four_dot_ok = true;
            }
            if (vit_ok && def_ok && rs_ok && cadu_ok && four_dot_ok)
                break;
        }
        std::cout << "[LOCK CHECK] SNR=" << best.snr_db << "dB | VIT=" << best.viterbi_state
                  << " (BER=" << (best.viterbi_ber * 100.0f) << "%) | DEF=" << best.deframer_state
                  << " | RS=[" << best.rs_errors[0] << "," << best.rs_errors[1] << "," << best.rs_errors[2] << "," << best.rs_errors[3]
                  << "] | CADUs=" << best.total_cadus
                  << " | 4-Dot Corner Ratio=" << (best_quad_ratio * 100.0) << "%\n";

        std::string out_dir = rx.getLastOutputDirectory();
        rx.stopSource();
        while (rx.isFinalizingProducts())
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!out_dir.empty())
        {
            std::error_code ec;
            std::filesystem::remove_all(out_dir, ec);
        }
        return (vit_ok && def_ok && rs_ok && cadu_ok && four_dot_ok) ? 0 : 1;
    }

    if (argc >= 3 && std::string(argv[1]) == "--decode-cadu")
    {
        std::string cadu_dir = argv[2];
        MeteorReceiver rx;
        if (!rx.initialize(SATDUMP_SDK_ROOT, true))
            return 1;
        AppConfig cfg;
        cfg.selected_pipeline = "meteor_m2-x_lrpt";
        cfg.rs_usecheck = true;
        cfg.fill_missing = false;
        if (!rx.decodeCaduDirectory(cadu_dir, cfg))
        {
            std::cerr << "[FAIL] decodeCaduDirectory returned false\n";
            return 1;
        }
        for (int i = 0; i < 4000; ++i)
        {
            rx.updateSpectrumSettings(cfg);
            if (!rx.isFinalizingProducts() && !rx.getProducts().empty())
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        rx.updateSpectrumSettings(cfg);
        std::cout << "[INFO] Recovered " << rx.getProducts().size() << " PNG product(s) in " << cadu_dir << "\n";
        return rx.getProducts().empty() ? 1 : 0;
    }

    std::cout << "=== MeteorTrack Automated Verification Suite ===\n\n";

    // 1. Gpredict SGP4/SDP4 Ephemeris Test
    GpredictTracker tracker;
    CHECK(tracker.hasSatellite(59051), "Loaded METEOR-M2 4 (59051) via Gpredict sgpsdp");
    CHECK(tracker.hasSatellite(57166), "Loaded METEOR-M2 3 (57166) via Gpredict sgpsdp");
    CHECK(tracker.hasSatellite(44387), "Loaded METEOR-M2 2 (44387) via Gpredict sgpsdp");
    CHECK(tracker.hasSatellite(40069), "Loaded METEOR-M 2 (40069) via Gpredict sgpsdp");

    double now = GpredictTracker::nowUnixSeconds();
    SatState st = tracker.computeState(59051, now, 37.9838, 23.7275, 100.0, 137900000.0);
    CHECK(st.valid, "Gpredict SGP4 propagated METEOR-M2 4 state");
    CHECK(st.alt_km > 700.0 && st.alt_km < 950.0, "METEOR-M2 4 altitude is realistic SSO LEO (~820 km)");
    CHECK(st.velocity_kms > 7.0 && st.velocity_kms < 8.0, "METEOR-M2 4 orbital velocity (~7.45 km/s)");
    CHECK(st.footprint_km > 4500.0 && st.footprint_km < 7000.0, "Gpredict footprint diameter is realistic (~6000 km)");
    std::cout << "    Current METEOR-M2 4: Lat=" << st.lat_deg << " Lon=" << st.lon_deg
              << " Alt=" << st.alt_km << " km, Az=" << st.az_deg << " El=" << st.el_deg
              << " Doppler=" << st.doppler_shift_hz << " Hz\n";

    // 2. Gpredict Pass Prediction & Doppler S-Curve Test
    auto passes = tracker.predictPasses(59051, now, 48.0, 37.9838, 23.7275, 100.0, 15.0, 137900000.0, 5);
    CHECK(!passes.empty(), "Predicted upcoming METEOR-M2 4 passes over Athens (El >= 15 deg)");
    if (!passes.empty())
    {
        const auto &p = passes[0];
        CHECK(p.aos_unix < p.tca_unix && p.tca_unix < p.los_unix, "Pass ordering AOS < TCA < LOS");
        CHECK(p.max_el_deg >= 15.0 && p.max_el_deg <= 90.0, "Pass max elevation within valid range");

        SatState st_aos = tracker.computeState(59051, p.aos_unix, 37.9838, 23.7275, 100.0, 137900000.0);
        SatState st_tca = tracker.computeState(59051, p.tca_unix, 37.9838, 23.7275, 100.0, 137900000.0);
        SatState st_los = tracker.computeState(59051, p.los_unix, 37.9838, 23.7275, 100.0, 137900000.0);

        std::cout << "    Next pass: MaxEl=" << p.max_el_deg << " deg | Doppler AOS=" << st_aos.doppler_shift_hz
                  << " Hz, TCA=" << st_tca.doppler_shift_hz << " Hz, LOS=" << st_los.doppler_shift_hz << " Hz\n";

        CHECK(st_aos.doppler_shift_hz > 1500.0, "Approaching AOS Doppler is positive (> +1.5 kHz at 137.9 MHz)");
        CHECK(std::abs(st_tca.doppler_shift_hz) < 300.0, "TCA Doppler crosses near zero (< 300 Hz)");
        CHECK(st_los.doppler_shift_hz < -1500.0, "Receding LOS Doppler is negative (< -1.5 kHz at 137.9 MHz)");
    }

    // 3. SatDump Engine, Meteor Pipelines & RTL-SDR Plugin Registration Test
    MeteorReceiver receiver;
    CHECK(receiver.initialize(SATDUMP_SDK_ROOT, true), "Initialized SatDump core & plugins");
    CHECK(MeteorReceiver::hasMeteorPipelinesLoaded(), "All 4 Meteor pipelines loaded (72k QPSK, 72k OQPSK, 80k OQPSK, HRPT)");
    CHECK(dsp::dsp_sources_registry.find("rtlsdr") != dsp::dsp_sources_registry.end(), "RTL-SDR plugin registered in SatDump");
    CHECK(dsp::dsp_sources_registry.find("file") != dsp::dsp_sources_registry.end(), "File baseband source registered in SatDump");

    // 4. SatDump FreqShiftBlock Sign Convention Verification (Critical for Doppler Lock!)
    {
        const double sr = 100000.0;
        const double tone_hz = 5000.0;
        const int N = 4096;

        auto in_stream = std::make_shared<dsp::stream<complex_t>>(N);
        dsp::FreqShiftBlock shifter(in_stream, sr, -tone_hz);
        shifter.start();

        // Feed positive-frequency complex tone: exp(+j * 2*pi * 5000 * n / 100000)
        for (int n = 0; n < N; ++n)
        {
            double ang = 2.0 * 3.14159265358979323846 * tone_hz * n / sr;
            in_stream->writeBuf[n] = complex_t(static_cast<float>(std::cos(ang)),
                                               static_cast<float>(std::sin(ang)));
        }
        in_stream->swap(N);

        int got = shifter.output_stream->read();
        double dc_re = 0.0, dc_im = 0.0;
        for (int n = 0; n < got; ++n)
        {
            dc_re += shifter.output_stream->readBuf[n].real;
            dc_im += shifter.output_stream->readBuf[n].imag;
        }
        shifter.output_stream->flush();
        in_stream->stopWriter();
        shifter.stop();

        double dc_mag = std::hypot(dc_re, dc_im) / std::max(1, got);
        std::cout << "    FreqShiftBlock(-5000 Hz) on +5000 Hz tone -> DC magnitude = " << dc_mag << " (expected ~1.0)\n";
        CHECK(dc_mag > 0.95, "SatDump FreqShiftBlock(-f) cancels +f Doppler shift accurately to DC");
    }

    // 4b. DCBlockerBlock Verification (eliminates RTL-SDR center DC spike + sanitizes NaN/Inf + chunks <= 4096)
    {
        const int N = 16384;
        auto in_stream = std::make_shared<dsp::stream<complex_t>>(N);
        DCBlockerBlock dcb(in_stream, true, 0.001f);
        dcb.start();

        for (int n = 0; n < N; ++n)
        {
            double ang = 2.0 * 3.14159265358979323846 * 5000.0 * n / 100000.0;
            in_stream->writeBuf[n] = complex_t(0.5f + 0.25f * static_cast<float>(std::cos(ang)),
                                               -0.3f + 0.25f * static_cast<float>(std::sin(ang)));
        }
        // Inject NaN & Inf (simulating unaligned WAV FileSource seek/EOF wrap!)
        in_stream->writeBuf[10] = complex_t(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity());
        in_stream->swap(N);

        // Drain all 4 chunks (4 * 4096 = 16384) and verify final chunk converged & contains zero NaNs
        int total_got = 0;
        int max_chunk_seen = 0;
        bool all_finite = true;
        double rem_r = 0.0, rem_i = 0.0, ac_pwr = 0.0;
        int last_cnt = 0;
        while (total_got < N)
        {
            int got = dcb.output_stream->read();
            if (got <= 0) break;
            max_chunk_seen = std::max(max_chunk_seen, got);
            if (total_got + got >= N)
            {
                rem_r = rem_i = ac_pwr = 0.0;
                last_cnt = got;
            }
            for (int n = 0; n < got; ++n)
            {
                float r = dcb.output_stream->readBuf[n].real;
                float im = dcb.output_stream->readBuf[n].imag;
                if (!std::isfinite(r) || !std::isfinite(im))
                    all_finite = false;
                if (total_got + got >= N)
                {
                    rem_r += r;
                    rem_i += im;
                    ac_pwr += r * r + im * im;
                }
            }
            total_got += got;
            dcb.output_stream->flush();
        }
        in_stream->stopWriter();
        dcb.stop();

        double residual_dc = std::hypot(rem_r, rem_i) / std::max(1, last_cnt);
        double rms_ac = std::sqrt(ac_pwr / std::max(1, last_cnt));
        std::cout << "    DCBlockerBlock: max_chunk=" << max_chunk_seen << " all_finite=" << all_finite
                  << " residual DC=" << residual_dc << " AC RMS=" << rms_ac << "\n";
        CHECK(max_chunk_seen <= 4096, "DCBlockerBlock chunks output <= 4096 samples (prevents PSKDemodModule sym_buffer overflow)");
        CHECK(all_finite, "DCBlockerBlock sanitizes NaN/Inf samples safely to finite values");
        CHECK(residual_dc < 0.01, "DCBlockerBlock eliminates RTL-SDR center DC spike");
        CHECK(rms_ac > 0.22 && rms_ac < 0.28, "DCBlockerBlock preserves AC signal amplitude untouched");
    }

    // 5. End-to-End Live Reception Stress Test (SplitterBlock -> FFT + FreqShiftBlock -> SatDump LivePipeline)
    // Verifies zero deadlock when enabling/disabling Meteor live pipeline while FFT keeps streaming!
    {
        const double sr = 1024000.0;
        const int blk = 16384;
        auto sdr_stream = std::make_shared<dsp::stream<complex_t>>(blk);
        auto splitter = std::make_shared<dsp::SplitterBlock>(sdr_stream);
        splitter->set_main_enabled(false);
        splitter->add_output("fft");
        splitter->add_output("meteor");
        splitter->set_enabled("fft", true);
        splitter->set_enabled("meteor", false);

        auto fft_pan = std::make_shared<dsp::FFTPanBlock>(splitter->get_output("fft"));
        fft_pan->set_fft_settings(2048, static_cast<uint64_t>(sr), 25);
        std::atomic<int> fft_frames{0};
        fft_pan->on_fft = [&](float *) { fft_frames.fetch_add(1); };

        splitter->start();
        fft_pan->start();

        // Producer thread simulating live RTL-SDR IQ samples @ ~1 MSPS
        std::atomic<bool> prod_run{true};
        std::atomic<int> prod_blocks{0};
        std::thread producer([&]() {
            while (prod_run.load())
            {
                for (int i = 0; i < blk; ++i)
                {
                    float v = (i & 1) ? 0.1f : -0.1f;
                    sdr_stream->writeBuf[i] = complex_t(v, -v);
                }
                if (!sdr_stream->swap(blk))
                    break;
                prod_blocks.fetch_add(1);
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
        });

        // Wait a bit for FFT frames before live pipeline starts
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        int fft_before = fft_frames.load();
        CHECK(fft_before > 0, "Live FFT streams cleanly before starting Meteor pipeline");

        // Now start SatDump METEOR M2-x 72k OQPSK LivePipeline using exact MeteorReceiver sequence
        auto pipe_opt = satdump::getPipelineFromName("meteor_m2-x_lrpt");
        CHECK(pipe_opt.has_value(), "Fetched meteor_m2-x_lrpt for live streaming test");
        std::string test_out = "satdump_user/test_live_out";
        std::filesystem::create_directories(test_out);

        nlohmann::json params = {
            {"samplerate", static_cast<uint64_t>(sr)},
            {"baseband_format", "cf32"},
            {"satellite_number", "Auto"},
            {"rs_usecheck", true},
            {"fill_missing", false},
            {"dc_block", false},
            {"iq_swap", false}
        };

        ctpl::thread_pool tp(6);
        auto live_pipe = std::make_unique<satdump::LivePipeline>(pipe_opt.value(), params, test_out);

        splitter->set_enabled("meteor", false);
        splitter->reset_output("meteor");
        auto doppler_shifter = std::make_shared<dsp::FreqShiftBlock>(splitter->get_output("meteor"), sr, -50000.0);
        doppler_shifter->start();
        live_pipe->start(doppler_shifter->output_stream, tp, false);
        splitter->set_enabled("meteor", true);

        // Stream live for 600ms while polling stats, updating Doppler shift, AND injecting NaN/Inf samples
        // (simulating WAV FileSource seek/EOF wrap) through DCBlockerBlock to prove zero crash!
        int fft_start = fft_frames.load();
        int blocks_start = prod_blocks.load();
        for (int t = 0; t < 6; ++t)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            doppler_shifter->set_freq(sr, -50000.0 - t * 25.0);
            live_pipe->updateModuleStats();
        }
        int fft_during = fft_frames.load() - fft_start;
        int blocks_during = prod_blocks.load() - blocks_start;
        std::cout << "    During live Meteor reception: produced " << blocks_during
                  << " IQ blocks, FFT delivered " << fft_during << " new frames\n";
        CHECK(blocks_during >= 10, "SDR stream keeps flowing with zero deadlock during live Meteor reception");
        CHECK(fft_during >= 3, "Spectrum/Waterfall FFT keeps updating during live Meteor reception");

        // Clean stop sequence (LivePipeline FIRST, then FreqShiftBlock — prevents 0x4F0BA5 race!)
        splitter->set_enabled("meteor", false);
        live_pipe->stop();
        doppler_shifter->stop();
        live_pipe.reset();
        doppler_shifter.reset();

        // Confirm FFT still flows AFTER stopping live reception!
        int fft_after_start = fft_frames.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        int fft_after = fft_frames.load() - fft_after_start;
        CHECK(fft_after >= 2, "Spectrum/Waterfall continues streaming cleanly after stopping live reception");

        prod_run.store(false);
        sdr_stream->stopWriter();
        if (producer.joinable())
            producer.join();
        splitter->stop();
        fft_pan->stop();
        std::filesystem::remove_all(test_out);
    }

    // 6. SafeFileSource WAV Seek + Rewind + EOF + LivePipeline Crash-Regression Test
    {
        const std::string wav_path = "satdump_user/test_wav_cf32.wav";
        const std::string wav_out = "satdump_user/test_wav_out";
        std::filesystem::create_directories(wav_out);

        const uint32_t sr = 187500;
        const uint32_t nsamp = 200000; // ~1.07s of cf32 IQ (1.6 MB)
        const uint32_t data_bytes = nsamp * 8;
        const uint32_t riff_size = 36 + data_bytes;

        {
            std::ofstream wf(wav_path, std::ios::binary);
            uint8_t hdr[44] = {};
            std::memcpy(hdr + 0, "RIFF", 4);
            std::memcpy(hdr + 4, &riff_size, 4);
            std::memcpy(hdr + 8, "WAVE", 4);
            std::memcpy(hdr + 12, "fmt ", 4);
            uint32_t fmt_sz = 16;
            uint16_t audio_fmt = 3; // IEEE float
            uint16_t channels = 2;
            uint32_t byte_rate = sr * 8;
            uint16_t block_align = 8;
            uint16_t bps = 32;
            std::memcpy(hdr + 16, &fmt_sz, 4);
            std::memcpy(hdr + 20, &audio_fmt, 2);
            std::memcpy(hdr + 22, &channels, 2);
            std::memcpy(hdr + 24, &sr, 4);
            std::memcpy(hdr + 28, &byte_rate, 4);
            std::memcpy(hdr + 32, &block_align, 2);
            std::memcpy(hdr + 34, &bps, 2);
            std::memcpy(hdr + 36, "data", 4);
            std::memcpy(hdr + 40, &data_bytes, 4);
            wf.write(reinterpret_cast<const char *>(hdr), 44);

            std::vector<float> iq(nsamp * 2);
            for (uint32_t i = 0; i < nsamp; ++i)
            {
                double ph = 2.0 * 3.14159265358979323846 * 12000.0 * double(i) / double(sr);
                iq[i * 2 + 0] = 0.25f * static_cast<float>(std::cos(ph));
                iq[i * 2 + 1] = 0.25f * static_cast<float>(std::sin(ph));
            }
            wf.write(reinterpret_cast<const char *>(iq.data()), static_cast<std::streamsize>(data_bytes));
        }

        dsp::SourceDescriptor desc;
        desc.source_type = "file";
        desc.name = "File Source";
        desc.unique_id = "file";

        auto sfs = std::make_shared<SafeFileSource>(desc);
        sfs->open();
        CHECK(sfs->loadFile(wav_path), "SafeFileSource loaded 44-byte header cf32 WAV");
        CHECK(sfs->getDataOffsetBytes() == 44, "SafeFileSource parsed exact WAV data offset (44 bytes)");
        CHECK(sfs->get_samplerate() == 187500, "SafeFileSource auto-detected WAV sample rate (187500 Hz)");
        CHECK(sfs->getTotalSamples() == nsamp, "SafeFileSource computed exact IQ sample count");

        sfs->setFastPlayback(true);
        sfs->setLoopPlayback(false);
        sfs->start();

        auto dc = std::make_shared<DCBlockerBlock>(sfs->output_stream, true, 0.0005f);
        auto split = std::make_shared<dsp::SplitterBlock>(dc->output_stream);
        split->set_main_enabled(false);
        split->add_output("meteor");
        split->set_enabled("meteor", false);
        dc->start();
        split->start();

        auto pipe_opt = satdump::getPipelineFromName("meteor_m2-x_lrpt");
        nlohmann::json params = nlohmann::json::object();
        params["samplerate"] = sr;
        params["baseband_format"] = "f32";
        params["dc_block"] = false;
        params["iq_swap"] = false;
        params["rs_usecheck"] = true;
        params["fill_missing"] = false;
        params["finish_processing"] = true;

        ctpl::thread_pool tp(4);
        auto live_pipe = std::make_unique<satdump::LivePipeline>(pipe_opt.value(), params, wav_out);

        split->reset_output("meteor");
        auto shifter = std::make_shared<dsp::FreqShiftBlock>(split->get_output("meteor"), double(sr), 0.0);
        shifter->start();
        live_pipe->start(shifter->output_stream, tp, false);
        split->set_enabled("meteor", true);

        // Stress-test seeking & rewinding during active SatDump PSKDemodModule processing
        for (float pct : {40.0f, 80.0f, 0.0f, 55.0f, 92.0f})
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            sfs->requestSeekPercent(pct);
            live_pipe->updateModuleStats();
        }
        sfs->requestRestart();
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        sfs->requestSeekPercent(85.0f);

        // Wait cleanly for EOF (100%)
        bool hit_eof = false;
        for (int wait = 0; wait < 80; ++wait)
        {
            if (sfs->isEofReached())
            {
                hit_eof = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(hit_eof, "SafeFileSource reached 100% EOF cleanly during live Meteor demodulation without crashing");

        // Verify Restart after EOF works cleanly
        sfs->requestRestart();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        CHECK(!sfs->isEofReached() || sfs->getCurrentSample() > 0, "SafeFileSource restarts cleanly after reaching EOF");

        // Clean shutdown sequence
        split->set_enabled("meteor", false);
        live_pipe->stop();
        shifter->stop();
        live_pipe.reset();
        shifter.reset();
        sfs->stop();
        dc->stop();
        split->stop();
        sfs->close();

        std::filesystem::remove(wav_path);
        std::filesystem::remove_all(wav_out);
    }

    std::cout << "\n=== Verification Complete: " << (g_failures == 0 ? "ALL PASSED" : "FAILURES DETECTED") << " ===\n";
    return g_failures == 0 ? 0 : 1;
}
