/*
 * cl_movie.c — optional full-screen pre-rendered movie playback.
 *
 * The client owns decoding/presentation. Game modules only queue an asset path
 * at a deferred session boundary, matching the Quake cinematic separation:
 * simulation chooses what should play; the client owns media I/O, A/V timing,
 * rendering, and skip input.
 */
#include "client.h"
#include "cl_movie_files.h"
#include "tr_public.h"
#include "sound/s_local.h"

#ifdef BZ_FFMPEG
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <errno.h>
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#endif

#define CL_MOVIE_VIDEO_QUEUE 3
#define CL_MOVIE_AUDIO_TARGET_FRAMES 44100
#define CL_MOVIE_READ_BYTES 65536 // one read of a movie by libavformat
#define CL_CAPTION_SIZE 0.02f     // UI\FrameDef\Glue\MovieScreen.fdf: MasterFont 0.02, its bottom 0.1 above the screen's
#define CL_CAPTION_ABOVE 0.1f
#define CL_MOVIE_PAUSE_MS 1000    // a longer gap between two updates: the console slept or showed its own menu

typedef struct {
    uint8_t *rgba;
    int64_t pts_ms;
} clMovieVideoFrame_t;

typedef struct {
    bool active;
    bool music_suspended;
    PATHSTR source_path;
    uint32_t width;
    uint32_t height;
    uint32_t start_ticks, update_ticks;
    uint8_t *current_rgba;
    bool current_valid;
    clCaption_t *captions;
    uint32_t caption_count;
    font_t *caption_font;
    uint32_t frames_shown, frames_late, worst_ms; /* said in the log when it ends */
#ifdef BZ_FFMPEG
    fsStream_t video_file, audio_file;
    AVFormatContext *format;
    AVFormatContext *audio_format; /* 3.0.1 keeps a movie's sound in a file of its own; else the same as format */
    AVCodecContext *video_codec;
    AVCodecContext *audio_codec;
    AVPacket *packet;
    AVFrame *video_frame;
    AVFrame *audio_frame;
    struct SwsContext *sws;
    SwrContext *swr;
    int video_stream;
    int audio_stream;
    bool demux_eof;
    bool audio_eof;
    bool video_flushed;
    bool audio_flushed;
    int64_t video_pts_origin;
    int64_t synthetic_video_pts;
    int64_t frame_duration_ms;
    uint8_t *audio_buffer;
    unsigned int audio_buffer_size;
    clMovieVideoFrame_t frames[CL_MOVIE_VIDEO_QUEUE];
    uint32_t frame_head;
    uint32_t frame_count;
    uint32_t packets; /* of the picture, read so far */
#endif
} clMovieState_t;

static clMovieState_t cl_movie;
static char cl_movie_list[MAX_PATHLEN]; /* the movies still to play after this one, separated by ';' */

/* MDX cinematics render in an isolated scene, independently of FFmpeg. */
typedef struct {
    model_t *model;
    uint32_t sequence, count, camera_count, duration;
    uint32_t sequence_started, previous_ticks, generation;
    bool active;
    bool music_suspended;
} clModelCinematic_t;

static clModelCinematic_t cl_model_cinematic;
static uint32_t cl_model_cinematic_generation;

static bool CL_ModelCinematicSequence(uint32_t sequence) {
    char name[24];
    uint32_t duration;
    snprintf(name, sizeof(name), "#%u", sequence);
    if (!re.GetModelAnimationDuration(cl_model_cinematic.model, name, &duration)) return false;
    cl_model_cinematic.sequence = sequence;
    cl_model_cinematic.duration = MAX(1u, duration);
    cl_model_cinematic.sequence_started = SDL_GetTicks();
    cl_model_cinematic.previous_ticks = cl_model_cinematic.sequence_started;
    return true;
}

static void CL_ModelCinematicClose(void) {
    if (!cl_model_cinematic.active) return;
    re.ReleaseEntityCameraEvents((uintptr_t)&cl_model_cinematic);
    re.ReleaseModel(cl_model_cinematic.model);
    if (cl_model_cinematic.music_suspended) CL_MusicResumeFromSuspend();
    memset(&cl_model_cinematic, 0, sizeof(cl_model_cinematic));
}

bool CL_PlayModelCinematic(cstring_t path) {
    modelInfo_t info;
    model_t *model;
    if (!path || !*path || cl_movie.active) return false;
    if (cl_model_cinematic.active) CL_ModelCinematicClose();
    model = re.LoadModel(path);
    if (!model || !re.GetModelInfo(model, &info) || !info.sequenceCount || !info.cameraCount) {
        if (model) re.ReleaseModel(model);
        fprintf(stderr, "WC3 model cinematic: unable to load %s or find sequences/cameras\n", path);
        CON_printf("Unable to play model cinematic: %s", path);
        return false;
    }
    cl_model_cinematic.model = model;
    cl_model_cinematic.count = info.sequenceCount;
    cl_model_cinematic.camera_count = info.cameraCount;
    cl_model_cinematic.generation = ++cl_model_cinematic_generation;
    cl_model_cinematic.active = true;
    /* BZ_COMPAT_GUESS: the Warsmash Arthas/Illidan viewer begins with sequence
     * 1, but the original engine's generic start rule is undocumented. Start
     * at 0 for non-specialised assets, and don't loop once the last ends. */
    if (!CL_ModelCinematicSequence(0)) { CL_ModelCinematicClose(); return false; }
    /* BZ_COMPAT_GUESS: isolate background gameplay music as for video movies;
     * model event sounds are still emitted through the normal MDX renderer.
     * Do not force an unverified Arthas/Illidan soundtrack here. */
    if (!CL_MusicIsSuspended()) {
        CL_MusicSuspend();
        cl_model_cinematic.music_suspended = true;
    }
    S_StopAllSounds();
    return true;
}

static void CL_ModelCinematicUpdateAt(uint32_t now) {
    if (!cl_model_cinematic.active) return;
    /* Use the SDL presentation clock while the server simulation is paused. */
    while (cl_model_cinematic.active &&
           now - cl_model_cinematic.sequence_started >= cl_model_cinematic.duration) {
        uint32_t next_started = cl_model_cinematic.sequence_started + cl_model_cinematic.duration;
        if (cl_model_cinematic.sequence + 1 >= cl_model_cinematic.count ||
            !CL_ModelCinematicSequence(cl_model_cinematic.sequence + 1)) {
            CL_ModelCinematicClose();
            break;
        }
        /* Preserve overshoot when presentation frames are delayed. Resetting
         * to 'now' would stretch every animation at a low frame rate. */
        cl_model_cinematic.sequence_started = next_started;
    }
}

static void CL_ModelCinematicUpdate(void) {
    CL_ModelCinematicUpdateAt(SDL_GetTicks());
}

/* BZ_COMPAT_GUESS: sequence-to-camera correspondence matches the Warsmash
 * Arthas/Illidan viewer. Clamp the camera for a model with fewer cameras. */
static uint32_t CL_ModelCinematicCameraIndex(clModelCinematic_t const *cine) {
    return cine->camera_count ? MIN(cine->sequence, cine->camera_count - 1) : 0;
}

static void CL_ModelCinematicDraw(void) {
    clModelCinematic_t *cine = &cl_model_cinematic;
    rect_t scene = re.GetUISceneRect();
    renderEntity_t entity = {0};
    viewDef_t view = {0};
    char anim[64];
    uint32_t elapsed;
    if (!cine->active) return;
    re.DrawFill(&scene, COLOR32_BLACK);
    elapsed = MIN(cine->duration, SDL_GetTicks() - cine->sequence_started);
    snprintf(anim, sizeof(anim), "#%u@%.8f", cine->sequence,
             (float)elapsed / (float)cine->duration);
    entity.model = cine->model;
    entity.scale = 1.0f;
    entity.instance_id = (uintptr_t)cine;
    entity.generation = cine->generation;
    entity.flags = RF_NO_SHADOW | RF_NO_FOGOFWAR;
    /* BZ_COMPAT_GUESS: the fight model pairs animation and camera indices. */
    entity.camera_index = CL_ModelCinematicCameraIndex(cine);
    if (!re.SetEntityAnimFrame(entity.model, anim, &entity)) return;
    view.viewport = MAKE(rect_t, 0, 0, 1, 1);
    view.scissor = view.viewport;
    view.rdflags = RDF_NOWORLDMODEL | RDF_NOFRUSTUMCULL | RDF_NOFOG |
                   RDF_USE_ENTITY_CAMERA | RDF_ISOLATED_PARTICLES;
    view.num_entities = 1;
    view.entities = &entity;
    view.time = SDL_GetTicks();
    view.deltaTime = view.time - cine->previous_ticks;
    cine->previous_ticks = view.time;
    re.RenderFrame(&view);
}


#ifdef BZ_FFMPEG
static void CL_MovieReleaseFrames(void) {
    FOR_LOOP(i, CL_MOVIE_VIDEO_QUEUE) {
        av_freep(&cl_movie.frames[i].rgba);
    }
    cl_movie.frame_head = 0;
    cl_movie.frame_count = 0;
}

/* What went wrong first, for the log: the step, and libav's number for it (0 when it gave none). */
static struct { cstring_t step; int error; } cl_movie_fault;
static char cl_movie_libav[256]; /* libav's own last complaint; its worker threads complain too */
static SDL_SpinLock cl_movie_libav_lock;

static bool CL_MovieFault(cstring_t step, int error) {
    if (!cl_movie_fault.step) cl_movie_fault.step = step, cl_movie_fault.error = error;
    return false;
}

static void CL_MovieLibavSays(void *from, int level, char const *format, va_list args) {
    int prefix = 0;
    if (level > AV_LOG_ERROR) return;
    SDL_AtomicLock(&cl_movie_libav_lock);
    av_log_format_line(from, level, format, args, cl_movie_libav, sizeof(cl_movie_libav), &prefix);
    cl_movie_libav[strcspn(cl_movie_libav, "\n")] = '\0';
    SDL_AtomicUnlock(&cl_movie_libav_lock);
}

static void CL_MovieLogFault(cstring_t path, cstring_t way) {
    char text[AV_ERROR_MAX_STRING_SIZE] = "no error number";
    if (cl_movie_fault.error) av_strerror(cl_movie_fault.error, text, sizeof(text));
    fprintf(stderr, "Movie %s, %s: %s failed: %s (%d); %u packets read, %u pictures waiting, %d threads, format %d; libav says: %s\n", path, way,
            cl_movie_fault.step ? cl_movie_fault.step : "nothing", text, cl_movie_fault.error, cl_movie.packets,
            cl_movie.frame_count, cl_movie.video_codec ? cl_movie.video_codec->thread_count : 0,
            cl_movie.video_codec ? (int)cl_movie.video_codec->pix_fmt : -1, cl_movie_libav[0] ? cl_movie_libav : "nothing");
    cl_movie_fault.step = NULL, cl_movie_fault.error = 0, cl_movie_libav[0] = '\0';
}

/* libavformat reads a movie where it lies, loose or in an archive: some have 100 MB, too much to copy first. */
typedef struct {
    fsStream_t *file;
    int64_t at;
} clMovieInput_t;

static int CL_MovieRead(void *opaque, uint8_t *buf, int size) {
    clMovieInput_t *in = opaque;
    int const part = (int)MIN((int64_t)size, (int64_t)in->file->size - in->at);
    if (part <= 0) return AVERROR_EOF;
    if (!FS_ReadStream(in->file, (uint32_t)in->at, buf, (uint32_t)part)) return CL_MovieFault("reading the file", AVERROR(EIO)), AVERROR(EIO);
    in->at += part;
    return part;
}

static int64_t CL_MovieSeek(void *opaque, int64_t offset, int whence) {
    clMovieInput_t *in = opaque;
    whence &= ~AVSEEK_FORCE;
    if (whence == AVSEEK_SIZE) return in->file->size;
    if (whence == SEEK_CUR) offset += in->at;
    else if (whence == SEEK_END) offset += in->file->size;
    else if (whence != SEEK_SET) return AVERROR(EINVAL);
    if (offset < 0 || offset > in->file->size) return AVERROR(EINVAL);
    return in->at = offset;
}

static void CL_MovieFreeIO(AVIOContext *io) {
    if (!io) return;
    av_free(io->opaque);
    av_freep(&io->buffer);
    avio_context_free(&io);
}

/* Leaves *format NULL and `file` closed when `path` is no media file. */
static bool CL_MovieOpenInput(cstring_t path, AVFormatContext **format, fsStream_t *file) {
    PATHSTR disk;
    AVIOContext *io = NULL;
    clMovieInput_t *in;
    uint8_t *buffer;

    *format = NULL;
    if (FS_ResolveLoosePath(path, disk, sizeof(disk))) {
        if (avformat_open_input(format, disk, NULL, NULL) < 0) return false;
    } else {
        if (!FS_OpenStream(path, file)) return false;
        in = av_mallocz(sizeof(*in));
        buffer = av_malloc(CL_MOVIE_READ_BYTES);
        if (in) in->file = file;
        if (in && buffer) io = avio_alloc_context(buffer, CL_MOVIE_READ_BYTES, 0, in, CL_MovieRead, NULL, CL_MovieSeek);
        if (!io) av_free(in), av_free(buffer);
        if (io && (*format = avformat_alloc_context())) (*format)->pb = io;
        /* A failed open frees the context, never the caller's pb. */
        if (!*format || avformat_open_input(format, path, NULL, NULL) < 0) {
            CL_MovieFreeIO(io);
            FS_CloseStream(file);
            return false;
        }
    }
    return true;
}

static void CL_MovieCloseInput(AVFormatContext **format, fsStream_t *file) {
    AVIOContext *own = *format && (file->member || file->disk) ? (*format)->pb : NULL;
    avformat_close_input(format);
    CL_MovieFreeIO(own);
    FS_CloseStream(file);
}

static void CL_MovieClose(void) {
    S_StreamStop(S_STREAM_MOVIE);
    if (cl_movie.music_suspended) CL_MusicResumeFromSuspend();
    re.DrawCinematicFrame(NULL);
    CL_MovieReleaseFrames();
    av_freep(&cl_movie.current_rgba);
    sws_freeContext(cl_movie.sws);
    cl_movie.sws = NULL;
    swr_free(&cl_movie.swr);
    av_freep(&cl_movie.audio_buffer);
    cl_movie.audio_buffer_size = 0;
    av_frame_free(&cl_movie.video_frame);
    av_frame_free(&cl_movie.audio_frame);
    av_packet_free(&cl_movie.packet);
    avcodec_free_context(&cl_movie.video_codec);
    avcodec_free_context(&cl_movie.audio_codec);
    if (cl_movie.audio_format != cl_movie.format) CL_MovieCloseInput(&cl_movie.audio_format, &cl_movie.audio_file);
    CL_MovieCloseInput(&cl_movie.format, &cl_movie.video_file);
    free(cl_movie.captions);
    if (cl_movie.frames_shown)
        fprintf(stderr, "Movie %s ended: %u pictures shown, %u left out, at most %u ms for one frame of the program\n",
                cl_movie.source_path, cl_movie.frames_shown, cl_movie.frames_late, cl_movie.worst_ms);
    memset(&cl_movie, 0, sizeof(cl_movie));
}

static bool CL_MovieOpenCodec(AVFormatContext *format, int stream_index, int threads, AVCodecContext **out) {
    AVStream *stream;
    AVCodec const *codec;
    AVCodecContext *ctx;
    int result;

    if (stream_index < 0 || !out) return false;
    stream = format->streams[stream_index];
    codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec) return false;
    ctx = avcodec_alloc_context3(codec);
    if (!ctx) return false;
    ctx->thread_count = threads; /* 0 is one per core */
    if ((result = avcodec_parameters_to_context(ctx, stream->codecpar)) < 0 ||
        (result = avcodec_open2(ctx, codec, NULL)) < 0) {
        avcodec_free_context(&ctx);
        return CL_MovieFault("opening the decoder", result);
    }
    *out = ctx;
    return true;
}

static int64_t CL_MovieFrameDuration(void) {
    AVRational rate = cl_movie.format->streams[cl_movie.video_stream]->avg_frame_rate;
    if (rate.num > 0 && rate.den > 0) {
        return MAX(1, av_rescale_q(1, av_inv_q(rate), (AVRational){1, 1000}));
    }
    return 40;
}

static int64_t CL_MovieVideoPtsMs(AVFrame const *frame) {
    int64_t pts;
    AVStream *stream = cl_movie.format->streams[cl_movie.video_stream];

    pts = frame->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) {
        pts = cl_movie.synthetic_video_pts;
        cl_movie.synthetic_video_pts += cl_movie.frame_duration_ms;
        return pts;
    }
    pts = av_rescale_q(pts, stream->time_base, (AVRational){1, 1000});
    if (cl_movie.video_pts_origin == AV_NOPTS_VALUE) {
        cl_movie.video_pts_origin = pts;
    }
    pts = MAX((int64_t)0, pts - cl_movie.video_pts_origin);
    cl_movie.synthetic_video_pts = pts + cl_movie.frame_duration_ms;
    return pts;
}

static bool CL_MovieEnsureVideoConversion(AVFrame const *frame) {
    if (cl_movie.sws) return true;
    cl_movie.width = (uint32_t)frame->width;
    cl_movie.height = (uint32_t)frame->height;
    if (!cl_movie.width || !cl_movie.height) return CL_MovieFault("taking the size", 0);
    cl_movie.sws = sws_getContext(frame->width, frame->height, (enum AVPixelFormat)frame->format,
                                  frame->width, frame->height, AV_PIX_FMT_RGBA,
                                  SWS_BILINEAR, NULL, NULL, NULL);
    if (!cl_movie.sws) return CL_MovieFault("preparing the colours", 0);
    if (frame->colorspace == AVCOL_SPC_BT709)
        sws_setColorspaceDetails(cl_movie.sws, sws_getCoefficients(SWS_CS_ITU709), frame->color_range == AVCOL_RANGE_JPEG,
                                 sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    FOR_LOOP(i, CL_MOVIE_VIDEO_QUEUE) {
        cl_movie.frames[i].rgba = av_malloc((size_t)cl_movie.width * cl_movie.height * 4);
        if (!cl_movie.frames[i].rgba) return CL_MovieFault("memory for pictures", AVERROR(ENOMEM));
    }
    cl_movie.current_rgba = av_malloc((size_t)cl_movie.width * cl_movie.height * 4);
    if (!cl_movie.current_rgba) return CL_MovieFault("memory for pictures", AVERROR(ENOMEM));
    return true;
}

static bool CL_MovieQueueVideoFrame(AVFrame const *frame) {
    uint32_t index;
    uint8_t *dst_data[4] = {0};
    int dst_linesize[4] = {0};

    if (cl_movie.frame_count >= CL_MOVIE_VIDEO_QUEUE) return false;
    if (!CL_MovieEnsureVideoConversion(frame)) return false;
    index = (cl_movie.frame_head + cl_movie.frame_count) % CL_MOVIE_VIDEO_QUEUE;
    dst_data[0] = cl_movie.frames[index].rgba;
    dst_linesize[0] = (int)cl_movie.width * 4;
    sws_scale(cl_movie.sws,
              (uint8_t const *const *)frame->data,
              frame->linesize,
              0,
              frame->height,
              dst_data,
              dst_linesize);
    cl_movie.frames[index].pts_ms = CL_MovieVideoPtsMs(frame);
    cl_movie.frame_count++;
    return true;
}

static bool CL_MovieDrainVideo(void) {
    int result;

    while (cl_movie.frame_count < CL_MOVIE_VIDEO_QUEUE) {
        result = avcodec_receive_frame(cl_movie.video_codec, cl_movie.video_frame);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return true;
        if (result < 0) return CL_MovieFault("decoding a picture", result);
        if (!CL_MovieQueueVideoFrame(cl_movie.video_frame)) return false;
        av_frame_unref(cl_movie.video_frame);
    }
    return true;
}

static bool CL_MovieEnsureAudioConversion(AVFrame const *frame) {
#if LIBAVUTIL_VERSION_MAJOR >= 57
    AVChannelLayout output_layout = AV_CHANNEL_LAYOUT_STEREO;
    int result;
#else
    int64_t input_layout;
#endif

    if (cl_movie.swr) return true;
#if LIBAVUTIL_VERSION_MAJOR >= 57
    if (frame->sample_rate <= 0 || frame->ch_layout.nb_channels <= 0) return false;
    result = swr_alloc_set_opts2(&cl_movie.swr,
                                 &output_layout,
                                 AV_SAMPLE_FMT_S16,
                                 44100,
                                 &frame->ch_layout,
                                 (enum AVSampleFormat)frame->format,
                                 frame->sample_rate,
                                 0,
                                 NULL);
#else
    if (frame->sample_rate <= 0 || frame->channels <= 0) return false;
    input_layout = frame->channel_layout;
    if (!input_layout) input_layout = av_get_default_channel_layout(frame->channels);
    if (!input_layout) return false;
    cl_movie.swr = swr_alloc_set_opts(NULL,
                                      AV_CH_LAYOUT_STEREO,
                                      AV_SAMPLE_FMT_S16,
                                      44100,
                                      input_layout,
                                      (enum AVSampleFormat)frame->format,
                                      frame->sample_rate,
                                      0,
                                      NULL);
#endif
#if LIBAVUTIL_VERSION_MAJOR >= 57
    if (result < 0 || !cl_movie.swr || swr_init(cl_movie.swr) < 0) {
#else
    if (!cl_movie.swr || swr_init(cl_movie.swr) < 0) {
#endif
        swr_free(&cl_movie.swr);
        return false;
    }
    return true;
}

static bool CL_MovieQueueAudioFrame(AVFrame const *frame) {
    int output_frames;
    int required_bytes;
    int converted;
    uint8_t *out;

    if (!CL_MovieEnsureAudioConversion(frame)) return false;
    output_frames = (int)av_rescale_rnd(swr_get_delay(cl_movie.swr, frame->sample_rate) + frame->nb_samples,
                                        44100,
                                        frame->sample_rate,
                                        AV_ROUND_UP);
    required_bytes = av_samples_get_buffer_size(NULL, 2, output_frames, AV_SAMPLE_FMT_S16, 1);
    if (required_bytes <= 0) return false;
    av_fast_malloc(&cl_movie.audio_buffer, &cl_movie.audio_buffer_size, (size_t)required_bytes);
    if (!cl_movie.audio_buffer) return false;
    out = cl_movie.audio_buffer;
    converted = swr_convert(cl_movie.swr,
                            &out,
                            output_frames,
                            (uint8_t const **)frame->extended_data,
                            frame->nb_samples);
    if (converted < 0) return false;
    S_StreamSamples(S_STREAM_MOVIE, (int16_t const *)cl_movie.audio_buffer, (uint32_t)converted);
    return true;
}

static bool CL_MovieDrainAudio(void) {
    int result;

    if (!cl_movie.audio_codec) return true;
    while (true) {
        result = avcodec_receive_frame(cl_movie.audio_codec, cl_movie.audio_frame);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return true;
        if (result < 0) return CL_MovieFault("decoding the sound", result);
        if (!CL_MovieQueueAudioFrame(cl_movie.audio_frame)) return CL_MovieFault("converting the sound", 0);
        av_frame_unref(cl_movie.audio_frame);
        if (S_StreamBufferedFrames(S_STREAM_MOVIE) >= CL_MOVIE_AUDIO_TARGET_FRAMES) return true;
    }
}

static bool CL_MovieFlushVideo(void) {
    if (!cl_movie.video_flushed) {
        int const result = avcodec_send_packet(cl_movie.video_codec, NULL);
        if (result >= 0 || result == AVERROR_EOF) cl_movie.video_flushed = true;
    }
    return CL_MovieDrainVideo();
}

static bool CL_MovieFlushAudio(void) {
    if (!cl_movie.audio_codec) return true;
    if (!cl_movie.audio_flushed) {
        int const result = avcodec_send_packet(cl_movie.audio_codec, NULL);
        if (result >= 0 || result == AVERROR_EOF) cl_movie.audio_flushed = true;
    }
    return CL_MovieDrainAudio();
}

static bool CL_MovieAudioReady(void) {
    return !cl_movie.audio_codec || S_StreamBufferedFrames(S_STREAM_MOVIE) >= CL_MOVIE_AUDIO_TARGET_FRAMES;
}

/* The sound that lies in a file of its own. */
static bool CL_MoviePumpAudio(void) {
    if (!cl_movie.audio_codec) return true;
    if (!CL_MovieDrainAudio()) return false;
    while (!cl_movie.audio_eof && !CL_MovieAudioReady()) {
        if (av_read_frame(cl_movie.audio_format, cl_movie.packet) < 0) {
            cl_movie.audio_eof = true;
            break;
        }
        int const result = cl_movie.packet->stream_index == cl_movie.audio_stream
            ? avcodec_send_packet(cl_movie.audio_codec, cl_movie.packet) : 0;
        av_packet_unref(cl_movie.packet);
        if (result < 0 && result != AVERROR(EAGAIN) && result != AVERROR_INVALIDDATA)
            return CL_MovieFault("giving the decoder sound", result);
        if (!CL_MovieDrainAudio()) return false;
    }
    return !cl_movie.audio_eof || CL_MovieFlushAudio();
}

static bool CL_MoviePump(void) {
    bool const together = cl_movie.audio_format == cl_movie.format;
    int guard = 0;

    if (!CL_MovieDrainVideo()) return false;
    if (together && !CL_MovieDrainAudio()) return false;
    if (!together && !CL_MoviePumpAudio()) { /* a sound that lies in its own file takes no picture with it */
        CL_MovieLogFault(cl_movie.source_path, "it goes on without its sound");
        avcodec_free_context(&cl_movie.audio_codec);
    }
    while (!cl_movie.demux_eof && guard++ < 128) {
        int result;

        if (cl_movie.frame_count >= CL_MOVIE_VIDEO_QUEUE) break;
        if (together && cl_movie.frame_count > 0 && CL_MovieAudioReady()) break;
        result = av_read_frame(cl_movie.format, cl_movie.packet);
        if (result < 0) {
            if (result != AVERROR_EOF) CL_MovieFault("reading a packet", result);
            cl_movie.demux_eof = true;
            break;
        }
        if (cl_movie.packet->stream_index == cl_movie.video_stream) {
            result = avcodec_send_packet(cl_movie.video_codec, cl_movie.packet);
            cl_movie.packets++;
            av_packet_unref(cl_movie.packet);
            if (result < 0 && result != AVERROR(EAGAIN)) return CL_MovieFault("giving the decoder a picture", result);
            if (!CL_MovieDrainVideo()) return false;
        } else if (together && cl_movie.packet->stream_index == cl_movie.audio_stream && cl_movie.audio_codec) {
            result = avcodec_send_packet(cl_movie.audio_codec, cl_movie.packet);
            av_packet_unref(cl_movie.packet);
            if (result < 0 && result != AVERROR(EAGAIN)) return false;
            if (!CL_MovieDrainAudio()) return false;
        } else {
            av_packet_unref(cl_movie.packet);
        }
    }
    if (!cl_movie.demux_eof) return true;
    return CL_MovieFlushVideo() && (!together || CL_MovieFlushAudio());
}

static void CL_MoviePresentFrames(void) {
    uint32_t const elapsed = SDL_GetTicks() - cl_movie.start_ticks;
    uint32_t taken = 0;

    while (cl_movie.frame_count) {
        clMovieVideoFrame_t *frame = &cl_movie.frames[cl_movie.frame_head];
        if ((uint32_t)frame->pts_ms > elapsed && cl_movie.current_valid) break;
        uint8_t *const shown = cl_movie.current_rgba;
        cl_movie.current_rgba = frame->rgba, frame->rgba = shown;
        cl_movie.current_valid = true;
        cl_movie.frame_head = (cl_movie.frame_head + 1) % CL_MOVIE_VIDEO_QUEUE;
        cl_movie.frame_count--;
        taken++;
    }
    if (taken) cl_movie.frames_shown++, cl_movie.frames_late += taken - 1;
}

static void CL_MovieOpenAudio(void) {
    PATHSTR path;
    int stream = av_find_best_stream(cl_movie.format, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);

    cl_movie.audio_format = cl_movie.format;
    if (stream < 0) {
        CL_MovieSideFile(cl_movie.source_path, "Audio", ".ogg", path, sizeof(path));
        if (!CL_MovieOpenInput(path, &cl_movie.audio_format, &cl_movie.audio_file)) {
            cl_movie.audio_format = cl_movie.format;
            fprintf(stderr, "Movie %s: it has no sound, and there is no %s\n", cl_movie.source_path, path);
            return;
        }
        if (avformat_find_stream_info(cl_movie.audio_format, NULL) >= 0)
            stream = av_find_best_stream(cl_movie.audio_format, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    }
    if (CL_MovieOpenCodec(cl_movie.audio_format, stream, 1, &cl_movie.audio_codec)) cl_movie.audio_stream = stream;
    else fprintf(stderr, "Movie %s: its sound cannot be decoded\n", cl_movie.source_path);
}

static void CL_MovieOpenCaptions(void) {
    PATHSTR path;
    string_t text;

    if (!Cvar_Integer("cl_subtitles", 1)) return;
    CL_MovieSideFile(cl_movie.source_path, "Captions", ".srt", path, sizeof(path));
    if (!FS_FileExists(path) || !(text = FS_ReadFileIntoString(path))) return;
    cl_movie.captions = CL_ParseCaptions(text, &cl_movie.caption_count);
    FS_FreeFileString(text);
    if (cl_movie.captions) cl_movie.caption_font = re.LoadFont("Fonts\\FRIZQT__.TTF", (uint32_t)(CL_CAPTION_SIZE * 1000.0f + 0.5f));
}

/* Says why in the log: the screen the player clicked on has no place for it. */
static bool CL_MovieFailed(cstring_t path, cstring_t why) {
    if (cl_movie_fault.step) CL_MovieLogFault(path, "being opened");
    fprintf(stderr, "Movie %s: %s\n", path, why);
    CON_printf("Movie %s: %s", path, why);
    CL_MovieClose();
    return false;
}

/* One way to play a movie. */
typedef struct {
    cstring_t name;
    int threads; /* of the picture's decoder; 0 is one per core */
    uint32_t width; /* the picture file to look for; 0 is the window's */
} clMovieWay_t;

static bool CL_MovieOpenWay(cstring_t path, clMovieWay_t const *way) {
    PATHSTR video;
    int stream;

    memset(&cl_movie, 0, sizeof(cl_movie));
    snprintf(cl_movie.source_path, sizeof(cl_movie.source_path), "%s", path);
    cl_movie.video_stream = cl_movie.audio_stream = -1;
    cl_movie.video_pts_origin = AV_NOPTS_VALUE;
    if (!CL_MovieVideoFile(path, way->width ? way->width : (uint32_t)re.GetWindowSize().width, video, sizeof(video)))
        return CL_MovieFailed(path, "not found");
    av_log_set_level(AV_LOG_ERROR);
    av_log_set_callback(CL_MovieLibavSays);
    if (!CL_MovieOpenInput(video, &cl_movie.format, &cl_movie.video_file) ||
        avformat_find_stream_info(cl_movie.format, NULL) < 0)
        return CL_MovieFailed(video, "cannot be opened");
    stream = av_find_best_stream(cl_movie.format, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (!CL_MovieOpenCodec(cl_movie.format, stream, way->threads, &cl_movie.video_codec))
        return CL_MovieFailed(video, "it has no picture that can be decoded");
    cl_movie.video_stream = stream;
    CL_MovieOpenAudio();
    CL_MovieOpenCaptions();
    cl_movie.packet = av_packet_alloc();
    cl_movie.video_frame = av_frame_alloc();
    cl_movie.audio_frame = av_frame_alloc();
    if (!cl_movie.packet || !cl_movie.video_frame || !cl_movie.audio_frame) return CL_MovieFailed(video, "out of memory");
    cl_movie.frame_duration_ms = CL_MovieFrameDuration();
    /* The one before it in a list may have silenced the music already. */
    if (!CL_MusicIsSuspended()) CL_MusicSuspend(), cl_movie.music_suspended = true;
    S_StopAllSounds();
    S_StreamStart(S_STREAM_MOVIE);
    cl_movie.active = true;
    if (!CL_MoviePump() || cl_movie.frame_count == 0) {
        CL_MovieLogFault(video, way->name);
        return CL_MovieFailed(video, "cannot be decoded");
    }
    cl_movie.start_ticks = cl_movie.update_ticks = SDL_GetTicks(); /* the first pictures may have taken a while */
    CL_MoviePresentFrames();
    fprintf(stderr, "Movie %s: %ux%u, %s sound, %u captions, %s\n", video, cl_movie.width, cl_movie.height,
            cl_movie.audio_codec ? "with" : "without", cl_movie.caption_count, way->name);
    return true;
}

static bool CL_MovieOpen(cstring_t path) {
    static clMovieWay_t const ways[] = {
        { "decoded on every core", 0, 0 }, { "decoded on one core", 1, 0 }, { "decoded on one core, the small picture", 1, 640 },
    };
    PATHSTR video;
    if (!CL_MovieVideoFile(path, (uint32_t)re.GetWindowSize().width, video, sizeof(video)))
        return CL_MovieOpenWay(path, ways); /* says that there is none */
    FOR_LOOP(i, sizeof(ways) / sizeof(*ways)) {
        cl_movie_fault.step = NULL, cl_movie_fault.error = 0;
        if (CL_MovieOpenWay(path, ways + i)) return true;
    }
    return false;
}

/* Starts the first movie left in the list that can be played. */
static bool CL_MovieNext(void) {
    PATHSTR path;
    if (cl_movie.active) CL_MovieClose();
    while (CL_MovieTakeName(cl_movie_list, path, sizeof(path))) if (CL_MovieOpen(path)) return true;
    return false;
}
#endif

void CL_MovieInit(void) {
    Cmd_AddCommand("playmovie", CL_Movie_f);
}

/* Cancel presentation without unregistering the playmovie command. Called on
 * disconnect, session replacement and client shutdown. Session pause and
 * deferred actions remain owned by cl_main.c, not by this renderer. */
void CL_MovieCancel(void) {
    cl_movie_list[0] = '\0';
    CL_ModelCinematicClose();
#ifdef BZ_FFMPEG
    if (cl_movie.active) CL_MovieClose();
#else
    memset(&cl_movie, 0, sizeof(cl_movie));
#endif
}

void CL_MovieShutdown(void) {
    Cmd_RemoveCommand("playmovie");
    CL_MovieCancel();
}

/* One movie, or several one after another with ';' between them. A model (.mdl, .mdx) plays as a model cinematic. */
bool CL_PlayMovie(cstring_t path) {
    cstring_t const dot = path ? strrchr(path, '.') : NULL;
    if (!path || !*path) return false;
    if (dot && (!strcasecmp(dot, ".mdl") || !strcasecmp(dot, ".mdx"))) return CL_PlayModelCinematic(path);
#ifndef BZ_FFMPEG
    CON_printf("Skipping movie %s: playback is disabled in this build (rebuild with FFMPEG=1).", path);
    return false;
#else
    snprintf(cl_movie_list, sizeof(cl_movie_list), "%s", path);
    return CL_MovieNext();
#endif
}

bool CL_MovieActive(void) {
    return cl_movie.active || cl_model_cinematic.active;
}

void CL_MovieUpdate(void) {
    CL_ModelCinematicUpdate();
#ifdef BZ_FFMPEG
    uint32_t const began = SDL_GetTicks();
    if (!cl_movie.active) return;
    if (began - cl_movie.update_ticks > CL_MOVIE_PAUSE_MS) cl_movie.start_ticks += began - cl_movie.update_ticks;
    cl_movie.update_ticks = began;
    CL_MoviePresentFrames();
    if (!CL_MoviePump()) {
        CL_MovieLogFault(cl_movie.source_path, "while it played");
        CL_MovieNext();
        return;
    }
    CL_MoviePresentFrames();
    cl_movie.worst_ms = MAX(cl_movie.worst_ms, SDL_GetTicks() - began);
    if (cl_movie.demux_eof && cl_movie.frame_count == 0 && S_StreamBufferedFrames(S_STREAM_MOVIE) == 0) CL_MovieNext();
#endif
}

static void CL_MovieDrawCaption(rect_t const *scene) {
    clCaption_t const *caption = CL_CaptionAt(cl_movie.captions, cl_movie.caption_count, SDL_GetTicks() - cl_movie.start_ticks);
    if (!caption || !cl_movie.caption_font) return;
    float const bottom = scene->y + scene->h - CL_CAPTION_ABOVE;
    re.DrawText(&MAKE(drawText_t, .font = cl_movie.caption_font, .text = caption->text,
                      .rect = { scene->x, scene->y, scene->w, bottom - scene->y }, .color = COLOR32_WHITE,
                      .textWidth = scene->w, .halign = FONT_JUSTIFYCENTER, .valign = FONT_JUSTIFYBOTTOM,
                      .shadowOffset = { 0.001f, 0.001f }, .shadowColor = COLOR32_BLACK));
}

void CL_MovieDraw(void) {
    rect_t scene;
    rect_t movie;
    float scene_aspect;
    float movie_aspect;

    if (cl_model_cinematic.active) { CL_ModelCinematicDraw(); return; }
    if (!cl_movie.active) return;
    scene = re.GetUISceneRect();
    re.DrawFill(&scene, COLOR32_BLACK);
    if (!cl_movie.current_valid || !cl_movie.width || !cl_movie.height) return;

    size2_t window = re.GetWindowSize();
    if (!window.width || !window.height) return;
    scene_aspect = (float)window.width / window.height;
    movie_aspect = (float)cl_movie.width / (float)cl_movie.height;
    movie = scene;
    if (movie_aspect > scene_aspect) {
        movie.h = scene.h * scene_aspect / movie_aspect;
        movie.y = scene.y + (scene.h - movie.h) * 0.5f;
    } else {
        movie.w = scene.w * movie_aspect / scene_aspect;
        movie.x = scene.x + (scene.w - movie.w) * 0.5f;
    }
    re.DrawCinematicFrame(&MAKE(drawCinematicFrame_t,
                                .width = cl_movie.width,
                                .height = cl_movie.height,
                                .pixels = cl_movie.current_rgba,
                                .screen = movie));
    CL_MovieDrawCaption(&scene);
}

bool CL_MovieKeyEvent(keyCode_t key, bool down) {
    if (cl_model_cinematic.active) {
        if (down && key == K_ESCAPE) CL_ModelCinematicClose();
        return true;
    }
    if (!cl_movie.active) return false;
    if (down && key == K_ESCAPE) {
#ifdef BZ_FFMPEG
        CL_MovieNext(); /* skips this one; the next key the next */
#else
        cl_movie.active = false;
#endif
    }
    return true;
}

void CL_Movie_f(void) {
    char path[MAX_PATHLEN];
    cstring_t arg;

    if (Cmd_Argc() != 2) {
        CON_printf("usage: playmovie <name-or-path>");
        return;
    }
    arg = Cmd_Argv(1);
    int written;
    if (strchr(arg, '/') || strchr(arg, '\\') || strchr(arg, '.')) {
        written = snprintf(path, sizeof(path), "%s", arg);
    } else {
        written = snprintf(path, sizeof(path), "Movies\\%s.mpq", arg);
    }
    if (written < 0 || written >= (int)sizeof(path)) {
        CON_printf("playmovie: path is too long");
        return;
    }
    CL_PlayMovie(path);
}

#ifdef BZ_TESTS
#include "shared/test.h"
static rect_t movie_test_rect;
static size2_t movie_test_window;
static rect_t CL_MovieTestScene(void) { return MAKE(rect_t, 0, 0, 0.8f, 0.6f); }
static size2_t CL_MovieTestWindow(void) { return movie_test_window; }
static void CL_MovieTestFill(rect_t const *rect, color32_t color) { (void)rect; (void)color; }
static void CL_MovieTestFrame(drawCinematicFrame_t const *frame) { movie_test_rect = frame->screen; }
/* Test the MDX scene's time/skip state machine without loading retail art or
 * creating a graphics device. Keep every renderer callback and model state
 * restored so this test cannot affect other client tests. */
static uint32_t cinematic_test_model_releases, cinematic_test_event_releases;
static bool CL_CinematicTestDuration(model_t const *model, cstring_t anim, uint32_t *duration) {
    (void)model;
    if (strcmp(anim, "#1") && strcmp(anim, "#2")) return false;
    *duration = 100;
    return true;
}
static void CL_CinematicTestReleaseModel(model_t *model) {
    (void)model;
    cinematic_test_model_releases++;
}
static void CL_CinematicTestReleaseEvents(uintptr_t id) {
    (void)id;
    cinematic_test_event_releases++;
}
TEST(client_movie, model_camera_index_never_exceeds_available_cameras) {
    clModelCinematic_t cine = { .sequence = 5, .camera_count = 3 };
    T_EQ(CL_ModelCinematicCameraIndex(&cine), 2u);
    cine.sequence = 1;
    T_EQ(CL_ModelCinematicCameraIndex(&cine), 1u);
    cine.camera_count = 0;
    T_EQ(CL_ModelCinematicCameraIndex(&cine), 0u);
}
TEST(client_movie, model_sequences_preserve_overshoot_and_stop_after_last) {
    refExport_t saved_re = re;
    clModelCinematic_t saved_model = cl_model_cinematic;
    cinematic_test_model_releases = cinematic_test_event_releases = 0;
    re.GetModelAnimationDuration = CL_CinematicTestDuration;
    re.ReleaseModel = CL_CinematicTestReleaseModel;
    re.ReleaseEntityCameraEvents = CL_CinematicTestReleaseEvents;
    cl_model_cinematic = (clModelCinematic_t){
        .model = (model_t *)(uintptr_t)1, .active = true,
        .count = 3, .duration = 100, .sequence_started = 1000
    };
    CL_ModelCinematicUpdateAt(1250);
    T_ASSERT(cl_model_cinematic.active);
    T_EQ(cl_model_cinematic.sequence, 2u);
    T_EQ(cl_model_cinematic.sequence_started, 1200u);
    CL_ModelCinematicUpdateAt(1310);
    T_ASSERT(!cl_model_cinematic.active);
    T_EQ(cinematic_test_model_releases, 1u);
    T_EQ(cinematic_test_event_releases, 1u);
    re = saved_re;
    cl_model_cinematic = saved_model;
}
TEST(client_movie, model_escape_releases_scene_once) {
    refExport_t saved_re = re;
    clModelCinematic_t saved_model = cl_model_cinematic;
    cinematic_test_model_releases = cinematic_test_event_releases = 0;
    re.ReleaseModel = CL_CinematicTestReleaseModel;
    re.ReleaseEntityCameraEvents = CL_CinematicTestReleaseEvents;
    cl_model_cinematic = (clModelCinematic_t){
        .model = (model_t *)(uintptr_t)1, .active = true,
        .count = 2, .duration = 100, .sequence_started = 1000
    };
    T_ASSERT(CL_MovieKeyEvent(K_ESCAPE, true));
    T_ASSERT(!cl_model_cinematic.active);
    CL_MovieCancel();
    T_EQ(cinematic_test_model_releases, 1u);
    T_EQ(cinematic_test_event_releases, 1u);
    re = saved_re;
    cl_model_cinematic = saved_model;
}
TEST(client_movie, letterboxing_uses_physical_aspect_on_stretched_canvas) {
    refExport_t saved_re = re;
    clMovieState_t saved_movie = cl_movie;
    size2_t windows[] = { {1024,768}, {1920,1200}, {1920,1080}, {3440,1440} };
    size2_t movies[] = { {640,480}, {1920,1080}, {640,800} };
    re.GetUISceneRect = CL_MovieTestScene; re.GetWindowSize = CL_MovieTestWindow;
    re.DrawFill = CL_MovieTestFill; re.DrawCinematicFrame = CL_MovieTestFrame;
    cl_movie = (clMovieState_t){ .active = true, .current_valid = true };
    FOR_LOOP(w, sizeof(windows) / sizeof(windows[0])) {
        movie_test_window = windows[w];
        FOR_LOOP(m, sizeof(movies) / sizeof(movies[0])) {
            cl_movie.width = movies[m].width; cl_movie.height = movies[m].height;
            CL_MovieDraw();
            float width = movie_test_rect.w / 0.8f * windows[w].width;
            float height = movie_test_rect.h / 0.6f * windows[w].height;
            T_FEQ(width / height, (float)movies[m].width / movies[m].height, 0.0001f);
            T_FEQ(movie_test_rect.x * 2 + movie_test_rect.w, 0.8f, 0.0001f);
            T_FEQ(movie_test_rect.y * 2 + movie_test_rect.h, 0.6f, 0.0001f);
            T_ASSERT(movie_test_rect.w <= 0.80001f && movie_test_rect.h <= 0.60001f);
        }
    }
    re = saved_re; cl_movie = saved_movie;
}
#endif
