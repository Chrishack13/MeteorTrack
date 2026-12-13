#pragma once

#include "imgui/imgui.h"
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace meteortrack
{
    enum class WaterfallColormap
    {
        Turbo = 0,
        GQRX = 1,
        Viridis = 2,
        Inferno = 3,
        Classic = 4
    };

    class SpectrumWaterfallWidget
    {
    public:
        SpectrumWaterfallWidget(int max_fft_size = 16384, int history_rows = 220);
        ~SpectrumWaterfallWidget();

        // Push a new FFT magnitude array (dB, length = fft_size, DC-centered [-bw/2 .. +bw/2])
        void pushFFT(const float *values, int size);
        void clear();

        // Frequency / RF metadata (updates instantly even when SDR is stopped)
        void setCenterFrequency(double center_freq_hz, double samplerate_hz);
        void setMeteorMarkers(double nominal_freq_hz, double tracked_rx_freq_hz, double passband_bw_hz);

        // Display controls
        void setRangeDb(float min_db, float max_db);
        void setColormap(int colormap_index);
        void setZoomSpanHz(double span_hz); // <= 0 means full bandwidth
        void resetZoom();

        // Draw spectrum & synced waterfall. Returns true and sets clicked_freq_hz if user left-clicks to tune.
        bool drawSpectrum(ImVec2 size, double &clicked_freq_hz);
        void drawWaterfall(ImVec2 size);
        void drawColormapLegend(ImVec2 size) const;

        // Public UI state
        float min_db = -85.0f;
        float max_db = -10.0f;
        int colormap_index = 0;
        bool peak_hold = true;
        float zoom_factor = 1.0f;      // 1.0 = full bandwidth, up to 16.0x zoomed in
        double pan_offset_hz = 0.0;    // offset from center_freq_hz when zoomed in

        double getVisibleSpanHz() const;
        double getVisibleMinFreqHz() const;
        double getVisibleMaxFreqHz() const;

        static const char *const *getColormapNames();
        static int getColormapCount();

    private:
        void rebuildPalette(int index);
        void rebuildWaterfallTextureLocked(int out_w);
        void ensureTextureLocked();
        void clampPan();
        uint32_t mapDbToRgba(float db) const;

        int max_fft_size_;
        int history_rows_;
        int fft_size_ = 2048;

        double center_freq_hz_ = 137900000.0;
        double samplerate_hz_ = 1024000.0;
        double nominal_freq_hz_ = 137900000.0;
        double tracked_rx_freq_hz_ = 137900000.0;
        double passband_bw_hz_ = 110000.0;

        mutable std::mutex mtx_;
        std::vector<float> latest_fft_;
        std::vector<float> peak_fft_;
        bool has_data_ = false;

        // Raw dB ring buffer [history_rows_ * max_fft_size_] so colormap/dB/zoom re-renders ALL rows instantly!
        std::vector<float> wf_db_ring_;
        int wf_write_row_ = 0;
        int wf_valid_rows_ = 0;

        // Palette LUT (256 RGBA colors)
        uint32_t palette_[256] = {};
        int active_palette_idx_ = -1;

        // OpenGL texture
        unsigned int wf_tex_id_ = 0;
        int wf_tex_w_ = 0;
        std::vector<uint32_t> wf_rgba_buf_;
        bool wf_dirty_ = true;

        // Drag-pan state
        bool dragging_pan_ = false;
    };
}
