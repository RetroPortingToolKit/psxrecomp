#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>

namespace PSXRecompV4 {

/* One original ISO file: the SHA-256 of its exact declared bytes and, where the
 * dependency also addresses the disc by sector, the file's first sector. A
 * required value without a sector accepts the file at any place. */
struct DiscFileIdentity {
    std::string sha256;
    int64_t lba = -1;

    DiscFileIdentity() = default;
    DiscFileIdentity(std::string digest, int64_t first_sector = -1)
        : sha256(std::move(digest)), lba(first_sector) {}
    DiscFileIdentity(const char* digest) : sha256(digest) {}
};

using DiscFileIdentities = std::map<std::string, DiscFileIdentity>;

/* Every required file must have been measured with the same bytes (and sector).
 * reason names the first file that does not match. */
inline bool disc_files_match(const DiscFileIdentities& required,
                             const DiscFileIdentities& measured, std::string& reason) {
    for (const auto& [path, expected] : required) {
        const auto found = measured.find(path);
        const bool readable = found != measured.end() && !found->second.sha256.empty();
        if (!readable || found->second.sha256 != expected.sha256) {
            reason = path + " differs; expected SHA-256 " + expected.sha256 + "; found " +
                (readable ? found->second.sha256 : "missing or unreadable file");
            return false;
        }
        if (expected.lba >= 0 && found->second.lba != expected.lba) {
            reason = path + " has the right data but starts at sector " +
                std::to_string(found->second.lba) + " of your disc image instead of sector " +
                std::to_string(expected.lba);
            return false;
        }
    }
    return true;
}

}  // namespace PSXRecompV4
