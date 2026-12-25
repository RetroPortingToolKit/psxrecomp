#pragma once

#include "disc_file_identity.h"
#include "disc_path.h"
#include "disc_toc_fingerprint.h"
#include "iso_reader.h"
#include "psx_sha256.h"
#include "psx_sha256_file.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace PSXRecompV4 {

// Hash only the named ISO file's declared bytes, before runtime overlays.
// Read bounded chunks; reject absent entries, directories and partial reads.
inline bool disc_file_sha256(PS1::ISOReader& disc, const std::string& path,
                             std::string& out) {
    out.clear();
    PS1::ISOFileEntry entry{};
    if (!disc.FindFile(path, entry) || entry.is_directory ||
        uint64_t(entry.size) > uint64_t(disc.GetSectorCount()) * 2048u)
        return false;
    psx_sha256_ctx hash;
    psx_sha256_init(&hash);
    std::array<uint8_t, 65536> buffer{};
    for (uint32_t offset = 0; offset < entry.size;) {
        const auto count = std::min<size_t>(buffer.size(), entry.size - offset);
        if (disc.ReadFile(entry, offset, buffer.data(), count) != count) return false;
        psx_sha256_update(&hash, buffer.data(), count);
        offset += uint32_t(count);
    }
    uint8_t digest[32];
    psx_sha256_final(&hash, digest);
    std::ostringstream text;
    for (uint8_t byte : digest)
        text << std::hex << std::setw(2) << std::setfill('0') << unsigned(byte);
    out = text.str();
    return true;
}

// The same measurement with the sector where the file starts. An unreadable
// file is an empty digest, which matches no requirement.
inline DiscFileIdentity measure_disc_file(PS1::ISOReader& disc, const std::string& path) {
    DiscFileIdentity file;
    PS1::ISOFileEntry entry{};
    if (disc_file_sha256(disc, path, file.sha256) && disc.FindFile(path, entry))
        file.lba = entry.lba;
    return file;
}

// The ISO file that holds a sector, for messages; empty outside every file.
inline std::string disc_file_at(PS1::ISOReader& disc, uint32_t lba,
                                const std::string& directory = {}, int depth = 0) {
    if (depth > 8) return {};
    for (const auto& entry : disc.ListFiles(directory)) {
        const std::string path = directory.empty() ? entry.name : directory + "/" + entry.name;
        if (entry.is_directory) {
            const std::string inside = entry.name.empty() || entry.name == "." || entry.name == ".."
                ? std::string() : disc_file_at(disc, lba, path, depth + 1);
            if (!inside.empty()) return inside;
        } else if (lba >= entry.lba && lba - entry.lba < (uint64_t(entry.size) + 2047u) / 2048u) {
            return path;
        }
    }
    return {};
}

// One byte identity for package targets and mandatory original-disc policy:
// CUE hashes its data-track file; CHD hashes every decoded raw 2352-byte sector.
// Host crypto and its portable fallback are shared through psx_sha256_file.
inline bool disc_content_sha256(const std::filesystem::path& path, std::string& out,
                 std::string* error) {
    out.clear();
    if (path.empty()) return true;
    const DiscPathResolution resolved = resolve_disc_path(path);
    const std::filesystem::path input = resolved.data;
    std::string extension = resolved.mount.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return (char)std::tolower(c); });
    if (extension == ".chd") {
        psx_sha256_ctx hash;
        psx_sha256_init(&hash);
        PS1::ISOReader disc;
        if (!disc.Open(resolved.mount.string())) {
            if (error) *error =
                "cannot decode image fingerprint: " + resolved.mount.string();
            return false;
        }
        std::array<uint8_t, 2352> sector{};
        for (uint32_t lba = 0; lba < disc.GetSectorCount(); ++lba) {
            if (!disc.ReadRawSector(lba, sector.data())) {
                if (error) *error =
                    "cannot finish decoding image fingerprint: " +
                    resolved.mount.string();
                return false;
            }
            psx_sha256_update(&hash, sector.data(), sector.size());
        }
        uint8_t digest[32];
        psx_sha256_final(&hash, digest);
        std::ostringstream text;
        for (uint8_t byte : digest)
            text << std::hex << std::setw(2) << std::setfill('0')
                 << (unsigned)byte;
        out = text.str();
        return true;
    }

    uint8_t digest[32];
    const auto result = psx_sha256_file(input, digest);
    if (result == PsxFileHashResult::OpenError) {
        if (error) *error = "cannot fingerprint image: " + input.string();
        return false;
    }
    if (result != PsxFileHashResult::Ok) {
        if (error) *error =
            "cannot finish fingerprinting image: " + input.string();
        return false;
    }
    std::ostringstream text;
    for (uint8_t byte : digest)
        text << std::hex << std::setw(2) << std::setfill('0') << (unsigned)byte;
    out = text.str();
    return true;
}

// Configured once from the title's [game] required_disc_sha256, before any
// launcher/provider call. This is title policy, independent of mod selections.
inline std::vector<std::string>& required_disc_sha256() {
    static std::vector<std::string> hashes;
    return hashes;
}

inline std::vector<std::string>& required_disc_fps() {
    static std::vector<std::string> fingerprints;
    return fingerprints;
}

inline bool required_disc_content_matches(const std::filesystem::path& path,
        const std::vector<std::string>& expected, std::string* error = nullptr,
        const std::vector<std::string>& expected_fps = {}) {
    if (expected.empty() && expected_fps.empty()) return true;
    if (!expected_fps.empty()) {
        const auto mount = resolve_disc_path(path).mount;
        PS1::ISOReader reader;
        std::array<uint8_t,2048> pvd{};
        // Geometry alone does not describe every container's data-sector
        // decoding. Require a readable mounted ISO data view as well.
        if (path.empty() || !reader.Open(mount.string()) ||
            !reader.ReadSector(16,pvd.data()) || pvd[0]!=1 ||
            !std::equal(pvd.begin()+1,pvd.begin()+6,"CD001") || pvd[6]!=1) {
            if(error) *error="Cannot verify the required original disc layout. Select the original supported disc image.";
            return false;
        }
        const auto actual_fp=disc_toc_fingerprint(reader);
        if (std::find(expected_fps.begin(),expected_fps.end(),actual_fp)==expected_fps.end()) {
            if(error) *error="Unsupported disc layout. Use the original disc and track layout; apply changes through Mods.";
            return false;
        }
    }
    if(expected.empty()) return true;
    std::string actual, detail;
    if (path.empty() || !disc_content_sha256(path, actual, &detail)) {
        if (error) *error = "Cannot verify the required original disc. " +
            (detail.empty() ? std::string("Select the original supported disc image.") : detail);
        return false;
    }
    if (std::find(expected.begin(), expected.end(), actual) != expected.end()) return true;
    if (error) *error = "Unsupported disc image. Use the verified original disc; "
        "apply changes through Mods. Disc SHA-256: " + actual;
    return false;
}

// [game.required_disc_files]: the original files a title needs, for a title
// that accepts every image holding them instead of one exact image.
inline DiscFileIdentities& required_disc_files() {
    static DiscFileIdentities files;
    return files;
}

inline bool required_disc_files_match(const std::filesystem::path& path,
        const DiscFileIdentities& expected, std::string* error = nullptr) {
    if (expected.empty()) return true;
    PS1::ISOReader reader;
    if (path.empty() || !reader.Open(resolve_disc_path(path).mount.string())) {
        if (error) *error = "Cannot verify the required original disc. Select the original supported disc image.";
        return false;
    }
    DiscFileIdentities measured;
    std::string reason;
    // Stop at the first file that does not match: another game's disc must
    // not cost a full pass over the list.
    for (const auto& file : expected) {
        measured[file.first] = measure_disc_file(reader, file.first);
        if (disc_files_match({file}, measured, reason)) continue;
        if (error) *error = "Unsupported disc image: " + reason +
            ". Use the original disc; apply changes through Mods.";
        return false;
    }
    return true;
}

inline bool required_original_disc_matches(const std::filesystem::path& path,
                                           std::string* error = nullptr) {
    return required_disc_content_matches(path, required_disc_sha256(), error, required_disc_fps()) &&
        required_disc_files_match(path, required_disc_files(), error);
}

} // namespace PSXRecompV4
