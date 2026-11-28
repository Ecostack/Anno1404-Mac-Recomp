// mss32.cpp - Miles Sound System 6 (mss32.dll) as a game imports it:
// stdcall exports whose decorated names carry their arity (_AIL_name@bytes).
// Samples play PCM WAVE images and streams decode MP3 through shared host
// audio channels. The 3D provider API reports "no providers" so a game can
// use its plain 2D path; Miles 7 positional samples are mixed down to stereo
// here. Every entry preserves the guest's stdcall stack.
#include "com.h"
#include "dx.h"
#include "host_api.h"
#include "riff.h"
#include "mp3_source.h"
#include "../runtime/imports.h"
#include "../runtime/guest.h"
#include "../runtime/memory.h"
#include "../runtime/win32.h"
#include "../platform/os.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include <iterator>
#include <map>
#include <memory>

namespace {

// The original Miles export returns stable storage, appends '/' unless the
// path already ends in a separator/colon, and clears the path for null or '.'.
uint32_t g_redist = 0, g_miles_error = 0;
std::string g_driver_error;
uint32_t g_file_callbacks[4]{};
void ail_set_file_callbacks(X86 *c) {
    for (int i = 0; i < 4; ++i)
        g_file_callbacks[i] = arg(c, i);
    set_eax(c, 0);
}
bool have_file_callbacks() {
    return std::all_of(std::begin(g_file_callbacks), std::end(g_file_callbacks),
                       [](uint32_t f) { return f != 0; });
}

uint32_t callback_file_read(X86 *c, uint32_t filename, uint32_t destination) {
    uint32_t handle_out = heap_alloc(4, true);
    if (!handle_out)
        return 0;
    X86 callback = *c;
    uint32_t opened = guest_call(&callback, g_file_callbacks[0], filename, handle_out);
    uint32_t handle = rd32(handle_out);
    heap_free(handle_out);
    if (!opened)
        return 0;
    uint32_t size = guest_call(&callback, g_file_callbacks[2], handle, 0, 2);
    bool allocate = !destination || destination == 0xffffffffu;
    uint32_t result = 0;
    if (size && size <= 0x10000000u) {
        if (allocate)
            destination = heap_alloc(size);
        if (destination && gm_valid(destination, size)) {
            guest_call(&callback, g_file_callbacks[2], handle, 0, 0);
            uint32_t done = 0;
            while (done < size) {
                uint32_t n = guest_call(&callback, g_file_callbacks[3], handle, destination + done,
                                        size - done);
                if (!n || n > size - done)
                    break;
                done += n;
            }
            if (done == size)
                result = destination;
        }
    }
    guest_call(&callback, g_file_callbacks[1], handle);
    if (!result && allocate && destination && destination != 0xffffffffu)
        heap_free(destination);
    return result;
}

void ail_redist(X86 *c) {
    std::string path = gm_str(arg(c, 0), 4094);
    if (path == ".")
        path.clear();
    if (!path.empty() && path.back() != '/' && path.back() != '\\' && path.back() != ':')
        path += '/';
    if (!g_redist || !heap_owns(g_redist))
        g_redist = heap_alloc(4096, true);
    if (g_redist)
        gm_put_str(g_redist, path.c_str(), 4096);
    set_eax(c, g_redist);
}
void ail_last_error(X86 *c) {
    if (!g_miles_error || !heap_owns(g_miles_error)) {
        g_miles_error = heap_alloc(128, true);
    }
    if (g_miles_error)
        gm_put_str(g_miles_error, g_driver_error.c_str(), 128);
    set_eax(c, g_miles_error);
}

const uint32_t SMP_FREE = 1, SMP_DONE = 2, SMP_PLAYING = 4;

int32_t miles_volume_mb(int32_t v) {
    v = std::clamp(v, 0, 127);
    return v == 0 ? -10000
                  : std::clamp((int32_t)std::lround(2000.0 * std::log10(v / 127.0)), -10000, 0);
}

int32_t miles_pan_mb(int32_t p) {
    p = std::clamp(p, 0, 127);
    return std::clamp((p - 64) * 10000 / 63, -10000, 10000);
}

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

struct Driver {
    uint32_t rate = 22050, bits = 16, channels = 2;
    int master = 127;
    // Miles 7 mixes on its own tick, so calls that follow AIL_start_sample
    // still reach the first buffer. Its samples start on the frame seam.
    bool deferred_start = false;
    Vec3 listener, forward{0, 0, 1}, up{0, 1, 0};
};
std::map<uint32_t, Driver> g_drivers;
uint32_t g_next_driver = 0x10000;
int32_t g_preferences[64]{};

int driver_master_mb(uint32_t driver) {
    auto it = g_drivers.find(driver);
    return miles_volume_mb(it == g_drivers.end() ? 127 : it->second.master);
}

// A positional voice as the stereo mix hears it: Miles' min/distance law,
// silent past the maximum (its DIG_3D_MUTE_AT_MAX default), and panned by the
// listener's right vector in Direct3D's left-handed space.
struct Spatial {
    bool enabled = false;
    Vec3 position;
    float min_distance = 1, max_distance = 1000000;
    int32_t gain_mb = 0, pan_mb = 0;
};

const int32_t SPATIAL_FULL_PAN_MB = 1500;

void spatial_update(Spatial &s, uint32_t driver) {
    auto it = g_drivers.find(driver);
    if (!s.enabled || it == g_drivers.end())
        return;
    const Driver &d = it->second;
    Vec3 to{s.position.x - d.listener.x, s.position.y - d.listener.y, s.position.z - d.listener.z};
    float distance = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
    if (distance > s.max_distance) {
        s.gain_mb = -10000;
    } else if (distance > s.min_distance && s.min_distance > 0) {
        s.gain_mb =
            std::max(-10000, (int32_t)std::lround(2000.0f * std::log10(s.min_distance / distance)));
    } else {
        s.gain_mb = 0;
    }
    Vec3 right{d.up.y * d.forward.z - d.up.z * d.forward.y,
               d.up.z * d.forward.x - d.up.x * d.forward.z,
               d.up.x * d.forward.y - d.up.y * d.forward.x};
    float length = std::sqrt(right.x * right.x + right.y * right.y + right.z * right.z);
    float side = distance > 0 && length > 0
                     ? (to.x * right.x + to.y * right.y + to.z * right.z) / (distance * length)
                     : 0;
    s.pan_mb = (int32_t)std::lround(std::clamp(side, -1.0f, 1.0f) * SPATIAL_FULL_PAN_MB);
}

// A named MP3 at least this long plays as it decodes. Anno-sized music tracks
// expand to tens of megabytes, and doing that at once stops the game for a
// visible moment at every track change.
const uint32_t LONG_MP3_BYTES = 256 * 1024;

struct Sample {
    uint32_t handle = 0, driver = 0;
    std::vector<int16_t> decoded;
    std::unique_ptr<Mp3Source> long_mp3;
    std::vector<int16_t> pending;
    size_t pending_pos = 0;
    uint64_t submitted = 0;
    bool alive = false;
    int32_t channel = -1;
    RiffWave wave{};
    int32_t volume = 127, pan = 64;
    uint32_t loops = 1, remaining = 0;
    bool playing = false, starting = false;
    Spatial spatial;
};
std::vector<Sample> g_samples(256);

Sample *sample_for(uint32_t handle) {
    if (!handle || handle > g_samples.size())
        return nullptr;
    Sample &s = g_samples[handle - 1];
    return s.alive ? &s : nullptr;
}

// The sample borrows its WAVE image. The host copies PCM on submission;
// Miles keeps the shared channel reserved until init or handle release.
void sample_stop(Sample &s) {
    if (s.channel >= 0)
        host_audio_stop(s.channel);
    s.playing = false;
    s.starting = false;
    s.remaining = 0;
    s.pending.clear();
    s.pending_pos = 0;
}

void sample_reset(Sample &s) {
    sample_stop(s);
    dx_free_audio_channel(s.channel);
    uint32_t handle = s.handle, driver = s.driver;
    s = Sample{};
    s.handle = handle;
    s.driver = driver;
    s.alive = true;
}

int sample_volume(const Sample &s) {
    return miles_volume_mb(s.volume) + driver_master_mb(s.driver) + s.spatial.gain_mb;
}

int sample_pan(const Sample &s) {
    return s.spatial.enabled ? s.spatial.pan_mb : miles_pan_mb(s.pan);
}

// A channel keeps a rate set on it, as a DirectSound buffer does, but a Miles
// sound plays at the rate p carries: channels are shared and a pitch change
// from the last sound must not reach this one.
void play_at_own_rate(const HostAudioPlay &p) {
    host_audio_set_frequency(p.channel, 0);
    host_audio_play(&p);
}

// Start a long MP3 from its first frame, then let long_mp3_update append.
void long_mp3_play(Sample &s) {
    s.long_mp3->seek_frames(0);
    s.pending.clear();
    s.pending_pos = 0;
    if (!s.long_mp3->decode_next(s.pending))
        return;
    HostAudioPlay p{};
    p.channel = s.channel;
    p.pcm = s.pending.data();
    p.bytes = (uint32_t)s.pending.size() * 2;
    p.sample_rate = (int32_t)s.long_mp3->rate();
    p.channels = (int32_t)s.long_mp3->channels();
    p.bits = 16;
    p.volume = std::max(-10000, sample_volume(s));
    p.pan = sample_pan(s);
    play_at_own_rate(p);
    s.submitted = p.bytes;
    s.pending.clear();
    s.playing = host_audio_stream(s.channel) >= 0;
    if (!s.playing)
        host_audio_stop(s.channel);
}

// As stream_update, for a sample: a second of PCM ahead, and decoder EOF is
// not playback EOF.
void long_mp3_update(Sample &s) {
    Mp3Source &source = *s.long_mp3;
    uint32_t ahead = source.rate() * source.channels() * 2;
    while (host_audio_queued_bytes(s.channel) < ahead) {
        if (s.pending.empty()) {
            if (!source.decode_next(s.pending)) {
                if (s.loops != 0 && s.remaining <= 1)
                    break;
                if (s.remaining > 1)
                    --s.remaining;
                source.seek_frames(0);
                if (!source.decode_next(s.pending))
                    break;
            }
            s.pending_pos = 0;
        }
        uint32_t bytes = (uint32_t)(s.pending.size() - s.pending_pos) * 2;
        int32_t taken = host_audio_queue(s.channel, s.pending.data() + s.pending_pos, bytes);
        if (taken <= 0)
            return;
        s.submitted += (uint32_t)taken;
        s.pending_pos += (uint32_t)taken / 2;
        if (s.pending_pos >= s.pending.size())
            s.pending.clear();
    }
    if (source.drained() && s.pending.empty() && host_audio_played_bytes(s.channel) >= s.submitted)
        s.playing = false;
}

void sample_play(Sample &s) {
    if (s.long_mp3) {
        long_mp3_play(s);
        return;
    }
    HostAudioPlay p{};
    p.channel = s.channel;
    p.pcm = s.decoded.empty() ? (const void *)(g_mem + s.wave.pcm) : s.decoded.data();
    p.bytes = s.wave.pcm_bytes;
    p.sample_rate = (int32_t)s.wave.rate;
    p.channels = s.wave.channels;
    p.bits = s.wave.bits;
    p.loop = s.loops == 0 ? 1 : 0;
    p.volume = std::max(-10000, sample_volume(s));
    p.pan = sample_pan(s);
    play_at_own_rate(p);
    s.playing = true;
}

void sample_spatialize(Sample &s) {
    if (!s.spatial.enabled)
        return;
    int32_t gain = s.spatial.gain_mb, pan = s.spatial.pan_mb;
    spatial_update(s.spatial, s.driver);
    if (s.channel < 0 || !s.playing || s.starting)
        return;
    if (gain != s.spatial.gain_mb)
        host_audio_set_volume(s.channel, std::max(-10000, sample_volume(s)));
    if (pan != s.spatial.pan_mb)
        host_audio_set_pan(s.channel, s.spatial.pan_mb);
}

// The host loop flag is boolean. Finite repeats restart at completion on
// the runtime's frame seam (also observed by status), with n total plays.
void sample_update(Sample &s) {
    if (s.starting) {
        s.starting = false;
        s.remaining = s.loops;
        spatial_update(s.spatial, s.driver);
        sample_play(s);
        return;
    }
    if (s.long_mp3) {
        if (s.playing)
            long_mp3_update(s);
        return;
    }
    if (!s.playing || host_audio_is_playing(s.channel))
        return;
    if (s.remaining > 1) {
        --s.remaining;
        sample_play(s);
    } else {
        s.remaining = 0;
        s.playing = false;
    }
}

// Use CreateFileA's read resolver, including overlays, drive mapping and
// case folding. Both NULL (ordinary Miles allocation) and FILE_READ_WITH_SIZE
// request a guest allocation here; the returned image begins with file bytes.
void ail_file_read(X86 *c) {
    set_eax(c, 0);
    if (have_file_callbacks()) {
        set_eax(c, callback_file_read(c, arg(c, 0), arg(c, 1)));
        return;
    }
    std::string path = win32_host_path_op(gm_str(arg(c, 0)), WIN32_FILE_READ);
    if (path.empty())
        return;
    int fd = os_fd_open(path.c_str(), OS_O_RDONLY);
    if (fd < 0)
        return;
    OsStat st{};
    if (os_fd_stat(fd, &st) != 0 || !st.is_regular || !st.size || st.size > UINT32_MAX) {
        os_fd_close(fd);
        return;
    }
    uint32_t bytes = (uint32_t)st.size, dest = arg(c, 1);
    bool allocate = dest == 0 || dest == 0xffffffffu;
    if (allocate)
        dest = heap_alloc(bytes);
    if (!dest || !gm_valid(dest, bytes)) {
        if (allocate && dest)
            heap_free(dest);
        os_fd_close(fd);
        return;
    }
    uint32_t got = 0;
    while (got < bytes) {
        int64_t n = os_fd_read(fd, g_mem + dest + got, bytes - got);
        if (n <= 0)
            break;
        got += (uint32_t)n;
    }
    os_fd_close(fd);
    if (got != bytes) {
        if (allocate)
            heap_free(dest);
        return;
    }
    set_eax(c, dest);
}

void ail_mem_free_lock(X86 *c) {
    heap_free(arg(c, 0));
    set_eax(c, 0);
}

void ail_allocate_sample_handle(X86 *c) {
    set_eax(c, 0);
    for (uint32_t i = 0; i < g_samples.size(); ++i) {
        Sample &s = g_samples[i];
        if (s.alive)
            continue;
        s = Sample{};
        s.handle = i + 1;
        s.driver = arg(c, 0);
        s.alive = true;
        set_eax(c, s.handle);
        return;
    }
}

void ail_release_sample_handle(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0))) {
        sample_reset(*s);
        s->alive = false;
    }
    set_eax(c, 0);
}

void ail_init_sample(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0)))
        sample_reset(*s);
    set_eax(c, 0);
}

void ail_set_sample_file(X86 *c) {
    set_eax(c, 0);
    Sample *s = sample_for(arg(c, 0));
    if (!s)
        return;
    sample_stop(*s);
    s->wave = RiffWave{};
    s->decoded.clear();
    uint32_t image = arg(c, 1);
    if (!image || !gm_valid(image, 12))
        return;
    // Miles supplies no length. Read it from RIFF, bounded by an allocation
    // when the image is at its start, and always by the guest arena.
    uint64_t bytes = (uint64_t)rd32(image + 4) + 8;
    uint32_t allocated = heap_size(image);
    if (bytes > UINT32_MAX || (allocated != UINT32_MAX && bytes > allocated))
        return;
    if (riff_parse_wave(image, (uint32_t)bytes, &s->wave))
        set_eax(c, 1);
}

// Named samples carry a byte length, allowing packed MP3 effects as well as RIFF.
void ail_set_named_sample_file(X86 *c) {
    Sample *s = sample_for(arg(c, 0));
    set_eax(c, 0);
    if (!s)
        return;
    sample_stop(*s);
    s->wave = {};
    s->decoded.clear();
    s->long_mp3.reset();
    s->spatial = Spatial{};
    uint32_t data = arg(c, 2), bytes = arg(c, 3);
    if (!data || !bytes || !gm_valid(data, bytes))
        return;
    if (riff_parse_wave(data, bytes, &s->wave)) {
        set_eax(c, 1);
        return;
    }
    RiffDecoded expanded;
    if (riff_decode_wave(g_mem + data, bytes, &expanded)) {
        s->decoded = std::move(expanded.pcm);
        s->wave.pcm_bytes = uint32_t(s->decoded.size() * 2);
        s->wave.rate = expanded.rate;
        s->wave.channels = (uint16_t)expanded.channels;
        s->wave.bits = 16;
        set_eax(c, 1);
        return;
    }
    Mp3Source source;
    if (!source.open(std::vector<uint8_t>(g_mem + data, g_mem + data + bytes))) {
        LOGW("mss32: named sample of %u bytes is neither PCM WAVE nor MPEG audio: %02x %02x %02x "
             "%02x, format tag %04x",
             bytes, g_mem[data], g_mem[data + 1], g_mem[data + 2], g_mem[data + 3],
             bytes > 22 ? rd16(data + 20) : 0);
        return;
    }
    if (bytes >= LONG_MP3_BYTES) {
        s->long_mp3 = std::make_unique<Mp3Source>(std::move(source));
        int64_t frames = s->long_mp3->duration_frames();
        s->wave.rate = s->long_mp3->rate();
        s->wave.channels = (uint16_t)s->long_mp3->channels();
        s->wave.bits = 16;
        s->wave.pcm_bytes = frames > 0 ? (uint32_t)frames * s->wave.channels * 2 : 1;
        set_eax(c, 1);
        return;
    }
    std::vector<int16_t> frame;
    while (source.decode_next(frame)) {
        if (s->decoded.size() + frame.size() > 64 * 1024 * 1024) {
            s->decoded.clear();
            return;
        }
        s->decoded.insert(s->decoded.end(), frame.begin(), frame.end());
    }
    s->wave.pcm_bytes = uint32_t(s->decoded.size() * 2);
    s->wave.rate = source.rate();
    s->wave.channels = source.channels();
    s->wave.bits = 16;
    set_eax(c, s->wave.pcm_bytes != 0);
}

// A successful waveOutOpen must populate HDIGDRIVER, not just return zero.
void ail_wave_open(X86 *c) {
    uint32_t out = arg(c, 0), fmt = arg(c, 3);
    set_eax(c, 1);
    if (!out || !gm_valid(out, 4))
        return;
    wr32(out, 0);
    if (!fmt || !gm_valid(fmt, 16) || rd16(fmt) != 1 || !rd32(fmt + 4) ||
        (rd16(fmt + 2) != 1 && rd16(fmt + 2) != 2) || (rd16(fmt + 14) != 8 && rd16(fmt + 14) != 16))
        return;
    uint32_t id = g_next_driver++;
    g_drivers[id] = {rd32(fmt + 4), rd16(fmt + 14), rd16(fmt + 2), 127};
    wr32(out, id);
    if (arg(c, 1) && gm_valid(arg(c, 1), 4))
        wr32(arg(c, 1), id);
    LOGV("mss32: opened digital driver %08x (%u Hz)", id, rd32(fmt + 4));
    set_eax(c, 0);
}
void ail_wave_close(X86 *c) {
    for (auto &s : g_samples)
        if (s.alive && s.driver == arg(c, 0)) {
            sample_reset(s);
            s.alive = false;
        }
    g_drivers.erase(arg(c, 0));
    set_eax(c, 0);
}
// AIL_open_digital_driver(frequency, bits, channel_spec, flags). The host
// mixes stereo whatever the spec asks for, including the system configuration.
void ail_open_digital_driver(X86 *c) {
    uint32_t rate = arg(c, 0), bits = arg(c, 1);
    set_eax(c, 0);
    if (!rate || (bits != 8 && bits != 16)) {
        g_driver_error = "Unsupported digital driver format.";
        return;
    }
    uint32_t id = g_next_driver++;
    Driver driver{};
    driver.rate = rate;
    driver.bits = bits;
    driver.deferred_start = true;
    g_drivers[id] = driver;
    LOGV("mss32: opened Miles 7 digital driver %08x (%u Hz, speaker setting %u)", id, rate,
         arg(c, 2));
    set_eax(c, id);
}
void streams_apply_volume(uint32_t driver);
void ail_configuration(X86 *c) {
    auto it = g_drivers.find(arg(c, 0));
    if (it != g_drivers.end()) {
        if (arg(c, 1) && gm_valid(arg(c, 1), 4))
            wr32(arg(c, 1), it->second.rate);
        if (arg(c, 2) && gm_valid(arg(c, 2), 4))
            wr32(arg(c, 2), (it->second.channels == 2 ? 2 : 0) | (it->second.bits == 16 ? 1 : 0));
        if (arg(c, 3) && gm_valid(arg(c, 3), 128))
            gm_put_str(arg(c, 3), "Native digital audio", 128);
    }
    set_eax(c, 0);
}
void ail_master_volume(X86 *c) {
    auto it = g_drivers.find(arg(c, 0));
    if (it != g_drivers.end())
        it->second.master = std::clamp((int32_t)arg(c, 1), 0, 127);
    for (auto &s : g_samples)
        if (s.alive && s.channel >= 0 && s.driver == arg(c, 0))
            host_audio_set_volume(s.channel, std::max(-10000, sample_volume(s)));
    streams_apply_volume(arg(c, 0));
    set_eax(c, 0);
}
void ail_preference(X86 *c) {
    uint32_t index = arg(c, 0);
    set_eax(c, index < 64 ? g_preferences[index] : 0);
    if (index < 64)
        g_preferences[index] = (int32_t)arg(c, 1);
}
void ail_get_preference(X86 *c) {
    set_eax(c, arg(c, 0) < 64 ? g_preferences[arg(c, 0)] : 0);
}

void ail_start_sample(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0)); s && s->wave.pcm_bytes) {
        if (s->channel < 0)
            s->channel = dx_alloc_audio_channel();
        auto it = g_drivers.find(s->driver);
        if (s->channel >= 0 && it != g_drivers.end() && it->second.deferred_start) {
            s->starting = s->playing = true;
        } else if (s->channel >= 0) {
            s->remaining = s->loops;
            sample_play(*s);
        }
    }
    set_eax(c, 0);
}

void ail_end_sample(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0)))
        sample_stop(*s);
    set_eax(c, 0);
}

void ail_sample_status(X86 *c) {
    Sample *s = sample_for(arg(c, 0));
    if (s)
        sample_update(*s);
    set_eax(c, !s ? SMP_FREE : s->playing ? SMP_PLAYING : SMP_DONE);
}

void ail_set_sample_volume(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0))) {
        s->volume = std::clamp((int32_t)arg(c, 1), 0, 127);
        if (s->channel >= 0)
            host_audio_set_volume(s->channel, std::max(-10000, sample_volume(*s)));
    }
    set_eax(c, 0);
}

void ail_set_sample_pan(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0))) {
        s->pan = std::clamp((int32_t)arg(c, 1), 0, 127);
        if (s->channel >= 0)
            host_audio_set_pan(s->channel, miles_pan_mb(s->pan));
    }
    set_eax(c, 0);
}

void ail_sample_loop_count(X86 *c) {
    Sample *s = sample_for(arg(c, 0));
    set_eax(c, s ? s->loops : 0);
}

// Stream handles own the encoded image, decoder and shared host channel.
// All state is serviced on the guest frame seam; the host copies each PCM
// submission. A refused chunk remains pending until a later frame accepts it.
// A stream is MPEG audio decoded frame by frame, or a WAVE file expanded on
// opening and handed out in the same pieces.
struct StreamSource {
    bool open(const std::vector<uint8_t> &bytes) {
        wave_ = riff_decode_wave(bytes.data(), (uint32_t)bytes.size(), &decoded_);
        position_ = 0;
        return wave_ || mp3_.open(bytes);
    }
    uint32_t rate() const {
        return wave_ ? decoded_.rate : mp3_.rate();
    }
    uint32_t channels() const {
        return wave_ ? decoded_.channels : mp3_.channels();
    }
    bool drained() const {
        return wave_ ? position_ >= decoded_.pcm.size() : mp3_.drained();
    }
    void seek_frames(uint64_t target) {
        if (wave_)
            position_ = (size_t)target * decoded_.channels;
        else
            mp3_.seek_frames(target);
    }
    int64_t duration_frames() {
        return wave_ ? (int64_t)(decoded_.pcm.size() / decoded_.channels) : mp3_.duration_frames();
    }
    bool decode_next(std::vector<int16_t> &out) {
        if (!wave_)
            return mp3_.decode_next(out);
        size_t count =
            std::min<size_t>(4096u * decoded_.channels,
                             decoded_.pcm.size() - std::min(position_, decoded_.pcm.size()));
        if (!count)
            return false;
        out.assign(decoded_.pcm.begin() + position_, decoded_.pcm.begin() + position_ + count);
        position_ += count;
        return true;
    }

  private:
    bool wave_ = false;
    Mp3Source mp3_;
    RiffDecoded decoded_;
    size_t position_ = 0;
};

struct Stream {
    bool alive = false, playing = false, paused = false;
    int32_t channel = -1, volume = 127, pan = 64;
    uint32_t driver = 0;
    uint32_t loops = 1, remaining = 1;
    uint64_t submitted = 0;
    StreamSource source;
    std::vector<int16_t> pending;
    size_t pending_pos = 0;
    Spatial spatial;
};
std::vector<Stream> g_streams(64);

// Miles streams play through a sample, and a game reaches their level and
// position by that handle. These stand for it, above every real sample handle.
const uint32_t STREAM_SAMPLE_BASE = 0x10000;

Stream *stream_for(uint32_t handle) {
    if (!handle || handle > g_streams.size())
        return nullptr;
    Stream &s = g_streams[handle - 1];
    return s.alive ? &s : nullptr;
}

Stream *stream_for_sample(uint32_t handle) {
    return handle > STREAM_SAMPLE_BASE ? stream_for(handle - STREAM_SAMPLE_BASE) : nullptr;
}

int stream_volume(const Stream &s) {
    return miles_volume_mb(s.volume) + driver_master_mb(s.driver) + s.spatial.gain_mb;
}

void stream_apply_volume(const Stream &s) {
    host_audio_set_volume(s.channel, s.paused ? -10000 : std::max(-10000, stream_volume(s)));
}

void streams_apply_volume(uint32_t driver) {
    for (const Stream &s : g_streams)
        if (s.alive && s.driver == driver)
            stream_apply_volume(s);
}

int stream_pan(const Stream &s) {
    return s.spatial.enabled ? s.spatial.pan_mb : miles_pan_mb(s.pan);
}

void stream_spatialize(Stream &s) {
    if (!s.spatial.enabled)
        return;
    int32_t gain = s.spatial.gain_mb, pan = s.spatial.pan_mb;
    spatial_update(s.spatial, s.driver);
    if (gain != s.spatial.gain_mb)
        stream_apply_volume(s);
    if (pan != s.spatial.pan_mb)
        host_audio_set_pan(s.channel, s.spatial.pan_mb);
}

void ail_set_sample_loop_count(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0)))
        s->loops = arg(c, 1);
    else if (Stream *s = stream_for_sample(arg(c, 0)))
        s->remaining = s->loops = arg(c, 1);
    set_eax(c, 0);
}

// Read through the runtime resolver, sharing CreateFileA's overlays, drive
// mapping and case folding.
bool read_host_file(const std::string &guest, std::vector<uint8_t> &bytes) {
    std::string path = win32_host_path_op(guest, WIN32_FILE_READ);
    int fd = path.empty() ? -1 : os_fd_open(path.c_str(), OS_O_RDONLY);
    if (fd < 0) {
        LOGW("mss32: open_stream(%s): cannot open %s", guest.c_str(), path.c_str());
        return false;
    }
    OsStat st{};
    if (os_fd_stat(fd, &st) != 0 || !st.is_regular || !st.size || st.size > UINT32_MAX) {
        os_fd_close(fd);
        return false;
    }
    bytes.resize((size_t)st.size);
    size_t got = 0;
    while (got < bytes.size()) {
        int64_t n = os_fd_read(fd, bytes.data() + got, bytes.size() - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    os_fd_close(fd);
    if (got != bytes.size()) {
        LOGW("mss32: open_stream(%s): short read of %s", guest.c_str(), path.c_str());
        return false;
    }
    return true;
}

// A game's file callbacks can reach what no host path names, such as a member
// of its archives. Open does not play until AIL_start_stream.
void ail_open_stream(X86 *c) {
    set_eax(c, 0);
    uint32_t name = arg(c, 1);
    if (!name || !gm_valid(name, 1))
        return;
    std::string guest = gm_str(name);
    std::vector<uint8_t> bytes;
    if (have_file_callbacks()) {
        uint32_t image = callback_file_read(c, name, 0);
        if (image) {
            bytes.assign(g_mem + image, g_mem + image + heap_size(image));
            heap_free(image);
        }
    }
    if (bytes.empty() && !read_host_file(guest, bytes))
        return;
    for (uint32_t i = 0; i < g_streams.size(); ++i) {
        Stream &s = g_streams[i];
        if (s.alive)
            continue;
        s = Stream{};
        if (!s.source.open(bytes)) {
            LOGW("mss32: open_stream(%s): not WAVE or MPEG audio: %02x %02x %02x %02x, %zu bytes",
                 guest.c_str(), bytes[0], bytes[1], bytes[2], bytes.size() > 3 ? bytes[3] : 0,
                 bytes.size());
            return;
        }
        s.channel = dx_alloc_audio_channel();
        if (s.channel < 0) {
            s = Stream{};
            return;
        }
        s.alive = true;
        s.driver = arg(c, 0);
        log_once("mss32.stream", "mss32: first stream: %s, %u Hz, %u channel(s), %zu bytes",
                 guest.c_str(), s.source.rate(), s.source.channels(), bytes.size());
        set_eax(c, i + 1);
        return;
    }
}

// Keep one second of appended PCM ahead. Decoder EOF is not playback EOF:
// status stays playing until the host consumes the first play and all queues.
void stream_update(Stream &s) {
    if (!s.playing || s.paused)
        return;
    uint32_t ahead = s.source.rate() * s.source.channels() * 2;
    while (host_audio_queued_bytes(s.channel) < ahead) {
        if (s.pending.empty()) {
            if (!s.source.decode_next(s.pending)) {
                if (s.loops != 0 && s.remaining <= 1)
                    break;
                if (s.remaining > 1)
                    --s.remaining;
                s.source.seek_frames(0);
                if (!s.source.decode_next(s.pending))
                    break;
            }
            s.pending_pos = 0;
        }
        uint32_t bytes = (uint32_t)(s.pending.size() - s.pending_pos) * 2;
        int32_t taken = host_audio_queue(s.channel, s.pending.data() + s.pending_pos, bytes);
        if (taken <= 0)
            return;
        s.submitted += (uint32_t)taken;
        s.pending_pos += (uint32_t)taken / 2;
        if (s.pending_pos >= s.pending.size())
            s.pending.clear();
    }
    if (s.source.drained() && s.pending.empty() &&
        host_audio_played_bytes(s.channel) >= s.submitted)
        s.playing = false;
}

// Start with one decoded frame, then convert the channel so subsequent
// frames append without restarting playback. Starting again rewinds.
void ail_start_stream(X86 *c) {
    if (Stream *s = stream_for(arg(c, 0))) {
        host_audio_stop(s->channel);
        s->playing = false;
        s->pending.clear();
        s->source.seek_frames(0);
        s->remaining = s->loops;
        if (s->source.decode_next(s->pending)) {
            HostAudioPlay p{};
            p.channel = s->channel;
            p.pcm = s->pending.data();
            p.bytes = (uint32_t)s->pending.size() * 2;
            p.sample_rate = (int32_t)s->source.rate();
            p.channels = (int32_t)s->source.channels();
            p.bits = 16;
            spatial_update(s->spatial, s->driver);
            p.volume = std::max(-10000, stream_volume(*s));
            p.pan = stream_pan(*s);
            play_at_own_rate(p);
            s->submitted = p.bytes;
            s->pending.clear();
            s->playing = host_audio_stream(s->channel) >= 0;
            if (!s->playing)
                host_audio_stop(s->channel);
        }
    }
    set_eax(c, 0);
}

void ail_close_stream(X86 *c) {
    if (Stream *s = stream_for(arg(c, 0))) {
        host_audio_stop(s->channel);
        dx_free_audio_channel(s->channel);
        *s = Stream{};
    }
    set_eax(c, 0);
}

void ail_stream_status(X86 *c) {
    Stream *s = stream_for(arg(c, 0));
    if (s)
        stream_update(*s);
    set_eax(c, s && s->playing ? SMP_PLAYING : SMP_DONE);
}

void ail_set_stream_volume(X86 *c) {
    if (Stream *s = stream_for(arg(c, 0))) {
        s->volume = std::clamp((int32_t)arg(c, 1), 0, 127);
        stream_apply_volume(*s);
    }
    set_eax(c, 0);
}

void ail_stream_volume(X86 *c) {
    Stream *s = stream_for(arg(c, 0));
    set_eax(c, s ? (uint32_t)s->volume : 0);
}

void ail_set_stream_loop_count(X86 *c) {
    if (Stream *s = stream_for(arg(c, 0)))
        s->remaining = s->loops = arg(c, 1);
    set_eax(c, 0);
}

// Miles 7 levels are F32: arguments arrive as their bits, results return in
// ST(0) like any x87 function result.
float arg_f32(X86 *c, int i) {
    uint32_t bits = arg(c, i);
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}
void put_f32(uint32_t p, float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    if (p && gm_valid(p, 4))
        wr32(p, bits);
}
void put_s32(uint32_t p, uint32_t v) {
    if (p && gm_valid(p, 4))
        wr32(p, v);
}
int32_t level_to_volume(float level) {
    return std::clamp((int32_t)std::lround(level * 127.0f), 0, 127);
}

void ail_master_volume_level(X86 *c) {
    auto it = g_drivers.find(arg(c, 0));
    fpush(c, (it == g_drivers.end() ? 127 : it->second.master) / 127.0);
}
void ail_set_master_volume_level(X86 *c) {
    auto it = g_drivers.find(arg(c, 0));
    if (it != g_drivers.end())
        it->second.master = level_to_volume(arg_f32(c, 1));
    for (auto &s : g_samples)
        if (s.alive && s.channel >= 0 && s.driver == arg(c, 0))
            host_audio_set_volume(s.channel, std::max(-10000, sample_volume(s)));
    streams_apply_volume(arg(c, 0));
    set_eax(c, 0);
}

// AIL_speaker_configuration(dig, &physical, &logical, &falloff_power, &spec)
// returns the logical speakers' positions, three floats each. The host mixes
// stereo: left and right of a listener facing +Z.
uint32_t g_speakers = 0;
void ail_speaker_configuration(X86 *c) {
    if (!g_speakers || !heap_owns(g_speakers)) {
        g_speakers = heap_alloc(24, true);
        if (g_speakers) {
            put_f32(g_speakers, -1.0f);
            put_f32(g_speakers + 12, 1.0f);
        }
    }
    put_s32(arg(c, 1), 2);
    put_s32(arg(c, 2), 2);
    put_f32(arg(c, 3), 1.0f);
    put_s32(arg(c, 4), 2); // MSS_MC_STEREO
    set_eax(c, g_speakers);
}

void ail_set_listener_position(X86 *c) {
    auto it = g_drivers.find(arg(c, 0));
    if (it != g_drivers.end())
        it->second.listener = {arg_f32(c, 1), arg_f32(c, 2), arg_f32(c, 3)};
    set_eax(c, 0);
}
void ail_set_listener_orientation(X86 *c) {
    auto it = g_drivers.find(arg(c, 0));
    if (it != g_drivers.end()) {
        it->second.forward = {arg_f32(c, 1), arg_f32(c, 2), arg_f32(c, 3)};
        it->second.up = {arg_f32(c, 4), arg_f32(c, 5), arg_f32(c, 6)};
    }
    set_eax(c, 0);
}
Spatial *spatial_for(uint32_t handle) {
    if (Sample *s = sample_for(handle))
        return &s->spatial;
    Stream *s = stream_for_sample(handle);
    return s ? &s->spatial : nullptr;
}
void ail_set_sample_3d_position(X86 *c) {
    if (Spatial *s = spatial_for(arg(c, 0))) {
        s->enabled = true;
        s->position = {arg_f32(c, 1), arg_f32(c, 2), arg_f32(c, 3)};
    }
    set_eax(c, 0);
}
// AIL_set_sample_3D_distances(sample, max, min, auto_3D_wet_atten).
void ail_set_sample_3d_distances(X86 *c) {
    if (Spatial *s = spatial_for(arg(c, 0))) {
        s->max_distance = arg_f32(c, 1);
        s->min_distance = arg_f32(c, 2);
    }
    set_eax(c, 0);
}

// Stop pauses in Miles; resume plays again from the start, which is the
// nearest the host's one-shot submission allows.
void ail_stop_sample(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0)); s && s->channel >= 0) {
        host_audio_stop(s->channel);
        s->playing = s->starting = false;
    }
    set_eax(c, 0);
}
void ail_resume_sample(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0));
        s && s->channel >= 0 && s->wave.pcm_bytes && !s->playing) {
        if (!s->remaining)
            s->remaining = s->loops;
        sample_play(*s);
    }
    set_eax(c, 0);
}
void ail_sample_ms_position(X86 *c) {
    Sample *s = sample_for(arg(c, 0));
    uint32_t frame_bytes = s ? s->wave.channels * (s->wave.bits / 8u) : 0;
    uint32_t total = 0, current = 0;
    if (s && frame_bytes && s->wave.rate) {
        total = (uint32_t)((uint64_t)s->wave.pcm_bytes / frame_bytes * 1000 / s->wave.rate);
        uint64_t position = !s->playing   ? 0
                            : s->long_mp3 ? host_audio_played_bytes(s->channel)
                                          : host_audio_position(s->channel);
        current = (uint32_t)(position / frame_bytes * 1000 / s->wave.rate);
    }
    put_s32(arg(c, 1), total);
    put_s32(arg(c, 2), std::min(current, total));
    set_eax(c, 0);
}
void ail_sample_playback_rate(X86 *c) {
    Sample *s = sample_for(arg(c, 0));
    set_eax(c, s ? s->wave.rate : 0);
}
void ail_set_sample_playback_rate(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0)); s && arg(c, 1) && !s->long_mp3) {
        s->wave.rate = arg(c, 1);
        if (s->channel >= 0)
            host_audio_set_frequency(s->channel, s->wave.rate);
    }
    set_eax(c, 0);
}
void ail_sample_volume_pan(X86 *c) {
    Sample *s = sample_for(arg(c, 0));
    Stream *stream = s ? nullptr : stream_for_sample(arg(c, 0));
    put_f32(arg(c, 1), (s ? s->volume : stream ? stream->volume : 0) / 127.0f);
    put_f32(arg(c, 2), s ? s->pan / 127.0f : stream ? stream->pan / 127.0f : 0.5f);
    set_eax(c, 0);
}
void ail_set_sample_volume_pan(X86 *c) {
    if (Sample *s = sample_for(arg(c, 0))) {
        s->volume = level_to_volume(arg_f32(c, 1));
        s->pan = level_to_volume(arg_f32(c, 2));
        if (s->channel >= 0) {
            host_audio_set_volume(s->channel, std::max(-10000, sample_volume(*s)));
            host_audio_set_pan(s->channel, sample_pan(*s));
        }
    } else if (Stream *s = stream_for_sample(arg(c, 0))) {
        s->volume = level_to_volume(arg_f32(c, 1));
        s->pan = level_to_volume(arg_f32(c, 2));
        stream_apply_volume(*s);
        host_audio_set_pan(s->channel, stream_pan(*s));
    }
    set_eax(c, 0);
}

// A paused stream keeps its decoder position and stops feeding the channel;
// the host cannot hold queued PCM, so the channel is muted meanwhile.
void ail_pause_stream(X86 *c) {
    if (Stream *s = stream_for(arg(c, 0))) {
        s->paused = arg(c, 1) != 0;
        stream_apply_volume(*s);
    }
    set_eax(c, 0);
}
void ail_stream_ms_position(X86 *c) {
    Stream *s = stream_for(arg(c, 0));
    uint32_t total = 0, current = 0;
    if (s && s->source.rate()) {
        int64_t frames = s->source.duration_frames();
        total = frames > 0 ? (uint32_t)((uint64_t)frames * 1000 / s->source.rate()) : 0;
        uint32_t frame_bytes = s->source.channels() * 2;
        if (frame_bytes)
            current = (uint32_t)((uint64_t)host_audio_played_bytes(s->channel) / frame_bytes *
                                 1000 / s->source.rate());
        if (total)
            current %= total;
    }
    put_s32(arg(c, 1), total);
    put_s32(arg(c, 2), current);
    set_eax(c, 0);
}
// AIL_stream_info(stream, &datarate, &sndtype, &length, &memory).
void ail_stream_info(X86 *c) {
    Stream *s = stream_for(arg(c, 0));
    put_s32(arg(c, 1), s ? s->source.rate() * s->source.channels() * 2 : 0);
    put_s32(arg(c, 2), 0);
    put_s32(arg(c, 3), s && s->source.duration_frames() > 0
                           ? (uint32_t)s->source.duration_frames() * s->source.channels() * 2
                           : 0);
    put_s32(arg(c, 4), 0);
    set_eax(c, 0);
}
void ail_stream_sample_handle(X86 *c) {
    uint32_t stream = arg(c, 0);
    set_eax(c, stream_for(stream) ? STREAM_SAMPLE_BASE + stream : 0);
}

void ret0(X86 *c) {
    set_eax(c, 0);
}
void ret1(X86 *c) {
    set_eax(c, 1);
}
void ret_done(X86 *c) {
    set_eax(c, SMP_DONE);
}

#define AIL(name, bytes, fn) {"mss32.dll", "_AIL_" #name "@" #bytes, (bytes) / 4, fn}

const ImportShim g_mss32_shims[] = {
    AIL(startup, 0, ret1),
    AIL(set_redist_directory, 4, ail_redist),
    AIL(set_file_callbacks, 16, ail_set_file_callbacks),
    AIL(last_error, 0, ail_last_error),
    AIL(open_digital_driver, 16, ail_open_digital_driver),
    AIL(shutdown, 0, ret0),
    AIL(set_preference, 8, ail_preference),
    AIL(get_preference, 4, ail_get_preference),
    AIL(waveOutOpen, 16, ail_wave_open),
    AIL(waveOutClose, 4, ail_wave_close),
    AIL(digital_configuration, 16, ail_configuration),
    AIL(set_digital_master_volume, 8, ail_master_volume),
    AIL(set_named_sample_file, 20, ail_set_named_sample_file),
    AIL(mem_free_lock, 4, ail_mem_free_lock),
    AIL(file_read, 8, ail_file_read),
    AIL(allocate_sample_handle, 4, ail_allocate_sample_handle),
    AIL(release_sample_handle, 4, ail_release_sample_handle),
    AIL(init_sample, 4, ail_init_sample),
    AIL(set_sample_file, 12, ail_set_sample_file),
    AIL(start_sample, 4, ail_start_sample),
    AIL(end_sample, 4, ail_end_sample),
    AIL(sample_status, 4, ail_sample_status),
    AIL(set_sample_volume, 8, ail_set_sample_volume),
    AIL(set_sample_pan, 8, ail_set_sample_pan),
    AIL(set_sample_loop_count, 8, ail_set_sample_loop_count),
    AIL(sample_loop_count, 4, ail_sample_loop_count),
    AIL(set_sample_reverb, 16, ret0),
    AIL(open_stream, 12, ail_open_stream),
    AIL(start_stream, 4, ail_start_stream),
    AIL(close_stream, 4, ail_close_stream),
    AIL(stream_status, 4, ail_stream_status),
    AIL(set_stream_volume, 8, ail_set_stream_volume),
    AIL(stream_volume, 4, ail_stream_volume),
    AIL(set_stream_loop_count, 8, ail_set_stream_loop_count),
    AIL(enumerate_3D_providers, 12, ret0),
    AIL(open_3D_provider, 4, ret1),
    AIL(close_3D_provider, 4, ret0),
    AIL(set_3D_provider_preference, 12, ret0),
    AIL(3D_provider_attribute, 12, ret0),
    AIL(allocate_3D_sample_handle, 4, ret0),
    AIL(release_3D_sample_handle, 4, ret0),
    AIL(set_3D_sample_file, 8, ret0),
    AIL(start_3D_sample, 4, ret0),
    AIL(end_3D_sample, 4, ret0),
    AIL(3D_sample_status, 4, ret_done),
    AIL(set_3D_sample_volume, 8, ret0),
    AIL(set_3D_sample_loop_count, 8, ret0),
    AIL(set_3D_position, 16, ret0),
    AIL(set_3D_orientation, 28, ret0),
    AIL(3D_update_position, 8, ret0),
    // Miles 7 entries a game reaches through delay-load GetProcAddress.
    AIL(close_digital_driver, 4, ail_wave_close),
    AIL(digital_CPU_percent, 4, ret0),
    AIL(digital_master_volume_level, 4, ail_master_volume_level),
    AIL(set_digital_master_volume_level, 8, ail_set_master_volume_level),
    AIL(speaker_configuration, 20, ail_speaker_configuration),
    AIL(serve, 0, ret0),
    AIL(stop_sample, 4, ail_stop_sample),
    AIL(resume_sample, 4, ail_resume_sample),
    AIL(sample_ms_position, 12, ail_sample_ms_position),
    AIL(sample_playback_rate, 4, ail_sample_playback_rate),
    AIL(set_sample_playback_rate, 8, ail_set_sample_playback_rate),
    AIL(sample_volume_pan, 12, ail_sample_volume_pan),
    AIL(set_sample_volume_pan, 12, ail_set_sample_volume_pan),
    AIL(pause_stream, 8, ail_pause_stream),
    AIL(stream_ms_position, 12, ail_stream_ms_position),
    AIL(stream_info, 20, ail_stream_info),
    AIL(stream_sample_handle, 4, ail_stream_sample_handle),
    AIL(set_3D_distance_factor, 8, ret0),
    AIL(set_listener_3D_position, 16, ail_set_listener_position),
    AIL(set_listener_3D_orientation, 28, ail_set_listener_orientation),
    AIL(set_sample_3D_position, 16, ail_set_sample_3d_position),
    AIL(set_sample_3D_distances, 16, ail_set_sample_3d_distances),
};

} // namespace

void mss32_frame_pump(X86 *c) {
    if (!c)
        return;
    for (auto &s : g_samples)
        if (s.alive) {
            sample_spatialize(s);
            sample_update(s);
        }
    for (auto &s : g_streams)
        if (s.alive) {
            stream_spatialize(s);
            stream_update(s);
        }
}

void mss32_register() {
    static bool done = false;
    if (done)
        return;
    done = true;
    imports_register(g_mss32_shims, std::size(g_mss32_shims));
}
