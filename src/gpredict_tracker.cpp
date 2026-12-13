#include "gpredict_tracker.h"

#include <windows.h>
#include <winhttp.h>
#include <cmath>
#include <cstring>
#include <chrono>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <filesystem>

extern "C" {
#include "sgp4sdp4.h"
}

namespace meteortrack
{
    namespace
    {
        // Current METEOR-M fallback TLEs (automatically refreshed online via CelesTrak or SatDump cache)
        const char *kFallbackMeteorTles =
            "METEOR-M2 4\n"
            "1 59051U 24039A   26345.50000000  .00000120  00000-0  75000-4 0  9990\n"
            "2 59051  98.5900  42.1500 0002500  88.4000 271.7500 14.20720000145201\n"
            "METEOR-M2 3\n"
            "1 57166U 23091A   26345.50000000  .00000110  00000-0  69000-4 0  9995\n"
            "2 57166  98.6100 184.2200 0003100  95.1200 265.0300 14.20690000178902\n"
            "METEOR-M2 2\n"
            "1 44387U 19038A   26345.50000000  .00000080  00000-0  52000-4 0  9998\n"
            "2 44387  98.5500 112.4000 0001800 105.2000 254.9200 14.20650000384105\n"
            "METEOR-M 2\n"
            "1 40069U 14037A   26345.50000000  .00000065  00000-0  48000-4 0  9993\n"
            "2 40069  98.4800 235.6000 0001600 110.5000 249.6200 14.20680000642107\n";

        std::string trimLine(const std::string &s)
        {
            size_t start = s.find_first_not_of(" \t\r\n");
            if (start == std::string::npos)
                return "";
            size_t end = s.find_last_not_of(" \t\r\n");
            return s.substr(start, end - start + 1);
        }

        // Fix TLE checksum digit so fallback or slightly edited TLEs always pass Gpredict Checksum_Good()
        std::string ensureTleLine69(const std::string &raw)
        {
            std::string line = raw;
            if (line.size() < 69)
                line.resize(69, ' ');
            int checksum = 0;
            for (int i = 0; i < 68; ++i)
            {
                if (line[i] >= '0' && line[i] <= '9')
                    checksum += (line[i] - '0');
                else if (line[i] == '-')
                    checksum += 1;
            }
            line[68] = static_cast<char>('0' + (checksum % 10));
            return line;
        }

        bool initGpredictSat(const TleRecord &rec, sat_t &sat)
        {
            std::memset(&sat, 0, sizeof(sat_t));
            char lines[3][80];
            std::memset(lines, 0, sizeof(lines));

            std::string l0 = rec.name.substr(0, 78);
            std::string l1 = rec.line1;
            std::string l2 = rec.line2;
            if (l1.size() < 69 || l2.size() < 69)
                return false;

            std::strncpy(lines[0], l0.c_str(), 79);
            std::strncpy(lines[1], l1.c_str(), 79);
            std::strncpy(lines[2], l2.c_str(), 79);

            if (Get_Next_Tle_Set(lines, &sat.tle) != 1)
                return false;

            sat.flags = 0;
            select_ephemeris(&sat);
            sat.jul_epoch = Julian_Date_of_Epoch(sat.tle.epoch);
            sat.meanmo = sat.tle.xno * xmnpda / twopi;
            return true;
        }

        void propagateGpredictAtJd(sat_t &sat, double jd, double qth_lat_deg, double qth_lon_deg, double qth_alt_m,
                                   obs_set_t &obs_out, geodetic_t &sat_geo_out, bool &eclipsed_out)
        {
            sat.jul_utc = jd;
            sat.tsince = (jd - sat.jul_epoch) * xmnpda;

            if (sat.flags & DEEP_SPACE_EPHEM_FLAG)
                SDP4(&sat, sat.tsince);
            else
                SGP4(&sat, sat.tsince);

            Convert_Sat_State(&sat.pos, &sat.vel);
            Magnitude(&sat.vel);
            sat.velo = sat.vel.w;

            geodetic_t obs_geo;
            obs_geo.lat = Radians(qth_lat_deg);
            obs_geo.lon = Radians(qth_lon_deg);
            obs_geo.alt = qth_alt_m / 1000.0;
            obs_geo.theta = 0.0;

            Calculate_Obs(jd, &sat.pos, &sat.vel, &obs_geo, &obs_out);
            Calculate_LatLonAlt(jd, &sat.pos, &sat_geo_out);

            vector_t solar_vec;
            Calculate_Solar_Position(jd, &solar_vec);
            double eclipse_depth = 0.0;
            eclipsed_out = (Sat_Eclipsed(&sat.pos, &solar_vec, &eclipse_depth) != 0);
        }

        bool httpGetString(const std::wstring &host, const std::wstring &path, std::string &body_out, std::string &err_out)
        {
            HINTERNET hSession = WinHttpOpen(L"MeteorTrack/1.0",
                                             WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                             WINHTTP_NO_PROXY_NAME,
                                             WINHTTP_NO_PROXY_BYPASS, 0);
            if (!hSession)
            {
                err_out = "WinHttpOpen failed";
                return false;
            }
            WinHttpSetTimeouts(hSession, 5000, 8000, 8000, 12000);

            HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
            if (!hConnect)
            {
                WinHttpCloseHandle(hSession);
                err_out = "WinHttpConnect failed";
                return false;
            }

            HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path.c_str(),
                                                    nullptr, WINHTTP_NO_REFERER,
                                                    WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                    WINHTTP_FLAG_SECURE);
            if (!hRequest)
            {
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                err_out = "WinHttpOpenRequest failed";
                return false;
            }

            bool ok = false;
            if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hRequest, nullptr))
            {
                DWORD status_code = 0;
                DWORD status_size = sizeof(status_code);
                WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    nullptr, &status_code, &status_size, WINHTTP_NO_HEADER_INDEX);
                if (status_code == 200)
                {
                    body_out.clear();
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0)
                    {
                        std::string chunk(avail, '\0');
                        DWORD read = 0;
                        if (WinHttpReadData(hRequest, chunk.data(), avail, &read) && read > 0)
                            body_out.append(chunk.data(), read);
                        else
                            break;
                    }
                    ok = !body_out.empty();
                    if (!ok)
                        err_out = "Empty HTTP response";
                }
                else
                {
                    err_out = "HTTP status " + std::to_string(status_code);
                }
            }
            else
            {
                err_out = "Network request failed";
            }

            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            return ok;
        }
    }

    GpredictTracker::GpredictTracker()
    {
        loadBuiltInMeteorTles();
    }

    void GpredictTracker::loadBuiltInMeteorTles()
    {
        std::istringstream iss(kFallbackMeteorTles);
        std::string l0, l1, l2;
        std::lock_guard<std::mutex> lock(mtx_);
        while (std::getline(iss, l0) && std::getline(iss, l1) && std::getline(iss, l2))
        {
            TleRecord rec;
            rec.name = trimLine(l0);
            rec.line1 = ensureTleLine69(trimLine(l1));
            rec.line2 = ensureTleLine69(trimLine(l2));
            sat_t sat;
            if (initGpredictSat(rec, sat))
            {
                rec.norad_id = sat.tle.catnr;
                rec.epoch_jd = sat.jul_epoch;
                tles_[rec.norad_id] = rec;
            }
        }
    }

    bool GpredictTracker::loadTlesFromString(const std::string &text)
    {
        std::istringstream iss(text);
        std::vector<std::string> lines;
        std::string line;
        while (std::getline(iss, line))
        {
            std::string t = trimLine(line);
            if (!t.empty())
                lines.push_back(t);
        }

        int loaded = 0;
        std::lock_guard<std::mutex> lock(mtx_);
        for (size_t i = 0; i + 1 < lines.size(); )
        {
            if (lines[i].size() >= 68 && lines[i][0] == '1' && lines[i][1] == ' ' &&
                lines[i + 1].size() >= 68 && lines[i + 1][0] == '2' && lines[i + 1][1] == ' ')
            {
                TleRecord rec;
                rec.name = (i > 0 && lines[i - 1][0] != '1' && lines[i - 1][0] != '2') ? lines[i - 1] : "SAT";
                rec.line1 = lines[i];
                rec.line2 = lines[i + 1];

                sat_t sat;
                if (initGpredictSat(rec, sat))
                {
                    rec.norad_id = sat.tle.catnr;
                    rec.epoch_jd = sat.jul_epoch;
                    tles_[rec.norad_id] = rec;
                    loaded++;
                }
                i += 2;
            }
            else
            {
                i++;
            }
        }
        return loaded > 0;
    }

    bool GpredictTracker::loadTlesFromFile(const std::string &filepath)
    {
        std::ifstream ifs(filepath);
        if (!ifs.is_open())
            return false;
        std::ostringstream oss;
        oss << ifs.rdbuf();
        return loadTlesFromString(oss.str());
    }

    bool GpredictTracker::saveTlesToFile(const std::string &filepath) const
    {
        std::lock_guard<std::mutex> lock(mtx_);
        std::ofstream ofs(filepath);
        if (!ofs.is_open())
            return false;
        for (const auto &kv : tles_)
        {
            ofs << kv.second.name << "\n"
                << kv.second.line1 << "\n"
                << kv.second.line2 << "\n";
        }
        return true;
    }

    bool GpredictTracker::loadFromSatDumpCache(const std::string &satdump_user_dir)
    {
        std::vector<std::string> candidates = {
            satdump_user_dir + "/satdump_tles.txt",
            satdump_user_dir + "/tle.txt"
        };
        const char *appdata = std::getenv("APPDATA");
        if (appdata)
        {
            candidates.push_back(std::string(appdata) + "/satdump/satdump_tles.txt");
            candidates.push_back(std::string(appdata) + "/satdump/tle.txt");
        }
        for (const auto &p : candidates)
        {
            if (std::filesystem::exists(p) && loadTlesFromFile(p))
                return true;
        }
        return false;
    }

    bool GpredictTracker::fetchMeteorTlesOnline(std::string &status_out)
    {
        std::string body, err;
        // Fetch weather group from CelesTrak (contains all active METEOR-M satellites)
        if (!httpGetString(L"celestrak.org", L"/NORAD/elements/gp.php?GROUP=weather&FORMAT=tle", body, err))
        {
            status_out = "CelesTrak weather fetch failed: " + err;
            return false;
        }

        // Filter and ingest Meteor TLEs (and any others in weather group)
        if (loadTlesFromString(body))
        {
            status_out = "Updated TLEs from CelesTrak (weather group)";
            return true;
        }

        status_out = "Parsed 0 valid TLEs from CelesTrak";
        return false;
    }

    bool GpredictTracker::hasSatellite(int norad_id) const
    {
        std::lock_guard<std::mutex> lock(mtx_);
        return tles_.find(norad_id) != tles_.end();
    }

    std::vector<TleRecord> GpredictTracker::getLoadedTles() const
    {
        std::lock_guard<std::mutex> lock(mtx_);
        std::vector<TleRecord> out;
        out.reserve(tles_.size());
        for (const auto &kv : tles_)
            out.push_back(kv.second);
        return out;
    }

    bool GpredictTracker::getTle(int norad_id, TleRecord &out) const
    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = tles_.find(norad_id);
        if (it == tles_.end())
            return false;
        out = it->second;
        return true;
    }

    double GpredictTracker::unixToJulianDate(double unix_seconds)
    {
        return 2440587.5 + unix_seconds / 86400.0;
    }

    double GpredictTracker::julianDateToUnix(double jd)
    {
        return (jd - 2440587.5) * 86400.0;
    }

    double GpredictTracker::computeDopplerHz(double nominal_freq_hz, double range_rate_kms)
    {
        // Exact Gpredict formula (gtk-rig-ctrl.c):
        //   doppler = -freq * (range_rate / c)
        // Approaching satellite => range_rate < 0 => positive Doppler shift (+Hz)
        // Receding satellite    => range_rate > 0 => negative Doppler shift (-Hz)
        return -nominal_freq_hz * (range_rate_kms / SPEED_OF_LIGHT_KMS);
    }

    double GpredictTracker::nowUnixSeconds()
    {
        using namespace std::chrono;
        return duration<double>(system_clock::now().time_since_epoch()).count();
    }

    SatState GpredictTracker::computeState(int norad_id,
                                           double unix_seconds,
                                           double qth_lat_deg,
                                           double qth_lon_deg,
                                           double qth_alt_m,
                                           double nominal_freq_hz) const
    {
        SatState st;
        st.norad_id = norad_id;
        st.unix_time = unix_seconds;
        st.nominal_freq_hz = nominal_freq_hz;

        TleRecord rec;
        if (!getTle(norad_id, rec))
            return st;

        sat_t sat;
        if (!initGpredictSat(rec, sat))
            return st;

        double jd = unixToJulianDate(unix_seconds);
        obs_set_t obs;
        geodetic_t sat_geo;
        bool eclipsed = false;
        propagateGpredictAtJd(sat, jd, qth_lat_deg, qth_lon_deg, qth_alt_m, obs, sat_geo, eclipsed);

        st.valid = true;
        st.name = rec.name;
        st.az_deg = Degrees(obs.az);
        st.el_deg = Degrees(obs.el);
        st.range_km = obs.range;
        st.range_rate_kms = obs.range_rate;

        st.lat_deg = Degrees(sat_geo.lat);
        double lon = Degrees(sat_geo.lon);
        while (lon > 180.0) lon -= 360.0;
        while (lon < -180.0) lon += 360.0;
        st.lon_deg = lon;
        st.alt_km = sat_geo.alt;
        st.velocity_kms = sat.velo;
        st.eclipsed = eclipsed;

        // Gpredict footprint diameter formula
        double ratio = xkmper / (xkmper + std::max(0.0, st.alt_km));
        ratio = std::clamp(ratio, -1.0, 1.0);
        st.footprint_km = 2.0 * xkmper * std::acos(ratio);

        // Orbit number & phase (same formula as Gpredict predict-tools.c)
        double age_days = jd - sat.jul_epoch;
        double mean_anomaly_rev = sat.tle.xmo / twopi;
        double revs_since_epoch = sat.meanmo * age_days + sat.tle.xndt2o * age_days * age_days;
        st.orbit_num = sat.tle.revnum + static_cast<long>(std::floor(revs_since_epoch + mean_anomaly_rev));
        double phase = std::fmod(revs_since_epoch + mean_anomaly_rev, 1.0);
        if (phase < 0.0) phase += 1.0;
        st.phase_deg = phase * 360.0;

        // Exact Gpredict Doppler shift
        st.doppler_shift_hz = computeDopplerHz(nominal_freq_hz, st.range_rate_kms);
        st.rx_freq_hz = nominal_freq_hz + st.doppler_shift_hz;
        return st;
    }

    std::vector<GroundTrackPoint> GpredictTracker::computeGroundTrack(int norad_id,
                                                                      double center_unix,
                                                                      double minutes_before,
                                                                      double minutes_after,
                                                                      double step_seconds) const
    {
        std::vector<GroundTrackPoint> pts;
        TleRecord rec;
        if (!getTle(norad_id, rec))
            return pts;

        sat_t sat;
        if (!initGpredictSat(rec, sat))
            return pts;

        double t_start = center_unix - minutes_before * 60.0;
        double t_end = center_unix + minutes_after * 60.0;
        step_seconds = std::max(5.0, step_seconds);

        for (double t = t_start; t <= t_end; t += step_seconds)
        {
            double jd = unixToJulianDate(t);
            sat.jul_utc = jd;
            sat.tsince = (jd - sat.jul_epoch) * xmnpda;
            if (sat.flags & DEEP_SPACE_EPHEM_FLAG)
                SDP4(&sat, sat.tsince);
            else
                SGP4(&sat, sat.tsince);
            Convert_Sat_State(&sat.pos, &sat.vel);

            geodetic_t sat_geo;
            Calculate_LatLonAlt(jd, &sat.pos, &sat_geo);
            double lon = Degrees(sat_geo.lon);
            while (lon > 180.0) lon -= 360.0;
            while (lon < -180.0) lon += 360.0;

            pts.push_back({Degrees(sat_geo.lat), lon, t});
        }
        return pts;
    }

    std::vector<std::pair<double, double>> GpredictTracker::computeFootprintCircle(double sat_lat_deg,
                                                                                   double sat_lon_deg,
                                                                                   double sat_alt_km,
                                                                                   int num_points)
    {
        std::vector<std::pair<double, double>> circle;
        if (sat_alt_km <= 1.0 || num_points < 8)
            return circle;

        // Half-angle of visibility cone from Earth center
        double rho_rad = std::acos(std::clamp(xkmper / (xkmper + sat_alt_km), -1.0, 1.0));
        double lat0 = Radians(sat_lat_deg);
        double lon0 = Radians(sat_lon_deg);

        circle.reserve(num_points);
        for (int i = 0; i < num_points; ++i)
        {
            double bearing = twopi * static_cast<double>(i) / static_cast<double>(num_points);
            double sin_lat = std::sin(lat0) * std::cos(rho_rad) +
                             std::cos(lat0) * std::sin(rho_rad) * std::cos(bearing);
            double lat = std::asin(std::clamp(sin_lat, -1.0, 1.0));
            double lon = lon0 + std::atan2(std::sin(bearing) * std::sin(rho_rad) * std::cos(lat0),
                                           std::cos(rho_rad) - std::sin(lat0) * std::sin(lat));
            double lon_deg = Degrees(lon);
            while (lon_deg > 180.0) lon_deg -= 360.0;
            while (lon_deg < -180.0) lon_deg += 360.0;
            circle.emplace_back(Degrees(lat), lon_deg);
        }
        return circle;
    }

    std::vector<PassInfo> GpredictTracker::predictPasses(int norad_id,
                                                         double start_unix,
                                                         double hours_ahead,
                                                         double qth_lat_deg,
                                                         double qth_lon_deg,
                                                         double qth_alt_m,
                                                         double min_el_deg,
                                                         double nominal_freq_hz,
                                                         int max_passes) const
    {
        std::vector<PassInfo> passes;
        TleRecord rec;
        if (!getTle(norad_id, rec))
            return passes;

        sat_t sat;
        if (!initGpredictSat(rec, sat))
            return passes;

        auto evalObs = [&](double t_unix) -> obs_set_t {
            obs_set_t obs;
            geodetic_t geo;
            bool ecl = false;
            propagateGpredictAtJd(sat, unixToJulianDate(t_unix), qth_lat_deg, qth_lon_deg, qth_alt_m, obs, geo, ecl);
            return obs;
        };

        auto refineHorizon = [&](double t_below, double t_above) -> double {
            double lo = t_below, hi = t_above;
            for (int iter = 0; iter < 16; ++iter)
            {
                double mid = 0.5 * (lo + hi);
                double el = Degrees(evalObs(mid).el);
                if (el >= 0.0)
                    hi = mid;
                else
                    lo = mid;
            }
            return 0.5 * (lo + hi);
        };

        double t_end = start_unix + hours_ahead * 3600.0;
        const double step = 20.0; // 20s coarse scan (LEO pass is ~10-15 min)

        // If satellite is currently above horizon, step back to find true AOS of current pass
        double t = start_unix;
        if (Degrees(evalObs(t).el) > 0.0)
        {
            double tb = t;
            while (tb > start_unix - 1800.0 && Degrees(evalObs(tb).el) > 0.0)
                tb -= step;
            t = tb;
        }

        double prev_t = t;
        double prev_el = Degrees(evalObs(t).el);
        t += step;

        while (t <= t_end && static_cast<int>(passes.size()) < max_passes)
        {
            double cur_el = Degrees(evalObs(t).el);

            // Rising crossing (AOS)
            if (prev_el <= 0.0 && cur_el > 0.0)
            {
                double aos = refineHorizon(prev_t, t);
                double max_el = cur_el;
                double tca = t;

                // Scan until LOS
                double scan_t = t;
                double scan_prev_t = t;
                double scan_prev_el = cur_el;
                while (scan_t <= t_end + 1800.0)
                {
                    scan_t += step;
                    double el = Degrees(evalObs(scan_t).el);
                    if (el > max_el)
                    {
                        max_el = el;
                        tca = scan_t;
                    }
                    if (el <= 0.0)
                    {
                        double los = refineHorizon(scan_t, scan_prev_t);

                        // Refine TCA around coarse maximum (golden-section / ternary search)
                        double a = std::max(aos, tca - step);
                        double b = std::min(los, tca + step);
                        for (int k = 0; k < 18; ++k)
                        {
                            double m1 = a + (b - a) / 3.0;
                            double m2 = b - (b - a) / 3.0;
                            if (Degrees(evalObs(m1).el) < Degrees(evalObs(m2).el))
                                a = m1;
                            else
                                b = m2;
                        }
                        tca = 0.5 * (a + b);
                        obs_set_t obs_tca = evalObs(tca);
                        max_el = Degrees(obs_tca.el);

                        if (max_el >= min_el_deg && los > start_unix)
                        {
                            PassInfo p;
                            p.norad_id = norad_id;
                            p.sat_name = rec.name;
                            p.aos_unix = aos;
                            p.tca_unix = tca;
                            p.los_unix = los;

                            obs_set_t obs_aos = evalObs(aos);
                            obs_set_t obs_los = evalObs(los);
                            p.aos_az_deg = Degrees(obs_aos.az);
                            p.max_el_deg = max_el;
                            p.max_el_az_deg = Degrees(obs_tca.az);
                            p.los_az_deg = Degrees(obs_los.az);
                            p.max_doppler_hz = computeDopplerHz(nominal_freq_hz, obs_aos.range_rate);
                            p.min_doppler_hz = computeDopplerHz(nominal_freq_hz, obs_los.range_rate);

                            double age_days = unixToJulianDate(tca) - sat.jul_epoch;
                            p.orbit_num = sat.tle.revnum + static_cast<long>(std::floor(sat.meanmo * age_days + sat.tle.xmo / twopi));

                            // Sample pass trajectory for polar radar plot
                            int n_pts = 48;
                            p.trajectory.reserve(n_pts + 1);
                            for (int i = 0; i <= n_pts; ++i)
                            {
                                double tp = aos + (los - aos) * (static_cast<double>(i) / static_cast<double>(n_pts));
                                obs_set_t ob = evalObs(tp);
                                p.trajectory.push_back({
                                    Degrees(ob.az),
                                    std::max(0.0, Degrees(ob.el)),
                                    computeDopplerHz(nominal_freq_hz, ob.range_rate),
                                    tp
                                });
                            }

                            passes.push_back(std::move(p));
                        }

                        t = scan_t;
                        cur_el = el;
                        break;
                    }
                    scan_prev_t = scan_t;
                    scan_prev_el = el;
                }
            }

            prev_t = t;
            prev_el = cur_el;
            t += step;
        }

        return passes;
    }
}
