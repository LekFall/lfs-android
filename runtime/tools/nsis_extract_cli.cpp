// Developer CLI: nsis_extract_cli <installer.exe> <dest_dir>
#include "lfs/nsis_extract.h"

#include <chrono>
#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <installer.exe> <dest_dir>\n", argv[0]);
        return 2;
    }
    lfs::nsis::Options o;
    o.archive_path = argv[1];
    o.dest_dir = argv[2];
    auto t0 = std::chrono::steady_clock::now();
    o.progress_interval_ms = 1000;
    o.on_progress = [](const lfs::nsis::Progress& p) {
        std::fprintf(stderr, "\r%5.1f%%  %u/%u files  %.0f MB written  %-40.40s",
                     p.input_total ? 100.0 * double(p.input_done) / double(p.input_total) : 0.0,
                     p.files_done, p.files_total, double(p.bytes_written) / 1048576.0,
                     p.current_file);
        return true;
    };
    lfs::nsis::Result r = lfs::nsis::Extract(o);
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "\n");
    if (!r.ok) {
        std::fprintf(stderr, "FAILED: %s\n", r.error.c_str());
        return 1;
    }
    std::printf("OK: %u files, %llu bytes, %u skipped, %.1fs\n", r.files,
                (unsigned long long)r.bytes, r.files_skipped, secs);
    return 0;
}
