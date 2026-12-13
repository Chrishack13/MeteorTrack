#include "spectrum_waterfall.h"
#include "imgui/imgui_image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace meteortrack
{
    namespace
    {
        struct ColorStop
        {
            float pos;
            uint8_t r, g, b;
        };

        uint32_t packRgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
        {
            return (static_cast<uint32_t>(a) << 24) |
                   (static_cast<uint32_t>(b) << 16) |
                   (static_cast<uint32_t>(g) << 8) |
                   static_cast<uint32_t>(r);
        }

        void buildGradientLut(const ColorStop *stops, int count, uint32_t out_lut[256])
        {
            for (int i = 0; i < 256; ++i)
            {
                float t = static_cast<float>(i) / 255.0f;
                int seg = 0;
                while (seg + 1 < count - 1 && t > stops[seg + 1].pos)
                    seg++;
                const auto &a = stops[seg];
                const auto &b = stops[seg + 1];
                float span = std::max(1e-5f, b.pos - a.pos);
                float f = std::clamp((t - a.pos) / span, 0.0f, 1.0f);
                uint8_t r = static_cast<uint8_t>(std::round(a.r + (b.r - a.r) * f));
                uint8_t g = static_cast<uint8_t>(std::round(a.g + (b.g - a.g) * f));
                uint8_t bl = static_cast<uint8_t>(std::round(a.b + (b.b - a.b) * f));
                out_lut[i] = packRgba(r, g, bl, 255);
            }
        }

        double chooseNiceStep(double span_hz, int target_ticks)
        {
            double raw = span_hz / std::max(2, target_ticks);
            double mag = std::pow(10.0, std::floor(std::log10(std::max(1.0, raw))));
            double norm = raw / mag;
            if (norm <= 1.5) return 1.0 * mag;
            if (norm <= 3.0) return 2.0 * mag;
            if (norm <= 7.0) return 5.0 * mag;
            return 10.0 * mag;
        }

        void formatFreqLabel(double freq_hz, double step_hz, char *buf, size_t buf_sz)
        {
            if (step_hz < 5000.0)
                std::snprintf(buf, buf_sz, "%.4fM", freq_hz / 1e6);
            else if (step_hz < 50000.0)
                std::snprintf(buf, buf_sz, "%.3fM", freq_hz / 1e6);
            else
                std::snprintf(buf, buf_sz, "%.2fM", freq_hz / 1e6);
        }
    }

    const char *const *SpectrumWaterfallWidget::getColormapNames()
    {
        static const char *const kNames[] = {"Turbo", "GQRX", "Viridis", "Inferno", "Classic"};
        return kNames;
    }

    int SpectrumWaterfallWidget::getColormapCount()
    {
        return 5;
    }

    SpectrumWaterfallWidget::SpectrumWaterfallWidget(int max_fft_size, int history_rows)
        : max_fft_size_(max_fft_size), history_rows_(history_rows)
    {
        latest_fft_.assign(max_fft_size_, -120.0f);
        peak_fft_.assign(max_fft_size_, -120.0f);
        wf_db_ring_.assign(static_cast<size_t>(history_rows_) * max_fft_size_, -130.0f);
        rebuildPalette(0);
    }

    SpectrumWaterfallWidget::~SpectrumWaterfallWidget()
    {
        if (wf_tex_id_ != 0 && deleteImageTexture)
            deleteImageTexture(wf_tex_id_);
    }

    void SpectrumWaterfallWidget::rebuildPalette(int index)
    {
        int clamped = std::clamp(index, 0, getColormapCount() - 1);
        if (clamped == active_palette_idx_)
            return;

        static const ColorStop kTurbo[] = {
            {0.00f, 18, 22, 58},
            {0.18f, 38, 92, 220},
            {0.38f, 28, 198, 210},
            {0.58f, 125, 240, 82},
            {0.78f, 250, 190, 35},
            {0.92f, 235, 65, 25},
            {1.00f, 175, 18, 18}
        };
        static const ColorStop kGqrx[] = {
            {0.00f, 6, 10, 28},
            {0.22f, 12, 34, 115},
            {0.45f, 18, 130, 215},
            {0.68f, 55, 225, 215},
            {0.84f, 250, 235, 70},
            {0.95f, 255, 110, 25},
            {1.00f, 255, 255, 255}
        };
        static const ColorStop kViridis[] = {
            {0.00f, 36, 12, 62},
            {0.25f, 59, 82, 139},
            {0.50f, 33, 145, 140},
            {0.75f, 94, 201, 98},
            {1.00f, 253, 231, 37}
        };
        static const ColorStop kInferno[] = {
            {0.00f, 6, 4, 14},
            {0.25f, 74, 12, 107},
            {0.50f, 165, 44, 96},
            {0.75f, 237, 105, 37},
            {0.92f, 251, 182, 26},
            {1.00f, 252, 255, 164}
        };
        static const ColorStop kClassic[] = {
            {0.00f, 0, 0, 0},
            {0.25f, 0, 28, 150},
            {0.50f, 140, 0, 175},
            {0.75f, 255, 90, 0},
            {0.92f, 255, 245, 40},
            {1.00f, 255, 255, 255}
        };

        switch (clamped)
        {
        case 0: buildGradientLut(kTurbo, 7, palette_); break;
        case 1: buildGradientLut(kGqrx, 7, palette_); break;
        case 2: buildGradientLut(kViridis, 5, palette_); break;
        case 3: buildGradientLut(kInferno, 6, palette_); break;
        default: buildGradientLut(kClassic, 6, palette_); break;
        }
        active_palette_idx_ = clamped;
        colormap_index = clamped;
        wf_dirty_ = true;
    }

    void SpectrumWaterfallWidget::setColormap(int index)
    {
        std::lock_guard<std::mutex> lock(mtx_);
        rebuildPalette(index);
    }

    void SpectrumWaterfallWidget::setRangeDb(float min_v, float max_v)
    {
        std::lock_guard<std::mutex> lock(mtx_);
        float clamped_min = std::min(min_v, max_v - 5.0f);
        float clamped_max = std::max(max_v, clamped_min + 5.0f);
        if (std::abs(clamped_min - min_db) > 1e-3f || std::abs(clamped_max - max_db) > 1e-3f)
        {
            min_db = clamped_min;
            max_db = clamped_max;
            wf_dirty_ = true;
        }
    }

    void SpectrumWaterfallWidget::setCenterFrequency(double center_freq_hz, double samplerate_hz)
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (samplerate_hz > 1000.0)
            samplerate_hz_ = samplerate_hz;
        center_freq_hz_ = center_freq_hz;
        clampPan();
    }

    void SpectrumWaterfallWidget::setMeteorMarkers(double nominal_freq_hz, double tracked_rx_freq_hz, double passband_bw_hz)
    {
        std::lock_guard<std::mutex> lock(mtx_);
        nominal_freq_hz_ = nominal_freq_hz;
        tracked_rx_freq_hz_ = tracked_rx_freq_hz;
        passband_bw_hz_ = std::max(10000.0, passband_bw_hz);
    }

    void SpectrumWaterfallWidget::setZoomSpanHz(double span_hz)
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (span_hz <= 0.0 || span_hz >= samplerate_hz_)
        {
            zoom_factor = 1.0f;
            pan_offset_hz = 0.0;
        }
        else
        {
            zoom_factor = std::clamp(static_cast<float>(samplerate_hz_ / span_hz), 1.0f, 16.0f);
            // Center view on tracked Meteor RX frequency when zooming in!
            pan_offset_hz = tracked_rx_freq_hz_ - center_freq_hz_;
            clampPan();
        }
        wf_dirty_ = true;
    }

    void SpectrumWaterfallWidget::resetZoom()
    {
        std::lock_guard<std::mutex> lock(mtx_);
        zoom_factor = 1.0f;
        pan_offset_hz = 0.0;
        wf_dirty_ = true;
    }

    void SpectrumWaterfallWidget::clampPan()
    {
        zoom_factor = std::clamp(zoom_factor, 1.0f, 16.0f);
        double visible_span = samplerate_hz_ / static_cast<double>(zoom_factor);
        double max_pan = std::max(0.0, 0.5 * (samplerate_hz_ - visible_span));
        pan_offset_hz = std::clamp(pan_offset_hz, -max_pan, max_pan);
    }

    double SpectrumWaterfallWidget::getVisibleSpanHz() const
    {
        return samplerate_hz_ / std::max(1.0, static_cast<double>(zoom_factor));
    }

    double SpectrumWaterfallWidget::getVisibleMinFreqHz() const
    {
        return center_freq_hz_ + pan_offset_hz - 0.5 * getVisibleSpanHz();
    }

    double SpectrumWaterfallWidget::getVisibleMaxFreqHz() const
    {
        return center_freq_hz_ + pan_offset_hz + 0.5 * getVisibleSpanHz();
    }

    void SpectrumWaterfallWidget::clear()
    {
        std::lock_guard<std::mutex> lock(mtx_);
        std::fill(latest_fft_.begin(), latest_fft_.end(), -120.0f);
        std::fill(peak_fft_.begin(), peak_fft_.end(), -120.0f);
        std::fill(wf_db_ring_.begin(), wf_db_ring_.end(), -130.0f);
        wf_write_row_ = 0;
        wf_valid_rows_ = 0;
        has_data_ = false;
        wf_dirty_ = true;
    }

    void SpectrumWaterfallWidget::pushFFT(const float *values, int size)
    {
        if (!values || size <= 0)
            return;

        std::lock_guard<std::mutex> lock(mtx_);
        int sz = std::min(size, max_fft_size_);
        if (sz != fft_size_)
        {
            fft_size_ = sz;
            std::fill(peak_fft_.begin(), peak_fft_.begin() + sz, -130.0f);
        }

        std::memcpy(latest_fft_.data(), values, static_cast<size_t>(sz) * sizeof(float));
        if (!has_data_)
        {
            std::memcpy(peak_fft_.data(), values, static_cast<size_t>(sz) * sizeof(float));
            has_data_ = true;
        }
        else
        {
            for (int i = 0; i < sz; ++i)
                peak_fft_[i] = std::max(values[i], peak_fft_[i] - 0.12f); // smooth peak-hold decay
        }

        // Write raw dB row into ring buffer
        float *row_dst = wf_db_ring_.data() + static_cast<size_t>(wf_write_row_) * max_fft_size_;
        std::memcpy(row_dst, values, static_cast<size_t>(sz) * sizeof(float));
        wf_write_row_ = (wf_write_row_ + 1) % history_rows_;
        if (wf_valid_rows_ < history_rows_)
            wf_valid_rows_++;
        wf_dirty_ = true;
    }

    uint32_t SpectrumWaterfallWidget::mapDbToRgba(float db) const
    {
        float norm = (db - min_db) / std::max(1.0f, max_db - min_db);
        int idx = std::clamp(static_cast<int>(std::round(norm * 255.0f)), 0, 255);
        return palette_[idx];
    }

    void SpectrumWaterfallWidget::ensureTextureLocked()
    {
        if (wf_tex_id_ == 0 && makeImageTexture)
            wf_tex_id_ = makeImageTexture();
    }

    void SpectrumWaterfallWidget::rebuildWaterfallTextureLocked(int out_w)
    {
        out_w = std::clamp(out_w, 128, 1200);
        ensureTextureLocked();
        if (wf_tex_id_ == 0 || !updateImageTexture)
            return;

        wf_tex_w_ = out_w;
        wf_rgba_buf_.resize(static_cast<size_t>(out_w) * history_rows_);

        double full_min = center_freq_hz_ - 0.5 * samplerate_hz_;
        double vis_min = getVisibleMinFreqHz();
        double vis_span = getVisibleSpanHz();
        double bin_scale = static_cast<double>(fft_size_) / std::max(1.0, samplerate_hz_);

        // Precompute visible bin range [b0, b1] for each pixel column x
        std::vector<int> col_b0(out_w), col_b1(out_w);
        for (int x = 0; x < out_w; ++x)
        {
            double f0 = vis_min + vis_span * (static_cast<double>(x) / static_cast<double>(out_w));
            double f1 = vis_min + vis_span * (static_cast<double>(x + 1) / static_cast<double>(out_w));
            int b0 = std::clamp(static_cast<int>(std::floor((f0 - full_min) * bin_scale)), 0, fft_size_ - 1);
            int b1 = std::clamp(static_cast<int>(std::ceil((f1 - full_min) * bin_scale)), b0, fft_size_ - 1);
            col_b0[x] = b0;
            col_b1[x] = b1;
        }

        // Row 0 at top of waterfall = newest FFT row
        uint32_t bg_col = palette_[0];
        for (int r = 0; r < history_rows_; ++r)
        {
            uint32_t *dst_row = wf_rgba_buf_.data() + static_cast<size_t>(r) * out_w;
            if (r >= wf_valid_rows_)
            {
                std::fill(dst_row, dst_row + out_w, bg_col);
                continue;
            }
            int ring_idx = (wf_write_row_ - 1 - r + history_rows_) % history_rows_;
            const float *src_db = wf_db_ring_.data() + static_cast<size_t>(ring_idx) * max_fft_size_;

            for (int x = 0; x < out_w; ++x)
            {
                int b0 = col_b0[x];
                int b1 = col_b1[x];
                float vmax = src_db[b0];
                for (int b = b0 + 1; b <= b1; ++b)
                    if (src_db[b] > vmax)
                        vmax = src_db[b];
                dst_row[x] = mapDbToRgba(vmax);
            }
        }

        updateImageTexture(wf_tex_id_, wf_rgba_buf_.data(), out_w, history_rows_);
        wf_dirty_ = false;
    }

    bool SpectrumWaterfallWidget::drawSpectrum(ImVec2 size, double &clicked_freq_hz)
    {
        bool tuned = false;
        std::lock_guard<std::mutex> lock(mtx_);

        ImVec2 p0 = ImGui::GetCursorScreenPos();
        float w = std::max(120.0f, size.x);
        float h = std::max(80.0f, size.y);
        ImVec2 p1(p0.x + w, p0.y + h);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        // Reserve interactive area
        ImGui::InvisibleButton("##SpectrumCanvas", ImVec2(w, h),
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        bool hovered = ImGui::IsItemHovered();

        const float pad_left = 48.0f;
        const float pad_right = 8.0f;
        const float pad_top = 8.0f;
        const float pad_bot = 20.0f;

        ImVec2 plot0(p0.x + pad_left, p0.y + pad_top);
        ImVec2 plot1(p1.x - pad_right, p1.y - pad_bot);
        float pw = std::max(40.0f, plot1.x - plot0.x);
        float ph = std::max(30.0f, plot1.y - plot0.y);

        // Background
        dl->AddRectFilled(p0, p1, IM_COL32(8, 12, 19, 255), 4.0f);
        dl->AddRectFilled(plot0, plot1, IM_COL32(10, 16, 25, 255));

        // Interactive Mouse Wheel Zoom (anchored around cursor frequency!)
        if (hovered)
        {
            ImGuiIO &io = ImGui::GetIO();
            if (std::abs(io.MouseWheel) > 0.01f)
            {
                float rel_x = std::clamp((io.MousePos.x - plot0.x) / pw, 0.0f, 1.0f);
                double freq_under_mouse = getVisibleMinFreqHz() + getVisibleSpanHz() * rel_x;
                float mult = (io.MouseWheel > 0.0f) ? 1.25f : (1.0f / 1.25f);
                zoom_factor = std::clamp(zoom_factor * mult, 1.0f, 16.0f);
                double new_span = getVisibleSpanHz();
                double new_min = freq_under_mouse - rel_x * new_span;
                pan_offset_hz = (new_min + 0.5 * new_span) - center_freq_hz_;
                clampPan();
                wf_dirty_ = true;
            }
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                zoom_factor = 1.0f;
                pan_offset_hz = 0.0;
                wf_dirty_ = true;
            }
            // Right-drag pans horizontally when zoomed in
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 2.0f) && zoom_factor > 1.01f)
            {
                float dx = io.MouseDelta.x;
                pan_offset_hz -= (static_cast<double>(dx) / static_cast<double>(pw)) * getVisibleSpanHz();
                clampPan();
                wf_dirty_ = true;
            }
            // Left-click tunes nominal frequency directly
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                io.MousePos.x >= plot0.x && io.MousePos.x <= plot1.x &&
                io.MousePos.y >= plot0.y && io.MousePos.y <= plot1.y)
            {
                float rel_x = std::clamp((io.MousePos.x - plot0.x) / pw, 0.0f, 1.0f);
                clicked_freq_hz = getVisibleMinFreqHz() + getVisibleSpanHz() * rel_x;
                tuned = true;
            }
        }

        double vis_min = getVisibleMinFreqHz();
        double vis_max = getVisibleMaxFreqHz();
        double vis_span = std::max(1.0, vis_max - vis_min);

        auto freqToX = [&](double f) -> float {
            return plot0.x + static_cast<float>((f - vis_min) / vis_span) * pw;
        };
        auto dbToY = [&](float db) -> float {
            float norm = (db - min_db) / std::max(1.0f, max_db - min_db);
            return plot1.y - std::clamp(norm, 0.0f, 1.0f) * ph;
        };

        // Horizontal dB gridlines
        float db_span = std::max(10.0f, max_db - min_db);
        float db_step = (db_span <= 40.0f) ? 5.0f : (db_span <= 85.0f ? 10.0f : 20.0f);
        float first_db = std::ceil(min_db / db_step) * db_step;
        for (float d = first_db; d <= max_db + 0.01f; d += db_step)
        {
            float y = dbToY(d);
            dl->AddLine(ImVec2(plot0.x, y), ImVec2(plot1.x, y), IM_COL32(60, 90, 125, 65));
            char lbl[16];
            std::snprintf(lbl, sizeof(lbl), "%.0f dB", d);
            dl->AddText(ImVec2(p0.x + 3.0f, y - 6.0f), IM_COL32(145, 170, 198, 220), lbl);
        }

        // Vertical Frequency gridlines (adaptive MHz/kHz ticks!)
        int target_ticks = std::clamp(static_cast<int>(pw / 85.0f), 4, 12);
        double f_step = chooseNiceStep(vis_span, target_ticks);
        double first_f = std::ceil(vis_min / f_step) * f_step;
        for (double f = first_f; f <= vis_max + 1.0; f += f_step)
        {
            float x = freqToX(f);
            dl->AddLine(ImVec2(x, plot0.y), ImVec2(x, plot1.y), IM_COL32(60, 90, 125, 65));
            char flbl[32];
            formatFreqLabel(f, f_step, flbl, sizeof(flbl));
            float tw = ImGui::CalcTextSize(flbl).x;
            dl->AddText(ImVec2(std::clamp(x - tw * 0.5f, plot0.x, plot1.x - tw), plot1.y + 3.0f),
                        IM_COL32(155, 190, 225, 230), flbl);
        }

        // Clip interior drawings to plot area
        dl->PushClipRect(plot0, plot1, true);

        // Shaded Meteor Passband Box centered on Gpredict Doppler-tracked RX frequency
        float pb_x0 = freqToX(tracked_rx_freq_hz_ - 0.5 * passband_bw_hz_);
        float pb_x1 = freqToX(tracked_rx_freq_hz_ + 0.5 * passband_bw_hz_);
        dl->AddRectFilled(ImVec2(pb_x0, plot0.y), ImVec2(pb_x1, plot1.y), IM_COL32(40, 215, 160, 28));
        dl->AddLine(ImVec2(pb_x0, plot0.y), ImVec2(pb_x0, plot1.y), IM_COL32(45, 220, 165, 90), 1.0f);
        dl->AddLine(ImVec2(pb_x1, plot0.y), ImVec2(pb_x1, plot1.y), IM_COL32(45, 220, 165, 90), 1.0f);

        // Nominal TX marker (amber)
        float nom_x = freqToX(nominal_freq_hz_);
        if (nom_x >= plot0.x && nom_x <= plot1.x)
        {
            dl->AddLine(ImVec2(nom_x, plot0.y), ImVec2(nom_x, plot1.y), IM_COL32(255, 185, 55, 150), 1.0f);
            char nlbl[40];
            std::snprintf(nlbl, sizeof(nlbl), "TX %.3fM", nominal_freq_hz_ / 1e6);
            dl->AddText(ImVec2(nom_x + 4.0f, plot0.y + 16.0f), IM_COL32(255, 200, 80, 220), nlbl);
        }

        // Gpredict Doppler-tracked RX carrier marker (bright emerald/red VFO needle)
        float rx_x = freqToX(tracked_rx_freq_hz_);
        if (rx_x >= plot0.x && rx_x <= plot1.x)
        {
            dl->AddLine(ImVec2(rx_x, plot0.y), ImVec2(rx_x, plot1.y), IM_COL32(60, 255, 150, 230), 1.6f);
            char rlbl[48];
            std::snprintf(rlbl, sizeof(rlbl), "RX %.4fM", tracked_rx_freq_hz_ / 1e6);
            dl->AddText(ImVec2(rx_x + 4.0f, plot0.y + 2.0f), IM_COL32(80, 255, 165, 255), rlbl);
        }

        // Subtle HW LO DC-spike marker if offset from RX
        if (std::abs(center_freq_hz_ - nominal_freq_hz_) > 5000.0)
        {
            float dc_x = freqToX(center_freq_hz_);
            if (dc_x >= plot0.x && dc_x <= plot1.x)
            {
                dl->AddLine(ImVec2(dc_x, plot0.y), ImVec2(dc_x, plot1.y), IM_COL32(255, 85, 85, 90), 1.0f);
                dl->AddText(ImVec2(dc_x + 3.0f, plot1.y - 16.0f), IM_COL32(255, 110, 110, 170), "LO/DC");
            }
        }

        // Live FFT & Peak-Hold traces
        if (has_data_ && fft_size_ > 16)
        {
            double full_min = center_freq_hz_ - 0.5 * samplerate_hz_;
            double bin_scale = static_cast<double>(fft_size_) / std::max(1.0, samplerate_hz_);
            int n_pts = std::clamp(static_cast<int>(pw), 64, 1400);

            std::vector<ImVec2> live_pts(n_pts);
            std::vector<ImVec2> peak_pts(n_pts);

            for (int i = 0; i < n_pts; ++i)
            {
                double f0 = vis_min + vis_span * (static_cast<double>(i) / static_cast<double>(n_pts));
                double f1 = vis_min + vis_span * (static_cast<double>(i + 1) / static_cast<double>(n_pts));
                int b0 = std::clamp(static_cast<int>(std::floor((f0 - full_min) * bin_scale)), 0, fft_size_ - 1);
                int b1 = std::clamp(static_cast<int>(std::ceil((f1 - full_min) * bin_scale)), b0, fft_size_ - 1);

                float vmax = latest_fft_[b0];
                float pmax = peak_fft_[b0];
                for (int b = b0 + 1; b <= b1; ++b)
                {
                    if (latest_fft_[b] > vmax) vmax = latest_fft_[b];
                    if (peak_fft_[b] > pmax) pmax = peak_fft_[b];
                }

                float x = plot0.x + pw * (static_cast<float>(i) / static_cast<float>(n_pts - 1));
                live_pts[i] = ImVec2(x, dbToY(vmax));
                peak_pts[i] = ImVec2(x, dbToY(pmax));
            }

            // Translucent fill under live FFT trace
            for (int i = 1; i < n_pts; ++i)
            {
                dl->AddQuadFilled(live_pts[i - 1], live_pts[i],
                                  ImVec2(live_pts[i].x, plot1.y), ImVec2(live_pts[i - 1].x, plot1.y),
                                  IM_COL32(45, 195, 255, 42));
            }

            // Peak hold trace (subtle amber)
            if (peak_hold)
                dl->AddPolyline(peak_pts.data(), n_pts, IM_COL32(255, 195, 65, 130), ImDrawFlags_None, 1.0f);

            // Live FFT curve (crisp cyan)
            dl->AddPolyline(live_pts.data(), n_pts, IM_COL32(75, 225, 255, 245), ImDrawFlags_None, 1.5f);
        }

        // Hover crosshair + live frequency/dB readout
        if (hovered)
        {
            ImVec2 mp = ImGui::GetIO().MousePos;
            if (mp.x >= plot0.x && mp.x <= plot1.x && mp.y >= plot0.y && mp.y <= plot1.y)
            {
                dl->AddLine(ImVec2(mp.x, plot0.y), ImVec2(mp.x, plot1.y), IM_COL32(220, 235, 255, 95));
                dl->AddLine(ImVec2(plot0.x, mp.y), ImVec2(plot1.x, mp.y), IM_COL32(220, 235, 255, 95));
                double hf = vis_min + vis_span * ((mp.x - plot0.x) / pw);
                float hdb = max_db - ((mp.y - plot0.y) / ph) * (max_db - min_db);
                char tip[64];
                std::snprintf(tip, sizeof(tip), "%.4f MHz | %.1f dB", hf / 1e6, hdb);
                float tw = ImGui::CalcTextSize(tip).x;
                float tx = std::min(mp.x + 8.0f, plot1.x - tw - 6.0f);
                float ty = std::max(mp.y - 20.0f, plot0.y + 4.0f);
                dl->AddRectFilled(ImVec2(tx - 3, ty - 2), ImVec2(tx + tw + 3, ty + 16), IM_COL32(10, 16, 26, 220), 3.0f);
                dl->AddText(ImVec2(tx, ty), IM_COL32(230, 245, 255, 255), tip);
            }
        }

        // Top-right live Doppler-Corrected RX & Active HW Tuner HUD
        {
            double dop_diff = tracked_rx_freq_hz_ - nominal_freq_hz_;
            char line1[80];
            char line2[80];
            std::snprintf(line1, sizeof(line1), "RX: %.6f MHz (%+.0f Hz)", tracked_rx_freq_hz_ / 1e6, dop_diff);
            std::snprintf(line2, sizeof(line2), "HW LO: %.6f MHz | TX: %.3f MHz", center_freq_hz_ / 1e6, nominal_freq_hz_ / 1e6);
            float tw = std::max(ImGui::CalcTextSize(line1).x, ImGui::CalcTextSize(line2).x);
            float bx0 = plot1.x - tw - 14.0f;
            if (bx0 > plot0.x + 210.0f)
            {
                dl->AddRectFilled(ImVec2(bx0, plot0.y + 2), ImVec2(plot1.x - 4, plot0.y + 34), IM_COL32(8, 16, 26, 215), 3.0f);
                dl->AddRect(ImVec2(bx0, plot0.y + 2), ImVec2(plot1.x - 4, plot0.y + 34), IM_COL32(50, 215, 150, 140), 3.0f);
                dl->AddText(ImVec2(bx0 + 5, plot0.y + 3), IM_COL32(80, 255, 175, 255), line1);
                dl->AddText(ImVec2(bx0 + 5, plot0.y + 18), IM_COL32(175, 215, 245, 230), line2);
            }
        }

        // Top-left span/zoom HUD badge (stays clear of centered RX/TX markers!)
        {
            char span_hud[64];
            if (vis_span >= 1e6)
                std::snprintf(span_hud, sizeof(span_hud), "Span: %.2f MHz (%.1fx) | Wheel: Zoom", vis_span / 1e6, zoom_factor);
            else
                std::snprintf(span_hud, sizeof(span_hud), "Span: %.0f kHz (%.1fx) | R-Drag: Pan", vis_span / 1e3, zoom_factor);
            float tw = ImGui::CalcTextSize(span_hud).x;
            dl->AddRectFilled(ImVec2(plot0.x + 4, plot0.y + 2), ImVec2(plot0.x + tw + 12, plot0.y + 18), IM_COL32(8, 13, 22, 195), 3.0f);
            dl->AddText(ImVec2(plot0.x + 8, plot0.y + 3), IM_COL32(165, 205, 240, 230), span_hud);
        }

        dl->PopClipRect();
        dl->AddRect(plot0, plot1, IM_COL32(55, 85, 120, 190));
        dl->AddRect(p0, p1, IM_COL32(45, 70, 100, 170), 4.0f);
        return tuned;
    }

    void SpectrumWaterfallWidget::drawWaterfall(ImVec2 size)
    {
        std::lock_guard<std::mutex> lock(mtx_);

        ImVec2 p0 = ImGui::GetCursorScreenPos();
        float w = std::max(120.0f, size.x);
        float h = std::max(70.0f, size.y);
        ImVec2 p1(p0.x + w, p0.y + h);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        ImGui::InvisibleButton("##WaterfallCanvas", ImVec2(w, h), ImGuiButtonFlags_MouseButtonRight);
        bool hovered = ImGui::IsItemHovered();

        const float pad_left = 48.0f;
        const float pad_right = 8.0f;
        const float pad_top = 2.0f;
        const float pad_bot = 4.0f;

        ImVec2 plot0(p0.x + pad_left, p0.y + pad_top);
        ImVec2 plot1(p1.x - pad_right, p1.y - pad_bot);
        float pw = std::max(40.0f, plot1.x - plot0.x);

        // Allow wheel zoom & right-drag pan over waterfall too (synced 1:1 with spectrum!)
        if (hovered)
        {
            ImGuiIO &io = ImGui::GetIO();
            if (std::abs(io.MouseWheel) > 0.01f)
            {
                float rel_x = std::clamp((io.MousePos.x - plot0.x) / pw, 0.0f, 1.0f);
                double freq_under_mouse = getVisibleMinFreqHz() + getVisibleSpanHz() * rel_x;
                float mult = (io.MouseWheel > 0.0f) ? 1.25f : (1.0f / 1.25f);
                zoom_factor = std::clamp(zoom_factor * mult, 1.0f, 16.0f);
                double new_span = getVisibleSpanHz();
                double new_min = freq_under_mouse - rel_x * new_span;
                pan_offset_hz = (new_min + 0.5 * new_span) - center_freq_hz_;
                clampPan();
                wf_dirty_ = true;
            }
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 2.0f) && zoom_factor > 1.01f)
            {
                float dx = io.MouseDelta.x;
                pan_offset_hz -= (static_cast<double>(dx) / static_cast<double>(pw)) * getVisibleSpanHz();
                clampPan();
                wf_dirty_ = true;
            }
        }

        dl->AddRectFilled(p0, p1, IM_COL32(8, 12, 19, 255), 4.0f);

        int desired_tex_w = std::clamp(static_cast<int>(pw), 256, 1024);
        if (wf_dirty_ || wf_tex_id_ == 0 || std::abs(desired_tex_w - wf_tex_w_) > 64)
            rebuildWaterfallTextureLocked(desired_tex_w);

        if (wf_tex_id_ != 0)
        {
            dl->AddImage(reinterpret_cast<ImTextureID>(static_cast<uintptr_t>(wf_tex_id_)), plot0, plot1);
        }
        else
        {
            dl->AddRectFilled(plot0, plot1, palette_[0]);
        }

        // Draw subtle color legend strip on the left margin of the waterfall so colormap is ALWAYS visible!
        ImVec2 lg0(p0.x + 8.0f, plot0.y + 4.0f);
        ImVec2 lg1(p0.x + 22.0f, plot1.y - 4.0f);
        float lg_h = std::max(16.0f, lg1.y - lg0.y);
        int segs = 32;
        for (int s = 0; s < segs; ++s)
        {
            float t0 = 1.0f - static_cast<float>(s) / static_cast<float>(segs);
            float t1 = 1.0f - static_cast<float>(s + 1) / static_cast<float>(segs);
            uint32_t c0 = palette_[std::clamp(static_cast<int>(t0 * 255.0f), 0, 255)];
            uint32_t c1 = palette_[std::clamp(static_cast<int>(t1 * 255.0f), 0, 255)];
            float y0 = lg0.y + lg_h * (static_cast<float>(s) / static_cast<float>(segs));
            float y1 = lg0.y + lg_h * (static_cast<float>(s + 1) / static_cast<float>(segs));
            dl->AddRectFilledMultiColor(ImVec2(lg0.x, y0), ImVec2(lg1.x, y1), c0, c0, c1, c1);
        }
        dl->AddRect(lg0, lg1, IM_COL32(90, 120, 155, 180));

        // Vertical RX needle overlay on waterfall (matches spectrum needle pixel-for-pixel!)
        double vis_min = getVisibleMinFreqHz();
        double vis_span = std::max(1.0, getVisibleSpanHz());
        float rx_x = plot0.x + static_cast<float>((tracked_rx_freq_hz_ - vis_min) / vis_span) * pw;
        if (rx_x >= plot0.x && rx_x <= plot1.x)
            dl->AddLine(ImVec2(rx_x, plot0.y), ImVec2(rx_x, plot1.y), IM_COL32(60, 255, 150, 125), 1.0f);

        dl->AddRect(plot0, plot1, IM_COL32(55, 85, 120, 190));
        dl->AddRect(p0, p1, IM_COL32(45, 70, 100, 170), 4.0f);
    }

    void SpectrumWaterfallWidget::drawColormapLegend(ImVec2 size) const
    {
        std::lock_guard<std::mutex> lock(mtx_);
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 p1(p0.x + size.x, p0.y + size.y);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        const int segs = 24;
        for (int s = 0; s < segs; ++s)
        {
            uint32_t c0 = palette_[std::clamp(s * 255 / segs, 0, 255)];
            uint32_t c1 = palette_[std::clamp((s + 1) * 255 / segs, 0, 255)];
            float x0 = p0.x + size.x * (static_cast<float>(s) / static_cast<float>(segs));
            float x1 = p0.x + size.x * (static_cast<float>(s + 1) / static_cast<float>(segs));
            dl->AddRectFilledMultiColor(ImVec2(x0, p0.y), ImVec2(x1, p1.y), c0, c1, c1, c0);
        }
        dl->AddRect(p0, p1, IM_COL32(95, 130, 170, 200), 2.0f);
        ImGui::Dummy(size);
    }
}
