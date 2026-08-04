// wavcore_c.h — flat C ABI over the wavcore C++ library, so Swift (or any C
// caller) can drive it without touching C++ types. All functions return 0 on
// success and non-zero on error, writing the message into err_buf.
#ifndef WAVCORE_C_H
#define WAVCORE_C_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Optional callbacks. ctx is passed straight through, untouched.
typedef void (*wavcore_log_fn)(const char* message, void* ctx);
typedef void (*wavcore_progress_fn)(double fraction, void* ctx);  // 0..1

typedef struct {
    uint16_t channels;
    uint32_t sample_rate;
    uint16_t bits_per_sample;
    int32_t  is_float;
    uint64_t frames;
    int32_t  ragged;
} wavcore_combine_result;

// Interleave input_count mono/poly WAVs into out_path (channel order follows
// argument order). names may be NULL (names_count 0) or one per input.
int wavcore_combine(const char* const* input_paths, int32_t input_count,
                    const char* out_path,
                    const char* const* names, int32_t names_count,
                    wavcore_log_fn log, wavcore_progress_fn progress, void* ctx,
                    wavcore_combine_result* result,
                    char* err_buf, int32_t err_buf_size);

typedef struct {
    int32_t     tc_channel;   // 1-based LTC channel; -1 => auto-detect
    const char* fps;          // NULL or "" => auto; else "23.976","29.97df",...
    int32_t     strip_tc;     // remove the LTC channel from the output
    int32_t     frame_align;  // snap TimeReference to the frame boundary
} wavcore_ltc_options;

typedef struct {
    int32_t  ltc_channel;
    int32_t  total_channels;
    int32_t  auto_picked;
    char     fps_label[16];
    double   measured_fps;
    int32_t  anchor_h, anchor_m, anchor_s, anchor_f;
    int32_t  anchor_drop;
    uint64_t anchor_sample;
    char     start_tc[24];
    int64_t  sub_frame;
    int32_t  frame_aligned;
    int64_t  time_reference;
    uint32_t sample_rate;
    int32_t  out_channels;
    int32_t  stripped;
} wavcore_ltc_result;

// Read LTC from in_path and write timecode metadata to out_path.
int wavcore_ltc_to_metadata(const char* in_path, const char* out_path,
                            const wavcore_ltc_options* opt,
                            wavcore_log_fn log, wavcore_progress_fn progress, void* ctx,
                            wavcore_ltc_result* result,
                            char* err_buf, int32_t err_buf_size);

typedef struct {
    uint16_t channels;
    uint32_t sample_rate;
    uint16_t bits_per_sample;
    int32_t  is_float;
    uint64_t frames;
} wavcore_split_result;

// Split in_path into one mono WAV per channel in out_dir. base_name may be NULL
// (derived from in_path); names may be NULL (names_count 0) or override labels.
// Written file paths are reported through the log callback.
int wavcore_split(const char* in_path, const char* out_dir, const char* base_name,
                  const char* const* names, int32_t names_count,
                  wavcore_log_fn log, wavcore_progress_fn progress, void* ctx,
                  wavcore_split_result* result,
                  char* err_buf, int32_t err_buf_size);

#ifdef __cplusplus
}
#endif

#endif  // WAVCORE_C_H
