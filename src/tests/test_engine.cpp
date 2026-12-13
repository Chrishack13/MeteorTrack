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
#include <filesystem>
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

int main()
{
    std::string satdump_bin = std::string(SATDUMP_SDK_ROOT) + "/bin";
    SetDllDirectoryA(satdump_bin.c_str());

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

    // 4b. DCBlockerBlock Verification (eliminates RTL-SDR center DC spike)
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
        in_stream->swap(N);

        int got = dcb.output_stream->read();
        // Measure residual DC on second half (after IIR converges)
        double rem_r = 0.0, rem_i = 0.0, ac_pwr = 0.0;
        int start = got / 2;
        int cnt = std::max(1, got - start);
        for (int n = start; n < got; ++n)
        {
            float r = dcb.output_stream->readBuf[n].real;
            float im = dcb.output_stream->readBuf[n].imag;
            rem_r += r;
            rem_i += im;
            ac_pwr += r * r + im * im;
        }
        dcb.output_stream->flush();
        in_stream->stopWriter();
        dcb.stop();

        double residual_dc = std::hypot(rem_r, rem_i) / cnt;
        double rms_ac = std::sqrt(ac_pwr / cnt);
        std::cout << "    DCBlockerBlock: input DC=0.583 -> residual DC=" << residual_dc
                  << ", preserved AC RMS=" << rms_ac << " (expected ~0.25)\n";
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

        // Stream live for 600ms while polling stats & updating Doppler shift!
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

        // Clean stop sequence
        splitter->set_enabled("meteor", false);
        doppler_shifter->stop();
        live_pipe->stop();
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

    std::cout << "\n=== Verification Complete: " << (g_failures == 0 ? "ALL PASSED" : "FAILURES DETECTED") << " ===\n";
    return g_failures == 0 ? 0 : 1;
}
