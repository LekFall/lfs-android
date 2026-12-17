// Native extractor for solid-LZMA NSIS (v2/v3, ANSI) installers.
//
// Purpose: unpack the official LFS installer (LFS_S3_*_setup.exe) on-device
// without Wine / 7-Zip. Only the file payload is extracted: the NSIS
// "script" is *not* executed; the header is scanned linearly for File /
// SetOutPath commands (the same approach 7-Zip uses) and the resulting
// relative paths are sanitised before anything is written.
//
// Streaming: the archive is decoded sequentially with bounded memory
// (LZMA dictionary + small buffers). Extraction cannot resume in the middle
// of the solid stream, but already completed files (same size) can be
// skipped quickly on a re-run (set skip_existing).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lfs::nsis {

struct Progress {
    uint64_t input_done = 0;     // compressed bytes consumed so far
    uint64_t input_total = 0;    // size of the compressed payload
    uint64_t bytes_written = 0;  // decompressed payload written to disk
    uint32_t files_done = 0;
    uint32_t files_total = 0;
    const char* current_file = "";  // relative path currently processed
};

// Return false from the callback to cancel extraction.
using ProgressFn = std::function<bool(const Progress&)>;

struct Options {
    std::string archive_path;
    std::string dest_dir;           // created if missing
    ProgressFn on_progress;         // may be empty
    uint64_t min_free_bytes = 0;    // fail early if less space is available
    bool skip_existing = true;      // do not rewrite files with matching size
    uint32_t progress_interval_ms = 100;
    uint64_t max_dictionary = 256ull << 20;  // refuse absurd dictionaries
};

struct Result {
    bool ok = false;
    bool cancelled = false;
    std::string error;           // human readable (English), empty on success
    uint32_t files = 0;          // number of files in the install set
    uint64_t bytes = 0;          // decompressed bytes of the install set
    uint32_t files_skipped = 0;  // already present with the same size
};

Result Extract(const Options& opt);

// ---- helpers exposed for tests ------------------------------------------

struct ParsedItem {
    std::string path;  // sanitised, '/'-separated, relative to the install dir
    uint32_t pos = 0;  // offset of the file record in the decompressed data
    uint64_t mtime_unix = 0;  // 0 if not stored
};

// Resolve a NSIS script-string value to a safe relative path. Returns false
// if the path is unsafe (absolute, "..", reserved, empty) or not under
// $INSTDIR.
bool SanitizeRelativePath(const std::string& in, std::string* out);

// Parse a decoded NSIS header and list files destined for $INSTDIR.
bool ParseHeader(const uint8_t* hdr, size_t size, std::vector<ParsedItem>* items,
                 std::string* error);

}  // namespace lfs::nsis
