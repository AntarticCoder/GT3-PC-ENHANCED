/* mp4_none.cpp - no H.264 / AAC movies on the PS Vita yet (mp4_movie.h; the
 * PC's are Windows Media Foundation's, mp4_movie.cpp).
 *
 * A modded movie (.mp4 beside the original .pss) or song (.mp4 in bgm/) is
 * not decoded: the readers say so, and the game plays the original movie
 * (docs/movies.md "MP4 movies").  The Vita's own decoder, SceAvPlayer, is the
 * port's phase 4 (docs/vita.md "Roadmap"). */
#include "engine/media/native/mp4_frames.h"
#include "engine/media/native/mp4_gpu.h"
#include "engine/media/native/mp4_movie.h"

#include "platform/log.h"

namespace gt3media {

MfScope::MfScope() {}
MfScope::~MfScope() {}

int64_t mp4_duration(const char *) { return 0; }

Mp4VideoReader::~Mp4VideoReader() {}

bool Mp4VideoReader::open(const char *path)
{
    pclog::write("movie: %s: MP4 movies are not played on the PS Vita yet", path != nullptr ? path : "?");
    return false;
}

void Mp4VideoReader::close() {}
bool Mp4VideoReader::next(int64_t *, const uint8_t **) { return false; }
bool Mp4VideoReader::seek(int64_t) { return false; }
bool Mp4VideoReader::read_type() { return false; }

Mp4AudioReader::~Mp4AudioReader() {}

bool Mp4AudioReader::open(const char *path)
{
    pclog::write("sound: %s: MP4 audio is not played on the PS Vita yet", path != nullptr ? path : "?");
    return false;
}

bool Mp4AudioReader::open(const wchar_t *)
{
    pclog::write("sound: MP4 audio is not played on the PS Vita yet");
    return false;
}

void Mp4AudioReader::close() {}
bool Mp4AudioReader::next(std::vector<int16_t> &) { return false; }
bool Mp4AudioReader::rewind() { return false; }
bool Mp4AudioReader::seek(int64_t) { return false; }

/* the movies' frames on a worker (mp4_frames.h) and on the GPU (mp4_gpu.h):
 * never ready - the media services then play the original movie */
struct Mp4FrameWorker::Impl {};

Mp4FrameWorker::Mp4FrameWorker(const std::string &path, int, int, int, bool) : path_(path) {}
Mp4FrameWorker::~Mp4FrameWorker() {}
bool Mp4FrameWorker::take(int, uint8_t *) { return false; }
double Mp4FrameWorker::aspect() const { return 0.0; }

struct Mp4GpuFrames::Impl {};

Mp4GpuFrames::Mp4GpuFrames() {}
Mp4GpuFrames::~Mp4GpuFrames() {}
std::unique_ptr<Mp4GpuFrames> Mp4GpuFrames::open(const std::string &, int, bool) { return nullptr; }
bool Mp4GpuFrames::take(int, Mp4GpuFrame *) { return false; }
int Mp4GpuFrames::width() const { return 0; }
int Mp4GpuFrames::height() const { return 0; }
double Mp4GpuFrames::aspect() const { return 0.0; }

void mp4_gpu_keep_from(uint32_t) {}

} // namespace gt3media
