#include "wavcore_c.h"

#include "wavcore.h"

#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace {

void copy_err(char* buf, int32_t n, const std::string& msg) {
    if (buf && n > 0) std::snprintf(buf, static_cast<size_t>(n), "%s", msg.c_str());
}

wavcore::LogFn make_log(wavcore_log_fn cb, void* ctx) {
    if (!cb) return {};
    return [cb, ctx](const std::string& m) { cb(m.c_str(), ctx); };
}

wavcore::ProgressFn make_progress(wavcore_progress_fn cb, void* ctx) {
    if (!cb) return {};
    return [cb, ctx](double f) { cb(f, ctx); };
}

}  // namespace

extern "C" int wavcore_combine(const char* const* input_paths, int32_t input_count,
                               const char* out_path,
                               const char* const* names, int32_t names_count,
                               wavcore_log_fn log, wavcore_progress_fn progress, void* ctx,
                               wavcore_combine_result* result,
                               char* err_buf, int32_t err_buf_size) {
    try {
        std::vector<std::string> inputs;
        inputs.reserve(input_count > 0 ? input_count : 0);
        for (int32_t i = 0; i < input_count; ++i)
            inputs.emplace_back(input_paths && input_paths[i] ? input_paths[i] : "");

        std::vector<std::string> nm;
        nm.reserve(names_count > 0 ? names_count : 0);
        for (int32_t i = 0; i < names_count; ++i)
            nm.emplace_back(names && names[i] ? names[i] : "");

        auto r = wavcore::combine(inputs, out_path ? out_path : "", nm,
                                  make_log(log, ctx), make_progress(progress, ctx));
        if (result) {
            result->channels = r.channels;
            result->sample_rate = r.sampleRate;
            result->bits_per_sample = r.bitsPerSample;
            result->is_float = r.isFloat ? 1 : 0;
            result->frames = r.frames;
            result->ragged = r.ragged ? 1 : 0;
        }
        return 0;
    } catch (const std::exception& e) {
        copy_err(err_buf, err_buf_size, e.what());
        return 1;
    } catch (...) {
        copy_err(err_buf, err_buf_size, "unknown error");
        return 1;
    }
}

extern "C" int wavcore_ltc_to_metadata(const char* in_path, const char* out_path,
                                       const wavcore_ltc_options* opt,
                                       wavcore_log_fn log, wavcore_progress_fn progress, void* ctx,
                                       wavcore_ltc_result* result,
                                       char* err_buf, int32_t err_buf_size) {
    try {
        wavcore::Ltc2TcOptions o;
        if (opt) {
            o.tcChannel = opt->tc_channel;
            o.fps = opt->fps ? opt->fps : "";
            o.stripTc = opt->strip_tc != 0;
            o.frameAlign = opt->frame_align != 0;
        }
        auto r = wavcore::ltc_to_metadata(in_path ? in_path : "", out_path ? out_path : "", o,
                                          make_log(log, ctx), make_progress(progress, ctx));
        if (result) {
            result->ltc_channel = r.ltcChannel;
            result->total_channels = r.totalChannels;
            result->auto_picked = r.autoPicked ? 1 : 0;
            std::snprintf(result->fps_label, sizeof result->fps_label, "%s", r.fpsLabel.c_str());
            result->measured_fps = r.measuredFps;
            result->anchor_h = r.anchorH;
            result->anchor_m = r.anchorM;
            result->anchor_s = r.anchorS;
            result->anchor_f = r.anchorF;
            result->anchor_drop = r.anchorDrop ? 1 : 0;
            result->anchor_sample = r.anchorSample;
            std::snprintf(result->start_tc, sizeof result->start_tc, "%s", r.startTc.c_str());
            result->sub_frame = r.subFrame;
            result->frame_aligned = r.frameAligned ? 1 : 0;
            result->time_reference = r.timeReference;
            result->sample_rate = r.sampleRate;
            result->out_channels = r.outChannels;
            result->stripped = r.stripped ? 1 : 0;
        }
        return 0;
    } catch (const std::exception& e) {
        copy_err(err_buf, err_buf_size, e.what());
        return 1;
    } catch (...) {
        copy_err(err_buf, err_buf_size, "unknown error");
        return 1;
    }
}

extern "C" int wavcore_split(const char* in_path, const char* out_dir, const char* base_name,
                             const char* const* names, int32_t names_count,
                             wavcore_log_fn log, wavcore_progress_fn progress, void* ctx,
                             wavcore_split_result* result,
                             char* err_buf, int32_t err_buf_size) {
    try {
        std::vector<std::string> nm;
        nm.reserve(names_count > 0 ? names_count : 0);
        for (int32_t i = 0; i < names_count; ++i)
            nm.emplace_back(names && names[i] ? names[i] : "");

        auto r = wavcore::split(in_path ? in_path : "", out_dir ? out_dir : "",
                                base_name ? base_name : "", nm,
                                make_log(log, ctx), make_progress(progress, ctx));
        if (result) {
            result->channels = r.channels;
            result->sample_rate = r.sampleRate;
            result->bits_per_sample = r.bitsPerSample;
            result->is_float = r.isFloat ? 1 : 0;
            result->frames = r.frames;
        }
        return 0;
    } catch (const std::exception& e) {
        copy_err(err_buf, err_buf_size, e.what());
        return 1;
    } catch (...) {
        copy_err(err_buf, err_buf_size, "unknown error");
        return 1;
    }
}
