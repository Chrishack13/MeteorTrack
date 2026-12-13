#include "safe_file_source.h"

#include "common/detect_header.h"
#include "imgui/imgui.h"

#include <windows.h>
#include <commdlg.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;

namespace meteortrack
{
    namespace
    {
        constexpr int kSafeChunkSamples = 4096;

        bool browseForIQFileDialog(std::string &out_path)
        {
            char filename[MAX_PATH] = {};
            OPENFILENAMEA ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = "Baseband / IQ Files (*.wav;*.cf32;*.f32;*.cs16;*.s16;*.c16;*.cs8;*.s8;*.cu8;*.u8;*.raw)\0"
                              "*.wav;*.cf32;*.f32;*.cs16;*.s16;*.c16;*.cs8;*.s8;*.cu8;*.u8;*.raw\0All Files (*.*)\0*.*\0";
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

        uint16_t readU16LE(const uint8_t *p)
        {
            return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
        }

        uint32_t readU32LE(const uint8_t *p)
        {
            return static_cast<uint32_t>(p[0]) |
                   (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16) |
                   (static_cast<uint32_t>(p[3]) << 24);
        }

        uint64_t readU64LE(const uint8_t *p)
        {
            return static_cast<uint64_t>(readU32LE(p)) |
                   (static_cast<uint64_t>(readU32LE(p + 4)) << 32);
        }

        std::string formatMinSec(double sec)
        {
            if (!std::isfinite(sec) || sec < 0.0)
                sec = 0.0;
            int total = static_cast<int>(sec);
            int m = total / 60;
            int s = total % 60;
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s);
            return buf;
        }
    }

    SafeFileSource::SafeFileSource(dsp::SourceDescriptor source)
        : dsp::DSPSampleSource(source)
    {
        raw_buf_.resize(static_cast<size_t>(kSafeChunkSamples) * 8);
    }

    SafeFileSource::~SafeFileSource()
    {
        stop();
        close();
    }

    uint64_t SafeFileSource::bytesPerSample(dsp::BasebandTypeEnum fmt)
    {
        switch (fmt)
        {
        case dsp::CF_32:
        case dsp::CS_32:
            return 8; // 2 x 4 bytes
        case dsp::CS_16:
        case dsp::WAV_16:
            return 4; // 2 x 2 bytes
        case dsp::CS_8:
        case dsp::CU_8:
            return 2; // 2 x 1 byte
        default:
            return 8;
        }
    }

    void SafeFileSource::recomputeSampleCountsLocked()
    {
        uint64_t bps = bytesPerSample(static_cast<dsp::BasebandTypeEnum>(baseband_type_));
        if (file_size_ > data_offset_)
        {
            uint64_t avail = file_size_ - data_offset_;
            if (wav_data_limit_ > 0 && wav_data_limit_ < avail)
                avail = wav_data_limit_;
            data_bytes_ = (avail / bps) * bps;
            total_samples_ = data_bytes_ / bps;
        }
        else
        {
            data_bytes_ = 0;
            total_samples_ = 0;
        }
    }

    void SafeFileSource::parseHeaderAndLayoutLocked(const std::string &path)
    {
        data_offset_ = 0;
        wav_data_limit_ = 0;
        file_size_ = 0;
        header_info_text_.clear();

        std::error_code ec;
        file_size_ = fs::file_size(path, ec);
        if (ec)
            file_size_ = 0;

        bool parsed_wav = false;
        uint32_t wav_sr = 0;
        uint16_t wav_fmt = 0;
        uint16_t wav_bits = 0;
        uint64_t rf64_data_size = 0;

        std::ifstream f(path, std::ios::binary);
        if (f.is_open() && file_size_ >= 12)
        {
            uint8_t riff[12] = {};
            f.read(reinterpret_cast<char *>(riff), 12);
            bool is_riff = (std::memcmp(riff, "RIFF", 4) == 0);
            bool is_rf64 = (std::memcmp(riff, "RF64", 4) == 0);
            bool is_wave = (std::memcmp(riff + 8, "WAVE", 4) == 0);

            if ((is_riff || is_rf64) && is_wave)
            {
                uint64_t pos = 12;
                while (pos + 8 <= file_size_)
                {
                    f.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
                    uint8_t chdr[8] = {};
                    f.read(reinterpret_cast<char *>(chdr), 8);
                    if (f.gcount() < 8)
                        break;

                    uint32_t csize = readU32LE(chdr + 4);
                    uint64_t payload_pos = pos + 8;

                    if (std::memcmp(chdr, "ds64", 4) == 0 && csize >= 16)
                    {
                        uint8_t ds[24] = {};
                        f.read(reinterpret_cast<char *>(ds), std::min<uint32_t>(csize, 24));
                        if (f.gcount() >= 16)
                            rf64_data_size = readU64LE(ds + 8);
                    }
                    else if (std::memcmp(chdr, "fmt ", 4) == 0 && csize >= 16)
                    {
                        uint8_t fmtb[16] = {};
                        f.read(reinterpret_cast<char *>(fmtb), 16);
                        if (f.gcount() >= 16)
                        {
                            wav_fmt = readU16LE(fmtb + 0);
                            wav_sr = readU32LE(fmtb + 4);
                            wav_bits = readU16LE(fmtb + 14);
                        }
                    }
                    else if (std::memcmp(chdr, "data", 4) == 0)
                    {
                        data_offset_ = payload_pos;
                        if (is_rf64 && csize == 0xFFFFFFFFu && rf64_data_size > 0)
                            wav_data_limit_ = rf64_data_size;
                        else if (csize > 0 && csize != 0xFFFFFFFFu && payload_pos + csize <= file_size_)
                            wav_data_limit_ = csize;
                        else
                            wav_data_limit_ = 0; // use remaining file bytes
                        parsed_wav = true;
                        break;
                    }

                    uint64_t advance = static_cast<uint64_t>(csize) + (csize & 1u); // RIFF pad byte
                    if (payload_pos + advance <= pos)
                        break;
                    pos = payload_pos + advance;
                }
            }
        }

        if (parsed_wav)
        {
            if (wav_sr >= 8000 && wav_sr <= 50000000)
                samplerate_ = wav_sr;

            if (wav_fmt == 3 && wav_bits == 32)
                baseband_type_ = dsp::CF_32;
            else if (wav_fmt == 1 && wav_bits == 32)
                baseband_type_ = dsp::CS_32;
            else if (wav_fmt == 1 && wav_bits == 16)
                baseband_type_ = dsp::CS_16;
            else if (wav_fmt == 1 && wav_bits == 8)
                baseband_type_ = dsp::CU_8;

            header_info_text_ = "WAV detected: " + std::string(baseband_type_) + " @ " +
                                std::to_string(samplerate_) + " Hz (data @" + std::to_string(data_offset_) + "B)";
        }
        else
        {
            // Fallback to SatDump's header/filename parser for raw IQ files
            try
            {
                HeaderInfo hdr = try_parse_header(path);
                if (hdr.valid)
                {
                    if (hdr.samplerate >= 8000)
                        samplerate_ = hdr.samplerate;
                    if (!hdr.type.empty())
                    {
                        dsp::BasebandType parsed(hdr.type);
                        // Keep supported uncompressed formats
                        if (parsed == dsp::CF_32 || parsed == dsp::CS_32 || parsed == dsp::CS_16 ||
                            parsed == dsp::WAV_16 || parsed == dsp::CS_8 || parsed == dsp::CU_8)
                        {
                            baseband_type_ = parsed;
                        }
                    }
                    header_info_text_ = "Detected: " + std::string(baseband_type_) + " @ " + std::to_string(samplerate_) + " Hz";
                }
            }
            catch (...)
            {
            }
        }

        recomputeSampleCountsLocked();
    }

    bool SafeFileSource::loadFile(const std::string &path)
    {
        if (path.empty() || !fs::exists(path))
            return false;

        std::lock_guard<std::mutex> lk(file_mtx_);
        if (input_file_.is_open())
            input_file_.close();

        file_path_ = path;
        parseHeaderAndLayoutLocked(path);

        input_file_.open(file_path_, std::ios::binary);
        if (!input_file_.is_open())
            return false;

        input_file_.clear();
        input_file_.seekg(static_cast<std::streamoff>(data_offset_), std::ios::beg);
        current_sample_.store(0);
        pending_seek_sample_.store(-1);
        progress_pct_.store(0.0f);
        eof_reached_.store(false);
        reset_pacing_.store(true);
        return true;
    }

    void SafeFileSource::setBasebandType(dsp::BasebandType t)
    {
        std::lock_guard<std::mutex> lk(file_mtx_);
        baseband_type_ = t;
        recomputeSampleCountsLocked();
        if (input_file_.is_open())
        {
            uint64_t cur = std::min(current_sample_.load(), total_samples_ > 0 ? total_samples_ - 1 : 0);
            uint64_t bps = bytesPerSample(static_cast<dsp::BasebandTypeEnum>(baseband_type_));
            input_file_.clear();
            input_file_.seekg(static_cast<std::streamoff>(data_offset_ + cur * bps), std::ios::beg);
            current_sample_.store(cur);
        }
    }

    void SafeFileSource::open()
    {
        is_open_.store(true);
    }

    void SafeFileSource::start()
    {
        if (is_started_.load())
            return;

        dsp::DSPSampleSource::start(); // creates fresh output_stream

        {
            std::lock_guard<std::mutex> lk(file_mtx_);
            if (!file_path_.empty() && fs::exists(file_path_))
            {
                if (!input_file_.is_open())
                {
                    parseHeaderAndLayoutLocked(file_path_);
                    input_file_.open(file_path_, std::ios::binary);
                }
                if (input_file_.is_open())
                {
                    // If previously at EOF, restart cleanly from sample 0 (data_offset_)
                    uint64_t start_samp = eof_reached_.load() ? 0 : current_sample_.load();
                    if (total_samples_ > 0 && start_samp >= total_samples_)
                        start_samp = 0;
                    uint64_t bps = bytesPerSample(static_cast<dsp::BasebandTypeEnum>(baseband_type_));
                    input_file_.clear();
                    input_file_.seekg(static_cast<std::streamoff>(data_offset_ + start_samp * bps), std::ios::beg);
                    current_sample_.store(start_samp);
                    eof_reached_.store(false);
                    progress_pct_.store(total_samples_ > 0 ? static_cast<float>(100.0 * double(start_samp) / double(total_samples_)) : 0.0f);
                }
            }
        }

        should_run_.store(true);
        is_started_.store(true);
        reset_pacing_.store(true);
        work_thread_ = std::thread(&SafeFileSource::runThread, this);
    }

    void SafeFileSource::stop()
    {
        if (!is_started_.load() && !work_thread_.joinable())
            return;

        should_run_.store(false);
        if (output_stream)
            output_stream->stopWriter();

        if (work_thread_.joinable())
            work_thread_.join();

        is_started_.store(false);
    }

    void SafeFileSource::close()
    {
        stop();
        std::lock_guard<std::mutex> lk(file_mtx_);
        if (input_file_.is_open())
            input_file_.close();
        is_open_.store(false);
    }

    void SafeFileSource::set_samplerate(uint64_t samplerate)
    {
        std::lock_guard<std::mutex> lk(file_mtx_);
        if (samplerate >= 8000)
        {
            samplerate_ = samplerate;
            reset_pacing_.store(true);
        }
    }

    uint64_t SafeFileSource::get_samplerate()
    {
        std::lock_guard<std::mutex> lk(file_mtx_);
        return samplerate_;
    }

    void SafeFileSource::set_settings(nlohmann::json settings)
    {
        d_settings = settings;
        if (settings.contains("file_path") && settings["file_path"].is_string())
            loadFile(settings["file_path"].get<std::string>());
        if (settings.contains("samplerate") && settings["samplerate"].is_number_unsigned())
            set_samplerate(settings["samplerate"].get<uint64_t>());
        if (settings.contains("baseband_type") && settings["baseband_type"].is_string())
            setBasebandType(dsp::BasebandType(settings["baseband_type"].get<std::string>()));
        if (settings.contains("fast_playback") && settings["fast_playback"].is_boolean())
            fast_playback_.store(settings["fast_playback"].get<bool>());
        if (settings.contains("loop_playback") && settings["loop_playback"].is_boolean())
            loop_playback_.store(settings["loop_playback"].get<bool>());
        if (settings.contains("iq_swap") && settings["iq_swap"].is_boolean())
            iq_swap_.store(settings["iq_swap"].get<bool>());
    }

    nlohmann::json SafeFileSource::get_settings()
    {
        std::lock_guard<std::mutex> lk(file_mtx_);
        nlohmann::json s;
        s["file_path"] = file_path_;
        s["samplerate"] = samplerate_;
        s["baseband_type"] = std::string(baseband_type_);
        s["fast_playback"] = fast_playback_.load();
        s["loop_playback"] = loop_playback_.load();
        s["iq_swap"] = iq_swap_.load();
        return s;
    }

    std::string SafeFileSource::getFilePath() const
    {
        std::lock_guard<std::mutex> lk(file_mtx_);
        return file_path_;
    }

    void SafeFileSource::requestSeekPercent(float pct)
    {
        pct = std::clamp(pct, 0.0f, 99.95f);
        uint64_t tot = 0;
        {
            std::lock_guard<std::mutex> lk(file_mtx_);
            tot = total_samples_;
        }
        if (tot == 0)
            return;

        uint64_t target = static_cast<uint64_t>(std::llround(double(tot - 1) * (double(pct) / 100.0)));
        if (target >= tot)
            target = tot - 1;
        pending_seek_sample_.store(static_cast<int64_t>(target));
        eof_reached_.store(false);
        progress_pct_.store(pct);

        // If stopped, apply immediately so next start begins at target
        if (!is_started_.load())
        {
            std::lock_guard<std::mutex> lk(file_mtx_);
            applyPendingSeekLocked();
        }
    }

    void SafeFileSource::requestRestart()
    {
        pending_seek_sample_.store(0);
        eof_reached_.store(false);
        progress_pct_.store(0.0f);
        if (!is_started_.load())
        {
            std::lock_guard<std::mutex> lk(file_mtx_);
            applyPendingSeekLocked();
        }
    }

    void SafeFileSource::applyPendingSeekLocked()
    {
        int64_t req = pending_seek_sample_.exchange(-1);
        if (req < 0 || !input_file_.is_open() || total_samples_ == 0)
            return;

        uint64_t target = std::min<uint64_t>(static_cast<uint64_t>(req), total_samples_ - 1);
        uint64_t bps = bytesPerSample(static_cast<dsp::BasebandTypeEnum>(baseband_type_));
        uint64_t byte_pos = data_offset_ + target * bps;

        input_file_.clear();
        input_file_.seekg(static_cast<std::streamoff>(byte_pos), std::ios::beg);
        current_sample_.store(target);
        eof_reached_.store(false);
        progress_pct_.store(static_cast<float>(100.0 * double(target) / double(total_samples_)));
        reset_pacing_.store(true);
    }

    int SafeFileSource::readAlignedChunkLocked(complex_t *dst, int max_samples)
    {
        if (!input_file_.is_open() || total_samples_ == 0 || max_samples <= 0)
            return 0;

        applyPendingSeekLocked();

        uint64_t cur = current_sample_.load();
        if (cur >= total_samples_)
        {
            if (loop_playback_.load())
            {
                input_file_.clear();
                input_file_.seekg(static_cast<std::streamoff>(data_offset_), std::ios::beg);
                cur = 0;
                current_sample_.store(0);
                progress_pct_.store(0.0f);
                eof_reached_.store(false);
                reset_pacing_.store(true);
            }
            else
            {
                eof_reached_.store(true);
                progress_pct_.store(100.0f);
                return 0;
            }
        }

        uint64_t remaining = total_samples_ - cur;
        int to_read = static_cast<int>(std::min<uint64_t>(static_cast<uint64_t>(max_samples), remaining));
        dsp::BasebandTypeEnum fmt = static_cast<dsp::BasebandTypeEnum>(baseband_type_);
        uint64_t bps = bytesPerSample(fmt);

        size_t need_bytes = static_cast<size_t>(to_read) * static_cast<size_t>(bps);
        if (raw_buf_.size() < need_bytes)
            raw_buf_.resize(need_bytes);

        input_file_.read(reinterpret_cast<char *>(raw_buf_.data()), static_cast<std::streamsize>(need_bytes));
        std::streamsize got_bytes = input_file_.gcount();
        if (got_bytes < static_cast<std::streamsize>(bps))
        {
            if (loop_playback_.load())
            {
                input_file_.clear();
                input_file_.seekg(static_cast<std::streamoff>(data_offset_), std::ios::beg);
                current_sample_.store(0);
                progress_pct_.store(0.0f);
                reset_pacing_.store(true);
                return 0;
            }
            eof_reached_.store(true);
            progress_pct_.store(100.0f);
            return 0;
        }

        int got_samples = static_cast<int>(static_cast<uint64_t>(got_bytes) / bps);
        bool swap_iq = iq_swap_.load();

        switch (fmt)
        {
        case dsp::CF_32:
        {
            const float *src = reinterpret_cast<const float *>(raw_buf_.data());
            for (int i = 0; i < got_samples; ++i)
            {
                float r = sanitizeFloat(src[i * 2 + 0]);
                float im = sanitizeFloat(src[i * 2 + 1]);
                dst[i] = swap_iq ? complex_t(im, r) : complex_t(r, im);
            }
            break;
        }
        case dsp::CS_32:
        {
            const int32_t *src = reinterpret_cast<const int32_t *>(raw_buf_.data());
            constexpr float kScale = 1.0f / 2147483648.0f;
            for (int i = 0; i < got_samples; ++i)
            {
                float r = static_cast<float>(src[i * 2 + 0]) * kScale;
                float im = static_cast<float>(src[i * 2 + 1]) * kScale;
                dst[i] = swap_iq ? complex_t(im, r) : complex_t(r, im);
            }
            break;
        }
        case dsp::CS_16:
        case dsp::WAV_16:
        {
            const int16_t *src = reinterpret_cast<const int16_t *>(raw_buf_.data());
            constexpr float kScale = 1.0f / 32768.0f;
            for (int i = 0; i < got_samples; ++i)
            {
                float r = static_cast<float>(src[i * 2 + 0]) * kScale;
                float im = static_cast<float>(src[i * 2 + 1]) * kScale;
                dst[i] = swap_iq ? complex_t(im, r) : complex_t(r, im);
            }
            break;
        }
        case dsp::CS_8:
        {
            const int8_t *src = reinterpret_cast<const int8_t *>(raw_buf_.data());
            constexpr float kScale = 1.0f / 128.0f;
            for (int i = 0; i < got_samples; ++i)
            {
                float r = static_cast<float>(src[i * 2 + 0]) * kScale;
                float im = static_cast<float>(src[i * 2 + 1]) * kScale;
                dst[i] = swap_iq ? complex_t(im, r) : complex_t(r, im);
            }
            break;
        }
        case dsp::CU_8:
        {
            const uint8_t *src = raw_buf_.data();
            constexpr float kScale = 1.0f / 127.5f;
            for (int i = 0; i < got_samples; ++i)
            {
                float r = (static_cast<float>(src[i * 2 + 0]) - 127.5f) * kScale;
                float im = (static_cast<float>(src[i * 2 + 1]) - 127.5f) * kScale;
                dst[i] = swap_iq ? complex_t(im, r) : complex_t(r, im);
            }
            break;
        }
        default:
            for (int i = 0; i < got_samples; ++i)
                dst[i] = complex_t(0.0f, 0.0f);
            break;
        }

        uint64_t next_cur = cur + static_cast<uint64_t>(got_samples);
        current_sample_.store(next_cur);
        progress_pct_.store(static_cast<float>(100.0 * double(next_cur) / double(total_samples_)));
        return got_samples;
    }

    void SafeFileSource::runThread()
    {
        pace_anchor_ = std::chrono::steady_clock::now();
        pace_samples_sent_ = 0;

        while (should_run_.load())
        {
            int n = 0;
            uint64_t sr = 1024000;
            {
                std::lock_guard<std::mutex> lk(file_mtx_);
                sr = std::max<uint64_t>(8000, samplerate_);
                if (output_stream && output_stream->writeBuf)
                    n = readAlignedChunkLocked(output_stream->writeBuf, kSafeChunkSamples);
            }

            if (n <= 0)
            {
                // Waiting for a file to be chosen or at EOF waiting for Restart / Stop
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                reset_pacing_.store(true);
                continue;
            }

            if (!output_stream->swap(n))
                break;

            if (!fast_playback_.load())
            {
                if (reset_pacing_.exchange(false))
                {
                    pace_anchor_ = std::chrono::steady_clock::now();
                    pace_samples_sent_ = 0;
                }
                pace_samples_sent_ += static_cast<uint64_t>(n);
                auto expected = pace_anchor_ + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(double(pace_samples_sent_) / double(sr)));
                auto now = std::chrono::steady_clock::now();
                if (expected > now)
                {
                    // Sleep in small slices so stop/seek reacts immediately
                    auto diff = expected - now;
                    if (diff > std::chrono::milliseconds(250))
                    {
                        pace_anchor_ = now;
                        pace_samples_sent_ = 0;
                    }
                    else
                    {
                        std::this_thread::sleep_until(expected);
                    }
                }
                else if ((now - expected) > std::chrono::milliseconds(250))
                {
                    // Re-anchor if CPU fell behind so we don't burst later
                    pace_anchor_ = now;
                    pace_samples_sent_ = 0;
                }
            }
            else
            {
                reset_pacing_.store(true);
            }
        }
    }

    void SafeFileSource::drawControlUI()
    {
        std::string cur_path;
        uint64_t sr_val = 0;
        uint64_t tot_s = 0;
        uint64_t cur_s = current_sample_.load();
        std::string hdr_txt;
        dsp::BasebandType fmt_copy;
        {
            std::lock_guard<std::mutex> lk(file_mtx_);
            cur_path = file_path_;
            sr_val = samplerate_;
            tot_s = total_samples_;
            hdr_txt = header_info_text_;
            fmt_copy = baseband_type_;
        }

        // File selector row
        bool started = is_started_.load();
        std::string short_name = cur_path.empty() ? "(No IQ / WAV file selected)" : fs::path(cur_path).filename().string();
        float avail = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(std::max(120.0f, avail - 72.0f));
        char path_disp[256];
        std::snprintf(path_disp, sizeof(path_disp), "%s", short_name.c_str());
        ImGui::InputText("##safefile_path", path_disp, sizeof(path_disp), ImGuiInputTextFlags_ReadOnly);
        if (ImGui::IsItemHovered() && !cur_path.empty())
            ImGui::SetTooltip("%s", cur_path.c_str());

        ImGui::SameLine(0.0f, 4.0f);
        if (started) ImGui::BeginDisabled();
        if (ImGui::Button("Open##iqfile", ImVec2(64.0f, 0.0f)))
        {
            std::string chosen;
            if (browseForIQFileDialog(chosen))
                loadFile(chosen);
        }
        if (started) ImGui::EndDisabled();

        if (!hdr_txt.empty())
            ImGui::TextColored(ImVec4(0.42f, 0.90f, 0.65f, 1.0f), "%s", hdr_txt.c_str());

        // Samplerate & Format (disabled while streaming)
        if (started) ImGui::BeginDisabled();
        int sr_int = static_cast<int>(std::clamp<uint64_t>(sr_val, 8000ULL, 50000000ULL));
        ImGui::SetNextItemWidth(130.0f);
        if (ImGui::InputInt("Rate (Hz)##sfsr", &sr_int, 10000, 100000))
            set_samplerate(static_cast<uint64_t>(std::clamp(sr_int, 8000, 50000000)));

        ImGui::SetNextItemWidth(130.0f);
        if (fmt_copy.draw_playback_combo("Format##sffmt"))
            setBasebandType(fmt_copy);
        if (started) ImGui::EndDisabled();

        // Playback flags row
        bool iq_sw = iq_swap_.load();
        if (ImGui::Checkbox("IQ Swap", &iq_sw))
            iq_swap_.store(iq_sw);
        ImGui::SameLine(0.0f, 8.0f);
        bool fast_p = fast_playback_.load();
        if (ImGui::Checkbox("Fast", &fast_p))
            fast_playback_.store(fast_p);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Decode at maximum CPU speed instead of 1x real-time");
        ImGui::SameLine(0.0f, 8.0f);
        bool loop_p = loop_playback_.load();
        if (ImGui::Checkbox("Loop", &loop_p))
            loop_playback_.store(loop_p);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("OFF (Recommended): auto-stops at 100%% and generates Meteor PNG photos.\nON: cleanly loops back to WAV data start without crashing.");

        // Progress slider + Restart (0%) button
        float prog = progress_pct_.load();
        double cur_sec = (sr_val > 0) ? (double(cur_s) / double(sr_val)) : 0.0;
        double tot_sec = (sr_val > 0) ? (double(tot_s) / double(sr_val)) : 0.0;
        char prog_fmt[64];
        std::snprintf(prog_fmt, sizeof(prog_fmt), "%.1f%% (%s / %s)",
                      prog, formatMinSec(cur_sec).c_str(), formatMinSec(tot_sec).c_str());

        ImGui::SetNextItemWidth(std::max(120.0f, avail - 84.0f));
        if (ImGui::SliderFloat("##sfprog", &prog, 0.0f, 100.0f, prog_fmt))
        {
            requestSeekPercent(prog);
        }
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("Restart", ImVec2(76.0f, 0.0f)))
        {
            requestRestart();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Rewind cleanly to sample 0 (skips WAV header safely)");

        if (eof_reached_.load())
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f), "End of file reached (100%%).");
    }
}
