#include "blend_core.h"
#include <string>
#include <stdexcept>
#include <cmath>
#include <cstdio>
#include <cstdarg>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/opt.h>
#include <libavutil/log.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

static thread_local std::string g_last_error;
static thread_local BlendLogFn g_log_fn = nullptr;
static thread_local void* g_log_userdata = nullptr;

static void ffmpeg_log_callback(void* ptr, int level, const char* fmt, va_list vl) {
    if (!g_log_fn) return;
    if (level > av_log_get_level()) return;
    char buf[2048];
    vsnprintf(buf, sizeof(buf), fmt, vl);
    size_t len = strlen(buf);
    while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r'))
        buf[--len] = '\0';
    if (len > 0)
        g_log_fn(buf, g_log_userdata);
}

struct InputContext {
    AVFormatContext* fmt_ctx = nullptr;
    AVCodecContext* dec_ctx = nullptr;
    AVStream* video_stream = nullptr;
    int video_stream_index = -1;
    int audio_stream_index = -1;
};

struct FilterContext {
    AVFilterGraph* graph = nullptr;
    AVFilterContext* buffersrc_ctx = nullptr;
    AVFilterContext* buffersink_ctx = nullptr;
};

struct OutputContext {
    AVFormatContext* fmt_ctx = nullptr;
    AVCodecContext* enc_ctx = nullptr;
    AVStream* stream = nullptr;
    AVStream* audio_stream = nullptr;
};

static void fail(const std::string& msg, int errnum = 0) {
    if (errnum < 0) {
        char buf[256];
        av_strerror(errnum, buf, sizeof(buf));
        throw std::runtime_error(std::string(msg) + " (ffmpeg error: " + buf + ")");
    }
    throw std::runtime_error(msg);
}

static double get_input_fps(AVStream* st) {
    AVRational r = st->avg_frame_rate.num && st->avg_frame_rate.den
                   ? st->avg_frame_rate
                   : st->r_frame_rate;
    if (!r.num || !r.den) return 0.0;
    return av_q2d(r);
}

// ---- probe ----
int blend_probe(const char* input_path, BlendVideoInfo* info) {
    if (!input_path || !info) return -1;
    *info = {};
    AVFormatContext* fmt_ctx = nullptr;
    if (avformat_open_input(&fmt_ctx, input_path, nullptr, nullptr) < 0) return -1;
    if (avformat_find_stream_info(fmt_ctx, nullptr) < 0) {
        avformat_close_input(&fmt_ctx);
        return -1;
    }
    for (unsigned i = 0; i < fmt_ctx->nb_streams; i++) {
        if (fmt_ctx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && info->width == 0) {
            info->width = fmt_ctx->streams[i]->codecpar->width;
            info->height = fmt_ctx->streams[i]->codecpar->height;
            AVRational r = fmt_ctx->streams[i]->avg_frame_rate;
            if (!r.num || !r.den) r = fmt_ctx->streams[i]->r_frame_rate;
            info->fps = (r.num && r.den) ? (double)r.num / r.den : 0;
        }
        if (fmt_ctx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
            info->has_audio = 1;
    }
    info->duration_secs = (fmt_ctx->duration > 0) ? (double)fmt_ctx->duration / AV_TIME_BASE : 0;
    info->bitrate = fmt_ctx->bit_rate;
    avformat_close_input(&fmt_ctx);
    return 0;
}

// ---- encoder selection ----
static const AVCodec* select_encoder(const char* encoder) {
    if (encoder && std::string(encoder) == "nvenc") {
        const AVCodec* enc = avcodec_find_encoder_by_name("h264_nvenc");
        if (enc) return enc;
    }
    if (encoder && std::string(encoder) == "x264") {
        const AVCodec* enc = avcodec_find_encoder_by_name("libx264");
        if (enc) return enc;
    }
    if (encoder && std::string(encoder) == "h264") {
        const AVCodec* enc = avcodec_find_encoder(AV_CODEC_ID_H264);
        if (enc) return enc;
    }
    const AVCodec* enc = avcodec_find_encoder_by_name("libx264");
    if (!enc) enc = avcodec_find_encoder(AV_CODEC_ID_H264);
    return enc;
}

// ---- open input ----
static void open_input(const std::string& input_path, InputContext& in) {
    int ret = avformat_open_input(&in.fmt_ctx, input_path.c_str(), nullptr, nullptr);
    if (ret < 0) fail("Could not open input file: " + input_path, ret);

    ret = avformat_find_stream_info(in.fmt_ctx, nullptr);
    if (ret < 0) fail("Failed to get stream info", ret);

    ret = av_find_best_stream(in.fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (ret < 0) fail("Could not find video stream", ret);
    in.video_stream_index = ret;
    in.video_stream = in.fmt_ctx->streams[in.video_stream_index];

    // Find audio stream (optional)
    int audio_idx = av_find_best_stream(in.fmt_ctx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audio_idx >= 0) in.audio_stream_index = audio_idx;

    AVCodecParameters* codecpar = in.video_stream->codecpar;
    const AVCodec* dec = avcodec_find_decoder(codecpar->codec_id);
    if (!dec) fail("No suitable decoder found");

    in.dec_ctx = avcodec_alloc_context3(dec);
    if (!in.dec_ctx) fail("Failed to allocate decoder context");

    ret = avcodec_parameters_to_context(in.dec_ctx, codecpar);
    if (ret < 0) fail("Failed to copy codec parameters to decoder context", ret);

    ret = avcodec_open2(in.dec_ctx, dec, nullptr);
    if (ret < 0) fail("Failed to open decoder", ret);
}

// ---- filters ----
//  Downscale FPS: buffer -> tmix(N) -> fps(target) -> [scale] -> format -> buffersink
//  Upscale   FPS: buffer -> minterpolate(target)   -> [scale] -> format -> buffersink
//  Same      FPS: buffer -> fps(target)             -> [scale] -> format -> buffersink
static void init_filters(const InputContext& in, FilterContext& flt,
                        int blend_frames, double input_fps, int target_fps,
                        int out_width, int out_height) {
    char args[512];
    int ret;

    const AVFilter* buffersrc    = avfilter_get_by_name("buffer");
    const AVFilter* buffersink   = avfilter_get_by_name("buffersink");
    const AVFilter* format_filt  = avfilter_get_by_name("format");
    if (!buffersrc || !buffersink || !format_filt)
        fail("Required filters (buffer/buffersink/format) are not available");

    flt.graph = avfilter_graph_alloc();
    if (!flt.graph) fail("Failed to allocate filter graph");

    // ---- buffer source ----
    AVRational tb = in.video_stream->time_base;
    AVRational fr = av_d2q(input_fps > 0.0 ? input_fps : 30.0, 1001000);
    const char* pix_fmt_name = av_get_pix_fmt_name(in.dec_ctx->pix_fmt);
    if (!pix_fmt_name) fail("Unknown pixel format");

    std::snprintf(args, sizeof(args),
                  "video_size=%dx%d:pix_fmt=%s:time_base=%d/%d:pixel_aspect=%d/%d:frame_rate=%d/%d",
                  in.dec_ctx->width, in.dec_ctx->height, pix_fmt_name,
                  tb.num, tb.den,
                  in.video_stream->sample_aspect_ratio.num ? in.video_stream->sample_aspect_ratio.num : 1,
                  in.video_stream->sample_aspect_ratio.den ? in.video_stream->sample_aspect_ratio.den : 1,
                  fr.num, fr.den);
    ret = avfilter_graph_create_filter(&flt.buffersrc_ctx, buffersrc, "in",
                                       args, nullptr, flt.graph);
    if (ret < 0) fail("Failed to create buffer filter", ret);

    // ---- format (yuv420p) ----
    AVFilterContext* format_ctx = nullptr;
    ret = avfilter_graph_create_filter(&format_ctx, format_filt, "format",
                                       "pix_fmts=yuv420p", nullptr, flt.graph);
    if (ret < 0) fail("Failed to create format filter", ret);

    // ---- buffer sink ----
    ret = avfilter_graph_create_filter(&flt.buffersink_ctx, buffersink, "out",
                                       nullptr, nullptr, flt.graph);
    if (ret < 0) fail("Failed to create buffersink filter", ret);

    // ---- Build FPS processing chain ----
    //  chain_tail tracks the last filter node so we can append scale/format/sink.
    AVFilterContext* chain_tail = nullptr;
    bool fps_up = ((double)target_fps > input_fps * 1.05);

    if (fps_up) {
        // --- FPS UPSCALE: motion-compensated interpolation ---
        const AVFilter* minterp = avfilter_get_by_name("minterpolate");
        if (minterp) {
            if (g_log_fn) g_log_fn("[blend] FPS upscale: using minterpolate (motion interpolation)",
                                    g_log_userdata);
            AVFilterContext* mi_ctx = nullptr;
            char mi_args[256];
            std::snprintf(mi_args, sizeof(mi_args),
                          "fps=%d:mi_mode=mci:mc_mode=aobmc:me_mode=bidir:vsbmc=1",
                          target_fps);
            ret = avfilter_graph_create_filter(&mi_ctx, minterp, "minterp",
                                               mi_args, nullptr, flt.graph);
            if (ret < 0) fail("Failed to create minterpolate filter", ret);
            ret = avfilter_link(flt.buffersrc_ctx, 0, mi_ctx, 0);
            if (ret < 0) fail("Failed to link src -> minterpolate", ret);
            chain_tail = mi_ctx;
        } else {
            // Fallback: simple fps filter (frame duplication)
            if (g_log_fn) g_log_fn("[blend] FPS upscale: minterpolate unavailable, "
                                    "falling back to frame duplication", g_log_userdata);
            const AVFilter* fps_filt = avfilter_get_by_name("fps");
            if (!fps_filt) fail("fps filter not available");
            AVFilterContext* fps_ctx = nullptr;
            char fps_args[64];
            std::snprintf(fps_args, sizeof(fps_args), "fps=%d", target_fps);
            ret = avfilter_graph_create_filter(&fps_ctx, fps_filt, "fps",
                                               fps_args, nullptr, flt.graph);
            if (ret < 0) fail("Failed to create fps filter", ret);
            ret = avfilter_link(flt.buffersrc_ctx, 0, fps_ctx, 0);
            if (ret < 0) fail("Failed to link src -> fps", ret);
            chain_tail = fps_ctx;
        }
    } else {
        // --- FPS DOWNSCALE (or same): tmix + fps ---
        const AVFilter* tmix_filt = avfilter_get_by_name("tmix");
        const AVFilter* fps_filt  = avfilter_get_by_name("fps");
        if (!tmix_filt || !fps_filt)
            fail("Required filters (tmix/fps) are not available");

        if (g_log_fn) {
            char msg[128];
            std::snprintf(msg, sizeof(msg),
                          "[blend] FPS downscale: tmix(frames=%d) + fps(%d)",
                          blend_frames, target_fps);
            g_log_fn(msg, g_log_userdata);
        }

        AVFilterContext* tmix_ctx = nullptr;
        char tmix_args[128];
        std::snprintf(tmix_args, sizeof(tmix_args), "frames=%d", blend_frames);
        ret = avfilter_graph_create_filter(&tmix_ctx, tmix_filt, "tmix",
                                           tmix_args, nullptr, flt.graph);
        if (ret < 0) fail("Failed to create tmix filter", ret);

        AVFilterContext* fps_ctx = nullptr;
        char fps_args[64];
        std::snprintf(fps_args, sizeof(fps_args), "fps=%d", target_fps);
        ret = avfilter_graph_create_filter(&fps_ctx, fps_filt, "fps",
                                           fps_args, nullptr, flt.graph);
        if (ret < 0) fail("Failed to create fps filter", ret);

        ret = avfilter_link(flt.buffersrc_ctx, 0, tmix_ctx, 0);
        if (ret < 0) fail("Failed to link src -> tmix", ret);
        ret = avfilter_link(tmix_ctx, 0, fps_ctx, 0);
        if (ret < 0) fail("Failed to link tmix -> fps", ret);
        chain_tail = fps_ctx;
    }

    // ---- Optional scale (up or down) -- uses lanczos for sharp upscaling ----
    if (out_width > 0 || out_height > 0) {
        const AVFilter* scale_filt = avfilter_get_by_name("scale");
        if (!scale_filt) fail("scale filter not available");

        bool is_upscale = false;
        int target_h = out_height > 0 ? out_height : 0;
        int target_w = out_width  > 0 ? out_width  : 0;
        if ((target_h > 0 && target_h > in.dec_ctx->height) ||
            (target_w > 0 && target_w > in.dec_ctx->width))
            is_upscale = true;

        // lanczos for upscale (sharper), bicubic for downscale (softer)
        const char* sws_flags = is_upscale ? "lanczos" : "bicubic";
        if (g_log_fn) {
            char msg[128];
            std::snprintf(msg, sizeof(msg),
                          "[blend] Resolution %s: %dx%d -> %s%d  (flags=%s)",
                          is_upscale ? "upscale" : "downscale",
                          in.dec_ctx->width, in.dec_ctx->height,
                          out_height > 0 ? "h=" : "w=",
                          out_height > 0 ? out_height : out_width,
                          sws_flags);
            g_log_fn(msg, g_log_userdata);
        }

        AVFilterContext* scale_ctx = nullptr;
        char scale_args[128];
        int w = out_width  > 0 ? out_width  : -2;
        int h = out_height > 0 ? out_height : -2;
        std::snprintf(scale_args, sizeof(scale_args),
                      "w=%d:h=%d:flags=%s", w, h, sws_flags);
        ret = avfilter_graph_create_filter(&scale_ctx, scale_filt, "scale",
                                           scale_args, nullptr, flt.graph);
        if (ret < 0) fail("Failed to create scale filter", ret);
        ret = avfilter_link(chain_tail, 0, scale_ctx, 0);
        if (ret < 0) fail("Failed to link -> scale", ret);
        chain_tail = scale_ctx;
    }

    // ---- Final chain: ... -> format -> buffersink ----
    ret = avfilter_link(chain_tail, 0, format_ctx, 0);
    if (ret < 0) fail("Failed to link -> format", ret);
    ret = avfilter_link(format_ctx, 0, flt.buffersink_ctx, 0);
    if (ret < 0) fail("Failed to link format -> sink", ret);

    ret = avfilter_graph_config(flt.graph, nullptr);
    if (ret < 0) fail("Failed to configure filter graph", ret);
}

// ---- open output ----
static void open_output(const std::string& output_path, const InputContext& in,
                        OutputContext& out, int target_fps, const char* encoder,
                        int out_width, int out_height, const BlendVideoSettings* video_settings,
                        const char* audio_mode) {
    int ret = avformat_alloc_output_context2(&out.fmt_ctx, nullptr, nullptr, output_path.c_str());
    if (ret < 0 || !out.fmt_ctx) fail("Failed to allocate output context", ret);

    const AVCodec* enc = select_encoder(encoder);
    if (!enc) fail("H.264 encoder (libx264 / h264_nvenc) not found");

    out.stream = avformat_new_stream(out.fmt_ctx, enc);
    if (!out.stream) fail("Failed to create output stream");

    out.enc_ctx = avcodec_alloc_context3(enc);
    if (!out.enc_ctx) fail("Failed to allocate encoder context");

    int enc_w = in.dec_ctx->width, enc_h = in.dec_ctx->height;
    if (out_width > 0 || out_height > 0) {
        if (out_width > 0 && out_height > 0) {
            enc_w = out_width; enc_h = out_height;
        } else if (out_width > 0) {
            enc_w = out_width;
            enc_h = (in.dec_ctx->height * out_width) / in.dec_ctx->width;
            if (enc_h % 2) enc_h++;
        } else {
            enc_h = out_height;
            enc_w = (in.dec_ctx->width * out_height) / in.dec_ctx->height;
            if (enc_w % 2) enc_w++;
        }
    }
    out.enc_ctx->width = enc_w;
    out.enc_ctx->height = enc_h;
    out.enc_ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    out.enc_ctx->time_base = AVRational{1, target_fps};
    out.stream->time_base = out.enc_ctx->time_base;

    BlendVideoSettings defaults = {};
    if (!video_settings) video_settings = &defaults;

    // Detect actual encoder for encoder-specific quality settings
    std::string enc_name = enc->name ? enc->name : "";
    bool is_x264  = (enc_name == "libx264");
    bool is_nvenc = (enc_name.find("nvenc") != std::string::npos);

    if (g_log_fn) {
        char msg[256];
        std::snprintf(msg, sizeof(msg), "[blend] encoder: %s  (%dx%d @ %dfps)",
                      enc->name, enc_w, enc_h, target_fps);
        g_log_fn(msg, g_log_userdata);
    }

    // Profile (only reliable on libx264)
    if (is_x264 && video_settings->profile && video_settings->profile[0])
        av_opt_set(out.enc_ctx->priv_data, "profile", video_settings->profile, 0);

    // Preset
    if (video_settings->preset && video_settings->preset[0]) {
        // NVENC uses p1-p7; "slow" may not work -- map it
        if (is_nvenc && std::string(video_settings->preset) == "slow")
            av_opt_set(out.enc_ctx->priv_data, "preset", "p7", 0);
        else
            av_opt_set(out.enc_ctx->priv_data, "preset", video_settings->preset, 0);
    } else {
        av_opt_set(out.enc_ctx->priv_data, "preset", is_nvenc ? "p5" : "slow", 0);
    }

    // Determine CRF value
    int crf_val = 14;
    if (video_settings->rc_mode && std::string(video_settings->rc_mode) == "crf"
        && video_settings->crf >= 0)
        crf_val = video_settings->crf;

    // Compute safe fallback bitrate scaled by resolution + fps
    //   ~0.15 bits/pixel/frame ≈ 9.3 Mbps for 1080p30, 18.7 Mbps for 1080p60
    //   Adjust down for higher CRF (every +6 CRF ≈ halves bitrate)
    int64_t safe_br = (int64_t)((double)enc_w * enc_h * target_fps * 0.15);
    {
        double crf_factor = std::pow(0.5, (crf_val - 14.0) / 6.0);
        safe_br = (int64_t)(safe_br * crf_factor);
    }
    if (safe_br < 2000000)  safe_br = 2000000;   // 2 Mbps floor
    if (safe_br > 80000000) safe_br = 80000000;   // 80 Mbps cap

    if (video_settings->max_bitrate > 0 || video_settings->avg_bitrate > 0) {
        // Explicit bitrate requested -- honour it for any encoder
        int bitrate = video_settings->avg_bitrate > 0
                          ? video_settings->avg_bitrate
                          : video_settings->max_bitrate;
        out.enc_ctx->bit_rate       = bitrate;
        out.enc_ctx->rc_max_rate    = bitrate * 2;
        out.enc_ctx->rc_buffer_size = bitrate * 2;
    } else if (is_x264) {
        // libx264: pure CRF mode (bit_rate intentionally left 0)
        char s[16]; std::snprintf(s, sizeof(s), "%d", crf_val);
        av_opt_set(out.enc_ctx->priv_data, "crf", s, 0);
    } else if (is_nvenc) {
        // NVENC: constant-QP mode (closest equivalent to CRF)
        char s[16]; std::snprintf(s, sizeof(s), "%d", crf_val);
        av_opt_set(out.enc_ctx->priv_data, "rc",  "constqp", 0);
        av_opt_set(out.enc_ctx->priv_data, "qp",  s, 0);
        // Also set nominal bitrate so muxer writes correct metadata
        out.enc_ctx->bit_rate       = safe_br;
        out.enc_ctx->rc_max_rate    = safe_br * 2;
        out.enc_ctx->rc_buffer_size = (int)(safe_br * 2);
    } else {
        // Generic encoder (h264_mf, h264_amf, h264_qsv, ...):
        // CRF may not be supported -- always set bitrate as safety net
        char s[16]; std::snprintf(s, sizeof(s), "%d", crf_val);
        av_opt_set(out.enc_ctx->priv_data, "crf", s, 0);   // best-effort
        out.enc_ctx->bit_rate       = safe_br;
        out.enc_ctx->rc_max_rate    = safe_br * 2;
        out.enc_ctx->rc_buffer_size = (int)(safe_br * 2);
    }

    if (out.fmt_ctx->oformat->flags & AVFMT_GLOBALHEADER)
        out.enc_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    ret = avcodec_open2(out.enc_ctx, enc, nullptr);
    if (ret < 0) fail("Failed to open encoder", ret);

    ret = avcodec_parameters_from_context(out.stream->codecpar, out.enc_ctx);
    if (ret < 0) fail("Failed to copy encoder parameters to stream", ret);

    // Audio stream (copy mode)
    std::string amode = audio_mode ? audio_mode : "copy";
    if (amode == "copy" && in.audio_stream_index >= 0) {
        AVStream* in_audio = in.fmt_ctx->streams[in.audio_stream_index];
        out.audio_stream = avformat_new_stream(out.fmt_ctx, nullptr);
        if (!out.audio_stream) fail("Failed to create audio output stream");
        ret = avcodec_parameters_copy(out.audio_stream->codecpar, in_audio->codecpar);
        if (ret < 0) fail("Failed to copy audio codec parameters", ret);
        out.audio_stream->codecpar->codec_tag = 0;
        out.audio_stream->time_base = in_audio->time_base;
    }

    if (!(out.fmt_ctx->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&out.fmt_ctx->pb, output_path.c_str(), AVIO_FLAG_WRITE);
        if (ret < 0) fail("Could not open output file: " + output_path, ret);
    }

    ret = avformat_write_header(out.fmt_ctx, nullptr);
    if (ret < 0) fail("Failed to write header", ret);
}

// ---- encode + write ----
static int encode_and_write_frame(OutputContext& out, AVFrame* frame) {
    int ret = avcodec_send_frame(out.enc_ctx, frame);
    if (ret < 0) fail("Failed to send frame to encoder", ret);

    AVPacket pkt;
    av_init_packet(&pkt);
    pkt.data = nullptr;
    pkt.size = 0;
    int frames_written = 0;

    while (true) {
        ret = avcodec_receive_packet(out.enc_ctx, &pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
        if (ret < 0) fail("Failed to receive encoded packet", ret);

        av_packet_rescale_ts(&pkt, out.enc_ctx->time_base, out.stream->time_base);
        pkt.stream_index = out.stream->index;
        ret = av_interleaved_write_frame(out.fmt_ctx, &pkt);
        av_packet_unref(&pkt);
        if (ret < 0) fail("Failed to write packet", ret);
        frames_written++;
    }
    return frames_written;
}

// ---- main processing loop ----
static void process(InputContext& in, FilterContext& flt, OutputContext& out,
                    int total_output_frames, int max_output_frames,
                    BlendProgressFn progress_fn, void* progress_userdata) {
    int ret;
    AVPacket pkt;
    AVFrame* frame = av_frame_alloc();
    AVFrame* filt_frame = av_frame_alloc();
    if (!frame || !filt_frame) fail("Failed to allocate frames");

    int output_frame_count = 0;
    bool limit_reached = false;

    auto report = [&]() {
        if (progress_fn && total_output_frames > 0) {
            int pct = (int)(100ULL * output_frame_count / total_output_frames);
            if (pct > 100) pct = 100;
            progress_fn(pct, progress_userdata);
        }
    };

    while (!limit_reached) {
        ret = av_read_frame(in.fmt_ctx, &pkt);
        if (ret < 0) break;

        // Audio passthrough
        if (pkt.stream_index == in.audio_stream_index && out.audio_stream) {
            AVStream* in_st = in.fmt_ctx->streams[in.audio_stream_index];
            av_packet_rescale_ts(&pkt, in_st->time_base, out.audio_stream->time_base);
            pkt.stream_index = out.audio_stream->index;
            av_interleaved_write_frame(out.fmt_ctx, &pkt);
            av_packet_unref(&pkt);
            continue;
        }

        if (pkt.stream_index != in.video_stream_index) {
            av_packet_unref(&pkt);
            continue;
        }

        ret = avcodec_send_packet(in.dec_ctx, &pkt);
        av_packet_unref(&pkt);
        if (ret < 0) fail("Failed to send packet to decoder", ret);

        while (!limit_reached) {
            ret = avcodec_receive_frame(in.dec_ctx, frame);
            if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
            if (ret < 0) fail("Failed to receive decoded frame", ret);

            ret = av_buffersrc_add_frame(flt.buffersrc_ctx, frame);
            av_frame_unref(frame);
            if (ret < 0) fail("Failed to push frame to filter graph", ret);

            while (!limit_reached) {
                ret = av_buffersink_get_frame(flt.buffersink_ctx, filt_frame);
                if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                if (ret < 0) fail("Failed to get frame from filter graph", ret);

                output_frame_count += encode_and_write_frame(out, filt_frame);
                report();
                av_frame_unref(filt_frame);

                if (max_output_frames > 0 && output_frame_count >= max_output_frames)
                    limit_reached = true;
            }
        }
    }

    if (!limit_reached) {
        ret = avcodec_send_packet(in.dec_ctx, nullptr);
        if (ret >= 0) {
            while (true) {
                ret = avcodec_receive_frame(in.dec_ctx, frame);
                if (ret == AVERROR_EOF || ret == AVERROR(EAGAIN)) break;
                if (ret < 0) fail("Failed to receive frame during decoder flush", ret);
                ret = av_buffersrc_add_frame(flt.buffersrc_ctx, frame);
                av_frame_unref(frame);
                if (ret < 0) break;
                while (true) {
                    ret = av_buffersink_get_frame(flt.buffersink_ctx, filt_frame);
                    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) break;
                    if (ret < 0) break;
                    output_frame_count += encode_and_write_frame(out, filt_frame);
                    report();
                    av_frame_unref(filt_frame);
                }
            }
        }
    }

    encode_and_write_frame(out, nullptr);
    if (progress_fn) progress_fn(100, progress_userdata);

    av_frame_free(&frame);
    av_frame_free(&filt_frame);
}

// ---- main entry ----
int blend_run(const char* input_path, const char* output_path, int target_fps,
              const char* encoder, int out_width, int out_height,
              const BlendVideoSettings* video_settings,
              BlendProgressFn progress_fn, void* progress_userdata,
              BlendLogFn log_fn, void* log_userdata,
              int max_seconds, const char* audio_mode) {
    g_log_fn = log_fn;
    g_log_userdata = log_userdata;

    if (log_fn) {
        av_log_set_level(AV_LOG_INFO);
        av_log_set_callback(ffmpeg_log_callback);
    } else {
        av_log_set_level(AV_LOG_ERROR);
        av_log_set_callback(av_log_default_callback);
    }

    InputContext in;
    FilterContext flt;
    OutputContext out;

    try {
        open_input(input_path, in);

        double input_fps = get_input_fps(in.video_stream);
        if (input_fps <= 0.0) input_fps = static_cast<double>(target_fps);

        int blend_frames = static_cast<int>(std::round(input_fps / target_fps));
        if (blend_frames < 1) blend_frames = 1;

        int64_t duration = in.fmt_ctx->duration;
        int total_output_frames = 0;
        if (duration != AV_NOPTS_VALUE && duration > 0)
            total_output_frames = static_cast<int>((duration * target_fps) / AV_TIME_BASE);

        int max_output_frames = 0;
        if (max_seconds > 0) {
            max_output_frames = max_seconds * target_fps;
            if (total_output_frames > max_output_frames)
                total_output_frames = max_output_frames;
        }

        init_filters(in, flt, blend_frames, input_fps, target_fps, out_width, out_height);
        open_output(output_path, in, out, target_fps, encoder ? encoder : "auto",
                    out_width, out_height, video_settings, audio_mode);

        process(in, flt, out, total_output_frames, max_output_frames, progress_fn, progress_userdata);

        av_write_trailer(out.fmt_ctx);
    } catch (const std::exception& e) {
        g_last_error = e.what();
        if (out.fmt_ctx && !(out.fmt_ctx->oformat->flags & AVFMT_NOFILE) && out.fmt_ctx->pb)
            avio_closep(&out.fmt_ctx->pb);
        if (out.enc_ctx) avcodec_free_context(&out.enc_ctx);
        if (out.fmt_ctx) avformat_free_context(out.fmt_ctx);
        if (flt.graph) avfilter_graph_free(&flt.graph);
        if (in.dec_ctx) avcodec_free_context(&in.dec_ctx);
        if (in.fmt_ctx) avformat_close_input(&in.fmt_ctx);
        return -1;
    }

    if (out.fmt_ctx && !(out.fmt_ctx->oformat->flags & AVFMT_NOFILE) && out.fmt_ctx->pb)
        avio_closep(&out.fmt_ctx->pb);
    if (out.enc_ctx) avcodec_free_context(&out.enc_ctx);
    if (out.fmt_ctx) avformat_free_context(out.fmt_ctx);
    if (flt.graph) avfilter_graph_free(&flt.graph);
    if (in.dec_ctx) avcodec_free_context(&in.dec_ctx);
    if (in.fmt_ctx) avformat_close_input(&in.fmt_ctx);
    return 0;
}

const char* blend_get_last_error(void) {
    return g_last_error.empty() ? "Unknown error" : g_last_error.c_str();
}
