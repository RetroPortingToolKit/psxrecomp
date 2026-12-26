/* psx_player_file.h -- the player's own small files: settings, key binds, mod
 * choices, game options.
 *
 * Two rules keep them. A file that is there but cannot be opened is not a
 * missing file, so nothing may be written over it. And a file is replaced as a
 * whole, never emptied in place. On Windows another program can hold a file
 * for a moment (a virus scanner, a backup); reading and writing wait for that. */
#ifndef PSX_PLAYER_FILE_H
#define PSX_PLAYER_FILE_H

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <recomp_persistence/atomic_file.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

/* After failed attempt number `tried` (from 0): wait and return 1 to try again. */
static inline int psx_player_file_again(int tried) {
#ifdef _WIN32
    if (tried >= 4) return 0;
    Sleep(20);
    return 1;
#else
    (void)tried;
    return 0;
#endif
}

/* Open for reading. NULL with *missing set when there is no such file, NULL
 * with it clear when the file cannot be opened or read now. */
static inline FILE *psx_player_file_open(const char *path, int *missing) {
    for (int tried = 0;; ++tried) {
        errno = 0;
        FILE *f = fopen(path, "rb");
        *missing = !f && errno == ENOENT;
        if (f) {   /* POSIX opens a folder too, and only reading it fails */
            const int first = fgetc(f);
            if (first != EOF) (void)ungetc(first, f);
            else if (ferror(f)) { fclose(f); f = NULL; }
        }
        if (f || *missing || !psx_player_file_again(tried)) return f;
    }
}

/* Replace the file with these bytes. 0: it still holds what it held. */
static inline int psx_player_file_store(const char *path, const void *data, size_t size) {
#ifndef _WIN32
    /* A rename asks only for the folder: a file the player made read-only is
     * refused here, as Windows does by itself, and its other modes are kept. */
    struct stat old;
    const int there = stat(path, &old) == 0;
    if (there && access(path, W_OK) != 0) return 0;
#endif
    for (int tried = 0; !recomp_atomic_file_store(path, data, size); ++tried)
        if (!psx_player_file_again(tried)) return 0;
#ifndef _WIN32
    if (there) (void)chmod(path, old.st_mode & 07777);
#endif
    return 1;
}

#ifdef __cplusplus
#include <filesystem>
#include <fstream>
#include <string>
#include "psx_path_utf8.h"

namespace psx {

enum class PlayerFile { Read, Missing, Unreadable };

inline PlayerFile read_player_file(const std::filesystem::path& path, std::string& text) {
    for (int tried = 0;; ++tried) {
        std::error_code ec;
        if (!std::filesystem::exists(path, ec) && !ec) return PlayerFile::Missing;
        const auto size = std::filesystem::file_size(path, ec);
        std::ifstream in(path, std::ios::binary);
        if (!ec && in) {
            text.assign(static_cast<size_t>(size), '\0');
            if (text.empty() || in.read(&text[0], static_cast<std::streamsize>(size))) return PlayerFile::Read;
        }
        if (!psx_player_file_again(tried)) return PlayerFile::Unreadable;
    }
}

inline bool write_player_file(const std::filesystem::path& path, const std::string& text) {
    std::error_code ec;
    std::filesystem::path target = path;
    /* A link stays a link: its file is the one to replace. */
    if (std::filesystem::is_symlink(path, ec)) target = std::filesystem::canonical(path, ec);
    if (target.empty()) target = path;
    return psx_player_file_store(psx_path::utf8(target).c_str(), text.data(), text.size()) != 0;
}

}  // namespace psx
#endif

#endif
