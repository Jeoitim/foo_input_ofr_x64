#include <SDK/foobar2000.h>
#include <OptimFROG/OptimFROG.h>

#include <array>
#include <cstring>
#include <string>

DECLARE_COMPONENT_VERSION(
    "OptimFROG Decoder",
    "1.52.0",
    "Native 64-bit OptimFROG (.ofr / .ofs) input component for foobar2000 v2.x.\n"
    "Features: native x64 decoding, smoothed sliding-window dynamic VBR bitrate, fast seeking, APEv2 tags & embedded artwork.\n"
    "Powered by official OptimFROG SDK 5.100 (OptimFROG.dll)."
);

VALIDATE_COMPONENT_FILENAME("foo_input_ofr.dll");

namespace {

struct ofr_reader_ctx {
    service_ptr_t<file> file;
    abort_callback* abort = nullptr;
    bool eof = false;
    bool failed = false;
};

static condition_t ofr_cb_close(void* /*instance*/) {
    return C_TRUE;
}

static sInt32_t ofr_cb_read(void* instance, void* destBuffer, uInt32_t count) {
    auto* ctx = static_cast<ofr_reader_ctx*>(instance);
    if (!ctx || !ctx->file.is_valid() || !ctx->abort) return -1;
    try {
        t_size got = ctx->file->read(destBuffer, count, *ctx->abort);
        if (got < count) ctx->eof = true;
        return static_cast<sInt32_t>(got);
    } catch (...) {
        ctx->failed = true;
        return -1;
    }
}

static condition_t ofr_cb_eof(void* instance) {
    auto* ctx = static_cast<ofr_reader_ctx*>(instance);
    if (!ctx || !ctx->file.is_valid() || !ctx->abort) return C_TRUE;
    try {
        if (ctx->eof) return C_TRUE;
        t_filesize pos = ctx->file->get_position(*ctx->abort);
        t_filesize len = ctx->file->get_size(*ctx->abort);
        if (len != filesize_invalid && pos >= len) {
            ctx->eof = true;
            return C_TRUE;
        }
        return C_FALSE;
    } catch (...) {
        return C_TRUE;
    }
}

static condition_t ofr_cb_seekable(void* instance) {
    auto* ctx = static_cast<ofr_reader_ctx*>(instance);
    if (!ctx || !ctx->file.is_valid()) return C_FALSE;
    return ctx->file->can_seek() ? C_TRUE : C_FALSE;
}

static sInt64_t ofr_cb_length(void* instance) {
    auto* ctx = static_cast<ofr_reader_ctx*>(instance);
    if (!ctx || !ctx->file.is_valid() || !ctx->abort) return -1;
    try {
        t_filesize sz = ctx->file->get_size(*ctx->abort);
        return (sz == filesize_invalid) ? -1 : static_cast<sInt64_t>(sz);
    } catch (...) {
        return -1;
    }
}

static sInt64_t ofr_cb_getPos(void* instance) {
    auto* ctx = static_cast<ofr_reader_ctx*>(instance);
    if (!ctx || !ctx->file.is_valid() || !ctx->abort) return -1;
    try {
        return static_cast<sInt64_t>(ctx->file->get_position(*ctx->abort));
    } catch (...) {
        return -1;
    }
}

static condition_t ofr_cb_seek(void* instance, sInt64_t pos) {
    auto* ctx = static_cast<ofr_reader_ctx*>(instance);
    if (!ctx || !ctx->file.is_valid() || !ctx->abort || pos < 0) return C_FALSE;
    try {
        ctx->file->seek(static_cast<t_filesize>(pos), *ctx->abort);
        ctx->eof = false;
        return C_TRUE;
    } catch (...) {
        ctx->failed = true;
        return C_FALSE;
    }
}

static ReadInterface g_ofr_read_interface = {
    &ofr_cb_close,
    &ofr_cb_read,
    &ofr_cb_eof,
    &ofr_cb_seekable,
    &ofr_cb_length,
    &ofr_cb_getPos,
    &ofr_cb_seek
};

class input_ofr : public input_stubs {
public:
    input_ofr() = default;

    ~input_ofr() {
        close_decoder();
    }

    void open(service_ptr_t<file> p_filehint, const char* p_path, t_input_open_reason p_reason, abort_callback& p_abort) {
        m_file = p_filehint;
        input_open_file_helper(m_file, p_path, p_reason, p_abort);

        m_is_ofs = false;
        if (p_path) {
            const char* dot = std::strrchr(p_path, '.');
            if (dot && stricmp_utf8(dot, ".ofs") == 0) {
                m_is_ofs = true;
            }
        }

        if (p_reason == input_open_info_write) {
            // Validate file header before allowing tag writes, then close decoder handle
            open_decoder(p_abort);
            close_decoder();
            return;
        }

        open_decoder(p_abort);
    }

    void get_info(file_info& p_info, abort_callback& p_abort) {
        m_ctx.abort = &p_abort;
        if (!m_decoder_open) {
            open_decoder(p_abort);
        }

        // Read APEv2 / ID3v1 trailing tags if present, always restoring file position
        t_filesize saved_pos = m_file->get_position(p_abort);
        try {
            tag_processor::read_trailing(m_file, p_info, p_abort);
        } catch (const exception_io_data&) {
            // No tags found
        }
        m_file->seek(saved_pos, p_abort);
        m_ctx.eof = false;

        const double length_sec = (m_info.samplerate > 0 && m_info.noPoints > 0)
            ? static_cast<double>(m_info.noPoints) / static_cast<double>(m_info.samplerate)
            : (m_info.length_ms > 0 ? static_cast<double>(m_info.length_ms) / 1000.0 : 0.0);

        if (length_sec > 0.0) {
            p_info.set_length(length_sec);
        }

        p_info.info_set("codec", m_is_ofs ? "OptimFROG DualStream" : "OptimFROG");
        p_info.info_set("encoding", m_is_ofs ? "lossy" : "lossless");
        p_info.info_set_int("samplerate", m_info.samplerate);
        p_info.info_set_int("channels", m_info.channels);
        p_info.info_set_int("bitspersample", m_info.bitspersample);
        if (m_info.bitspersample >= 32) {
            p_info.info_set("bitspersample_extra", "fixed-point");
        }

        t_int64 bitrate = static_cast<t_int64>(m_info.bitrate);
        if (bitrate <= 0 && length_sec > 0.0) {
            t_filesize fsize = m_file->get_size(p_abort);
            if (fsize != filesize_invalid) {
                bitrate = static_cast<t_int64>((static_cast<double>(fsize) * 8.0 / length_sec + 500.0) / 1000.0);
            }
        }
        if (bitrate > 0) {
            p_info.info_set_bitrate(bitrate);
        }

        if (m_info.method && m_info.method[0] != '\0') {
            std::string prof = m_info.method;
            if (m_info.speedup && m_info.speedup[0] != '\0' && std::strcmp(m_info.speedup, "1x") != 0) {
                prof += " (";
                prof += m_info.speedup;
                prof += ")";
            }
            p_info.info_set("codec_profile", prof.c_str());
        }

        if (m_info.version > 0) {
            pfc::string8 tool = "OptimFROG ";
            tool << (m_info.version / 1000) << "." << pfc::format_uint(m_info.version % 1000, 3);
            p_info.info_set("tool", tool.c_str());
        }
    }

    t_filestats2 get_stats2(unsigned f, abort_callback& a) {
        return m_file->get_stats2_(f, a);
    }

    t_filestats get_file_stats(abort_callback& p_abort) {
        return m_file->get_stats(p_abort);
    }

    void decode_initialize(unsigned /*p_flags*/, abort_callback& p_abort) {
        // Always reopen cleanly from offset 0 so decoder state and file position are 100% synchronized
        close_decoder();
        open_decoder(p_abort);
        reset_dynamic_bitrate(p_abort);
    }

    bool decode_run(audio_chunk& p_chunk, abort_callback& p_abort) {
        p_abort.check();
        if (!m_decoder_open) return false;

        m_ctx.abort = &p_abort;
        m_ctx.failed = false;

        constexpr uInt32_t block_points = 1024;
        const uInt32_t bytes_per_sample = m_info.bitspersample / 8;
        if (bytes_per_sample == 0 || m_info.channels == 0) return false;

        const size_t bytes_per_frame = static_cast<size_t>(bytes_per_sample) * m_info.channels;
        m_pcm_buf.set_size(static_cast<size_t>(block_points) * bytes_per_frame);

        sInt32_t points_read = OptimFROG_read(m_decoder, m_pcm_buf.get_ptr(), block_points, C_FALSE);
        p_abort.check();

        if (points_read < 0) {
            throw exception_io_data("OptimFROG decoding error");
        }
        if (points_read == 0) {
            return false;
        }

        // Track consumed compressed bytes vs decoded samples using a 2-second sliding window
        // (~8 x 0.25s buckets) + light EMA smoothing to eliminate 16 KiB read-buffer quantization steps.
        m_dyn_samples += static_cast<t_uint64>(points_read);
        if (m_info.samplerate > 0 && m_dyn_samples >= (m_info.samplerate / 4)) {
            t_filesize cur_pos = m_file->get_position(p_abort);
            t_uint64 delta_bytes = (cur_pos >= m_dyn_last_pos) ? (cur_pos - m_dyn_last_pos) : 0;
            m_dyn_last_pos = cur_pos;

            m_dyn_ring[m_dyn_ring_idx] = { delta_bytes, m_dyn_samples };
            m_dyn_ring_idx = (m_dyn_ring_idx + 1) % kDynWindowSlots;
            if (m_dyn_ring_count < kDynWindowSlots) {
                ++m_dyn_ring_count;
            }
            m_dyn_samples = 0;

            t_uint64 sum_bytes = 0;
            t_uint64 sum_samples = 0;
            for (size_t i = 0; i < m_dyn_ring_count; ++i) {
                sum_bytes += m_dyn_ring[i].bytes;
                sum_samples += m_dyn_ring[i].samples;
            }
            if (sum_bytes > 0 && sum_samples > 0) {
                const double sec = static_cast<double>(sum_samples) / static_cast<double>(m_info.samplerate);
                const double win_kbps = (static_cast<double>(sum_bytes) * 8.0 / sec) / 1000.0;
                if (m_dyn_ema_kbps <= 0.0) {
                    m_dyn_ema_kbps = win_kbps;
                } else {
                    m_dyn_ema_kbps = 0.65 * m_dyn_ema_kbps + 0.35 * win_kbps;
                }
                const t_int64 rounded = static_cast<t_int64>(m_dyn_ema_kbps + 0.5);
                if (rounded > 0) {
                    m_dyn_bitrate = rounded;
                    m_dyn_dirty = true;
                }
            }
        }

        const size_t total_bytes = static_cast<size_t>(points_read) * bytes_per_frame;
        const unsigned ch_mask = audio_chunk::g_guess_channel_config(m_info.channels);

        if (m_info.bitspersample == 8 && !m_is_unsigned_8bit) {
            // set_data_fixedpoint uses WAV convention (8-bit unsigned); convert signed 8-bit if needed
            t_uint8* ptr = m_pcm_buf.get_ptr();
            for (size_t i = 0; i < total_bytes; ++i) {
                ptr[i] = static_cast<t_uint8>(ptr[i] ^ 0x80);
            }
        }

        p_chunk.set_data_fixedpoint(
            m_pcm_buf.get_ptr(),
            total_bytes,
            m_info.samplerate,
            m_info.channels,
            m_info.bitspersample,
            ch_mask
        );
        return true;
    }

    void decode_seek(double p_seconds, abort_callback& p_abort) {
        p_abort.check();
        if (!m_decoder_open) {
            open_decoder(p_abort);
        }
        m_ctx.abort = &p_abort;
        if (!OptimFROG_seekable(m_decoder)) {
            throw exception_io_object_not_seekable();
        }
        sInt64_t target = static_cast<sInt64_t>(audio_math::time_to_samples(p_seconds, m_info.samplerate));
        if (target < 0) target = 0;
        if (m_info.noPoints > 0 && target > m_info.noPoints) target = m_info.noPoints;
        if (!OptimFROG_seekPoint(m_decoder, target)) {
            throw exception_io_data("OptimFROG seek failed");
        }
        reset_dynamic_bitrate(p_abort);
    }

    bool decode_can_seek() {
        return m_decoder_open && (OptimFROG_seekable(m_decoder) != C_FALSE);
    }

    bool decode_get_dynamic_info(file_info& p_out, double& p_timestamp_delta) {
        if (!m_dyn_dirty || m_dyn_bitrate <= 0) {
            return false;
        }
        p_out.info_set_bitrate_vbr(m_dyn_bitrate);
        p_timestamp_delta = 0.0;
        m_dyn_dirty = false;
        return true;
    }
    bool decode_get_dynamic_info_track(file_info& /*p_out*/, double& /*p_timestamp_delta*/) { return false; }
    void decode_on_idle(abort_callback& p_abort) { m_file->on_idle(p_abort); }

    void retag(const file_info& p_info, abort_callback& p_abort) {
        close_decoder();
        tag_processor::write_apev2(m_file, p_info, p_abort);
    }

    void remove_tags(abort_callback& p_abort) {
        close_decoder();
        tag_processor::remove_trailing(m_file, p_abort);
    }

    static bool g_is_our_content_type(const char* /*p_content_type*/) { return false; }

    static bool g_is_our_path(const char* /*p_path*/, const char* p_extension) {
        return stricmp_utf8(p_extension, "ofr") == 0 || stricmp_utf8(p_extension, "ofs") == 0;
    }

    static const char* g_get_name() { return "OptimFROG Decoder"; }

    static const GUID g_get_guid() {
        static const GUID guid_input_ofr = {
            0x7e4c9a12, 0x3b8f, 0x4d5e, { 0x91, 0x2a, 0x6c, 0x44, 0x8f, 0x0e, 0x51, 0xb7 }
        };
        return guid_input_ofr;
    }

private:
    void open_decoder(abort_callback& p_abort) {
        close_decoder();
        m_file->seek(0, p_abort);
        m_ctx.file = m_file;
        m_ctx.abort = &p_abort;
        m_ctx.eof = false;
        m_ctx.failed = false;

        m_decoder = OptimFROG_createInstance();
        if (!m_decoder) {
            throw std::bad_alloc();
        }
        if (!OptimFROG_openExt(m_decoder, &g_ofr_read_interface, &m_ctx, C_FALSE)) {
            OptimFROG_destroyInstance(m_decoder);
            m_decoder = nullptr;
            throw exception_io_unsupported_format();
        }
        std::memset(&m_info, 0, sizeof(m_info));
        if (!OptimFROG_getInfo(m_decoder, &m_info)) {
            OptimFROG_close(m_decoder);
            OptimFROG_destroyInstance(m_decoder);
            m_decoder = nullptr;
            throw exception_io_data("Failed to query OptimFROG stream info");
        }
        m_is_unsigned_8bit = (m_info.sampleType && std::strncmp(m_info.sampleType, "UINT8", 5) == 0);
        m_decoder_open = true;
    }

    void close_decoder() {
        if (m_decoder) {
            if (m_decoder_open) {
                OptimFROG_close(m_decoder);
                m_decoder_open = false;
            }
            OptimFROG_destroyInstance(m_decoder);
            m_decoder = nullptr;
        }
    }

    void reset_dynamic_bitrate(abort_callback& p_abort) {
        m_dyn_last_pos = m_file.is_valid() ? m_file->get_position(p_abort) : 0;
        m_dyn_samples = 0;
        m_dyn_ring_idx = 0;
        m_dyn_ring_count = 0;
        m_dyn_ema_kbps = 0.0;
        m_dyn_bitrate = 0;
        m_dyn_dirty = false;
    }

    struct dyn_bucket {
        t_uint64 bytes = 0;
        t_uint64 samples = 0;
    };
    static constexpr size_t kDynWindowSlots = 8;

    service_ptr_t<file> m_file;
    ofr_reader_ctx m_ctx;
    void* m_decoder = nullptr;
    bool m_decoder_open = false;
    bool m_is_ofs = false;
    bool m_is_unsigned_8bit = false;
    OptimFROG_Info m_info = {};
    pfc::array_t<t_uint8> m_pcm_buf;
    t_filesize m_dyn_last_pos = 0;
    t_uint64 m_dyn_samples = 0;
    std::array<dyn_bucket, kDynWindowSlots> m_dyn_ring = {};
    size_t m_dyn_ring_idx = 0;
    size_t m_dyn_ring_count = 0;
    double m_dyn_ema_kbps = 0.0;
    t_int64 m_dyn_bitrate = 0;
    bool m_dyn_dirty = false;
};

static input_singletrack_factory_t<input_ofr> g_input_ofr_factory;

class album_art_extractor_ofr : public album_art_extractor_v2 {
public:
    bool is_our_path(const char* /*p_path*/, const char* p_extension) override {
        return input_ofr::g_is_our_path(nullptr, p_extension);
    }

    album_art_extractor_instance_ptr open(file_ptr p_filehint, const char* p_path, abort_callback& p_abort) override {
        file_ptr f = p_filehint;
        if (f.is_empty()) {
            filesystem::g_open_read(f, p_path, p_abort);
        }
        return tag_processor_album_art_utils::get()->open(f, p_abort);
    }

    GUID get_guid() override {
        return input_ofr::g_get_guid();
    }
};

class album_art_editor_ofr : public album_art_editor_v2 {
public:
    bool is_our_path(const char* /*p_path*/, const char* p_extension) override {
        return input_ofr::g_is_our_path(nullptr, p_extension);
    }

    album_art_editor_instance_ptr open(file_ptr p_filehint, const char* p_path, abort_callback& p_abort) override {
        file_ptr f = p_filehint;
        if (f.is_empty()) {
            filesystem::g_open(f, p_path, filesystem::open_mode_write_existing, p_abort);
        }
        return tag_processor_album_art_utils::get()->edit(f, p_abort);
    }

    GUID get_guid() override {
        return input_ofr::g_get_guid();
    }
};

static service_factory_single_t<album_art_extractor_ofr> g_album_art_extractor_ofr_factory;
static service_factory_single_t<album_art_editor_ofr> g_album_art_editor_ofr_factory;

DECLARE_FILE_TYPE("OptimFROG files", "*.OFR;*.OFS");

} // namespace
