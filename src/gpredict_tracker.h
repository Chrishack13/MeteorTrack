#pragma once

#include <string>
#include <vector>
#include <map>
#include <mutex>
#include <cstdint>

namespace meteortrack
{
    struct TleRecord
    {
        int norad_id = 0;
        std::string name;
        std::string line1;
        std::string line2;
        double epoch_jd = 0.0;
    };

    struct SatState
    {
        bool valid = false;
        int norad_id = 0;
        std::string name;
        double unix_time = 0.0;

        // Topocentric observer coordinates (from Gpredict sgpsdp Calculate_Obs)
        double az_deg = 0.0;
        double el_deg = 0.0;
        double range_km = 0.0;
        double range_rate_kms = 0.0; // negative = approaching, positive = receding

        // Sub-satellite point (from Gpredict sgpsdp Calculate_LatLonAlt)
        double lat_deg = 0.0;
        double lon_deg = 0.0; // [-180, 180]
        double alt_km = 0.0;
        double velocity_kms = 0.0;
        double footprint_km = 0.0;
        double phase_deg = 0.0;
        long orbit_num = 0;
        bool eclipsed = false;

        // Exact Gpredict Doppler shift for nominal frequency
        double nominal_freq_hz = 0.0;
        double doppler_shift_hz = 0.0; // -nominal_freq * (range_rate / c)
        double rx_freq_hz = 0.0;       // nominal_freq + doppler_shift_hz
    };

    struct GroundTrackPoint
    {
        double lat_deg;
        double lon_deg;
        double unix_time;
    };

    struct PassTrajectoryPoint
    {
        double az_deg;
        double el_deg;
        double doppler_hz;
        double unix_time;
    };

    struct PassInfo
    {
        int norad_id = 0;
        std::string sat_name;
        double aos_unix = 0.0;
        double tca_unix = 0.0;
        double los_unix = 0.0;
        double aos_az_deg = 0.0;
        double max_el_deg = 0.0;
        double max_el_az_deg = 0.0;
        double los_az_deg = 0.0;
        double max_doppler_hz = 0.0;
        double min_doppler_hz = 0.0;
        long orbit_num = 0;
        std::vector<PassTrajectoryPoint> trajectory;
    };

    class GpredictTracker
    {
    public:
        static constexpr double SPEED_OF_LIGHT_KMS = 299792.458;

        GpredictTracker();

        // TLE Management
        void loadBuiltInMeteorTles();
        bool loadTlesFromFile(const std::string &filepath);
        bool loadTlesFromString(const std::string &text);
        bool saveTlesToFile(const std::string &filepath) const;
        bool fetchMeteorTlesOnline(std::string &status_out);
        bool loadFromSatDumpCache(const std::string &satdump_user_dir);

        bool hasSatellite(int norad_id) const;
        std::vector<TleRecord> getLoadedTles() const;
        bool getTle(int norad_id, TleRecord &out) const;

        // Gpredict SGP4/SDP4 Propagation & Doppler
        static double unixToJulianDate(double unix_seconds);
        static double julianDateToUnix(double jd);
        static double computeDopplerHz(double nominal_freq_hz, double range_rate_kms);
        static double nowUnixSeconds();

        SatState computeState(int norad_id,
                              double unix_seconds,
                              double qth_lat_deg,
                              double qth_lon_deg,
                              double qth_alt_m,
                              double nominal_freq_hz) const;

        // Ground track & visibility footprint circle for World Map
        std::vector<GroundTrackPoint> computeGroundTrack(int norad_id,
                                                         double center_unix,
                                                         double minutes_before,
                                                         double minutes_after,
                                                         double step_seconds) const;

        static std::vector<std::pair<double, double>> computeFootprintCircle(double sat_lat_deg,
                                                                             double sat_lon_deg,
                                                                             double sat_alt_km,
                                                                             int num_points = 72);

        // Gpredict-style AOS / TCA / LOS Pass Predictor
        std::vector<PassInfo> predictPasses(int norad_id,
                                            double start_unix,
                                            double hours_ahead,
                                            double qth_lat_deg,
                                            double qth_lon_deg,
                                            double qth_alt_m,
                                            double min_el_deg,
                                            double nominal_freq_hz,
                                            int max_passes = 10) const;

    private:
        mutable std::mutex mtx_;
        std::map<int, TleRecord> tles_;
    };
}
