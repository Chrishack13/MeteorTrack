#include "ui_dashboard.h"

#include "imgui/imgui.h"
#include "imgui/imgui_image.h"
#include "common/image/io.h"
#include "common/detect_header.h"
#include "resources.h"

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;

namespace meteortrack
{
    namespace
    {
        constexpr double kPi = 3.14159265358979323846;

        std::string formatUtcTime(double unix_sec)
        {
            if (unix_sec <= 0.0)
                return "--:--:--";
            std::time_t t = static_cast<std::time_t>(unix_sec);
            std::tm tm_utc{};
            gmtime_s(&tm_utc, &t);
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
            return buf;
        }

        std::string formatUtcDateTime(double unix_sec)
        {
            if (unix_sec <= 0.0)
                return "--";
            std::time_t t = static_cast<std::time_t>(unix_sec);
            std::tm tm_utc{};
            gmtime_s(&tm_utc, &t);
            char buf[48];
            std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d UTC",
                          tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
                          tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
            return buf;
        }

        std::string formatDuration(double seconds)
        {
            if (seconds < 0.0)
                seconds = 0.0;
            int total = static_cast<int>(seconds);
            int h = total / 3600;
            int m = (total % 3600) / 60;
            int s = total % 60;
            char buf[32];
            if (h > 0)
                std::snprintf(buf, sizeof(buf), "%dh %02dm %02ds", h, m, s);
            else
                std::snprintf(buf, sizeof(buf), "%02dm %02ds", m, s);
            return buf;
        }

        bool browseForBasebandFile(std::string &out_path)
        {
            char filename[MAX_PATH] = {};
            OPENFILENAMEA ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = "Baseband / IQ Files (*.wav;*.c16;*.s16;*.cs16;*.s8;*.u8;*.f32;*.cf32;*.ziq;*.raw)\0"
                              "*.wav;*.c16;*.s16;*.cs16;*.s8;*.u8;*.f32;*.cf32;*.ziq;*.raw\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = filename;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameA(&ofn))
            {
                out_path = filename;
                return true;
            }
            return false;
        }

        bool browseForFolder(std::string &out_dir)
        {
            BROWSEINFOA bi{};
            bi.lpszTitle = "Select SatDump / MeteorTrack Capture Output Folder";
            bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
            LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
            if (!pidl)
                return false;
            char path[MAX_PATH] = {};
            bool ok = SHGetPathFromIDListA(pidl, path) != 0;
            CoTaskMemFree(pidl);
            if (ok)
                out_dir = path;
            return ok;
        }

        void drawBadge(const char *label, const ImVec4 &bg_col, const ImVec4 &txt_col = ImVec4(0.95f, 0.98f, 1.0f, 1.0f))
        {
            ImGui::PushStyleColor(ImGuiCol_Button, bg_col);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, bg_col);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, bg_col);
            ImGui::PushStyleColor(ImGuiCol_Text, txt_col);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f, 2.5f));
            ImGui::SmallButton(label);
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(4);
        }
    }

    MissionDashboard::MissionDashboard(AppConfig &cfg, GpredictTracker &tracker, MeteorReceiver &receiver)
        : cfg_(cfg), tracker_(tracker), receiver_(receiver)
    {
        receiver_.setIQTappedCallback([this](const complex_t *samples, int count, double sr, double nco_hz) {
            comm_viz_.pushLiveIQ(samples, count, sr, nco_hz);
        });
    }

    MissionDashboard::~MissionDashboard()
    {
        if (tle_thread_.joinable())
            tle_thread_.join();
        if (pass_thread_.joinable())
            pass_thread_.join();
        if (world_map_tex_ != 0 && deleteImageTexture)
            deleteImageTexture(world_map_tex_);
    }

    void MissionDashboard::initResources()
    {
        // Load world map background from SatDump's bundled NASA Blue Marble / Night map
        try
        {
            std::string map_path = resources::getResourcePath("maps/nasa_night.jpg");
            if (!fs::exists(map_path))
                map_path = resources::getResourcePath("maps/nasa.jpg");

            if (fs::exists(map_path) && makeImageTexture && updateImageTexture)
            {
                image::Image img;
                image::load_img(img, map_path);
                if (img.size() > 0)
                {
                    // Resize down to 1024x512 for crisp & fast GPU rendering
                    if (img.width() > 1024)
                        img.resize(1024, 512);
                    world_map_w_ = static_cast<int>(img.width());
                    world_map_h_ = static_cast<int>(img.height());
                    std::vector<uint32_t> rgba(static_cast<size_t>(world_map_w_) * world_map_h_);
                    if (img.depth() == 8)
                        uchar_to_rgba(static_cast<uint8_t *>(img.raw_data()), rgba.data(), world_map_w_ * world_map_h_, img.channels());
                    else
                        ushort_to_rgba(static_cast<uint16_t *>(img.raw_data()), rgba.data(), world_map_w_ * world_map_h_, img.channels());
                    world_map_tex_ = makeImageTexture();
                    updateImageTexture(world_map_tex_, rgba.data(), world_map_w_, world_map_h_);
                }
            }
        }
        catch (...)
        {
        }

        // Load cached TLEs from local cache or SatDump cache
        if (fs::exists(cfg_.tle_cache_file))
            tracker_.loadTlesFromFile(cfg_.tle_cache_file);
        else
            tracker_.loadFromSatDumpCache(".");

        recomputePassesAndTrack();
    }

    void MissionDashboard::startTleUpdateAsync()
    {
        if (tle_updating_)
            return;
        if (tle_thread_.joinable())
            tle_thread_.join();

        tle_updating_.store(true);
        {
            std::lock_guard<std::mutex> lock(tle_status_mtx_);
            tle_status_ = "Updating TLEs from CelesTrak...";
        }

        tle_thread_ = std::thread([this]() {
            std::string status;
            bool ok = tracker_.fetchMeteorTlesOnline(status);
            if (ok)
                tracker_.saveTlesToFile(cfg_.tle_cache_file);
            {
                std::lock_guard<std::mutex> lock(tle_status_mtx_);
                tle_status_ = status;
            }
            force_recompute_ = true;
            tle_updating_.store(false);
        });
    }

    void MissionDashboard::recomputePassesAndTrack()
    {
        if (pass_computing_.exchange(true))
            return;
        if (pass_thread_.joinable())
            pass_thread_.join();

        int norad = cfg_.selected_norad;
        double lat = cfg_.qth_lat_deg;
        double lon = cfg_.qth_lon_deg;
        double alt = cfg_.qth_alt_m;
        double min_el = cfg_.min_pass_el_deg;
        double freq = cfg_.nominal_freq_hz;
        double now = GpredictTracker::nowUnixSeconds();

        last_track_update_ = now;
        last_pass_update_ = now;
        force_recompute_ = false;

        pass_thread_ = std::thread([this, norad, lat, lon, alt, min_el, freq, now]() {
            auto gt = tracker_.computeGroundTrack(norad, now, 15.0, 95.0, 30.0);
            auto ps = tracker_.predictPasses(norad, now, 36.0, lat, lon, alt, min_el, freq, 6);
            {
                std::lock_guard<std::mutex> lock(orbit_mtx_);
                ground_track_ = std::move(gt);
                upcoming_passes_ = std::move(ps);
            }
            pass_computing_.store(false);
        });
    }

    void MissionDashboard::updateTrackingAndDoppler()
    {
        double now = GpredictTracker::nowUnixSeconds();
        // Propagate SGP4 & Doppler at 10 Hz (plenty smooth for 137 MHz LEO and saves CPU!)
        if ((now - last_sat_eval_) >= 0.10 || !current_sat_.valid || current_sat_.norad_id != cfg_.selected_norad)
        {
            last_sat_eval_ = now;
            current_sat_ = tracker_.computeState(cfg_.selected_norad, now,
                                                 cfg_.qth_lat_deg, cfg_.qth_lon_deg, cfg_.qth_alt_m,
                                                 cfg_.nominal_freq_hz);
            receiver_.applyDoppler(current_sat_, cfg_);

            if (current_sat_.valid && ((now - last_footprint_update_) >= 1.0 || cached_footprint_.empty()))
            {
                last_footprint_update_ = now;
                cached_footprint_ = GpredictTracker::computeFootprintCircle(
                    current_sat_.lat_deg, current_sat_.lon_deg, current_sat_.alt_km, 72);
            }
        }

        receiver_.updateSpectrumSettings(cfg_);
        comm_viz_.update(cfg_, current_sat_, receiver_.getTelemetry(),
                         receiver_.getAppliedNcoShiftHz(),
                         receiver_.isSourceRunning(), receiver_.isPipelineRunning(),
                         receiver_.isOfflineRunning());

        if (force_recompute_ || (now - last_pass_update_) > 120.0)
        {
            recomputePassesAndTrack();
        }

        // Optional Auto-Record on AOS
        if (cfg_.auto_record_on_aos && current_sat_.valid)
        {
            if (current_sat_.el_deg >= cfg_.aos_record_el_deg)
            {
                if (!receiver_.isPipelineRunning() && !auto_recorded_this_pass_)
                {
                    std::string err;
                    if (receiver_.startLivePipeline(cfg_, err))
                    {
                        auto_recorded_this_pass_ = true;
                        banner_msg_ = "Auto-started reception on AOS (" + current_sat_.name + ")";
                    }
                }
            }
            else if (current_sat_.el_deg < (cfg_.aos_record_el_deg - 1.5))
            {
                if (auto_recorded_this_pass_ && receiver_.isPipelineRunning())
                {
                    receiver_.stopLivePipeline();
                    banner_msg_ = "Auto-stopped reception on LOS; generating Meteor imagery...";
                }
                auto_recorded_this_pass_ = false;
            }
        }
    }

    void MissionDashboard::renderFrame(float window_w, float window_h)
    {
        updateTrackingAndDoppler();

        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(window_w, window_h), ImGuiCond_Always);
        ImGuiWindowFlags root_flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                      ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::Begin("MeteorTrackRoot", nullptr, root_flags);

        const float top_bar_h = 46.0f;
        drawTopCommandBar(window_w - 16.0f);

        float body_h = std::max(220.0f, window_h - top_bar_h - 18.0f);
        float body_w = window_w - 16.0f;
        float gap = 6.0f;
        float left_w = std::clamp(body_w * 0.27f, 380.0f, 480.0f);

        drawLeftTrackingColumn(left_w, body_h);
        ImGui::SameLine(0.0f, gap);

        if (comm_viz_.expanded_view)
        {
            float exp_w = std::max(500.0f, body_w - left_w - gap);
            comm_viz_.drawExpandedPresentationView(exp_w, body_h);
        }
        else
        {
            float right_w = std::clamp(body_w * 0.25f, 320.0f, 440.0f);
            float center_w = std::max(440.0f, body_w - left_w - right_w - 2.0f * gap);
            drawCenterPipelineColumn(center_w, body_h);
            ImGui::SameLine(0.0f, gap);
            drawRightProductsColumn(right_w, body_h);
        }

        drawOfflineDialogModal();

        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    void MissionDashboard::drawTopCommandBar(float width)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.07f, 0.09f, 0.13f, 1.0f));
        ImGui::BeginChild("TopCommandBar", ImVec2(width, 44.0f), true, ImGuiWindowFlags_NoScrollbar);

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImVec4(0.25f, 0.85f, 1.0f, 1.0f), "METEORTRACK");
        ImGui::SameLine();
        ImGui::TextDisabled("| SatDump + Gpredict");
        ImGui::SameLine(0.0f, 12.0f);

        // Satellite Selector
        const auto &sats = getMeteorSatellitePresets();
        std::string cur_sat_label = "METEOR-M2 4";
        for (const auto &s : sats)
            if (s.norad_id == cfg_.selected_norad)
                cur_sat_label = s.name;

        ImGui::SetNextItemWidth(148.0f);
        if (ImGui::BeginCombo("##SatSel", cur_sat_label.c_str()))
        {
            for (const auto &s : sats)
            {
                bool sel = (s.norad_id == cfg_.selected_norad);
                std::string item = s.name + " (" + std::to_string(s.norad_id) + ")";
                if (ImGui::Selectable(item.c_str(), sel))
                {
                    cfg_.selected_norad = s.norad_id;
                    cfg_.selected_pipeline = s.default_pipeline;
                    cfg_.nominal_freq_hz = s.default_freq_hz;
                    receiver_.retuneNominalFrequency(cfg_);
                    force_recompute_ = true;
                    cfg_.save();
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine(0.0f, 6.0f);

        // Meteor Pipeline Mode Selector (72k OQPSK, 80k OQPSK, 72k QPSK, HRPT)
        const auto &pipes = getMeteorPipelinePresets();
        const auto *cur_pipe = findMeteorPipelinePreset(cfg_.selected_pipeline);
        std::string pipe_label = cur_pipe ? cur_pipe->label : cfg_.selected_pipeline;

        ImGui::SetNextItemWidth(242.0f);
        if (ImGui::BeginCombo("##PipeSel", pipe_label.c_str()))
        {
            for (const auto &p : pipes)
            {
                bool sel = (p.id == cfg_.selected_pipeline);
                if (ImGui::Selectable(p.label.c_str(), sel))
                {
                    bool was_running = receiver_.isPipelineRunning();
                    cfg_.selected_pipeline = p.id;
                    cfg_.nominal_freq_hz = p.default_freq_hz;
                    cfg_.samplerate = p.default_samplerate;
                    receiver_.retuneNominalFrequency(cfg_);
                    force_recompute_ = true;
                    cfg_.save();
                    if (was_running)
                    {
                        receiver_.stopLivePipeline();
                        std::string err;
                        if (!receiver_.startLivePipeline(cfg_, err))
                            banner_msg_ = err;
                        else
                            banner_msg_ = "Switched live pipeline to " + p.label;
                    }
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine(0.0f, 6.0f);

        // Quick VHF Meteor frequency presets (immediately re-centers spectrum & retunes SDR!)
        bool is_1379 = std::abs(cfg_.nominal_freq_hz - 137900000.0) < 5000.0;
        bool is_1371 = std::abs(cfg_.nominal_freq_hz - 137100000.0) < 5000.0;
        if (is_1379) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.50f, 0.72f, 1.0f));
        if (ImGui::Button("137.9M"))
        {
            cfg_.nominal_freq_hz = 137900000.0;
            receiver_.retuneNominalFrequency(cfg_);
            cfg_.save();
        }
        if (is_1379) ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 3.0f);
        if (is_1371) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.50f, 0.72f, 1.0f));
        if (ImGui::Button("137.1M"))
        {
            cfg_.nominal_freq_hz = 137100000.0;
            receiver_.retuneNominalFrequency(cfg_);
            cfg_.save();
        }
        if (is_1371) ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 8.0f);

        // Primary SDR Stream Button
        bool sdr_on = receiver_.isSourceRunning();
        ImGui::PushStyleColor(ImGuiCol_Button, sdr_on ? ImVec4(0.65f, 0.28f, 0.14f, 1.0f) : ImVec4(0.14f, 0.42f, 0.65f, 1.0f));
        if (ImGui::Button(sdr_on ? "Stop SDR" : "Start SDR"))
        {
            if (sdr_on)
                receiver_.stopSource();
            else
                receiver_.startSource(cfg_);
        }
        ImGui::PopStyleColor();

        ImGui::SameLine(0.0f, 6.0f);

        // Primary Live Meteor Reception Button
        bool pipe_on = receiver_.isPipelineRunning();
        ImGui::PushStyleColor(ImGuiCol_Button, pipe_on ? ImVec4(0.78f, 0.16f, 0.20f, 1.0f) : ImVec4(0.12f, 0.58f, 0.34f, 1.0f));
        if (ImGui::Button(pipe_on ? "STOP RECEPTION" : "START RECEPTION"))
        {
            if (pipe_on)
            {
                receiver_.stopLivePipeline();
            }
            else
            {
                std::string err;
                if (!receiver_.startLivePipeline(cfg_, err))
                    banner_msg_ = err;
            }
        }
        ImGui::PopStyleColor();

        ImGui::SameLine(0.0f, 8.0f);

        if (ImGui::Button("Process Baseband..."))
        {
            std::string f;
            if (browseForBasebandFile(f))
            {
                std::snprintf(offline_file_buf_, sizeof(offline_file_buf_), "%s", f.c_str());
                HeaderInfo hdr = try_parse_header(f);
                if (hdr.valid)
                {
                    if (hdr.samplerate > 0)
                        offline_sr_hz_ = hdr.samplerate;
                    if (!hdr.type.empty())
                        offline_bb_type_ = hdr.type;
                    offline_detect_msg_ = "Auto-detected from file header: " + std::string(offline_bb_type_) +
                                          " @ " + std::to_string(offline_sr_hz_) + " Hz";
                }
                else
                {
                    offline_detect_msg_ = "Header not detected; verify format & sample rate below.";
                }
                show_offline_modal_ = true;
            }
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Open Capture"))
        {
            std::string dir;
            if (browseForFolder(dir))
            {
                receiver_.scanProductsDirectory(dir);
                // If folder only has a .cadu file (no PNGs yet), automatically build the PNGs!
                if (receiver_.getProducts().empty())
                    receiver_.decodeCaduDirectory(dir, cfg_);
            }
        }

        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button(tle_updating_ ? "TLEs..." : "Update TLEs"))
        {
            startTleUpdateAsync();
        }

        ImGui::SameLine(0.0f, 6.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, comm_viz_.expanded_view ? ImVec4(0.18f, 0.56f, 0.74f, 1.0f) : ImVec4(0.24f, 0.20f, 0.44f, 1.0f));
        if (ImGui::Button(comm_viz_.expanded_view ? "3-Col View" : "Comm Pipeline"))
        {
            comm_viz_.expanded_view = !comm_viz_.expanded_view;
        }
        ImGui::PopStyleColor();

        // Right-aligned live UTC Clock
        std::string utc_str = formatUtcDateTime(GpredictTracker::nowUnixSeconds());
        float text_w = ImGui::CalcTextSize(utc_str.c_str()).x;
        float avail = ImGui::GetContentRegionAvail().x;
        if (avail > text_w + 10.0f)
        {
            ImGui::SameLine(ImGui::GetCursorPosX() + avail - text_w - 4.0f);
            ImGui::TextColored(ImVec4(0.75f, 0.88f, 1.0f, 1.0f), "%s", utc_str.c_str());
        }

        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    void MissionDashboard::drawWorldMap(float width, float height)
    {
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 p1(p0.x + width, p0.y + height);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(p0, p1, IM_COL32(10, 16, 26, 255), 4.0f);
        if (world_map_tex_ != 0)
        {
            dl->AddImage(reinterpret_cast<ImTextureID>(static_cast<uintptr_t>(world_map_tex_)), p0, p1);
            dl->AddRectFilled(p0, p1, IM_COL32(6, 12, 22, 65));
        }

        auto latLonToScreen = [&](double lat, double lon) -> ImVec2 {
            float x = p0.x + static_cast<float>((lon + 180.0) / 360.0) * width;
            float y = p0.y + static_cast<float>((90.0 - lat) / 180.0) * height;
            return ImVec2(x, y);
        };

        // Subtle lat/lon grid
        for (int lon = -120; lon <= 120; lon += 60)
        {
            ImVec2 a = latLonToScreen(90.0, lon);
            ImVec2 b = latLonToScreen(-90.0, lon);
            dl->AddLine(a, b, IM_COL32(120, 160, 210, 35));
        }
        for (int lat = -60; lat <= 60; lat += 30)
        {
            ImVec2 a = latLonToScreen(lat, -180.0);
            ImVec2 b = latLonToScreen(lat, 180.0);
            dl->AddLine(a, b, IM_COL32(120, 160, 210, 35));
        }

        // Ground Track (Gpredict SGP4 orbit)
        double now = current_sat_.unix_time;
        {
            std::lock_guard<std::mutex> lock(orbit_mtx_);
            for (size_t i = 1; i < ground_track_.size(); ++i)
            {
                const auto &a = ground_track_[i - 1];
                const auto &b = ground_track_[i];
                if (std::abs(b.lon_deg - a.lon_deg) > 180.0)
                    continue;
                ImU32 col = (b.unix_time < now) ? IM_COL32(80, 180, 220, 110) : IM_COL32(60, 230, 255, 220);
                dl->AddLine(latLonToScreen(a.lat_deg, a.lon_deg), latLonToScreen(b.lat_deg, b.lon_deg), col, 1.6f);
            }
        }

        // Satellite footprint circle & marker (cached 1 Hz)
        if (current_sat_.valid)
        {
            const auto &fp = cached_footprint_;
            for (size_t i = 0; i < fp.size(); ++i)
            {
                const auto &a = fp[i];
                const auto &b = fp[(i + 1) % fp.size()];
                if (std::abs(b.second - a.second) > 120.0)
                    continue;
                dl->AddLine(latLonToScreen(a.first, a.second), latLonToScreen(b.first, b.second),
                            IM_COL32(60, 240, 150, 175), 1.4f);
            }

            ImVec2 sp = latLonToScreen(current_sat_.lat_deg, current_sat_.lon_deg);
            ImU32 sat_col = (current_sat_.el_deg > 0.0) ? IM_COL32(50, 255, 130, 255) : IM_COL32(255, 210, 60, 255);
            dl->AddCircleFilled(sp, 4.5f, sat_col);
            dl->AddCircle(sp, 8.0f, sat_col, 16, 1.2f);
            dl->AddText(ImVec2(sp.x + 8.0f, sp.y - 7.0f), IM_COL32(235, 245, 255, 255), current_sat_.name.c_str());
        }

        // QTH Ground Station Marker
        ImVec2 qp = latLonToScreen(cfg_.qth_lat_deg, cfg_.qth_lon_deg);
        dl->AddLine(ImVec2(qp.x - 5, qp.y), ImVec2(qp.x + 5, qp.y), IM_COL32(255, 95, 95, 255), 1.5f);
        dl->AddLine(ImVec2(qp.x, qp.y - 5), ImVec2(qp.x, qp.y + 5), IM_COL32(255, 95, 95, 255), 1.5f);
        dl->AddCircle(qp, 3.5f, IM_COL32(255, 95, 95, 255), 12, 1.3f);

        dl->AddRect(p0, p1, IM_COL32(60, 90, 130, 180), 4.0f);
        ImGui::Dummy(ImVec2(width, height));
    }

    void MissionDashboard::drawPolarRadar(float size)
    {
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 center(p0.x + size * 0.5f, p0.y + size * 0.5f);
        float radius = size * 0.44f;
        ImDrawList *dl = ImGui::GetWindowDrawList();

        dl->AddCircleFilled(center, radius, IM_COL32(10, 18, 28, 255), 48);
        // Elevation rings (0, 30, 60 deg)
        dl->AddCircle(center, radius, IM_COL32(70, 135, 190, 180), 48, 1.2f);
        dl->AddCircle(center, radius * 0.6667f, IM_COL32(70, 135, 190, 80), 48, 1.0f);
        dl->AddCircle(center, radius * 0.3333f, IM_COL32(70, 135, 190, 80), 48, 1.0f);
        // Crosshairs
        dl->AddLine(ImVec2(center.x - radius, center.y), ImVec2(center.x + radius, center.y), IM_COL32(70, 135, 190, 80));
        dl->AddLine(ImVec2(center.x, center.y - radius), ImVec2(center.x, center.y + radius), IM_COL32(70, 135, 190, 80));

        // Compass labels
        dl->AddText(ImVec2(center.x - 4, center.y - radius - 14), IM_COL32(160, 210, 255, 220), "N");
        dl->AddText(ImVec2(center.x - 4, center.y + radius + 1), IM_COL32(160, 210, 255, 220), "S");
        dl->AddText(ImVec2(center.x + radius + 3, center.y - 7), IM_COL32(160, 210, 255, 220), "E");
        dl->AddText(ImVec2(center.x - radius - 12, center.y - 7), IM_COL32(160, 210, 255, 220), "W");

        auto azElToPolar = [&](double az_deg, double el_deg) -> ImVec2 {
            double r = radius * (1.0 - std::clamp(el_deg, 0.0, 90.0) / 90.0);
            double rad = az_deg * kPi / 180.0;
            return ImVec2(center.x + static_cast<float>(r * std::sin(rad)),
                          center.y - static_cast<float>(r * std::cos(rad)));
        };

        // Draw active or next pass arc
        {
            std::lock_guard<std::mutex> lock(orbit_mtx_);
            if (!upcoming_passes_.empty())
            {
                const auto &pass = upcoming_passes_[0];
                for (size_t i = 1; i < pass.trajectory.size(); ++i)
                {
                    ImVec2 a = azElToPolar(pass.trajectory[i - 1].az_deg, pass.trajectory[i - 1].el_deg);
                    ImVec2 b = azElToPolar(pass.trajectory[i].az_deg, pass.trajectory[i].el_deg);
                    dl->AddLine(a, b, IM_COL32(60, 220, 255, 200), 1.8f);
                }
                if (!pass.trajectory.empty())
                {
                    ImVec2 aos_p = azElToPolar(pass.aos_az_deg, 0.0);
                    ImVec2 los_p = azElToPolar(pass.los_az_deg, 0.0);
                    dl->AddCircleFilled(aos_p, 3.0f, IM_COL32(70, 255, 130, 255));
                    dl->AddCircleFilled(los_p, 3.0f, IM_COL32(255, 95, 95, 255));
                }
            }
        }

        // Live satellite dot if above horizon
        if (current_sat_.valid && current_sat_.el_deg > 0.0)
        {
            ImVec2 sp = azElToPolar(current_sat_.az_deg, current_sat_.el_deg);
            dl->AddCircleFilled(sp, 5.0f, IM_COL32(50, 255, 130, 255));
            dl->AddCircle(sp, 8.5f, IM_COL32(50, 255, 130, 180), 16, 1.4f);
        }

        ImGui::Dummy(ImVec2(size, size));
    }

    void MissionDashboard::drawDopplerCard()
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.12f, 0.17f, 1.0f));
        ImGui::BeginChild("DopplerCard", ImVec2(0, 252.0f), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

        ImGui::TextColored(ImVec4(0.35f, 0.88f, 1.0f, 1.0f), "DOPPLER ENGINE");
        ImGui::SameLine();
        if (cfg_.doppler_mode == DopplerMode::BasebandNCO)
            drawBadge("LOCK-SAFE NCO", ImVec4(0.10f, 0.52f, 0.30f, 1.0f));
        else if (cfg_.doppler_mode == DopplerMode::HardwareRetune)
            drawBadge("ACTIVE HW TUNER", ImVec4(0.68f, 0.45f, 0.10f, 1.0f));
        else
            drawBadge("OFF", ImVec4(0.35f, 0.35f, 0.38f, 1.0f));

        double dop = current_sat_.valid ? current_sat_.doppler_shift_hz : 0.0;
        double eff_rx_hz = receiver_.getEffectiveRxFreqHz();
        double hw_lo_hz = static_cast<double>(receiver_.getCurrentHwFrequency());
        double nco_hz = receiver_.getAppliedNcoShiftHz();
        bool dop_active = (cfg_.doppler_mode != DopplerMode::Disabled);

        // Prominent live Doppler-Corrected Frequency readout box
        {
            ImDrawList *dl = ImGui::GetWindowDrawList();
            ImVec2 box_pos = ImGui::GetCursorScreenPos();
            float box_w = ImGui::GetContentRegionAvail().x;
            float box_h = 62.0f;
            ImU32 bg_col = dop_active ? IM_COL32(10, 32, 42, 235) : IM_COL32(22, 26, 34, 220);
            ImU32 bd_col = dop_active ? IM_COL32(55, 225, 165, 210) : IM_COL32(85, 95, 110, 160);
            dl->AddRectFilled(box_pos, ImVec2(box_pos.x + box_w, box_pos.y + box_h), bg_col, 4.0f);
            dl->AddRect(box_pos, ImVec2(box_pos.x + box_w, box_pos.y + box_h), bd_col, 4.0f, 0, 1.4f);

            // Line 1: Big corrected RX frequency
            char rx_line[64];
            std::snprintf(rx_line, sizeof(rx_line), "%s: %.6f MHz",
                          dop_active ? "CORRECTED RX" : "FIXED RX", eff_rx_hz / 1e6);
            ImU32 rx_col = dop_active ? IM_COL32(85, 255, 175, 255) : IM_COL32(190, 200, 215, 255);
            dl->AddText(ImVec2(box_pos.x + 8.0f, box_pos.y + 5.0f), rx_col, rx_line);

            // Live tracking status tag on top-right
            const char *dir_tag = (dop > 15.0) ? "APPROACHING (+)" : (dop < -15.0 ? "RECEDING (-)" : "TCA (~0 Hz)");
            float tag_w = ImGui::CalcTextSize(dir_tag).x;
            if (box_w > 290.0f)
                dl->AddText(ImVec2(box_pos.x + box_w - tag_w - 8.0f, box_pos.y + 5.0f),
                            (dop > 15.0) ? IM_COL32(95, 235, 255, 230) : IM_COL32(255, 195, 95, 230), dir_tag);

            // Line 2: Nominal TX vs Doppler shift
            char line2[96];
            std::snprintf(line2, sizeof(line2), "Nominal: %.6f MHz  |  Doppler: %+.1f Hz (%+.2f km/s)",
                          cfg_.nominal_freq_hz / 1e6, dop, current_sat_.range_rate_kms);
            dl->AddText(ImVec2(box_pos.x + 8.0f, box_pos.y + 23.0f), IM_COL32(205, 225, 245, 235), line2);

            // Line 3: Active HW Tuner LO & NCO shift
            char line3[96];
            if (cfg_.doppler_mode == DopplerMode::HardwareRetune)
            {
                std::snprintf(line3, sizeof(line3), "HW Tuner: %.6f MHz [LIVE TRACKING | #%llu]",
                              hw_lo_hz / 1e6, static_cast<unsigned long long>(receiver_.getHwRetuneCount()));
            }
            else if (cfg_.doppler_mode == DopplerMode::BasebandNCO)
            {
                std::snprintf(line3, sizeof(line3), "HW LO: %.6f MHz  |  Active NCO: %+.1f Hz",
                              hw_lo_hz / 1e6, nco_hz);
            }
            else
            {
                std::snprintf(line3, sizeof(line3), "HW LO: %.6f MHz  |  Doppler Compensation: OFF", hw_lo_hz / 1e6);
            }
            dl->AddText(ImVec2(box_pos.x + 8.0f, box_pos.y + 41.0f), IM_COL32(150, 205, 245, 235), line3);

            ImGui::Dummy(ImVec2(box_w, box_h + 2.0f));
        }

        // Visual Doppler shift gauge (-4 kHz .. 0 .. +4 kHz)
        {
            ImDrawList *dl = ImGui::GetWindowDrawList();
            ImVec2 g0 = ImGui::GetCursorScreenPos();
            float gw = ImGui::GetContentRegionAvail().x;
            float gh = 14.0f;
            ImVec2 g1(g0.x + gw, g0.y + gh);
            dl->AddRectFilled(g0, g1, IM_COL32(14, 20, 30, 230), 3.0f);
            float mid_x = g0.x + gw * 0.5f;
            dl->AddLine(ImVec2(mid_x, g0.y + 1), ImVec2(mid_x, g1.y - 1), IM_COL32(140, 165, 195, 140), 1.0f);

            float norm = std::clamp(static_cast<float>(dop / 4000.0), -1.0f, 1.0f);
            float px = mid_x + norm * (gw * 0.46f);
            ImU32 bar_col = dop_active ? ((dop >= 0.0) ? IM_COL32(55, 230, 160, 220) : IM_COL32(255, 170, 65, 220))
                                       : IM_COL32(110, 120, 135, 140);
            dl->AddRectFilled(ImVec2(std::min(mid_x, px), g0.y + 3), ImVec2(std::max(mid_x, px), g1.y - 3), bar_col, 2.0f);
            dl->AddCircleFilled(ImVec2(px, g0.y + gh * 0.5f), 4.2f, IM_COL32(235, 250, 255, 255));
            dl->AddText(ImVec2(g0.x + 4, g0.y), IM_COL32(130, 150, 175, 190), "-4k");
            dl->AddText(ImVec2(g1.x - 24, g0.y), IM_COL32(130, 150, 175, 190), "+4k");
            dl->AddRect(g0, g1, IM_COL32(50, 75, 105, 160), 3.0f);
            ImGui::Dummy(ImVec2(gw, gh + 3.0f));
        }

        // Mode radio buttons
        int mode = static_cast<int>(cfg_.doppler_mode);
        bool changed = false;
        changed |= ImGui::RadioButton("Baseband NCO", &mode, 0);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Phase-coherent digital NCO tracks Doppler continuously with zero PLL lock-loss (Recommended).");
        ImGui::SameLine();
        changed |= ImGui::RadioButton("HW Retune", &mode, 1);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Actively retunes the RTL-SDR hardware tuner frequency in real time from Gpredict Doppler.");
        ImGui::SameLine();
        changed |= ImGui::RadioButton("Off", &mode, 2);
        if (changed)
        {
            cfg_.doppler_mode = static_cast<DopplerMode>(mode);
            receiver_.applyDoppler(current_sat_, cfg_);
            cfg_.save();
        }

        if (ImGui::Checkbox("DC Block (Remove Spike)", &cfg_.dc_block))
        {
            receiver_.setDCBlockEnabled(cfg_.dc_block);
            cfg_.save();
        }
        ImGui::SameLine(0.0f, 10.0f);
        if (ImGui::Checkbox("LO Offset 50k", &cfg_.use_dc_offset))
        {
            receiver_.retuneNominalFrequency(cfg_);
            cfg_.save();
        }
        if (ImGui::Checkbox("Auto-Record on AOS (El >= 5 deg)", &cfg_.auto_record_on_aos))
            cfg_.save();

        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    void MissionDashboard::drawPassTable()
    {
        ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f), "UPCOMING PASSES (GPREDICT SGP4)");
        std::vector<PassInfo> passes_copy;
        {
            std::lock_guard<std::mutex> lock(orbit_mtx_);
            passes_copy = upcoming_passes_;
        }

        // Inline table (no nested scroll trap so mouse wheel smoothly scrolls LeftTrackingCol!)
        if (ImGui::BeginTable("PassTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("AOS (UTC)", ImGuiTableColumnFlags_WidthStretch, 0.27f);
            ImGui::TableSetupColumn("Max El", ImGuiTableColumnFlags_WidthStretch, 0.22f);
            ImGui::TableSetupColumn("Dur", ImGuiTableColumnFlags_WidthStretch, 0.23f);
            ImGui::TableSetupColumn("Doppler", ImGuiTableColumnFlags_WidthStretch, 0.28f);
            ImGui::TableHeadersRow();

            double now = GpredictTracker::nowUnixSeconds();
            int shown = 0;
            for (const auto &p : passes_copy)
            {
                if (++shown > 4)
                    break;
                ImGui::TableNextRow();
                bool active = (now >= p.aos_unix && now <= p.los_unix);
                if (active)
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(25, 95, 55, 110));

                ImGui::TableSetColumnIndex(0);
                ImGui::Text("%s", formatUtcTime(p.aos_unix).c_str());

                ImGui::TableSetColumnIndex(1);
                ImVec4 el_col = (p.max_el_deg >= 40.0) ? ImVec4(0.3f, 1.0f, 0.5f, 1.0f)
                              : (p.max_el_deg >= 20.0) ? ImVec4(1.0f, 0.85f, 0.35f, 1.0f)
                                                       : ImVec4(0.75f, 0.80f, 0.85f, 1.0f);
                ImGui::TextColored(el_col, "%.1f deg", p.max_el_deg);

                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%s", formatDuration(p.los_unix - p.aos_unix).c_str());

                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%+.1f/%+.1fk", p.max_doppler_hz / 1000.0, p.min_doppler_hz / 1000.0);
            }
            ImGui::EndTable();
        }
    }

    void MissionDashboard::drawSdrAndQthCard()
    {
        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f), "RTL-SDR & METEOR DECODER");

        const auto &devs = receiver_.getDevices();
        int sel_idx = receiver_.getSelectedDeviceIndex();
        std::string dev_label = (sel_idx >= 0 && sel_idx < static_cast<int>(devs.size()))
                                ? (devs[sel_idx].name + " [" + devs[sel_idx].source_type + "]")
                                : "No SDR Detected";

        ImGui::SetNextItemWidth(std::max(140.0f, ImGui::GetContentRegionAvail().x - 128.0f));
        if (ImGui::BeginCombo("##SdrDev", dev_label.c_str()))
        {
            for (int i = 0; i < static_cast<int>(devs.size()); ++i)
            {
                std::string lbl = devs[i].name + " [" + devs[i].source_type + "]";
                if (ImGui::Selectable(lbl.c_str(), i == sel_idx))
                {
                    if (devs[i].source_type == "file")
                    {
                        cfg_.doppler_mode = DopplerMode::Disabled;
                        banner_msg_ = "File Source selected (Doppler set to Off for recorded baseband)";
                    }
                    else if (devs[i].source_type == "rtlsdr" && cfg_.doppler_mode == DopplerMode::Disabled)
                    {
                        cfg_.doppler_mode = DopplerMode::BasebandNCO;
                    }
                    receiver_.selectDevice(i, cfg_);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Open", ImVec2(58.0f, 0.0f)) && sel_idx >= 0)
        {
            if (devs[sel_idx].source_type == "file")
                cfg_.doppler_mode = DopplerMode::Disabled;
            receiver_.selectDevice(sel_idx, cfg_);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Scan", ImVec2(58.0f, 0.0f)))
            receiver_.refreshDevices();

        double freq_mhz = cfg_.nominal_freq_hz / 1e6;
        ImGui::SetNextItemWidth(std::max(195.0f, ImGui::GetContentRegionAvail().x - 105.0f));
        if (ImGui::InputDouble("Freq (MHz)", &freq_mhz, 0.1, 1.0, "%.4f"))
        {
            cfg_.nominal_freq_hz = std::clamp(freq_mhz * 1e6, 24e6, 1800e6);
            receiver_.retuneNominalFrequency(cfg_);
            cfg_.save();
        }
        if (cfg_.doppler_mode == DopplerMode::HardwareRetune)
        {
            ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.35f, 1.0f),
                               "  Active HW Tuner: %.6f MHz (Gpredict Live)",
                               static_cast<double>(receiver_.getCurrentHwFrequency()) / 1e6);
        }
        else if (cfg_.doppler_mode == DopplerMode::BasebandNCO)
        {
            ImGui::TextColored(ImVec4(0.38f, 0.95f, 0.65f, 1.0f),
                               "  Active RX: %.6f MHz (LO %.3fM + NCO)",
                               receiver_.getEffectiveRxFreqHz() / 1e6,
                               static_cast<double>(receiver_.getCurrentHwFrequency()) / 1e6);
        }

        // Native SatDump RTL-SDR / SafeFileSource controls with comfortable height so nothing clips
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.06f, 0.08f, 0.11f, 1.0f));
        ImGui::BeginChild("SdrNativeControls", ImVec2(0, 198.0f), true);
        receiver_.drawSourceControlUI();
        ImGui::EndChild();
        ImGui::PopStyleColor();

        // Meteor Decoder Options (SatDump parameters)
        if (ImGui::Checkbox("RS(255,223) Check", &cfg_.rs_usecheck))
            cfg_.save();
        ImGui::SameLine(0.0f, 12.0f);
        if (ImGui::Checkbox("Fill Missing Lines", &cfg_.fill_missing))
            cfg_.save();

        // Observer QTH (Gpredict Ground Station) - wide fields so full coordinates never truncate!
        if (ImGui::CollapsingHeader("Observer QTH (Ground Station)", ImGuiTreeNodeFlags_DefaultOpen))
        {
            bool qth_changed = false;
            float qth_field_w = std::max(190.0f, ImGui::GetContentRegionAvail().x - 105.0f);
            ImGui::SetNextItemWidth(qth_field_w);
            qth_changed |= ImGui::InputDouble("Lat (deg)", &cfg_.qth_lat_deg, 0.01, 1.0, "%.5f");
            ImGui::SetNextItemWidth(qth_field_w);
            qth_changed |= ImGui::InputDouble("Lon (deg)", &cfg_.qth_lon_deg, 0.01, 1.0, "%.5f");
            ImGui::SetNextItemWidth(qth_field_w);
            qth_changed |= ImGui::InputDouble("Alt (m)", &cfg_.qth_alt_m, 10.0, 100.0, "%.1f");
            if (qth_changed)
            {
                cfg_.qth_lat_deg = std::clamp(cfg_.qth_lat_deg, -90.0, 90.0);
                cfg_.qth_lon_deg = std::clamp(cfg_.qth_lon_deg, -180.0, 180.0);
                force_recompute_ = true;
                cfg_.save();
            }
        }
    }

    void MissionDashboard::drawLeftTrackingColumn(float width, float height)
    {
        ImGui::BeginChild("LeftTrackingCol", ImVec2(width, height), true);

        float inner_w = ImGui::GetContentRegionAvail().x;
        drawWorldMap(inner_w, inner_w * 0.48f);

        ImGui::Spacing();

        // Polar Radar + Live Ephemeris Telemetry side-by-side
        float radar_sz = 136.0f;
        drawPolarRadar(radar_sz);
        ImGui::SameLine(0.0f, 8.0f);

        ImGui::BeginGroup();
        bool visible = current_sat_.valid && current_sat_.el_deg > 0.0;
        if (visible)
            drawBadge("IN PASS - VISIBLE", ImVec4(0.10f, 0.60f, 0.32f, 1.0f));
        else
            drawBadge("BELOW HORIZON", ImVec4(0.32f, 0.34f, 0.40f, 1.0f));

        ImGui::Text("AZ:  %6.1f deg", current_sat_.az_deg);
        ImGui::Text("EL:  %+6.1f deg", current_sat_.el_deg);
        ImGui::Text("RNG: %6.0f km", current_sat_.range_km);
        ImGui::Text("ALT: %6.0f km", current_sat_.alt_km);
        ImGui::Text("ORB: #%ld", current_sat_.orbit_num);

        // Countdown to AOS / LOS
        {
            std::lock_guard<std::mutex> lock(orbit_mtx_);
            if (!upcoming_passes_.empty())
            {
                double now = GpredictTracker::nowUnixSeconds();
                const auto &p0 = upcoming_passes_[0];
                if (now >= p0.aos_unix && now <= p0.los_unix)
                    ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.55f, 1.0f), "LOS in %s", formatDuration(p0.los_unix - now).c_str());
                else if (p0.aos_unix > now)
                    ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.35f, 1.0f), "AOS in %s", formatDuration(p0.aos_unix - now).c_str());
            }
        }
        ImGui::EndGroup();

        ImGui::Spacing();
        drawDopplerCard();
        ImGui::Spacing();
        drawPassTable();
        drawSdrAndQthCard();

        ImGui::EndChild();
    }

    void MissionDashboard::drawPipelineHealthStrip(const PipelineTelemetry &tel)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.07f, 0.10f, 0.15f, 1.0f));
        ImGui::BeginChild("PipelineHealthStrip", ImVec2(0, 38.0f), true, ImGuiWindowFlags_NoScrollbar);

        // Stage 1: SDR
        drawBadge(receiver_.isSourceRunning() ? "1. SDR LIVE" : "1. SDR IDLE",
                  receiver_.isSourceRunning() ? ImVec4(0.10f, 0.52f, 0.30f, 1.0f) : ImVec4(0.25f, 0.28f, 0.34f, 1.0f));
        ImGui::SameLine();
        ImGui::TextDisabled("->");
        ImGui::SameLine();

        // Stage 2: Doppler
        char dop_buf[48];
        std::snprintf(dop_buf, sizeof(dop_buf), "2. DOP %+.0fHz", current_sat_.doppler_shift_hz);
        drawBadge(dop_buf, cfg_.doppler_mode != DopplerMode::Disabled
                           ? ImVec4(0.12f, 0.42f, 0.62f, 1.0f) : ImVec4(0.30f, 0.30f, 0.34f, 1.0f));
        ImGui::SameLine();
        ImGui::TextDisabled("->");
        ImGui::SameLine();

        // Stage 3: Demod SNR
        char snr_buf[48];
        if (tel.has_snr)
            std::snprintf(snr_buf, sizeof(snr_buf), "3. SNR %.1fdB", tel.snr_db);
        else
            std::snprintf(snr_buf, sizeof(snr_buf), "3. DEMOD");
        ImVec4 snr_col = !tel.has_snr ? ImVec4(0.25f, 0.28f, 0.34f, 1.0f)
                       : (tel.snr_db >= 8.0f ? ImVec4(0.10f, 0.56f, 0.30f, 1.0f)
                       : (tel.snr_db >= 4.0f ? ImVec4(0.65f, 0.48f, 0.10f, 1.0f)
                                             : ImVec4(0.65f, 0.18f, 0.20f, 1.0f)));
        drawBadge(snr_buf, snr_col);
        ImGui::SameLine();
        ImGui::TextDisabled("->");
        ImGui::SameLine();

        // Stage 4: Viterbi / FEC
        char fec_buf[64];
        bool vit_sync = (tel.viterbi_state == "SYNCED");
        if (tel.has_viterbi)
            std::snprintf(fec_buf, sizeof(fec_buf), "4. VIT %s (%.2f)", vit_sync ? "LOCK" : "NOSYNC", tel.viterbi_ber);
        else
            std::snprintf(fec_buf, sizeof(fec_buf), "4. VITERBI/RS");
        drawBadge(fec_buf, vit_sync ? ImVec4(0.10f, 0.56f, 0.30f, 1.0f) : ImVec4(0.25f, 0.28f, 0.34f, 1.0f));
        ImGui::SameLine();
        ImGui::TextDisabled("->");
        ImGui::SameLine();

        // Stage 5: Deframer / MSU-MR
        bool def_sync = (tel.deframer_state == "SYNCED");
        char out_buf[64];
        if (tel.processing_active)
            std::snprintf(out_buf, sizeof(out_buf), "5. BUILD %.0f%% (%d PNG)",
                          tel.processing_progress * 100.0f, tel.generated_png_count);
        else if (tel.finalizing)
            std::snprintf(out_buf, sizeof(out_buf), "5. MSU-MR BUILDING...");
        else if (tel.total_cadus > 0)
            std::snprintf(out_buf, sizeof(out_buf), "5. CADU %llu", static_cast<unsigned long long>(tel.total_cadus));
        else
            std::snprintf(out_buf, sizeof(out_buf), "5. MSU-MR");
        drawBadge(out_buf, (def_sync || tel.finalizing || tel.processing_active) ? ImVec4(0.16f, 0.52f, 0.68f, 1.0f) : ImVec4(0.25f, 0.28f, 0.34f, 1.0f));

        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    void MissionDashboard::drawCenterPipelineColumn(float width, float height)
    {
        ImGui::BeginChild("CenterPipelineCol", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);

        PipelineTelemetry tel = receiver_.getTelemetry();
        drawPipelineHealthStrip(tel);

        // Spectrum + Waterfall interactive controls (Span/Zoom, dB Range, Peak Hold, Waterfall Colormap + Live Legend!)
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f), "RF SPECTRUM");
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::SmallButton("Full")) receiver_.setSpectrumSpanHz(0.0);
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("500k")) receiver_.setSpectrumSpanHz(500000.0);
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("250k")) receiver_.setSpectrumSpanHz(250000.0);
        ImGui::SameLine(0.0f, 3.0f);
        if (ImGui::SmallButton("150k")) receiver_.setSpectrumSpanHz(150000.0);

        ImGui::SameLine(0.0f, 10.0f);
        ImGui::SetNextItemWidth(105.0f);
        if (ImGui::SliderFloat("Min##fft", &cfg_.fft_min_db, -130.0f, -20.0f, "%.0f dB"))
            cfg_.fft_min_db = std::min(cfg_.fft_min_db, cfg_.fft_max_db - 5.0f);
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::SetNextItemWidth(105.0f);
        if (ImGui::SliderFloat("Max##fft", &cfg_.fft_max_db, -80.0f, 20.0f, "%.0f dB"))
            cfg_.fft_max_db = std::max(cfg_.fft_max_db, cfg_.fft_min_db + 5.0f);

        ImGui::SameLine(0.0f, 8.0f);
        bool pk = receiver_.getPeakHold();
        if (ImGui::Checkbox("Peak", &pk))
            receiver_.setPeakHold(pk);

        ImGui::SameLine(0.0f, 8.0f);
        ImGui::SetNextItemWidth(92.0f);
        if (ImGui::Combo("##cmap", &cfg_.colormap_index,
                         SpectrumWaterfallWidget::getColormapNames(),
                         SpectrumWaterfallWidget::getColormapCount()))
        {
            cfg_.save();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Waterfall color palette (maps signal power in dB to color)");
        ImGui::SameLine(0.0f, 5.0f);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f);
        receiver_.drawColormapLegend(ImVec2(54.0f, 14.0f));

        float avail_w = ImGui::GetContentRegionAvail().x;
        float avail_h = ImGui::GetContentRegionAvail().y;

        float fft_h = std::max(115.0f, avail_h * 0.23f);
        float wf_h = std::max(105.0f, avail_h * 0.21f);
        float pipe_h = std::max(245.0f, avail_h - fft_h - wf_h - 32.0f);

        double clicked_freq = 0.0;
        if (receiver_.drawFFT(ImVec2(avail_w, fft_h), clicked_freq))
        {
            cfg_.nominal_freq_hz = std::clamp(clicked_freq, 24e6, 1800e6);
            receiver_.retuneNominalFrequency(cfg_);
            cfg_.save();
        }
        receiver_.drawWaterfall(ImVec2(avail_w, wf_h));

        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f), "COMMUNICATIONS PIPELINE (I/Q -> EYE -> CONSTELLATION -> BITS -> VITERBI -> RS)");
        ImGui::SameLine(0.0f, 10.0f);
        if (ImGui::SmallButton(show_satdump_native_modules_ ? "Show Comm Stages" : "SatDump Modules"))
            show_satdump_native_modules_ = !show_satdump_native_modules_;
        if (!banner_msg_.empty())
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.35f, 1.0f), "  [%s]", banner_msg_.c_str());
        }

        ImGui::BeginChild("SatDumpPipelineArea", ImVec2(avail_w, pipe_h), true);
        if (show_satdump_native_modules_ && (receiver_.isPipelineRunning() || receiver_.isOfflineRunning() || receiver_.isFinalizingProducts()))
        {
            receiver_.drawPipelineModuleUIs();
        }
        else
        {
            comm_viz_.drawCompactView(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().y);
        }
        ImGui::EndChild();

        ImGui::EndChild();
    }

    void MissionDashboard::drawRightProductsColumn(float width, float height)
    {
        ImGui::BeginChild("RightProductsCol", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);

        ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f), "METEOR MSU-MR IMAGERY");
        const auto &prods = receiver_.getProducts();
        int sel_p = receiver_.getSelectedProductIndex();
        int img_w = 0, img_h = 0;
        receiver_.getSelectedImageSize(img_w, img_h);
        if (img_w > 0 && img_h > 0)
        {
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::TextDisabled("(%dx%d)", img_w, img_h);
        }

        std::string out_dir = receiver_.getLastOutputDirectory();
        if (!out_dir.empty())
        {
            float btn_right = ImGui::GetWindowContentRegionMax().x;
            float offset = (sel_p >= 0 && sel_p < static_cast<int>(prods.size())) ? 124.0f : 56.0f;
            ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 4.0f, btn_right - offset));
            if (sel_p >= 0 && sel_p < static_cast<int>(prods.size()))
            {
                if (ImGui::SmallButton("Open PNG"))
                {
                    ShellExecuteA(nullptr, "open", fs::absolute(prods[sel_p].full_path).string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                ImGui::SameLine(0.0f, 4.0f);
            }
            if (ImGui::SmallButton("Folder"))
            {
                ShellExecuteA(nullptr, "open", fs::absolute(out_dir).string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        }

        float avail_w = ImGui::GetContentRegionAvail().x;
        float avail_h = ImGui::GetContentRegionAvail().y;

        // Live animated Processing / Image Generation Progress Banner
        PipelineTelemetry tel = receiver_.getTelemetry();
        bool busy_building = tel.processing_active || receiver_.isOfflineRunning() || receiver_.isFinalizingProducts();
        float prog_banner_h = 0.0f;
        if (busy_building)
        {
            prog_banner_h = 84.0f;
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.14f, 0.21f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.22f, 0.72f, 0.92f, 0.85f));
            ImGui::BeginChild("ProcessingProgressCard", ImVec2(avail_w, prog_banner_h), true, ImGuiWindowFlags_NoScrollbar);

            // Header + Elapsed time
            char hdr_buf[96];
            std::snprintf(hdr_buf, sizeof(hdr_buf), "%s  (%.1fs)",
                          tel.processing_stage_label.empty() ? "Building Meteor PNG Imagery..." : tel.processing_stage_label.c_str(),
                          tel.processing_elapsed_sec);
            ImGui::TextColored(ImVec4(0.45f, 0.92f, 1.0f, 1.0f), "%s", hdr_buf);

            // Progress bar with smooth animated pulse shimmer so user always knows it's actively working
            float frac = std::clamp(tel.processing_progress, 0.02f, 0.99f);
            char pct_buf[48];
            std::snprintf(pct_buf, sizeof(pct_buf), "%.0f%%  (%d / ~%d PNGs)",
                          frac * 100.0f, tel.generated_png_count, std::max(1, tel.expected_png_count));
            ImVec2 bar_pos = ImGui::GetCursorScreenPos();
            float bar_w = ImGui::GetContentRegionAvail().x;
            float bar_h = 20.0f;
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.16f, 0.68f, 0.82f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.05f, 0.08f, 0.13f, 1.0f));
            ImGui::ProgressBar(frac, ImVec2(bar_w, bar_h), pct_buf);
            ImGui::PopStyleColor(2);

            // Animated moving highlight sweep across filled part
            float phase = static_cast<float>(std::fmod(ImGui::GetTime() * 0.9, 1.3)) - 0.15f;
            float fill_w = bar_w * frac;
            if (fill_w > 10.0f)
            {
                float sx0 = bar_pos.x + std::clamp(phase * fill_w, 0.0f, fill_w);
                float sx1 = bar_pos.x + std::clamp((phase + 0.22f) * fill_w, 0.0f, fill_w);
                if (sx1 > sx0 + 1.0f)
                {
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        ImVec2(sx0, bar_pos.y + 1.0f), ImVec2(sx1, bar_pos.y + bar_h - 1.0f),
                        IM_COL32(255, 255, 255, 55), 2.0f);
                }
            }

            if (!tel.processing_detail.empty())
                ImGui::TextColored(ImVec4(0.75f, 0.88f, 0.95f, 1.0f), "%s", tel.processing_detail.c_str());
            else
                ImGui::TextDisabled("SatDump is decoding MSU-MR scanlines & rendering RGB composites...");

            ImGui::EndChild();
            ImGui::PopStyleColor(2);
            ImGui::Spacing();
            avail_h = std::max(160.0f, ImGui::GetContentRegionAvail().y);
        }

        float viewer_h = std::max(150.0f, avail_h * (busy_building ? 0.48f : 0.52f));
        float list_h = std::max(85.0f, avail_h * 0.24f);
        float log_h = std::max(65.0f, avail_h - viewer_h - list_h - 36.0f);

        // Decoded Meteor image viewer (pan/zoom via SatDump ImageViewWidget)
        receiver_.drawSelectedProduct(ImVec2(avail_w, viewer_h));

        ImGui::Spacing();
        static bool show_all_variants = false;
        int primary_count = 0;
        for (const auto &p : prods)
            if (p.is_primary) primary_count++;

        ImGui::Text("Meteor Photos (%d key / %zu total)", primary_count, prods.size());
        ImGui::SameLine();
        ImGui::Checkbox("All variants", &show_all_variants);

        ImGui::BeginChild("ProductsList", ImVec2(avail_w, list_h), true);
        for (int i = 0; i < static_cast<int>(prods.size()); ++i)
        {
            if (!show_all_variants && !prods[i].is_primary)
                continue;
            std::string label = prods[i].display_name.empty()
                                ? ("[" + prods[i].category + "] " + prods[i].name)
                                : prods[i].display_name;
            if (ImGui::Selectable((label + "##prod" + std::to_string(i)).c_str(), i == sel_p, ImGuiSelectableFlags_AllowDoubleClick))
            {
                receiver_.selectProduct(i);
                if (ImGui::IsMouseDoubleClicked(0))
                    ShellExecuteA(nullptr, "open", fs::absolute(prods[i].full_path).string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\n(Double-click to open full PNG)", prods[i].full_path.c_str());
        }
        if (prods.empty())
            ImGui::TextDisabled("Waiting for decoded Meteor PNG photos (press STOP RECEPTION or Process Baseband)...");
        ImGui::EndChild();

        ImGui::Spacing();
        {
            std::lock_guard<std::mutex> lock(tle_status_mtx_);
            ImGui::Text("Activity Log  |  TLE: %s", tle_status_.c_str());
        }
        ImGui::BeginChild("ActivityLog", ImVec2(avail_w, log_h), true);
        auto logs = receiver_.getRecentLogs(30);
        for (const auto &line : logs)
            ImGui::TextUnformatted(line.c_str());
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 5.0f)
            ImGui::SetScrollHereY(1.0f);
        ImGui::EndChild();

        ImGui::EndChild();
    }

    void MissionDashboard::drawOfflineDialogModal()
    {
        if (show_offline_modal_)
        {
            ImGui::OpenPopup("Process Meteor Baseband File");
            show_offline_modal_ = false;
        }

        if (ImGui::BeginPopupModal("Process Meteor Baseband File", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::Text("Run SatDump Meteor pipeline on an IQ baseband recording:");
            ImGui::Separator();

            ImGui::SetNextItemWidth(360.0f);
            ImGui::InputText("File", offline_file_buf_, sizeof(offline_file_buf_));
            ImGui::SameLine();
            if (ImGui::Button("Browse...", ImVec2(90.0f, 0.0f)))
            {
                std::string f;
                if (browseForBasebandFile(f))
                {
                    std::snprintf(offline_file_buf_, sizeof(offline_file_buf_), "%s", f.c_str());
                    HeaderInfo hdr = try_parse_header(f);
                    if (hdr.valid)
                    {
                        if (hdr.samplerate > 0)
                            offline_sr_hz_ = hdr.samplerate;
                        if (!hdr.type.empty())
                            offline_bb_type_ = hdr.type;
                        offline_detect_msg_ = "Auto-detected from file header: " + std::string(offline_bb_type_) +
                                              " @ " + std::to_string(offline_sr_hz_) + " Hz";
                    }
                    else
                    {
                        offline_detect_msg_ = "Header not detected; verify format & sample rate below.";
                    }
                }
            }

            if (!offline_detect_msg_.empty())
                ImGui::TextColored(ImVec4(0.45f, 0.90f, 0.65f, 1.0f), "%s", offline_detect_msg_.c_str());

            ImGui::SetNextItemWidth(260.0f);
            offline_bb_type_.draw_playback_combo("Baseband Format");

            int sr_int = static_cast<int>(std::clamp<uint64_t>(offline_sr_hz_, 50000ULL, 30000000ULL));
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::InputInt("Sample Rate (Hz)", &sr_int, 10000, 100000))
                offline_sr_hz_ = static_cast<uint64_t>(std::clamp(sr_int, 50000, 30000000));

            ImGui::TextDisabled("Active Pipeline: %s", cfg_.selected_pipeline.c_str());
            ImGui::Separator();

            if (ImGui::Button("Start Decoding", ImVec2(140, 0)))
            {
                std::string err;
                if (!receiver_.startOfflineBaseband(offline_file_buf_, std::string(offline_bb_type_),
                                                    offline_sr_hz_, cfg_, err))
                {
                    banner_msg_ = err;
                }
                else
                {
                    banner_msg_ = "Offline Meteor decoding started!";
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(100, 0)))
            {
                ImGui::CloseCurrentPopup();
            }

            ImGui::EndPopup();
        }
    }
}
