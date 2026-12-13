#include "app_config.h"
#include "nlohmann/json.hpp"
#include <fstream>
#include <filesystem>

namespace meteortrack
{
    const std::vector<MeteorSatellitePreset> &getMeteorSatellitePresets()
    {
        static const std::vector<MeteorSatellitePreset> presets = {
            {59051, "METEOR-M2 4", "meteor_m2-x_lrpt", 137900000.0, "Active VHF LRPT 72k/80k OQPSK (137.9 / 137.1 MHz)"},
            {57166, "METEOR-M2 3", "meteor_m2-x_lrpt", 137900000.0, "Active VHF LRPT 72k/80k OQPSK (137.9 / 137.1 MHz)"},
            {44387, "METEOR-M2 2", "meteor_m2-x_lrpt", 137900000.0, "METEOR-M2-2 LRPT OQPSK / HRPT"},
            {40069, "METEOR-M 2",  "meteor_m2_lrpt",   137100000.0, "Legacy METEOR-M2 LRPT 72k QPSK (137.1 / 137.9 MHz)"}
        };
        return presets;
    }

    const std::vector<MeteorPipelinePreset> &getMeteorPipelinePresets()
    {
        static const std::vector<MeteorPipelinePreset> presets = {
            {"meteor_m2-x_lrpt",     "METEOR M2-x LRPT 72k (OQPSK)", "OQPSK 72k",  72000,  137900000.0, 137100000.0, 1024000},
            {"meteor_m2-x_lrpt_80k", "METEOR M2-x LRPT 80k (OQPSK)", "OQPSK 80k",  80000,  137900000.0, 137100000.0, 1024000},
            {"meteor_m2_lrpt",       "METEOR M2 LRPT 72k (QPSK)",    "QPSK 72k",   72000,  137100000.0, 137900000.0, 1024000},
            {"meteor_hrpt",          "METEOR HRPT 665.4k (PM L-Band)", "PM 665.4k", 665400, 1700000000.0, 1700000000.0, 2400000}
        };
        return presets;
    }

    const MeteorPipelinePreset *findMeteorPipelinePreset(const std::string &id)
    {
        for (const auto &p : getMeteorPipelinePresets())
            if (p.id == id)
                return &p;
        return nullptr;
    }

    bool AppConfig::load(const std::string &path)
    {
        try
        {
            if (!std::filesystem::exists(path))
                return false;
            std::ifstream ifs(path);
            if (!ifs.is_open())
                return false;
            nlohmann::json j;
            ifs >> j;

            qth_name = j.value("qth_name", qth_name);
            qth_lat_deg = j.value("qth_lat_deg", qth_lat_deg);
            qth_lon_deg = j.value("qth_lon_deg", qth_lon_deg);
            qth_alt_m = j.value("qth_alt_m", qth_alt_m);

            selected_norad = j.value("selected_norad", selected_norad);
            selected_pipeline = j.value("selected_pipeline", selected_pipeline);
            satellite_number_override = j.value("satellite_number_override", satellite_number_override);
            rs_usecheck = j.value("rs_usecheck", rs_usecheck);
            fill_missing = j.value("fill_missing", fill_missing);

            nominal_freq_hz = j.value("nominal_freq_hz", nominal_freq_hz);
            samplerate = j.value("samplerate", samplerate);
            dc_offset_hz = j.value("dc_offset_hz", dc_offset_hz);
            use_dc_offset = j.value("use_dc_offset", use_dc_offset);
            dc_block = j.value("dc_block", dc_block);

            doppler_mode = static_cast<DopplerMode>(j.value("doppler_mode", static_cast<int>(doppler_mode)));
            hw_retune_step_hz = j.value("hw_retune_step_hz", hw_retune_step_hz);
            min_pass_el_deg = j.value("min_pass_el_deg", min_pass_el_deg);
            auto_record_on_aos = j.value("auto_record_on_aos", auto_record_on_aos);
            aos_record_el_deg = j.value("aos_record_el_deg", aos_record_el_deg);

            fft_min_db = j.value("fft_min_db", fft_min_db);
            fft_max_db = j.value("fft_max_db", fft_max_db);
            fft_size = j.value("fft_size", fft_size);
            fft_rate = j.value("fft_rate", fft_rate);
            colormap_index = j.value("colormap_index", colormap_index);

            output_root = j.value("output_root", output_root);
            tle_cache_file = j.value("tle_cache_file", tle_cache_file);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool AppConfig::save(const std::string &path) const
    {
        try
        {
            nlohmann::json j = {
                {"qth_name", qth_name},
                {"qth_lat_deg", qth_lat_deg},
                {"qth_lon_deg", qth_lon_deg},
                {"qth_alt_m", qth_alt_m},
                {"selected_norad", selected_norad},
                {"selected_pipeline", selected_pipeline},
                {"satellite_number_override", satellite_number_override},
                {"rs_usecheck", rs_usecheck},
                {"fill_missing", fill_missing},
                {"nominal_freq_hz", nominal_freq_hz},
                {"samplerate", samplerate},
                {"dc_offset_hz", dc_offset_hz},
                {"use_dc_offset", use_dc_offset},
                {"dc_block", dc_block},
                {"doppler_mode", static_cast<int>(doppler_mode)},
                {"hw_retune_step_hz", hw_retune_step_hz},
                {"min_pass_el_deg", min_pass_el_deg},
                {"auto_record_on_aos", auto_record_on_aos},
                {"aos_record_el_deg", aos_record_el_deg},
                {"fft_min_db", fft_min_db},
                {"fft_max_db", fft_max_db},
                {"fft_size", fft_size},
                {"fft_rate", fft_rate},
                {"colormap_index", colormap_index},
                {"output_root", output_root},
                {"tle_cache_file", tle_cache_file}
            };
            std::ofstream ofs(path);
            if (!ofs.is_open())
                return false;
            ofs << j.dump(2);
            return true;
        }
        catch (...)
        {
            return false;
        }
    }
}
