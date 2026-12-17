#include "lfs/nsis_extract.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <unistd.h>
#include <utime.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>

extern "C" {
#include "lzma/LzmaDec.h"
}

namespace lfs::nsis {

namespace {

// ---- small helpers ---------------------------------------------------------

inline uint32_t Get32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline uint32_t Get16(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8); }

constexpr uint32_t kCmdSize = 28;  // opcode + 6 params
constexpr uint32_t kEwCreateDir = 11;
constexpr uint32_t kEwExtractFile = 20;
constexpr uint32_t kEwAssignVar = 25;
constexpr uint32_t kVarInstDir = 21;
constexpr uint32_t kVarOutDir = 22;
constexpr uint32_t kVarSpecOutDir = 31;  // $_OUTDIR (NSIS 2.26+)

enum class Mode { Nsis2Ansi, Nsis3Ansi, Nsis3Unicode };

struct Tok {
    enum Kind : uint8_t { Char, Var, Shell, Lang } kind = Char;
    uint32_t v = 0;
};

void AppendUtf8(std::string& s, uint32_t c) {
    if (c < 0x80) {
        s += char(c);
    } else if (c < 0x800) {
        s += char(0xC0 | (c >> 6));
        s += char(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        s += char(0xE0 | (c >> 12));
        s += char(0x80 | ((c >> 6) & 0x3F));
        s += char(0x80 | (c & 0x3F));
    } else {
        s += char(0xF0 | (c >> 18));
        s += char(0x80 | ((c >> 12) & 0x3F));
        s += char(0x80 | ((c >> 6) & 0x3F));
        s += char(0x80 | (c & 0x3F));
    }
}

struct StringTable {
    const uint8_t* data = nullptr;
    size_t bytes = 0;
    Mode mode = Mode::Nsis2Ansi;
    uint32_t NumChars() const { return mode == Mode::Nsis3Unicode ? uint32_t(bytes / 2) : uint32_t(bytes); }
};

// Tokenise the NSIS string at character offset `off`.
bool Tokenize(const StringTable& st, uint32_t off, std::vector<Tok>* out) {
    out->clear();
    if (off >= st.NumChars()) return false;
    auto num = [](uint32_t c0, uint32_t c1) { return (c0 & 0x7F) | ((c1 & 0x7F) << 7); };
    if (st.mode == Mode::Nsis3Unicode) {
        const uint8_t* p = st.data + size_t(off) * 2;
        const uint8_t* e = st.data + st.bytes;
        for (;;) {
            if (p + 2 > e) return false;
            uint32_t c = Get16(p);
            p += 2;
            if (c == 0) return true;
            if (c <= 4) {
                if (p + 2 > e) return false;
                uint32_t n = Get16(p);
                p += 2;
                if (n == 0) return true;
                if (c == 4) {
                    out->push_back({Tok::Char, n});
                } else if (c == 2) {
                    out->push_back({Tok::Shell, n});
                } else if (c == 3) {
                    out->push_back({Tok::Var, (n & 0x7F) | (((n >> 8) & 0x7F) << 7)});
                } else {
                    out->push_back({Tok::Lang, (n & 0x7F) | (((n >> 8) & 0x7F) << 7)});
                }
                continue;
            }
            if (c >= 0xD800 && c < 0xDC00 && p + 2 <= e) {
                uint32_t lo = Get16(p);
                if (lo >= 0xDC00 && lo < 0xE000) {
                    p += 2;
                    c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                }
            }
            out->push_back({Tok::Char, c});
        }
    }
    const uint8_t* p = st.data + off;
    const uint8_t* e = st.data + st.bytes;
    const bool n3 = st.mode == Mode::Nsis3Ansi;
    for (;;) {
        if (p >= e) return false;
        uint32_t c = *p++;
        if (c == 0) return true;
        const bool special = n3 ? (c <= 4) : (c >= 252);
        if (!special) {
            out->push_back({Tok::Char, c});
            continue;
        }
        if (p >= e) return false;
        uint32_t c0 = *p++;
        if (c0 == 0) return true;
        const uint32_t skip = n3 ? 4 : 252;
        if (c == skip) {
            out->push_back({Tok::Char, c0});
            continue;
        }
        if (p >= e) return false;
        uint32_t c1 = *p++;
        if (c1 == 0) return true;
        uint32_t kind;
        if (n3) {
            kind = (c == 2) ? Tok::Shell : (c == 3) ? Tok::Var : Tok::Lang;
        } else {
            kind = (c == 254) ? Tok::Shell : (c == 253) ? Tok::Var : Tok::Lang;
        }
        out->push_back({Tok::Kind(kind), kind == Tok::Shell ? (c0 | (c1 << 8)) : num(c0, c1)});
    }
}

struct PathState {
    enum Kind { Foreign, Unsafe, Ok } kind = Foreign;
    std::string path;  // valid when Ok; '/'-separated, relative to $INSTDIR
};

bool IsReservedChar(unsigned char c) {
    return c < 0x20 || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|';
}

PathState Resolve(const std::vector<Tok>& t, const PathState& cur, const PathState& spec,
                  Mode mode) {
    PathState base;
    size_t i = 0;
    bool leading_var = false;
    if (!t.empty() && t[0].kind == Tok::Var) {
        leading_var = true;
        i = 1;
        switch (t[0].v) {
            case kVarInstDir: base = {PathState::Ok, ""}; break;
            case kVarOutDir: base = cur; break;
            case kVarSpecOutDir: base = spec; break;
            default: return {PathState::Foreign, ""};
        }
    } else {
        base = cur;
    }
    std::string rest;
    for (; i < t.size(); i++) {
        if (t[i].kind != Tok::Char) return {PathState::Foreign, ""};
        if (mode == Mode::Nsis3Unicode) AppendUtf8(rest, t[i].v);
        else rest += char(t[i].v);
    }
    if (!leading_var) {
        // Absolute Windows paths (C:\..., \\server, \foo) are not inside $INSTDIR.
        if (!rest.empty() && (rest[0] == '\\' || rest[0] == '/')) return {PathState::Foreign, ""};
        if (rest.size() >= 2 && rest[1] == ':') return {PathState::Foreign, ""};
    }
    if (base.kind != PathState::Ok) return base;
    std::replace(rest.begin(), rest.end(), '\\', '/');
    size_t skip = 0;
    while (skip < rest.size() && rest[skip] == '/') skip++;
    rest.erase(0, skip);
    std::string joined = base.path;
    if (!rest.empty()) {
        if (!joined.empty()) joined += '/';
        joined += rest;
    }
    std::string clean;
    if (!SanitizeRelativePath(joined, &clean)) return {PathState::Unsafe, ""};
    return {PathState::Ok, clean};
}

}  // namespace

bool SanitizeRelativePath(const std::string& in, std::string* out) {
    out->clear();
    if (in.size() > 2048) return false;
    if (!in.empty() && (in[0] == '/' || in[0] == '\\')) return false;
    std::string s = in;
    std::replace(s.begin(), s.end(), '\\', '/');
    std::string result;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t next = s.find('/', pos);
        if (next == std::string::npos) next = s.size();
        std::string comp = s.substr(pos, next - pos);
        pos = next + 1;
        if (comp.empty() || comp == ".") continue;
        if (comp == "..") return false;
        if (comp.size() > 255) return false;
        for (unsigned char c : comp)
            if (IsReservedChar(c)) return false;
        if (!result.empty()) result += '/';
        result += comp;
    }
    *out = std::move(result);
    return true;
}

bool ParseHeader(const uint8_t* h, size_t size, std::vector<ParsedItem>* items,
                 std::string* error) {
    auto fail = [&](const char* m) {
        if (error) *error = m;
        return false;
    };
    items->clear();
    if (size < 4 + 8 * 8) return fail("NSIS header too small");
    // Block headers: pages, sections, entries, strings, langtables, ...
    const uint32_t ent_off = Get32(h + 4 + 8 * 2), ent_num = Get32(h + 4 + 8 * 2 + 4);
    const uint32_t str_off = Get32(h + 4 + 8 * 3);
    const uint32_t lang_off = Get32(h + 4 + 8 * 4);
    if (ent_num > (1u << 25)) return fail("NSIS header: too many commands");
    if (uint64_t(ent_off) + uint64_t(ent_num) * kCmdSize > size)
        return fail("NSIS header: entries out of range");
    if (str_off > size || lang_off > size || lang_off < str_off + 2)
        return fail("NSIS header: bad string table");
    StringTable st;
    st.data = h + str_off;
    st.bytes = lang_off - str_off;
    if (st.data[st.bytes - 1] != 0) return fail("NSIS header: string table not terminated");

    const bool unicode = Get16(st.data) == 0;
    const uint8_t* ent = h + ent_off;
    if (unicode) {
        if (st.bytes & 1) return fail("NSIS header: bad unicode string table");
        st.mode = Mode::Nsis3Unicode;
        // Jim Park's Unicode NSIS uses private-use control characters.
        for (size_t i = 0; i + 1 < st.bytes; i += 2) {
            uint32_t c = Get16(st.data + i);
            if (c >= 0xE000 && c <= 0xE003)
                return fail("Unsupported NSIS variant (Park Unicode)");
        }
    } else {
        // NSIS 2 uses 252..255 as control bytes, NSIS 3 uses 1..4. Look at the
        // strings referenced by File/SetOutPath commands to decide.
        unsigned s2 = 0, s3 = 0;
        for (uint32_t i = 0; i < ent_num; i++) {
            const uint8_t* e = ent + size_t(i) * kCmdSize;
            uint32_t op = Get32(e), off = 0;
            if (op == kEwExtractFile) off = Get32(e + 8);
            else if (op == kEwCreateDir && Get32(e + 8) != 0) off = Get32(e + 4);
            else continue;
            if (off >= st.bytes) continue;
            uint8_t c = st.data[off];
            if (c >= 1 && c <= 4) s3++;
            else if (c >= 252) s2++;
        }
        st.mode = s3 > s2 ? Mode::Nsis3Ansi : Mode::Nsis2Ansi;
    }

    PathState cur{PathState::Ok, ""}, spec{PathState::Foreign, ""};
    std::vector<Tok> toks;
    for (uint32_t i = 0; i < ent_num; i++) {
        const uint8_t* e = ent + size_t(i) * kCmdSize;
        const uint32_t op = Get32(e);
        uint32_t p[6];
        for (int k = 0; k < 6; k++) p[k] = Get32(e + 4 + 4 * k);
        if (op == kEwCreateDir) {
            if (p[1] == 0) continue;  // CreateDirectory, not SetOutPath
            if (!Tokenize(st, p[0], &toks)) return fail("NSIS header: bad SetOutPath string");
            cur = Resolve(toks, cur, spec, st.mode);
        } else if (op == kEwAssignVar) {
            if (p[0] != kVarSpecOutDir) continue;
            spec = {PathState::Foreign, ""};
            if (p[2] == 0 && p[3] == 0 && Tokenize(st, p[1], &toks) && toks.size() == 1 &&
                toks[0].kind == Tok::Var && toks[0].v == kVarOutDir)
                spec = cur;
        } else if (op == kEwExtractFile) {
            if (!Tokenize(st, p[1], &toks)) return fail("NSIS header: bad file name string");
            PathState r = Resolve(toks, cur, spec, st.mode);
            if (r.kind == PathState::Foreign) continue;  // plugins, temp files, ...
            if (r.kind == PathState::Unsafe || r.path.empty())
                return fail("Archive contains an unsafe file path");
            ParsedItem it;
            it.path = std::move(r.path);
            it.pos = p[2];
            if (!(p[3] == 0xFFFFFFFFu && p[4] == 0xFFFFFFFFu) && (p[3] | p[4])) {
                uint64_t ft = (uint64_t(p[4]) << 32) | p[3];
                uint64_t secs = ft / 10000000ull;
                if (secs > 11644473600ull) it.mtime_unix = secs - 11644473600ull;
            }
            items->push_back(std::move(it));
        }
    }
    return true;
}

namespace {

// ---- streaming LZMA reader --------------------------------------------------

void* AllocFn(ISzAllocPtr, size_t sz) { return std::malloc(sz); }
void FreeFn(ISzAllocPtr, void* p) { std::free(p); }

class LzmaReader {
public:
    ~LzmaReader() {
        if (inited_) LzmaDec_Free(&dec_, &alloc_);
    }
    bool Init(FILE* f, uint64_t avail, uint64_t max_dict, std::string* err) {
        f_ = f;
        remaining_ = avail;
        uint8_t props[LZMA_PROPS_SIZE];
        if (remaining_ < LZMA_PROPS_SIZE + 1 || fread(props, 1, sizeof(props), f_) != sizeof(props)) {
            *err = "Truncated archive";
            return false;
        }
        remaining_ -= sizeof(props);
        if (props[0] >= 9 * 5 * 5) {
            *err = "Unsupported NSIS archive (not a solid LZMA stream)";
            return false;
        }
        uint32_t dict = Get32(props + 1);
        if (dict > max_dict) {
            *err = "LZMA dictionary too large";
            return false;
        }
        alloc_.Alloc = AllocFn;
        alloc_.Free = FreeFn;
        LzmaDec_Construct(&dec_);
        if (LzmaDec_Allocate(&dec_, props, LZMA_PROPS_SIZE, &alloc_) != SZ_OK) {
            *err = "Out of memory allocating LZMA dictionary";
            return false;
        }
        inited_ = true;
        LzmaDec_Init(&dec_);
        in_.resize(1 << 18);
        scratch_.resize(1 << 16);
        return true;
    }

    // Reads n bytes into dst (or discards when dst == nullptr).
    bool Read(uint8_t* dst, uint64_t n, std::string* err) {
        while (n > 0) {
            if (in_pos_ == in_len_) {
                if (!Refill(err)) return false;
            }
            uint8_t* out = dst ? dst : scratch_.data();
            size_t out_cap = size_t(std::min<uint64_t>(n, dst ? n : scratch_.size()));
            size_t dest_len = out_cap;
            size_t src_len = in_len_ - in_pos_;
            ELzmaStatus status;
            SRes r = LzmaDec_DecodeToBuf(&dec_, out, &dest_len, in_.data() + in_pos_, &src_len,
                                         LZMA_FINISH_ANY, &status);
            if (r != SZ_OK) {
                *err = "Corrupt archive (LZMA error)";
                return false;
            }
            in_pos_ += src_len;
            consumed_ += src_len;
            decoded_ += dest_len;
            n -= dest_len;
            if (dst) dst += dest_len;
            if (n == 0) break;
            if (status == LZMA_STATUS_FINISHED_WITH_MARK) {
                *err = "Archive ended unexpectedly";
                return false;
            }
            if (dest_len == 0 && src_len == 0) {
                if (in_pos_ == in_len_ && remaining_ == 0) {
                    *err = "Truncated archive";
                    return false;
                }
            }
        }
        return true;
    }

    uint64_t consumed() const { return consumed_ + LZMA_PROPS_SIZE; }
    uint64_t decoded() const { return decoded_; }

private:
    bool Refill(std::string* err) {
        if (remaining_ == 0) {
            *err = "Truncated archive";
            return false;
        }
        size_t want = size_t(std::min<uint64_t>(remaining_, in_.size()));
        size_t got = fread(in_.data(), 1, want, f_);
        if (got == 0) {
            *err = "Truncated archive";
            return false;
        }
        remaining_ -= got;
        in_pos_ = 0;
        in_len_ = got;
        return true;
    }

    FILE* f_ = nullptr;
    CLzmaDec dec_;
    ISzAlloc alloc_{};
    bool inited_ = false;
    std::vector<uint8_t> in_, scratch_;
    size_t in_pos_ = 0, in_len_ = 0;
    uint64_t remaining_ = 0, consumed_ = 0, decoded_ = 0;
};

// ---- filesystem helpers -----------------------------------------------------

bool MkdirAll(const std::string& path, std::string* err) {
    std::string cur;
    size_t pos = 0;
    while (pos <= path.size()) {
        size_t next = path.find('/', pos);
        if (next == std::string::npos) next = path.size();
        cur = path.substr(0, next);
        pos = next + 1;
        if (cur.empty()) continue;
        if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
            *err = "Cannot create directory: " + cur + ": " + strerror(errno);
            return false;
        }
    }
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        *err = "Not a directory: " + path;
        return false;
    }
    return true;
}

// Creates relative subdirectories strictly inside base_dir, rejecting any symlink component.
bool MkdirAllSafe(const std::string& base_dir, const std::string& rel_dir, std::string* err) {
    if (rel_dir.empty()) return true;
    std::string cur = base_dir;
    size_t pos = 0;
    while (pos <= rel_dir.size()) {
        size_t next = rel_dir.find('/', pos);
        if (next == std::string::npos) next = rel_dir.size();
        std::string comp = rel_dir.substr(pos, next - pos);
        pos = next + 1;
        if (comp.empty()) continue;
        cur += '/';
        cur += comp;
        struct stat st;
        if (lstat(cur.c_str(), &st) == 0) {
            if (S_ISLNK(st.st_mode)) {
                *err = "Refusing symlink directory: " + comp;
                return false;
            }
            if (!S_ISDIR(st.st_mode)) {
                *err = "Not a directory: " + comp;
                return false;
            }
        } else if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
            *err = "Cannot create directory: " + cur + ": " + strerror(errno);
            return false;
        } else {
            if (lstat(cur.c_str(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
                *err = "Refusing unsafe directory: " + comp;
                return false;
            }
        }
    }
    return true;
}

bool WriteAll(int fd, const uint8_t* data, size_t n, std::string* err) {
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, data + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            *err = std::string("Write failed: ") + strerror(errno);
            return false;
        }
        off += size_t(w);
    }
    return true;
}

std::string DirName(const std::string& p) {
    size_t i = p.rfind('/');
    return i == std::string::npos ? std::string() : p.substr(0, i);
}

class Throttle {
public:
    explicit Throttle(uint32_t ms) : interval_(std::chrono::milliseconds(ms)) {}
    bool Due() {
        auto now = std::chrono::steady_clock::now();
        if (now - last_ >= interval_) {
            last_ = now;
            return true;
        }
        return false;
    }

private:
    std::chrono::steady_clock::duration interval_;
    std::chrono::steady_clock::time_point last_{};
};

struct FileCloser {
    void operator()(FILE* f) const {
        if (f) fclose(f);
    }
};

}  // namespace

Result Extract(const Options& opt) {
    Result res;
    auto fail = [&](const std::string& m) {
        res.ok = false;
        res.error = m;
        return res;
    };

    std::unique_ptr<FILE, FileCloser> f(fopen(opt.archive_path.c_str(), "rb"));
    if (!f) return fail("Cannot open installer: " + std::string(strerror(errno)));
    if (fseeko(f.get(), 0, SEEK_END) != 0) return fail("Cannot seek installer");
    const uint64_t file_size = uint64_t(ftello(f.get()));

    // Locate the NSIS FirstHeader (512-byte aligned).
    uint64_t base = 0;
    uint8_t fh[28];
    bool found = false;
    const uint64_t scan_limit = std::min<uint64_t>(file_size, 64ull << 20);
    for (uint64_t off = 0; off + sizeof(fh) <= scan_limit; off += 512) {
        if (fseeko(f.get(), off_t(off), SEEK_SET) != 0) break;
        if (fread(fh, 1, sizeof(fh), f.get()) != sizeof(fh)) break;
        if (Get32(fh + 4) == 0xDEADBEEFu && memcmp(fh + 8, "NullsoftInst", 12) == 0) {
            base = off;
            found = true;
            break;
        }
    }
    if (!found) return fail("Not an NSIS installer");
    const uint32_t header_len = Get32(fh + 20);
    const uint64_t arc_len = Get32(fh + 24);
    if (arc_len < 33 || base + arc_len > file_size) return fail("Installer is truncated or corrupt");
    if (header_len < 68 || header_len > (256u << 20)) return fail("Bad NSIS header size");

    if (fseeko(f.get(), off_t(base + 28), SEEK_SET) != 0) return fail("Cannot seek installer");
    LzmaReader rd;
    std::string err;
    const uint64_t payload = arc_len - 28;
    if (!rd.Init(f.get(), payload, opt.max_dictionary, &err)) return fail(err);

    uint8_t len4[4];
    if (!rd.Read(len4, 4, &err)) return fail(err);
    if (Get32(len4) != header_len) return fail("Unsupported NSIS archive (header size mismatch)");
    std::vector<uint8_t> header(header_len);
    if (!rd.Read(header.data(), header_len, &err)) return fail(err);

    std::vector<ParsedItem> items;
    if (!ParseHeader(header.data(), header.size(), &items, &err)) return fail(err);
    if (items.empty()) return fail("Installer contains no files for the install directory");

    // Deduplicate by path (the last command wins), then group by data position.
    std::map<std::string, ParsedItem> by_path;
    for (auto& it : items) by_path[it.path] = it;
    std::map<uint32_t, std::vector<const ParsedItem*>> by_pos;
    for (auto& kv : by_path) by_pos[kv.second.pos].push_back(&kv.second);
    res.files = uint32_t(by_path.size());

    std::string dest = opt.dest_dir;
    while (dest.size() > 1 && dest.back() == '/') dest.pop_back();
    if (!MkdirAll(dest, &err)) return fail(err);
    if (opt.min_free_bytes) {
        struct statvfs sv;
        if (statvfs(dest.c_str(), &sv) == 0) {
            uint64_t freeb = uint64_t(sv.f_bavail) * sv.f_frsize;
            if (freeb < opt.min_free_bytes) return fail("Not enough free storage space");
        }
    }

    Progress prog;
    prog.input_total = payload;
    prog.files_total = res.files;
    Throttle throttle(opt.progress_interval_ms);
    bool cancelled = false;
    auto report = [&](bool force) {
        if (!opt.on_progress) return true;
        if (!force && !throttle.Due()) return true;
        prog.input_done = rd.consumed();
        if (!opt.on_progress(prog)) {
            cancelled = true;
            return false;
        }
        return true;
    };

    uint64_t cursor = 0;  // position inside the data area (after the header)
    std::vector<uint8_t> buf(1 << 18);
    std::vector<uint8_t> disk_buf(1 << 18);
    for (auto& [pos, paths] : by_pos) {
        if (pos < cursor) return fail("Corrupt archive (overlapping file records)");
        if (!rd.Read(nullptr, pos - cursor, &err)) return fail(err);
        cursor = pos;
        if (!report(false)) break;
        if (!rd.Read(len4, 4, &err)) return fail(err);
        cursor += 4;
        uint32_t fsize = Get32(len4);
        if (fsize & 0x80000000u) return fail("Unsupported NSIS archive (compressed file record)");

        // First path receives the data; further paths (same record) are copies.
        std::string first_full;
        for (size_t pi = 0; pi < paths.size(); pi++) {
            const ParsedItem& it = *paths[pi];
            std::string rel_dir = DirName(it.path);
            if (!MkdirAllSafe(dest, rel_dir, &err)) return fail(err);
            std::string full = dest + "/" + it.path;
            struct stat full_st;
            if (lstat(full.c_str(), &full_st) == 0 && S_ISLNK(full_st.st_mode)) {
                return fail("Refusing symlink target: " + it.path);
            }
            prog.current_file = it.path.c_str();
            if (pi == 0) {
                first_full = full;
                // When skip_existing is enabled and an existing regular file has the expected
                // size, verify its bytes against the solid LZMA stream instead of trusting size alone.
                int verify_fd = -1;
                if (opt.skip_existing && lstat(full.c_str(), &full_st) == 0 &&
                    S_ISREG(full_st.st_mode) && uint64_t(full_st.st_size) == fsize) {
                    verify_fd = open(full.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
                }

                const std::string part = full + ".lfspart";
                int out_fd = -1;
                auto open_part_for_write = [&](uint64_t verified_prefix) -> bool {
                    out_fd = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
                    if (out_fd < 0) {
                        err = "Cannot create file: " + it.path + ": " + strerror(errno);
                        return false;
                    }
                    if (verified_prefix > 0 && verify_fd >= 0) {
                        if (lseek(verify_fd, 0, SEEK_SET) != 0) {
                            err = "Cannot rewind existing file for repair: " + it.path;
                            return false;
                        }
                        uint64_t copy_left = verified_prefix;
                        while (copy_left > 0) {
                            size_t chunk = size_t(std::min<uint64_t>(copy_left, disk_buf.size()));
                            ssize_t rr = read(verify_fd, disk_buf.data(), chunk);
                            if (rr <= 0) {
                                if (rr < 0 && errno == EINTR) continue;
                                err = "Cannot read verified prefix for repair: " + it.path;
                                return false;
                            }
                            if (!WriteAll(out_fd, disk_buf.data(), size_t(rr), &err)) return false;
                            copy_left -= size_t(rr);
                        }
                    }
                    if (verify_fd >= 0) {
                        close(verify_fd);
                        verify_fd = -1;
                    }
                    return true;
                };

                if (verify_fd < 0) {
                    if (!open_part_for_write(0)) return fail(err);
                }

                uint64_t left = fsize;
                uint64_t verified_bytes = 0;
                bool werr = false;
                std::string rerr;
                bool rok = true;
                while (left > 0) {
                    size_t n = size_t(std::min<uint64_t>(left, buf.size()));
                    if (!rd.Read(buf.data(), n, &rerr)) {
                        rok = false;
                        break;
                    }
                    if (verify_fd >= 0) {
                        size_t got = 0;
                        bool match = true;
                        while (got < n) {
                            ssize_t rr = read(verify_fd, disk_buf.data() + got, n - got);
                            if (rr < 0) {
                                if (errno == EINTR) continue;
                                match = false;
                                break;
                            }
                            if (rr == 0) {
                                match = false;
                                break;
                            }
                            got += size_t(rr);
                        }
                        if (match && std::memcmp(buf.data(), disk_buf.data(), n) == 0) {
                            verified_bytes += n;
                        } else {
                            // Content mismatch: switch to atomic rewrite preserving verified prefix.
                            if (!open_part_for_write(verified_bytes) ||
                                !WriteAll(out_fd, buf.data(), n, &err)) {
                                werr = true;
                                break;
                            }
                            prog.bytes_written += verified_bytes + n;
                        }
                    } else {
                        if (!WriteAll(out_fd, buf.data(), n, &err)) {
                            werr = true;
                            break;
                        }
                        prog.bytes_written += n;
                    }
                    left -= n;
                    if (!report(false)) break;
                }
                if (verify_fd >= 0) {
                    close(verify_fd);
                    verify_fd = -1;
                }
                if (out_fd >= 0) close(out_fd);
                if (!rok) {
                    if (out_fd >= 0) unlink(part.c_str());
                    return fail(rerr);
                }
                if (werr || cancelled) {
                    if (out_fd >= 0) unlink(part.c_str());
                    if (werr) return fail(err);
                    break;
                }
                cursor += fsize;
                res.bytes += fsize;
                if (out_fd >= 0) {
                    if (it.mtime_unix) {
                        struct utimbuf ut;
                        ut.actime = ut.modtime = time_t(it.mtime_unix);
                        utime(part.c_str(), &ut);
                    }
                    if (rename(part.c_str(), full.c_str()) != 0)
                        return fail("Cannot finalize file: " + it.path + ": " + strerror(errno));
                } else {
                    res.files_skipped++;
                }
                prog.files_done++;
            } else {
                // Duplicate target for the same data record: copy safely without following symlinks.
                int in_fd = open(first_full.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
                if (in_fd < 0) {
                    return fail("Cannot read back extracted file: " + it.path);
                }
                const std::string part = full + ".lfspart";
                int out_fd = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
                if (out_fd < 0) {
                    close(in_fd);
                    return fail("Cannot create file: " + it.path + ": " + strerror(errno));
                }
                bool ok = true;
                for (;;) {
                    ssize_t n = read(in_fd, buf.data(), buf.size());
                    if (n < 0) {
                        if (errno == EINTR) continue;
                        ok = false;
                        break;
                    }
                    if (n == 0) break;
                    if (!WriteAll(out_fd, buf.data(), size_t(n), &err)) {
                        ok = false;
                        break;
                    }
                }
                close(in_fd);
                if (close(out_fd) != 0) ok = false;
                if (!ok || rename(part.c_str(), full.c_str()) != 0) {
                    unlink(part.c_str());
                    return fail("Cannot copy file: " + it.path);
                }
                res.bytes += fsize;
                prog.files_done++;
            }
        }
        if (cancelled) break;
    }

    if (cancelled) {
        res.cancelled = true;
        res.error = "Cancelled";
        return res;
    }
    prog.current_file = "";
    report(true);
    if (cancelled) {
        res.cancelled = true;
        res.error = "Cancelled";
        return res;
    }
    res.ok = true;
    return res;
}

}  // namespace lfs::nsis
