#pragma once

#include <string>
#include <vector>
#include <cstdint>

namespace meteortrack
{
    struct MeteorSatellitePreset
    {
        int norad_id;
        std::string name;
        std::string default_pipeline;
        double default_freq_hz;
        std::string description;
    };

    struct MeteorPipelinePreset
    {
        std::string id;
        std::string label;
        std::string modulation;
        int symbolrate;
        double default_freq_hz;
        double backup_freq_hz;
        uint64_t default_samplerate;
    };

    enum class DopplerMode
    {
        BasebandNCO = 0,   // Phase-coherent NCO shift via SatDump FreqShiftBlock (no PLL lock loss!)
        HardwareRetune = 1, // Retune RTL-SDR hardware frequency when shift exceeds threshold
        Disabled = 2
    };

    struct AppConfig
    {
        // Observer QTH (defaults to Athens, Greece)
        std::string qth_name = "Athens";
        double qth_lat_deg = 37.9838;
        double qth_lon_deg = 23.7275;
        double qth_alt_m = 100.0;

        // Selected Meteor satellite & pipeline
        int selected_norad = 59051; // METEOR-M2 4
        std::string selected_pipeline = "meteor_m2-x_lrpt";
        std::string satellite_number_override = "Auto";
        bool rs_usecheck = true;
        bool fill_missing = true;

        // RF / SDR settings
        double nominal_freq_hz = 137900000.0;
        uint64_t samplerate = 1024000;
        double dc_offset_hz = 50000.0; // Offset HW tune by -50 kHz so LO stays outside Meteor passband
        bool use_dc_offset = true;
        bool dc_block = true;          // Real-time IIR IQ DC blocker (eliminates center DC spike!)

        // Gpredict Doppler mitigation
        DopplerMode doppler_mode = DopplerMode::BasebandNCO;
        double hw_retune_step_hz = 100.0;
        double min_pass_el_deg = 5.0;
        bool auto_record_on_aos = false;
        double aos_record_el_deg = 5.0;

        // Spectrum / Waterfall UI
        float fft_min_db = -85.0f;
        float fft_max_db = -10.0f;
        int fft_size = 2048;
        int fft_rate = 25;
        int colormap_index = 0; // 0=turbo, 1=gqrx, 2=viridis, 3=classic

        // Paths
        std::string output_root = "captures";
        std::string tle_cache_file = "meteor_tles.txt";
        std::string satdump_root = SATDUMP_SDK_ROOT;

        bool load(const std::string &path = "meteortrack_config.json");
        bool save(const std::string &path = "meteortrack_config.json") const;
    };

    const std::vector<MeteorSatellitePreset> &getMeteorSatellitePresets();
    const std::vector<MeteorPipelinePreset> &getMeteorPipelinePresets();
    const MeteorPipelinePreset *findMeteorPipelinePreset(const std::string &id);
}
