/*
 * cl_backdrop.c - the menu's background video (docs/gameplay-and-sound-options.md#the-menus-look).
 *
 * cl_movie.c's cinematics own the screen and the sound; this one plays under the menu, so it has its own decoder: one
 * video stream, no queue, a frame decoded when its time comes and the file started over at its end.
 */
#include <SDL2/SDL.h>
#include "cl_backdrop.h"
#include "tr_public.h"

#ifdef BZ_FFMPEG
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>

#define CL_BACKDROP_STEPS 4 // frames decoded in one of ours at most; further behind, the clock waits for the video

static struct {
    PATHSTR path, disk, failed;
    AVFormatContext *format;
    AVCodecContext *codec;
    AVPacket *packet;
    AVFrame *frame;
    struct SwsContext *sws;
    uint8_t *rgba;
    int stream, width, height;
    int64_t origin, pts_ms; /* the first frame's time stamp; the shown frame's time since it */
    uint32_t start;         /* ticks at which the loop began */
    bool extracted;
} cl_backdrop;

void CL_BackdropClose(void) {
    PATHSTR failed;
    sws_freeContext(cl_backdrop.sws);
    av_free(cl_backdrop.rgba);
    av_frame_free(&cl_backdrop.frame);
    av_packet_free(&cl_backdrop.packet);
    avcodec_free_context(&cl_backdrop.codec);
    avformat_close_input(&cl_backdrop.format);
    if (cl_backdrop.extracted) remove(cl_backdrop.disk);
    snprintf(failed, sizeof(failed), "%s", cl_backdrop.failed);
    memset(&cl_backdrop, 0, sizeof(cl_backdrop));
    snprintf(cl_backdrop.failed, sizeof(cl_backdrop.failed), "%s", failed);
}

/* The next picture into rgba, going round at the file's end; false when the file cannot be decoded. */
static bool CL_BackdropDecode(void) {
    for (int rounds = 0; rounds < 2;) {
        int result = avcodec_receive_frame(cl_backdrop.codec, cl_backdrop.frame);
        if (!result) {
            AVFrame const *f = cl_backdrop.frame;
            uint8_t *out[4] = { cl_backdrop.rgba };
            int const stride[4] = { cl_backdrop.width * 4 };
            int64_t const pts = f->best_effort_timestamp;
            if (f->width != cl_backdrop.width || f->height != cl_backdrop.height) return false;
            cl_backdrop.sws = sws_getCachedContext(cl_backdrop.sws, f->width, f->height, f->format, f->width,
                                                   f->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
            if (!cl_backdrop.sws) return false;
            sws_scale(cl_backdrop.sws, (uint8_t const *const *)f->data, f->linesize, 0, f->height, out, stride);
            if (pts != AV_NOPTS_VALUE) {
                if (cl_backdrop.origin == AV_NOPTS_VALUE) cl_backdrop.origin = pts;
                cl_backdrop.pts_ms = av_rescale_q(pts - cl_backdrop.origin,
                    cl_backdrop.format->streams[cl_backdrop.stream]->time_base, (AVRational){ 1, 1000 });
            }
            av_frame_unref(cl_backdrop.frame);
            return true;
        }
        if (result == AVERROR_EOF) { /* drained: from the start again */
            rounds++;
            if (av_seek_frame(cl_backdrop.format, cl_backdrop.stream, 0, AVSEEK_FLAG_BACKWARD) < 0) return false;
            avcodec_flush_buffers(cl_backdrop.codec);
            cl_backdrop.start = SDL_GetTicks();
            continue;
        }
        if (result != AVERROR(EAGAIN)) return false;
        if (av_read_frame(cl_backdrop.format, cl_backdrop.packet) < 0) {
            avcodec_send_packet(cl_backdrop.codec, NULL);
            continue;
        }
        result = cl_backdrop.packet->stream_index == cl_backdrop.stream
            ? avcodec_send_packet(cl_backdrop.codec, cl_backdrop.packet) : 0;
        av_packet_unref(cl_backdrop.packet);
        if (result < 0) return false;
    }
    return false;
}

static bool CL_BackdropOpen(cstring_t path) {
    AVCodecParameters const *par;
    AVCodec const *codec;

    CL_BackdropClose();
    snprintf(cl_backdrop.path, sizeof(cl_backdrop.path), "%s", path);
    if (!FS_ResolveLoosePath(path, cl_backdrop.disk, sizeof(cl_backdrop.disk))) {
        FS_UserPath("oww-backdrop.tmp", cl_backdrop.disk, sizeof(cl_backdrop.disk));
        remove(cl_backdrop.disk);
        if (!FS_ExtractFile(path, cl_backdrop.disk)) return false;
        cl_backdrop.extracted = true;
    }
    av_log_set_level(AV_LOG_ERROR);
    if (avformat_open_input(&cl_backdrop.format, cl_backdrop.disk, NULL, NULL) < 0 ||
        avformat_find_stream_info(cl_backdrop.format, NULL) < 0) return false;
    cl_backdrop.stream = av_find_best_stream(cl_backdrop.format, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (cl_backdrop.stream < 0) return false;
    par = cl_backdrop.format->streams[cl_backdrop.stream]->codecpar;
    if (!(codec = avcodec_find_decoder(par->codec_id)) || !(cl_backdrop.codec = avcodec_alloc_context3(codec)) ||
        avcodec_parameters_to_context(cl_backdrop.codec, par) < 0) return false;
    cl_backdrop.codec->thread_count = 0; /* as many as the decoder likes: the menu has nothing else to do */
    if (avcodec_open2(cl_backdrop.codec, codec, NULL) < 0) return false;
    cl_backdrop.width = par->width;
    cl_backdrop.height = par->height;
    cl_backdrop.origin = AV_NOPTS_VALUE;
    cl_backdrop.packet = av_packet_alloc();
    cl_backdrop.frame = av_frame_alloc();
    cl_backdrop.rgba = par->width > 0 && par->height > 0 ? av_malloc((size_t)par->width * par->height * 4) : NULL;
    if (!cl_backdrop.packet || !cl_backdrop.frame || !cl_backdrop.rgba || !CL_BackdropDecode()) return false;
    cl_backdrop.start = SDL_GetTicks();
    return true;
}

bool CL_DrawBackdrop(cstring_t path, rect_t const *screen) {
    size2_t const window = re.GetWindowSize();
    rect_t out = *screen;

    if (!path || !strcmp(path, cl_backdrop.failed) || !window.width || !window.height) return false;
    if (strcmp(path, cl_backdrop.path) && !CL_BackdropOpen(path)) {
        CL_BackdropClose();
        snprintf(cl_backdrop.failed, sizeof(cl_backdrop.failed), "%s", path);
        fprintf(stderr, "Menu video %s cannot be played; the menu's own scene is shown\n", path);
        return false;
    }
    for (int i = 0; i < CL_BACKDROP_STEPS && SDL_GetTicks() - cl_backdrop.start >= (uint32_t)cl_backdrop.pts_ms; i++) {
        if (CL_BackdropDecode()) continue;
        snprintf(cl_backdrop.failed, sizeof(cl_backdrop.failed), "%s", path);
        fprintf(stderr, "Menu video %s stopped decoding; the menu's own scene is shown\n", path);
        CL_BackdropClose();
        return false;
    }
    if (SDL_GetTicks() - cl_backdrop.start > (uint32_t)cl_backdrop.pts_ms + 250)
        cl_backdrop.start = SDL_GetTicks() - (uint32_t)cl_backdrop.pts_ms;
    /* Cover the window: the longer side runs off it. */
    float const have = (float)cl_backdrop.width / cl_backdrop.height, want = (float)window.width / window.height;
    if (have > want) out.w *= have / want, out.x -= (out.w - screen->w) * 0.5f;
    else out.h *= want / have, out.y -= (out.h - screen->h) * 0.5f;
    re.DrawCinematicFrame(&MAKE(drawCinematicFrame_t, .width = cl_backdrop.width, .height = cl_backdrop.height,
                                .pixels = cl_backdrop.rgba, .screen = out));
    return true;
}
#else
bool CL_DrawBackdrop(cstring_t path, rect_t const *screen) { (void)path; (void)screen; return false; }
void CL_BackdropClose(void) {}
#endif
