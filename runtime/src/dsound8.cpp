#include "lfs/dsound8.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"
#include "lfs/win32.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace lfs {

DirectSound8Backend::DirectSound8Backend(GuestMemory& mem, ThunkTable& thunks, Win32State& win32)
    : mem_(mem), thunks_(thunks), win32_(win32) {}

DirectSound8Backend::~DirectSound8Backend() {
    shutdown();
}

void DirectSound8Backend::shutdown() {
    mixer_running_.store(false);
    if (mixer_thread_.joinable()) mixer_thread_.join();
}

uint32_t DirectSound8Backend::build_vtable(
    const std::string& name,
    const std::vector<std::tuple<std::string, uint16_t, std::function<void(ThunkCall&)>, bool>>& methods) {
    uint32_t vt = mem_.alloc_com(static_cast<uint32_t>(methods.size() * 4), 16);
    for (size_t i = 0; i < methods.size(); ++i) {
        const auto& [mname, nargs, fn, cb] = methods[i];
        uint32_t thunk = thunks_.register_thunk("COM::" + name + "::" + mname, nargs, fn, cb);
        mem_.write<uint32_t>(vt + static_cast<uint32_t>(i * 4), thunk);
    }
    return vt;
}

uint32_t DirectSound8Backend::alloc_com_obj(uint32_t vtable_va, uint32_t host_id) {
    uint32_t va = mem_.alloc_com(8, 8);
    mem_.write<uint32_t>(va + 0, vtable_va);
    mem_.write<uint32_t>(va + 4, host_id);
    return va;
}

void DirectSound8Backend::mix_audio(int16_t* out_stereo, size_t frame_count) {
    constexpr double OUT_RATE = 44100.0;
    size_t samples = frame_count * 2;
    if (mix_accum_.size() < samples) {
        mix_accum_.resize(samples, 0.0f);
    } else {
        std::fill_n(mix_accum_.data(), samples, 0.0f);
    }
    float* accum = mix_accum_.data();

    std::lock_guard<std::mutex> lock(mtx_);
    for (auto& kv : buffers_) {
        DsBufferObj& b = *kv.second;
        if (b.is_primary || !b.playing || !b.guest_pcm_va || b.pcm_bytes == 0) continue;

        uint32_t bytes_per_frame = std::max<uint32_t>(1, b.channels * (b.bits_per_sample / 8));
        uint32_t total_frames = b.pcm_bytes / bytes_per_frame;
        if (total_frames == 0) continue;

        const uint8_t* pcm = static_cast<const uint8_t*>(mem_.to_host(b.guest_pcm_va, b.pcm_bytes));
        if (!pcm) continue;

        // DirectSound volume: hundredths of dB (0 = 1.0, -10000 = silence)
        float gain = (b.volume_mb <= -9900) ? 0.0f : std::pow(10.0f, static_cast<float>(b.volume_mb) / 2000.0f);
        float pan = std::clamp(static_cast<float>(b.pan_mb) / 10000.0f, -1.0f, 1.0f);
        float gl = gain * (pan > 0.0f ? (1.0f - pan) : 1.0f);
        float gr = gain * (pan < 0.0f ? (1.0f + pan) : 1.0f);

        double step = static_cast<double>(b.freq_hz ? b.freq_hz : b.sample_rate) / OUT_RATE;
        for (size_t i = 0; i < frame_count; ++i) {
            uint32_t idx = static_cast<uint32_t>(b.play_pos_frames);
            if (idx >= total_frames) {
                if (b.looping) {
                    b.play_pos_frames = std::fmod(b.play_pos_frames, static_cast<double>(total_frames));
                    idx = static_cast<uint32_t>(b.play_pos_frames);
                } else {
                    b.playing = false;
                    b.play_pos_frames = 0.0;
                    break;
                }
            }
            float sl = 0.0f, sr = 0.0f;
            if (b.bits_per_sample == 16) {
                const auto* s16 = reinterpret_cast<const int16_t*>(pcm);
                if (b.channels >= 2) {
                    sl = s16[idx * 2] / 32768.0f;
                    sr = s16[idx * 2 + 1] / 32768.0f;
                } else {
                    sl = sr = s16[idx] / 32768.0f;
                }
            } else {
                float s = (static_cast<int>(pcm[idx * b.channels]) - 128) / 128.0f;
                sl = sr = s;
            }
            accum[i * 2 + 0] += sl * gl;
            accum[i * 2 + 1] += sr * gr;
            b.play_pos_frames += step;
        }
    }

    for (size_t i = 0; i < frame_count * 2; ++i) {
        float v = std::clamp(accum[i], -1.0f, 1.0f);
        out_stereo[i] = static_cast<int16_t>(v * 32767.0f);
    }
}

bool DirectSound8Backend::init() {
    mix_accum_.assign(4096 * 2, 0.0f);
    using M = std::tuple<std::string, uint16_t, std::function<void(ThunkCall&)>, bool>;
    auto ok = [](ThunkCall& c) { c.set_ret(0); };
    auto ref1 = [](ThunkCall& c) { c.set_ret(1); };

    auto get_buf = [this](uint32_t obj_va) -> DsBufferObj* {
        uint32_t id = mem_.read<uint32_t>(obj_va + 4);
        auto it = buffers_.find(id);
        return it != buffers_.end() ? it->second.get() : nullptr;
    };

    // --- IDirectSoundBuffer / IDirectSoundBuffer8 (24 methods) ---
    vt_buf_ = build_vtable("IDirectSoundBuffer", {
        M{"QueryInterface", 3, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            uint32_t self_va = c.arg(0);
            uint32_t ppv = c.arg(2);
            if (!ppv) { c.set_ret(0x80004003u); return; } // E_POINTER
            if (DsBufferObj* b = get_buf(self_va)) ++b->refcount;
            c.mem.write<uint32_t>(ppv, self_va);
            c.set_ret(0);
        }, false},
        M{"AddRef", 1, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            uint32_t rc = 1;
            if (DsBufferObj* b = get_buf(c.arg(0))) rc = ++b->refcount;
            c.set_ret(rc);
        }, false},
        M{"Release", 1, [this](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            uint32_t id = mem_.read<uint32_t>(c.arg(0) + 4);
            auto it = buffers_.find(id);
            if (it != buffers_.end()) {
                if (it->second->refcount > 1) {
                    --it->second->refcount;
                    c.set_ret(it->second->refcount);
                    return;
                }
                if (it->second->guest_pcm_va) mem_.heap_free(it->second->guest_pcm_va);
                buffers_.erase(it);
            }
            c.set_ret(0);
        }, false},
        M{"GetCaps", 2, [this, get_buf](ThunkCall& c) { // 3: DSBCAPS (20 bytes)
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            uint32_t dst = c.arg(1);
            if (b && dst && c.mem.to_host(dst, 20)) {
                c.mem.write<uint32_t>(dst + 0, 20);
                c.mem.write<uint32_t>(dst + 4, 0x000000E0); // CTRL freq/pan/vol
                c.mem.write<uint32_t>(dst + 8, b->pcm_bytes);
                c.mem.write<uint32_t>(dst + 12, 0);
                c.mem.write<uint32_t>(dst + 16, 0);
            }
            c.set_ret(0);
        }, false},
        M{"GetCurrentPosition", 3, [this, get_buf](ThunkCall& c) { // 4
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            uint32_t byte_pos = 0;
            if (b && b->pcm_bytes > 0) {
                uint32_t bpf = std::max<uint32_t>(1, b->channels * (b->bits_per_sample / 8));
                byte_pos = (static_cast<uint32_t>(b->play_pos_frames) * bpf) % b->pcm_bytes;
            }
            if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), byte_pos);
            if (c.arg(2)) c.mem.write<uint32_t>(c.arg(2), (byte_pos + 1024) % std::max<uint32_t>(1, b ? b->pcm_bytes : 1));
            c.set_ret(0);
        }, false},
        M{"GetFormat", 4, [this, get_buf](ThunkCall& c) { // 5
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            uint32_t dst = c.arg(1);
            if (b && dst && c.mem.to_host(dst, 18)) {
                uint16_t align = static_cast<uint16_t>(b->channels * (b->bits_per_sample / 8));
                c.mem.write<uint16_t>(dst + 0, 1); // WAVE_FORMAT_PCM
                c.mem.write<uint16_t>(dst + 2, static_cast<uint16_t>(b->channels));
                c.mem.write<uint32_t>(dst + 4, b->sample_rate);
                c.mem.write<uint32_t>(dst + 8, b->sample_rate * align);
                c.mem.write<uint16_t>(dst + 12, align);
                c.mem.write<uint16_t>(dst + 14, static_cast<uint16_t>(b->bits_per_sample));
                c.mem.write<uint16_t>(dst + 16, 0);
            }
            if (c.arg(3)) c.mem.write<uint32_t>(c.arg(3), 18);
            c.set_ret(0);
        }, false},
        M{"GetVolume", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            if (b && c.arg(1)) c.mem.write<int32_t>(c.arg(1), b->volume_mb);
            c.set_ret(0);
        }, false},
        M{"GetPan", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            if (b && c.arg(1)) c.mem.write<int32_t>(c.arg(1), b->pan_mb);
            c.set_ret(0);
        }, false},
        M{"GetFrequency", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            if (b && c.arg(1)) c.mem.write<uint32_t>(c.arg(1), b->freq_hz);
            c.set_ret(0);
        }, false},
        M{"GetStatus", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            uint32_t st = 0;
            if (b && b->playing) st |= 1 | (b->looping ? 4 : 0);
            if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), st);
            c.set_ret(0);
        }, false},
        M{"Initialize", 3, ok, false},
        M{"Lock", 8, [this, get_buf](ThunkCall& c) { // 11: (this, offset, bytes, pp1, pcb1, pp2, pcb2, flags)
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            if (!b || !b->guest_pcm_va) { c.set_ret(0x80070057u); return; }
            uint32_t off = c.arg(1) % std::max<uint32_t>(1, b->pcm_bytes);
            uint32_t bytes = c.arg(2);
            if (c.arg(7) & 2) bytes = b->pcm_bytes; // DSBLOCK_ENTIREBUFFER
            uint32_t part1 = std::min(bytes, b->pcm_bytes - off);
            uint32_t part2 = (bytes > part1) ? std::min(bytes - part1, off) : 0;
            if (c.arg(3)) c.mem.write<uint32_t>(c.arg(3), b->guest_pcm_va + off);
            if (c.arg(4)) c.mem.write<uint32_t>(c.arg(4), part1);
            if (c.arg(5)) c.mem.write<uint32_t>(c.arg(5), part2 ? b->guest_pcm_va : 0);
            if (c.arg(6)) c.mem.write<uint32_t>(c.arg(6), part2);
            c.set_ret(0);
        }, false},
        M{"Play", 4, [this, get_buf](ThunkCall& c) { // 12
            std::lock_guard<std::mutex> lock(mtx_);
            if (DsBufferObj* b = get_buf(c.arg(0))) {
                b->playing = true;
                b->looping = (c.arg(3) & 1) != 0;
            }
            c.set_ret(0);
        }, false},
        M{"SetCurrentPosition", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            if (DsBufferObj* b = get_buf(c.arg(0))) {
                uint32_t bpf = std::max<uint32_t>(1, b->channels * (b->bits_per_sample / 8));
                b->play_pos_frames = static_cast<double>(c.arg(1) / bpf);
            }
            c.set_ret(0);
        }, false},
        M{"SetFormat", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* b = get_buf(c.arg(0));
            uint32_t wf = c.arg(1);
            if (b && wf && c.mem.to_host(wf, 16)) {
                b->channels = std::max<uint32_t>(1, c.mem.read<uint16_t>(wf + 2));
                b->sample_rate = std::max<uint32_t>(8000, c.mem.read<uint32_t>(wf + 4));
                b->bits_per_sample = std::max<uint32_t>(8, c.mem.read<uint16_t>(wf + 14));
                b->freq_hz = b->sample_rate;
            }
            c.set_ret(0);
        }, false},
        M{"SetVolume", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            if (DsBufferObj* b = get_buf(c.arg(0))) b->volume_mb = static_cast<int32_t>(c.arg(1));
            c.set_ret(0);
        }, false},
        M{"SetPan", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            if (DsBufferObj* b = get_buf(c.arg(0))) b->pan_mb = static_cast<int32_t>(c.arg(1));
            c.set_ret(0);
        }, false},
        M{"SetFrequency", 2, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            if (DsBufferObj* b = get_buf(c.arg(0))) {
                uint32_t f = c.arg(1);
                b->freq_hz = (f == 0) ? b->sample_rate : f;
            }
            c.set_ret(0);
        }, false},
        M{"Stop", 1, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            if (DsBufferObj* b = get_buf(c.arg(0))) b->playing = false;
            c.set_ret(0);
        }, false},
        M{"Unlock", 5, ok, false},
        M{"Restore", 1, ok, false},
        // IDirectSoundBuffer8 extensions (slots 21..23)
        M{"SetFX", 4, ok, false},
        M{"AcquireResources", 4, ok, false},
        M{"GetObjectInPath", 5, [](ThunkCall& c) { c.set_ret(0x88780032u); }, false}, // DSERR_OBJECTNOTFOUND
    });

    // --- IDirectSound8 (12 methods) ---
    vt_ds8_ = build_vtable("IDirectSound8", {
        M{"QueryInterface", 3, [](ThunkCall& c) {
            if (!c.arg(2)) { c.set_ret(0x80004003u); return; }
            c.mem.write<uint32_t>(c.arg(2), c.arg(0));
            c.set_ret(0);
        }, false},
        M{"AddRef", 1, ref1, false},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }, false},
        M{"CreateSoundBuffer", 4, [this](ThunkCall& c) { // 3: (this, lpcDSBufferDesc, lplpDSBuffer, pUnkOuter)
            uint32_t desc = c.arg(1), pp_buf = c.arg(2);
            uint32_t flags = c.mem.read<uint32_t>(desc + 4);
            uint32_t bytes = c.mem.read<uint32_t>(desc + 8);
            uint32_t wf_va = c.mem.read<uint32_t>(desc + 16);

            auto b = std::make_unique<DsBufferObj>();
            b->id = next_id_++;
            b->is_primary = (flags & 1) != 0; // DSBCAPS_PRIMARYBUFFER
            if (wf_va && c.mem.to_host(wf_va, 16)) {
                b->channels = std::max<uint32_t>(1, c.mem.read<uint16_t>(wf_va + 2));
                b->sample_rate = std::max<uint32_t>(8000, c.mem.read<uint32_t>(wf_va + 4));
                b->bits_per_sample = std::max<uint32_t>(8, c.mem.read<uint16_t>(wf_va + 14));
                b->freq_hz = b->sample_rate;
            }
            b->pcm_bytes = b->is_primary ? 0 : std::max<uint32_t>(bytes, 1024);
            if (b->pcm_bytes > 0) b->guest_pcm_va = mem_.heap_alloc(b->pcm_bytes, true);
            b->guest_va = alloc_com_obj(vt_buf_, b->id);
            uint32_t va = b->guest_va;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                buffers_[b->id] = std::move(b);
            }
            if (pp_buf) c.mem.write<uint32_t>(pp_buf, va);
            c.set_ret(0);
        }, false},
        M{"GetCaps", 2, [](ThunkCall& c) { // 4: DSCAPS (96 bytes)
            uint32_t dst = c.arg(1);
            if (dst && c.mem.to_host(dst, 96)) {
                std::memset(c.mem.to_host(dst, 96), 0, 96);
                c.mem.write<uint32_t>(dst + 0, 96);
                c.mem.write<uint32_t>(dst + 4, 0x00000F1F);
                c.mem.write<uint32_t>(dst + 8, 8000);
                c.mem.write<uint32_t>(dst + 12, 96000);
                c.mem.write<uint32_t>(dst + 16, 1);
                c.mem.write<uint32_t>(dst + 20, 64);
            }
            c.set_ret(0);
        }, false},
        M{"DuplicateSoundBuffer", 3, [this, get_buf](ThunkCall& c) {
            std::lock_guard<std::mutex> lock(mtx_);
            DsBufferObj* orig = get_buf(c.arg(1));
            if (!orig) { c.set_ret(0x80070057u); return; }
            auto b = std::make_unique<DsBufferObj>(*orig);
            b->id = next_id_++;
            b->refcount = 1;
            b->playing = false;
            b->play_pos_frames = 0.0;
            if (orig->pcm_bytes > 0 && orig->guest_pcm_va) {
                b->guest_pcm_va = mem_.heap_alloc(orig->pcm_bytes, false);
                std::memcpy(mem_.to_host(b->guest_pcm_va, orig->pcm_bytes),
                            mem_.to_host(orig->guest_pcm_va, orig->pcm_bytes), orig->pcm_bytes);
            }
            b->guest_va = alloc_com_obj(vt_buf_, b->id);
            if (c.arg(2)) c.mem.write<uint32_t>(c.arg(2), b->guest_va);
            buffers_[b->id] = std::move(b);
            c.set_ret(0);
        }, false},
        M{"SetCooperativeLevel", 3, ok, false},
        M{"Compact", 1, ok, false},
        M{"GetSpeakerConfig", 2, [](ThunkCall& c) { if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), 6); c.set_ret(0); }, false},
        M{"SetSpeakerConfig", 2, ok, false},
        M{"Initialize", 2, ok, false},
        M{"VerifyCertification", 2, ok, false},
    });

    ds8_obj_va_ = alloc_com_obj(vt_ds8_, 1);

    // DSOUND.DLL ordinal 2 = DirectSoundEnumerateA(lpDSEnumCallback, lpContext)
    thunks_.register_thunk(make_ordinal_key("DSOUND.DLL", 2), 2, [this](ThunkCall& c) {
        uint32_t cb_fn = c.arg(0), ctx = c.arg(1);
        if (cb_fn) {
            uint32_t desc = mem_.heap_alloc(64);
            uint32_t mod = mem_.heap_alloc(64);
            mem_.write_cstr(desc, "LFS Android AAudio", 64);
            mem_.write_cstr(mod, "aaudio", 64);
            c.cpu.call_stdcall(cb_fn, {0, desc, mod, ctx});
            mem_.heap_free(desc);
            mem_.heap_free(mod);
        }
        c.set_ret(0);
    }, /*may_callback=*/true);

    // DSOUND.DLL ordinal 11 = DirectSoundCreate8(lpcGuidDevice, ppDS8, pUnkOuter)
    thunks_.register_thunk(make_ordinal_key("DSOUND.DLL", 11), 3, [this](ThunkCall& c) {
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), ds8_obj_va_);
        std::fprintf(stderr, "[DSOUND8] DirectSoundCreate8 -> 0x%08x\n", ds8_obj_va_);
        if (win32_.platform().init_audio) win32_.platform().init_audio(44100, 2);
        c.set_ret(0);
    });

    // Optional background mixer thread if platform supplies push_audio
    if (win32_.platform().push_audio) {
        mixer_running_.store(true);
        mixer_thread_ = std::thread([this]() {
            constexpr size_t FRAMES = 512; // ~11.6 ms chunks at 44.1 kHz
            std::vector<int16_t> buf(FRAMES * 2);
            while (mixer_running_.load()) {
                mix_audio(buf.data(), FRAMES);
                win32_.platform().push_audio(buf.data(), FRAMES);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
    }

    return true;
}

} // namespace lfs
