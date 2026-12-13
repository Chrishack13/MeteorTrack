#pragma once

#include "app_config.h"
#include "gpredict_tracker.h"
#include "meteor_receiver.h"
#include "comm_pipeline_viz.h"
#include "common/dsp/io/baseband_type.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace meteortrack
{
    class MissionDashboard
    {
    public:
        MissionDashboard(AppConfig &cfg, GpredictTracker &tracker, MeteorReceiver &receiver);
        ~MissionDashboard();

        void initResources();
        void renderFrame(float window_w, float window_h);

    private:
        void updateTrackingAndDoppler();
        void recomputePassesAndTrack();
        void startTleUpdateAsync();

        void drawTopCommandBar(float width);
        void drawLeftTrackingColumn(float width, float height);
        void drawCenterPipelineColumn(float width, float height);
        void drawRightProductsColumn(float width, float height);

        void drawWorldMap(float width, float height);
        void drawPolarRadar(float size);
        void drawDopplerCard();
        void drawPassTable();
        void drawSdrAndQthCard();
        void drawPipelineHealthStrip(const PipelineTelemetry &tel);
        void drawOfflineDialogModal();

        AppConfig &cfg_;
        GpredictTracker &tracker_;
        MeteorReceiver &receiver_;
        CommPipelineVisualizer comm_viz_;
        bool show_satdump_native_modules_ = false;

        // Cached orbital state
        SatState current_sat_;
        mutable std::mutex orbit_mtx_;
        std::vector<GroundTrackPoint> ground_track_;
        std::vector<PassInfo> upcoming_passes_;
        std::vector<std::pair<double, double>> cached_footprint_;
        double last_sat_eval_ = 0.0;
        double last_footprint_update_ = 0.0;
        double last_track_update_ = 0.0;
        double last_pass_update_ = 0.0;
        bool force_recompute_ = true;
        std::atomic<bool> pass_computing_{false};
        std::thread pass_thread_;

        // Auto-record on AOS tracking state
        bool auto_recorded_this_pass_ = false;

        // World map texture (loaded from SatDump nasa_night.jpg)
        unsigned int world_map_tex_ = 0;
        int world_map_w_ = 0;
        int world_map_h_ = 0;

        // Async TLE update
        std::atomic<bool> tle_updating_{false};
        std::thread tle_thread_;
        std::mutex tle_status_mtx_;
        std::string tle_status_ = "Ready";

        // UI status / dialogs
        std::string banner_msg_;
        bool show_offline_modal_ = false;
        char offline_file_buf_[512] = {};
        dsp::BasebandType offline_bb_type_{dsp::CS_16};
        uint64_t offline_sr_hz_ = 1024000;
        std::string offline_detect_msg_;
    };
}
