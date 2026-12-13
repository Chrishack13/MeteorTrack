#include "comm_pipeline_viz.h"
#include "imgui/imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace meteortrack
{
    namespace
    {
        constexpr double kPi = 3.14159265358979323846;

        void drawStageTitleBadge(const char *num, const char *title, const ImVec4 &accent)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, accent);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, accent);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5.0f, 1.5f));
            ImGui::SmallButton(num);
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);
            ImGui::SameLine(0.0f, 6.0f);
            ImGui::TextColored(ImVec4(0.86f, 0.93f, 1.0f, 1.0f), "%s", title);
        }
    }

    CommPipelineVisualizer::CommPipelineVisualizer()
    {
        snap_.wave_i.resize(160, 0.0f);
        snap_.wave_q.resize(160, 0.0f);
        snap_.constellation.reserve(512);
        snap_.snr_history.reserve(80);
        snap_.ber_history.reserve(80);
    }

    void CommPipelineVisualizer::pushLiveIQ(const complex_t *samples, int count, double samplerate, double nco_shift_hz)
    {
        if (!samples || count <= 0)
            return;
        std::lock_guard<std::mutex> lock(iq_mtx_);
        int take = std::min(count, 4096);
        live_iq_buf_.assign(samples, samples + take);
        live_iq_sr_ = samplerate > 0.0 ? samplerate : 1024000.0;
        live_iq_nco_hz_ = nco_shift_hz;
        has_fresh_iq_ = true;
    }

    void CommPipelineVisualizer::update(const AppConfig &cfg,
                                        const SatState &sat_state,
                                        const PipelineTelemetry &real_tel,
                                        double applied_nco_shift_hz,
                                        bool sdr_running,
                                        bool pipeline_running,
                                        bool offline_running)
    {
        double now = GpredictTracker::nowUnixSeconds();
        if ((now - last_tick_time_) < 0.05)
            return;
        last_tick_time_ = now;

        const auto *preset = findMeteorPipelinePreset(cfg.selected_pipeline);
        snap_.modulation = preset ? preset->modulation : "OQPSK 72k";
        snap_.nominal_freq_hz = cfg.nominal_freq_hz;
        snap_.doppler_hz = sat_state.valid ? sat_state.doppler_shift_hz : 0.0;
        snap_.nco_shift_hz = applied_nco_shift_hz;
        snap_.doppler_locked = (cfg.doppler_mode != DopplerMode::Disabled);

        if (sdr_running || pipeline_running || offline_running)
        {
            analyzeRealSignal(cfg, sat_state, real_tel, applied_nco_shift_hz);
        }
        else
        {
            snap_.active = false;
            snap_.residual_freq_hz = 0.0;
            snap_.has_viterbi = false;
            snap_.has_deframer = false;
            snap_.has_rs = false;
        }
    }

    void CommPipelineVisualizer::analyzeRealSignal(const AppConfig &cfg,
                                                   const SatState &sat_state,
                                                   const PipelineTelemetry &real_tel,
                                                   double applied_nco_shift_hz)
    {
        snap_.active = true;
        snap_.residual_freq_hz = real_tel.has_snr ? real_tel.demod_freq_hz : (snap_.doppler_locked ? 0.0 : snap_.doppler_hz);

        std::vector<complex_t> iq;
        double sr = 1024000.0;
        double nco_hz = applied_nco_shift_hz;
        {
            std::lock_guard<std::mutex> lock(iq_mtx_);
            if (has_fresh_iq_ && !live_iq_buf_.empty())
            {
                iq = live_iq_buf_;
                sr = live_iq_sr_;
                nco_hz = live_iq_nco_hz_;
                has_fresh_iq_ = false;
            }
        }

        if (!iq.empty())
        {
            // Apply the exact same Doppler NCO shift on the tapped IQ buffer so the
            // waveform, eye diagram, and constellation reflect the Doppler-corrected baseband!
            if (std::abs(nco_hz) > 0.1)
            {
                double dphi = 2.0 * kPi * nco_hz / sr;
                double phi = 0.0;
                for (auto &c : iq)
                {
                    float cs = static_cast<float>(std::cos(phi));
                    float sn = static_cast<float>(std::sin(phi));
                    float r = c.real * cs - c.imag * sn;
                    float im = c.real * sn + c.imag * cs;
                    c.real = r;
                    c.imag = im;
                    phi += dphi;
                }
            }

            // Simple moving-average lowpass matched to Meteor LRPT symbol bandwidth for clean eye/waveform display
            const auto *preset = findMeteorPipelinePreset(cfg.selected_pipeline);
            double symrate = preset ? static_cast<double>(preset->symbolrate) : 72000.0;
            double sps = std::clamp(sr / symrate, 2.0, 64.0);
            int lpf_len = std::clamp(static_cast<int>(std::round(sps * 0.5)), 1, 16);

            std::vector<complex_t> filt(iq.size());
            float acc_r = 0.0f, acc_i = 0.0f;
            float inv_l = 1.0f / static_cast<float>(lpf_len);
            for (size_t i = 0; i < iq.size(); ++i)
            {
                acc_r += iq[i].real;
                acc_i += iq[i].imag;
                if (static_cast<int>(i) >= lpf_len)
                {
                    acc_r -= iq[i - lpf_len].real;
                    acc_i -= iq[i - lpf_len].imag;
                }
                filt[i] = complex_t(acc_r * inv_l, acc_i * inv_l);
            }

            // Normalize RMS amplitude
            double pwr = 0.0;
            for (const auto &c : filt)
                pwr += static_cast<double>(c.real) * c.real + static_cast<double>(c.imag) * c.imag;
            float rms = static_cast<float>(std::sqrt(std::max(1e-12, pwr / static_cast<double>(filt.size()))));
            float gain = 0.78f / rms;

            // 1. Time-domain I/Q waveform (pre-Costas baseband I/Q)
            int wn = std::min<int>(160, static_cast<int>(filt.size()));
            snap_.wave_i.resize(wn);
            snap_.wave_q.resize(wn);
            for (int i = 0; i < wn; ++i)
            {
                snap_.wave_i[i] = std::clamp(filt[i].real * gain, -2.0f, 2.0f);
                snap_.wave_q[i] = std::clamp(filt[i].imag * gain, -2.0f, 2.0f);
            }

            // Carrier phase derotation + OQPSK T/2 Q-delay alignment for crisp open Eye Diagram!
            bool is_oqpsk = (snap_.modulation.find("OQPSK") != std::string::npos);
            std::vector<complex_t> eye_sig(filt.size());
            {
                // Apply residual demod frequency offset + lightweight 4th-order Costas phase tracker
                double init_df = real_tel.has_snr ? static_cast<double>(real_tel.demod_freq_hz) : 0.0;
                double dphi = -2.0 * kPi * init_df / sr;
                double phase = 0.0;
                double freq = dphi;
                const double alpha = 0.035;
                const double beta = 0.0004;

                for (size_t i = 0; i < filt.size(); ++i)
                {
                    float cs = static_cast<float>(std::cos(phase));
                    float sn = static_cast<float>(std::sin(phase));
                    float zr = (filt[i].real * cs - filt[i].imag * sn) * gain;
                    float zi = (filt[i].real * sn + filt[i].imag * cs) * gain;
                    eye_sig[i] = complex_t(zr, zi);

                    // QPSK/OQPSK Costas phase detector (locks to +/-0.707 axes)
                    float err = ((zr >= 0.0f ? 1.0f : -1.0f) * zi - (zi >= 0.0f ? 1.0f : -1.0f) * zr);
                    err = std::clamp(err, -1.5f, 1.5f);
                    freq = std::clamp(freq + beta * err, -0.15, 0.15);
                    phase += freq + alpha * err;
                }

                // In OQPSK, Q is offset by half a symbol (T/2); align I & Q for eye/constellation display
                if (is_oqpsk && sps >= 2.0)
                {
                    int half_sym = std::max(1, static_cast<int>(std::round(0.5 * sps)));
                    for (size_t i = eye_sig.size() - 1; i >= static_cast<size_t>(half_sym); --i)
                        eye_sig[i].imag = eye_sig[i - half_sym].imag;
                }
            }

            // Find optimal symbol-strobe timing offset in [0, sps) (maximizes |I|+|Q| eye opening at 25% & 75%)
            double best_phase = 0.0;
            double best_energy = -1.0;
            int n_start = std::min<int>(static_cast<int>(eye_sig.size()) / 3, std::max(lpf_len * 2, 128));
            for (int ph = 0; ph < 8; ++ph)
            {
                double off = (sps * ph) / 8.0;
                double e = 0.0;
                int cnt = 0;
                for (double p = n_start + off; p + 1.0 < static_cast<double>(eye_sig.size()) && cnt < 40; p += sps, ++cnt)
                {
                    int idx = static_cast<int>(p);
                    e += std::abs(eye_sig[idx].real) + std::abs(eye_sig[idx].imag);
                }
                if (e > best_energy)
                {
                    best_energy = e;
                    best_phase = off;
                }
            }

            // 2. Eye Diagram (2-symbol overlaid traces aligned so eye opens at 25% and 75% strobe lines)
            int traces = 0;
            double pos = static_cast<double>(n_start) + best_phase - 0.5 * sps;
            if (pos < 0.0) pos += sps;
            while (traces < CommStageSnapshot::EYE_TRACES && (pos + 2.0 * sps + 2.0) < static_cast<double>(eye_sig.size()))
            {
                for (int k = 0; k < CommStageSnapshot::EYE_SAMPLES; ++k)
                {
                    double idx = pos + (2.0 * sps) * (static_cast<double>(k) / static_cast<double>(CommStageSnapshot::EYE_SAMPLES - 1));
                    int i0 = static_cast<int>(idx);
                    float frac = static_cast<float>(idx - i0);
                    float ri = eye_sig[i0].real * (1.0f - frac) + eye_sig[i0 + 1].real * frac;
                    float rq = eye_sig[i0].imag * (1.0f - frac) + eye_sig[i0 + 1].imag * frac;
                    snap_.eye_i[traces][k] = std::clamp(ri, -2.0f, 2.0f);
                    snap_.eye_q[traces][k] = std::clamp(rq, -2.0f, 2.0f);
                }
                pos += 2.0 * sps;
                traces++;
            }
            snap_.eye_trace_count = traces;

            // 3. Fallback pre-reception constellation (from Costas-aligned baseband IQ)
            if (!real_tel.has_demod_constellation)
            {
                snap_.constellation_from_demod = false;
                snap_.constellation.clear();
                for (double p = static_cast<double>(n_start) + best_phase;
                     p < static_cast<double>(eye_sig.size()) && snap_.constellation.size() < 280;
                     p += sps)
                {
                    int idx = static_cast<int>(p);
                    snap_.constellation.emplace_back(std::clamp(eye_sig[idx].real, -1.6f, 1.6f),
                                                     std::clamp(eye_sig[idx].imag, -1.6f, 1.6f));
                }

                snap_.soft_bits.clear();
                snap_.raw_bits.clear();
                for (size_t i = 0; i < std::min<size_t>(48, snap_.constellation.size()); ++i)
                {
                    int8_t si = static_cast<int8_t>(std::clamp(snap_.constellation[i].real * 110.0f, -127.0f, 127.0f));
                    int8_t sq = static_cast<int8_t>(std::clamp(snap_.constellation[i].imag * 110.0f, -127.0f, 127.0f));
                    snap_.soft_bits.push_back(si);
                    snap_.soft_bits.push_back(sq);
                    snap_.raw_bits.push_back(si >= 0 ? 1 : 0);
                    snap_.raw_bits.push_back(sq >= 0 ? 1 : 0);
                }
            }
        }

        // When SatDump PSKDemodModule is live, show its EXACT carrier-locked, OQPSK-aligned,
        // clock-recovered 4-dot constellation & real soft-decision Viterbi input bits!
        if (real_tel.has_demod_constellation && !real_tel.demod_constellation.empty())
        {
            snap_.constellation_from_demod = true;
            snap_.constellation = real_tel.demod_constellation;
            snap_.soft_bits = real_tel.demod_soft_bits;
            snap_.raw_bits.clear();
            snap_.raw_bits.reserve(snap_.soft_bits.size());
            for (int8_t b : snap_.soft_bits)
                snap_.raw_bits.push_back(b >= 0 ? 1 : 0);
        }

        // Merge REAL SatDump LivePipeline / Offline pipeline telemetry
        snap_.snr_db = real_tel.has_snr ? real_tel.snr_db : 0.0f;
        snap_.peak_snr_db = real_tel.has_snr ? real_tel.peak_snr_db : 0.0f;
        snap_.evm_pct = real_tel.has_snr ? std::clamp(100.0f * std::pow(10.0f, -snap_.snr_db / 20.0f), 1.0f, 99.0f) : 0.0f;

        snap_.has_viterbi = real_tel.has_viterbi;
        snap_.viterbi_locked = (real_tel.viterbi_state == "SYNCED");
        snap_.viterbi_ber = real_tel.has_viterbi ? real_tel.viterbi_ber : 0.5f;

        snap_.has_deframer = real_tel.has_deframer;
        snap_.deframer_locked = (real_tel.deframer_state == "SYNCED");

        snap_.has_rs = real_tel.has_rs;
        for (int i = 0; i < 4; ++i)
            snap_.rs_errors[i] = real_tel.has_rs ? real_tel.rs_errors[i] : -1;
        snap_.total_cadus = real_tel.total_cadus;

        if (real_tel.has_snr)
        {
            snap_.snr_history.push_back(snap_.snr_db);
            if (snap_.snr_history.size() > 80) snap_.snr_history.erase(snap_.snr_history.begin());
        }
        if (real_tel.has_viterbi)
        {
            snap_.ber_history.push_back(snap_.viterbi_ber * 100.0f);
            if (snap_.ber_history.size() > 80) snap_.ber_history.erase(snap_.ber_history.begin());
        }
    }

    void CommPipelineVisualizer::drawIQWaveformPlot(float width, float height)
    {
        ImGui::BeginChild("Stage1_IQ", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
        drawStageTitleBadge("1", "Baseband I/Q & Doppler NCO", ImVec4(0.14f, 0.46f, 0.68f, 1.0f));
        ImGui::Text("Doppler: %+.0f Hz  |  NCO: %+.0f Hz (%s)",
                    snap_.doppler_hz, snap_.nco_shift_hz,
                    snap_.doppler_locked ? "NCO ACTIVE" : "OFF");

        ImVec2 avail = ImGui::GetContentRegionAvail();
        float plot_w = std::max(80.0f, avail.x);
        float plot_h = std::max(55.0f, avail.y - 4.0f);
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 p1(p0.x + plot_w, p0.y + plot_h);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(p0, p1, IM_COL32(8, 13, 21, 255), 3.0f);
        float mid_y = 0.5f * (p0.y + p1.y);
        dl->AddLine(ImVec2(p0.x, mid_y), ImVec2(p1.x, mid_y), IM_COL32(70, 100, 135, 90));

        if (snap_.active && snap_.wave_i.size() > 2)
        {
            float scale_y = plot_h * 0.22f;
            size_t n = snap_.wave_i.size();
            for (size_t i = 1; i < n; ++i)
            {
                float x0 = p0.x + plot_w * static_cast<float>(i - 1) / static_cast<float>(n - 1);
                float x1 = p0.x + plot_w * static_cast<float>(i) / static_cast<float>(n - 1);
                dl->AddLine(ImVec2(x0, mid_y - snap_.wave_i[i - 1] * scale_y),
                            ImVec2(x1, mid_y - snap_.wave_i[i] * scale_y),
                            IM_COL32(60, 225, 255, 230), 1.4f);
                dl->AddLine(ImVec2(x0, mid_y - snap_.wave_q[i - 1] * scale_y),
                            ImVec2(x1, mid_y - snap_.wave_q[i] * scale_y),
                            IM_COL32(255, 165, 65, 200), 1.2f);
            }
            dl->AddText(ImVec2(p0.x + 6, p0.y + 3), IM_COL32(60, 225, 255, 255), "I(t)");
            dl->AddText(ImVec2(p0.x + 34, p0.y + 3), IM_COL32(255, 165, 65, 255), "Q(t)");
        }
        else
        {
            dl->AddText(ImVec2(p0.x + 10, mid_y - 8), IM_COL32(130, 150, 175, 200), "Waiting for SDR / Baseband IQ");
        }
        dl->AddRect(p0, p1, IM_COL32(45, 70, 100, 180), 3.0f);
        ImGui::Dummy(ImVec2(plot_w, plot_h));
        ImGui::EndChild();
    }

    void CommPipelineVisualizer::drawEyeDiagramPlot(float width, float height)
    {
        ImGui::BeginChild("Stage2_Eye", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
        drawStageTitleBadge("2", "RRC Eye Diagram (2 Sym)", ImVec4(0.14f, 0.56f, 0.42f, 1.0f));
        ImGui::Text("RRC alpha=0.5  |  Mode: %s  |  EVM: %.1f%%", snap_.modulation.c_str(), snap_.evm_pct);

        ImVec2 avail = ImGui::GetContentRegionAvail();
        float plot_w = std::max(80.0f, avail.x);
        float plot_h = std::max(55.0f, avail.y - 4.0f);
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 p1(p0.x + plot_w, p0.y + plot_h);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(p0, p1, IM_COL32(8, 13, 21, 255), 3.0f);
        float mid_y = 0.5f * (p0.y + p1.y);
        dl->AddLine(ImVec2(p0.x, mid_y), ImVec2(p1.x, mid_y), IM_COL32(90, 125, 165, 90));
        dl->AddLine(ImVec2(p0.x + plot_w * 0.25f, p0.y), ImVec2(p0.x + plot_w * 0.25f, p1.y), IM_COL32(100, 220, 140, 65));
        dl->AddLine(ImVec2(p0.x + plot_w * 0.75f, p0.y), ImVec2(p0.x + plot_w * 0.75f, p1.y), IM_COL32(100, 220, 140, 65));

        if (snap_.active && snap_.eye_trace_count > 0)
        {
            float scale_y = plot_h * 0.24f;
            for (int tr = 0; tr < snap_.eye_trace_count; ++tr)
            {
                for (int k = 1; k < CommStageSnapshot::EYE_SAMPLES; ++k)
                {
                    float x0 = p0.x + plot_w * static_cast<float>(k - 1) / static_cast<float>(CommStageSnapshot::EYE_SAMPLES - 1);
                    float x1 = p0.x + plot_w * static_cast<float>(k) / static_cast<float>(CommStageSnapshot::EYE_SAMPLES - 1);
                    dl->AddLine(ImVec2(x0, mid_y - snap_.eye_i[tr][k - 1] * scale_y),
                                ImVec2(x1, mid_y - snap_.eye_i[tr][k] * scale_y),
                                IM_COL32(55, 240, 170, 95), 1.2f);
                    dl->AddLine(ImVec2(x0, mid_y - snap_.eye_q[tr][k - 1] * scale_y),
                                ImVec2(x1, mid_y - snap_.eye_q[tr][k] * scale_y),
                                IM_COL32(95, 175, 255, 60), 1.0f);
                }
            }
            dl->AddText(ImVec2(p0.x + 6, p0.y + 3), IM_COL32(55, 240, 170, 240), "I-Eye");
            dl->AddText(ImVec2(p0.x + 48, p0.y + 3), IM_COL32(95, 175, 255, 220), "Q-Eye");
        }
        else
        {
            dl->AddText(ImVec2(p0.x + 10, mid_y - 8), IM_COL32(130, 150, 175, 200), "Eye Diagram (Waiting for signal)");
        }
        dl->AddRect(p0, p1, IM_COL32(45, 70, 100, 180), 3.0f);
        ImGui::Dummy(ImVec2(plot_w, plot_h));
        ImGui::EndChild();
    }

    void CommPipelineVisualizer::drawConstellationPlot(float width, float height)
    {
        ImGui::BeginChild("Stage3_Const", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
        drawStageTitleBadge("3", "Constellation & SNR", ImVec4(0.52f, 0.34f, 0.78f, 1.0f));
        ImVec4 snr_col = (snap_.snr_db >= 8.0f) ? ImVec4(0.30f, 1.0f, 0.55f, 1.0f)
                       : (snap_.snr_db >= 4.0f) ? ImVec4(1.0f, 0.82f, 0.30f, 1.0f)
                                                : ImVec4(0.75f, 0.82f, 0.90f, 1.0f);
        ImGui::Text("SNR:");
        ImGui::SameLine();
        ImGui::TextColored(snr_col, "%.1f dB", snap_.snr_db);
        ImGui::SameLine();
        ImGui::TextDisabled("(Pk %.1f) | %s", snap_.peak_snr_db, snap_.modulation.c_str());

        ImVec2 avail = ImGui::GetContentRegionAvail();
        float side = std::max(55.0f, std::min(avail.x, avail.y - 4.0f));
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        p0.x += (avail.x - side) * 0.5f;
        ImVec2 p1(p0.x + side, p0.y + side);
        ImVec2 c(p0.x + side * 0.5f, p0.y + side * 0.5f);
        ImDrawList *dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(p0, p1, IM_COL32(8, 13, 21, 255), 3.0f);
        dl->AddLine(ImVec2(p0.x, c.y), ImVec2(p1.x, c.y), IM_COL32(90, 120, 160, 100));
        dl->AddLine(ImVec2(c.x, p0.y), ImVec2(c.x, p1.y), IM_COL32(90, 120, 160, 100));
        float r_ref = side * 0.28f;
        for (int sx : {-1, 1})
            for (int sy : {-1, 1})
                dl->AddCircle(ImVec2(c.x + sx * r_ref, c.y - sy * r_ref), 5.0f, IM_COL32(180, 210, 255, 70), 12, 1.0f);

        if (snap_.active)
        {
            float scale = snap_.constellation_from_demod ? (side * 0.42f) : (side * 0.36f);
            ImU32 dot_col = snap_.constellation_from_demod ? IM_COL32(75, 255, 175, 220) : IM_COL32(90, 220, 255, 185);
            for (const auto &pt : snap_.constellation)
            {
                float px = std::clamp(c.x + pt.real * scale, p0.x + 2.0f, p1.x - 2.0f);
                float py = std::clamp(c.y - pt.imag * scale, p0.y + 2.0f, p1.y - 2.0f);
                dl->AddCircleFilled(ImVec2(px, py), 1.9f, dot_col);
            }
            const char *tag = snap_.constellation_from_demod ? "COSTAS LOCK" : "PRE-DEMOD IQ";
            ImU32 tag_col = snap_.constellation_from_demod ? IM_COL32(75, 255, 165, 235) : IM_COL32(170, 195, 220, 185);
            dl->AddText(ImVec2(p0.x + 4.0f, p0.y + 2.0f), tag_col, tag);
        }
        dl->AddRect(p0, p1, IM_COL32(45, 70, 100, 180), 3.0f);
        ImGui::Dummy(ImVec2(avail.x, side));
        ImGui::EndChild();
    }

    void CommPipelineVisualizer::drawBitsAndViterbiPanel(float width, float height)
    {
        ImGui::BeginChild("Stage4_BitsVit", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
        drawStageTitleBadge("4", "Soft Bits, Viterbi (K=7, r=1/2) & BER", ImVec4(0.70f, 0.46f, 0.12f, 1.0f));

        ImVec4 vit_col = !snap_.has_viterbi ? ImVec4(0.65f, 0.72f, 0.80f, 1.0f)
                       : (snap_.viterbi_locked ? ImVec4(0.30f, 1.0f, 0.55f, 1.0f) : ImVec4(1.0f, 0.42f, 0.42f, 1.0f));
        ImGui::Text("Viterbi:");
        ImGui::SameLine();
        ImGui::TextColored(vit_col, "%s", !snap_.has_viterbi ? "IDLE" : (snap_.viterbi_locked ? "SYNCED" : "NOSYNC"));
        ImGui::SameLine(0.0f, 12.0f);
        if (snap_.has_viterbi)
            ImGui::Text("BER: %.2f%%", snap_.viterbi_ber * 100.0f);
        else
            ImGui::TextDisabled("BER: --");

        ImVec2 avail = ImGui::GetContentRegionAvail();
        float bar_w = std::max(80.0f, avail.x);
        float bar_h = 34.0f;
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 p1(p0.x + bar_w, p0.y + bar_h);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, IM_COL32(8, 13, 21, 255), 3.0f);
        float mid_y = 0.5f * (p0.y + p1.y);
        dl->AddLine(ImVec2(p0.x, mid_y), ImVec2(p1.x, mid_y), IM_COL32(100, 130, 165, 90));

        if (snap_.active && !snap_.soft_bits.empty())
        {
            int nb = std::min<int>(64, static_cast<int>(snap_.soft_bits.size()));
            float bw = bar_w / static_cast<float>(nb);
            for (int i = 0; i < nb; ++i)
            {
                float norm = static_cast<float>(snap_.soft_bits[i]) / 127.0f;
                float y_end = mid_y - norm * (bar_h * 0.44f);
                ImU32 col = (norm >= 0.0f) ? IM_COL32(55, 225, 160, 210) : IM_COL32(75, 175, 255, 210);
                dl->AddRectFilled(ImVec2(p0.x + i * bw + 0.5f, std::min(mid_y, y_end)),
                                  ImVec2(p0.x + (i + 1) * bw - 0.5f, std::max(mid_y, y_end)), col);
            }
        }
        dl->AddRect(p0, p1, IM_COL32(45, 70, 100, 180), 3.0f);
        ImGui::Dummy(ImVec2(bar_w, bar_h));

        if (snap_.active && !snap_.raw_bits.empty())
        {
            int show_bits = std::min<int>(48, static_cast<int>(snap_.raw_bits.size()));
            std::string raw_str;
            raw_str.reserve(show_bits + 8);
            for (int i = 0; i < show_bits; ++i)
            {
                if (i > 0 && (i % 8) == 0) raw_str += ' ';
                raw_str += (snap_.raw_bits[i] ? '1' : '0');
            }
            ImGui::TextColored(ImVec4(0.45f, 0.92f, 1.0f, 1.0f), "Demod Bits: %s", raw_str.c_str());
            ImGui::TextDisabled("Live soft-decision LLR & SatDump Viterbi K=7 r=1/2 decoder");
        }
        else
        {
            ImGui::TextDisabled("Start SDR / Reception or Process Baseband to inspect live soft bits & Viterbi BER.");
        }

        ImGui::EndChild();
    }

    void CommPipelineVisualizer::drawReedSolomonAndCaduPanel(float width, float height)
    {
        ImGui::BeginChild("Stage5_RS", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
        drawStageTitleBadge("5", "Deframer (1ACFFC1D) & Reed-Solomon RS(255,223)", ImVec4(0.18f, 0.58f, 0.30f, 1.0f));

        ImVec4 def_col = !snap_.has_deframer ? ImVec4(0.65f, 0.72f, 0.80f, 1.0f)
                       : (snap_.deframer_locked ? ImVec4(0.30f, 1.0f, 0.55f, 1.0f) : ImVec4(1.0f, 0.42f, 0.42f, 1.0f));
        ImGui::Text("CCSDS Deframer:");
        ImGui::SameLine();
        ImGui::TextColored(def_col, "%s", !snap_.has_deframer ? "IDLE" : (snap_.deframer_locked ? "LOCKED" : "SEARCHING"));
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::Text("CADUs: %llu", static_cast<unsigned long long>(snap_.total_cadus));

        float bar_w = std::max(60.0f, (ImGui::GetContentRegionAvail().x - 18.0f) * 0.25f);
        for (int i = 0; i < 4; ++i)
        {
            if (i > 0) ImGui::SameLine(0.0f, 6.0f);
            int e = snap_.rs_errors[i];
            float frac = (!snap_.has_rs) ? 0.0f
                       : (e < 0) ? 1.0f
                       : (e == 0) ? 1.0f
                                  : std::clamp(1.0f - static_cast<float>(e) / 16.0f, 0.12f, 1.0f);
            ImVec4 col = (!snap_.has_rs) ? ImVec4(0.24f, 0.28f, 0.34f, 1.0f)
                       : (e < 0) ? ImVec4(0.75f, 0.18f, 0.20f, 1.0f)
                       : (e == 0) ? ImVec4(0.12f, 0.62f, 0.32f, 1.0f)
                       : (e <= 8) ? ImVec4(0.22f, 0.66f, 0.42f, 1.0f)
                                  : ImVec4(0.78f, 0.55f, 0.14f, 1.0f);
            char lbl[32];
            if (!snap_.has_rs) std::snprintf(lbl, sizeof(lbl), "RS%d: --", i);
            else if (e < 0) std::snprintf(lbl, sizeof(lbl), "RS%d: FAIL", i);
            else if (e == 0) std::snprintf(lbl, sizeof(lbl), "RS%d: OK (0)", i);
            else std::snprintf(lbl, sizeof(lbl), "RS%d: %d fix", i, e);

            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, col);
            ImGui::ProgressBar(frac, ImVec2(bar_w, 18.0f), lbl);
            ImGui::PopStyleColor();
        }

        ImGui::Spacing();
        ImGui::TextWrapped("Stage 5 -> 6: CCSDS Sync [1A CF FC 1D] -> Derandomizer -> RS(255,223) I=4 -> MSU-MR JPEG/MCU Image & RGB Composites.");

        ImGui::EndChild();
    }

    void CommPipelineVisualizer::drawCompactView(float width, float height)
    {
        float avail_h = std::max(150.0f, height);
        float gap = 6.0f;
        float top_h = avail_h * 0.52f;
        float bot_h = std::max(95.0f, avail_h - top_h - gap);

        float col3_w = (width - 2.0f * gap) / 3.0f;
        drawIQWaveformPlot(col3_w, top_h);
        ImGui::SameLine(0.0f, gap);
        drawEyeDiagramPlot(col3_w, top_h);
        ImGui::SameLine(0.0f, gap);
        drawConstellationPlot(col3_w, top_h);

        float col2_w = (width - gap) * 0.5f;
        drawBitsAndViterbiPanel(col2_w, bot_h);
        ImGui::SameLine(0.0f, gap);
        drawReedSolomonAndCaduPanel(col2_w, bot_h);
    }

    void CommPipelineVisualizer::drawExpandedPresentationView(float width, float height)
    {
        ImGui::BeginChild("ExpandedCommPipeline", ImVec2(width, height), true);

        ImGui::TextColored(ImVec4(0.30f, 0.88f, 1.0f, 1.0f), "END-TO-END METEOR DIGITAL COMMUNICATIONS PIPELINE");
        ImGui::SameLine(0.0f, 16.0f);
        if (ImGui::Button("Back to 3-Column View"))
            expanded_view = false;
        ImGui::Separator();

        float inner_w = ImGui::GetContentRegionAvail().x;
        float inner_h = std::max(280.0f, ImGui::GetContentRegionAvail().y);
        float gap = 8.0f;
        float row1_h = inner_h * 0.48f;
        float row2_h = inner_h * 0.34f;
        float row3_h = std::max(72.0f, inner_h - row1_h - row2_h - 2.0f * gap);

        float w3 = (inner_w - 2.0f * gap) / 3.0f;
        drawIQWaveformPlot(w3, row1_h);
        ImGui::SameLine(0.0f, gap);
        drawEyeDiagramPlot(w3, row1_h);
        ImGui::SameLine(0.0f, gap);
        drawConstellationPlot(w3, row1_h);

        float w2 = (inner_w - gap) * 0.5f;
        drawBitsAndViterbiPanel(w2, row2_h);
        ImGui::SameLine(0.0f, gap);
        drawReedSolomonAndCaduPanel(w2, row2_h);

        ImGui::BeginChild("TrendRow", ImVec2(inner_w, row3_h), true, ImGuiWindowFlags_NoScrollbar);
        float tw = (ImGui::GetContentRegionAvail().x - 10.0f) * 0.5f;
        float th = std::max(38.0f, ImGui::GetContentRegionAvail().y - 4.0f);
        if (!snap_.snr_history.empty())
            ImGui::PlotLines("SNR History (dB)", snap_.snr_history.data(), static_cast<int>(snap_.snr_history.size()),
                             0, nullptr, 0.0f, 20.0f, ImVec2(tw - 115.0f, th));
        else
            ImGui::TextDisabled("SNR History: waiting for live demodulator telemetry...");
        ImGui::SameLine(0.0f, 10.0f);
        if (!snap_.ber_history.empty())
            ImGui::PlotLines("Viterbi BER (%)", snap_.ber_history.data(), static_cast<int>(snap_.ber_history.size()),
                             0, nullptr, 0.0f, 50.0f, ImVec2(tw - 115.0f, th));
        ImGui::EndChild();

        ImGui::EndChild();
    }
}
