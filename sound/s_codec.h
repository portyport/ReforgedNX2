#ifndef s_codec_h
#define s_codec_h

#include "common/shared.h"

/* The engine's own FLAC and Ogg Vorbis decoders, and the reader that turns either into the mixer's S16 at 44.1 kHz.
 * 3.0.1 stores nearly every sound so. All state lives in the object an Open answers, so any number of threads may
 * decode at once; one object belongs to one thread at a time. The file's bytes stay the caller's and must outlive it.
 * Every read is bounded by the file: damaged input ends in an error, never in a stray access. */

#define AUDIO_CHANNELS 8 // channels; FLAC's limit, and the most Vorbis defines an order for
#define AUDIO_RATE 44100 // Hz; the mixer's rate, which S_AudioRead answers in

/* What a file holds, filled in by an Open; why is set when an Open answers NULL or a block answers -1. */
typedef struct {
    uint32_t rate, channels;
    uint32_t bits;   /* bits a sample of a FLAC file, 0 for Vorbis, whose samples are floats in -1..1 */
    uint64_t frames; /* samples a channel; 0 when the file does not say */
    cstring_t why;
} audioInfo_t;

/* s_flac.c (RFC 9639). A block's samples stay valid until the next call; it answers the frames in it, 0 at the end
 * and -1 when the file is damaged there. */
typedef struct flacDecoder_s flacDecoder_t;
flacDecoder_t *Flac_Open(uint8_t const *data, uint32_t size, audioInfo_t *info);
int Flac_Block(flacDecoder_t *d, int32_t const *planes[AUDIO_CHANNELS]);
/* Go on at the block that holds `frame`, counted from the start; answers the first frame of that block. */
uint64_t Flac_Skip(flacDecoder_t *d, uint64_t frame);
void Flac_Close(flacDecoder_t *d);

/* s_vorbis.c (Vorbis I over RFC 3533's Ogg), the same way. */
typedef struct vorbisDecoder_s vorbisDecoder_t;
vorbisDecoder_t *Vorbis_Open(uint8_t const *data, uint32_t size, audioInfo_t *info);
int Vorbis_Block(vorbisDecoder_t *d, float const *planes[AUDIO_CHANNELS]);
uint64_t Vorbis_Skip(vorbisDecoder_t *d, uint64_t frame);
void Vorbis_Close(vorbisDecoder_t *d);

/* s_audiofile.c: either of them as S16 at 44.1 kHz with `channels` channels, 1 (all averaged) or 2 (a mono file on
 * both; the first two of a larger one). */
typedef struct audioFile_s audioFile_t;
/* Whether the file is FLAC or Ogg, by its first bytes past an ID3v2 tag. */
bool S_IsCodecFile(uint8_t const *data, uint32_t size);
audioFile_t *S_AudioOpen(uint8_t const *data, uint32_t size, uint32_t channels, audioInfo_t *info);
/* The next frames, fewer than asked only at the end or where the file is damaged, which sets info->why. */
uint32_t S_AudioRead(audioFile_t *f, int16_t *out, uint32_t frames);
/* Go on at a frame of the output, counted from the start. */
bool S_AudioSeek(audioFile_t *f, uint64_t frame);
void S_AudioClose(audioFile_t *f);

#endif
