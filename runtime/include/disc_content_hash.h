#pragma once

#include "disc_path.h"
#include "disc_toc_fingerprint.h"
#include "iso_reader.h"
#include "psx_sha256.h"
#include "psx_sha256_file.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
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

// One byte identity for package targets and mandatory original-disc policy:
// CUE hashes its data-track file; CHD hashes every decoded raw 2352-byte sector.
// Host crypto and its portable fallback are shared through psx_sha256_file.
inline bool disc_content_sha256_uncached(const DiscPathResolution& resolved,
                 std::string& out, std::string* error) {
    out.clear();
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

// Where digests are remembered between runs; empty keeps them for the session
// only. The host sets it once at startup (psxrecomp: <exe dir>/cache).
inline std::filesystem::path& disc_digest_store() {
    static std::filesystem::path store;
    return store;
}

// The store is one line per image: the hex of its key (below), a tab, its
// digest. Unreadable or malformed lines are skipped.
inline void disc_digest_store_load(std::map<std::string, std::string>& digests) {
    if (disc_digest_store().empty()) return;
    std::ifstream in(disc_digest_store());
    auto nibble = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    auto unhex = [&](const std::string& hex, std::string& out) {
        if (hex.empty() || hex.size() % 2) return false;
        out.clear();
        for (size_t i = 0; i < hex.size(); i += 2) {
            const int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
            if (hi < 0 || lo < 0) return false;
            out.push_back(char(hi * 16 + lo));
        }
        return true;
    };
    for (std::string line; std::getline(in, line);) {
        const auto tab = line.find('\t');
        if (tab == std::string::npos || line.size() - tab - 1 != 64) continue;
        std::string key;
        if (unhex(line.substr(0, tab), key)) digests[key] = line.substr(tab + 1);
    }
}

// Rewrites the whole store through a temporary file, so a crash mid-write
// leaves the old store. A store that cannot be written is only a slower start.
inline void disc_digest_store_save(const std::map<std::string, std::string>& digests) {
    if (disc_digest_store().empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(disc_digest_store().parent_path(), ec);
    auto temp = disc_digest_store();
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::trunc);
        static const char* digits = "0123456789abcdef";
        for (const auto& [key, digest] : digests) {
            for (unsigned char c : key) out << digits[c >> 4] << digits[c & 15];
            out << '\t' << digest << '\n';
        }
        if (!out) { std::filesystem::remove(temp, ec); return; }
    }
    std::filesystem::rename(temp, disc_digest_store(), ec);
    if (ec) std::filesystem::remove(temp, ec);
}

// The whole-image hash is checked at disc selection, at Play and again at
// boot. A CHD has to be decoded sector by sector to hash, which takes seconds,
// so a digest is kept and reused while the image's files are unchanged (same
// paths, sizes and modification times): for the session, and across runs in
// disc_digest_store() when the host sets one. Only successes are kept: a
// failed or changed image is always read again.
inline bool disc_content_sha256(const std::filesystem::path& path, std::string& out,
                 std::string* error) {
    out.clear();
    if (path.empty()) return true;
    const DiscPathResolution resolved = resolve_disc_path(path);
    std::string key;
    for (const auto& file : {resolved.mount, resolved.data}) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(file, ec);
        if (ec) { key.clear(); break; }
        const auto stamp = std::filesystem::last_write_time(file, ec);
        if (ec) { key.clear(); break; }
        const auto name = file.u8string();
        key.append(reinterpret_cast<const char*>(name.data()), name.size());
        // The clock's tick type differs by library (__int128 in libc++ on
        // Windows), so its bytes go into the key rather than a decimal string.
        const auto ticks = stamp.time_since_epoch().count();
        key += '\n' + std::to_string(size) + '\n';
        key.append(reinterpret_cast<const char*>(&ticks), sizeof ticks);
        key += '\n';
    }
    static std::mutex lock;
    static std::map<std::string, std::string> digests;
    static std::filesystem::path loaded_from;
    if (!key.empty()) {
        std::lock_guard<std::mutex> guard(lock);
        if (loaded_from != disc_digest_store()) {
            loaded_from = disc_digest_store();
            disc_digest_store_load(digests);
        }
        const auto found = digests.find(key);
        if (found != digests.end()) { out = found->second; return true; }
    }
    if (!disc_content_sha256_uncached(resolved, out, error)) return false;
    if (!key.empty()) {
        std::lock_guard<std::mutex> guard(lock);
        // One entry per image: drop what this image's earlier files left.
        const std::string image = key.substr(0, key.find('\n') + 1);
        for (auto it = digests.begin(); it != digests.end();)
            it = it->first.compare(0, image.size(), image) == 0 ? digests.erase(it) : std::next(it);
        digests[key] = out;
        disc_digest_store_save(digests);
    }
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
    const DiscPathResolution resolved = resolve_disc_path(path);
    // Files that are not on disk say nothing about the dump: report what is
    // missing and how to fix it, not "unsupported disc".
    if (resolved.files_missing) {
        if (error) *error = resolved.note;
        return false;
    }
    if (!expected_fps.empty()) {
        const auto& mount = resolved.mount;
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

// Configured once from the title's [game] required_disc_hint, beside the
// allowlists above: a sentence naming the dump the title needs.
inline std::string& required_disc_hint() {
    static std::string hint;
    return hint;
}

inline bool required_original_disc_matches(const std::filesystem::path& path,
                                           std::string* error = nullptr) {
    if (required_disc_content_matches(path, required_disc_sha256(), error, required_disc_fps()))
        return true;
    // The hint leads: the launcher's disc badge holds 160 characters, and the
    // generic text ends in a 64-character hash. The full text still follows.
    // Not for missing files: the dump may be fine, and the note says why.
    if (error && !required_disc_hint().empty() && !resolve_disc_path(path).files_missing)
        *error = required_disc_hint() + " " + *error;
    return false;
}

} // namespace PSXRecompV4
