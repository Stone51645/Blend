#ifndef BLEND_CORE_H
#define BLEND_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*BlendProgressFn)(int percent, void* userdata);
typedef void (*BlendLogFn)(const char* msg, void* userdata);

typedef struct {
    const char* profile;
    const char* bitrate_mode;
    int max_bitrate;
    int avg_bitrate;
    const char* preset;
    const char* rc_mode;
    int crf;
    const char* chroma_subsampling;
    int ref_frames;
    int deblocking;
} BlendVideoSettings;

typedef struct {
    int width;
    int height;
    double fps;
    double duration_secs;
    int64_t bitrate;
    int has_audio;
} BlendVideoInfo;

/* Probe video file info without processing */
int blend_probe(const char* input_path, BlendVideoInfo* info);

/* Main processing function
   audio_mode: "copy" = copy audio, "none" = no audio, NULL = copy
   max_seconds: 0 = full, >0 = limit output duration */
int blend_run(const char* input_path,
              const char* output_path,
              int target_fps,
              const char* encoder,
              int out_width,
              int out_height,
              const BlendVideoSettings* video_settings,
              BlendProgressFn progress_fn,
              void* progress_userdata,
              BlendLogFn log_fn,
              void* log_userdata,
              int max_seconds,
              const char* audio_mode);

const char* blend_get_last_error(void);

#ifdef __cplusplus
}
#endif

#endif
