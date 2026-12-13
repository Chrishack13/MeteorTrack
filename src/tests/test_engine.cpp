#include "app_config.h"
#include "gpredict_tracker.h"
#include "meteor_receiver.h"
#include "common/dsp/utils/freq_shift.h"
#include "common/dsp/buffer.h"
#include "common/dsp_source_sink/dsp_sample_source.h"

#include <windows.h>
#include <cmath>
#include <complex>
#include <iostream>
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

    std::cout << "\n=== Verification Complete: " << (g_failures == 0 ? "ALL PASSED" : "FAILURES DETECTED") << " ===\n";
    return g_failures == 0 ? 0 : 1;
}
