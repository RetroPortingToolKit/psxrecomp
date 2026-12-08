#ifndef PSX_ARCHIVE_INPUT_H
#define PSX_ARCHIVE_INPUT_H
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace PSXRecompV4 {
/* Read original named members without extracting archive paths. Each required
 * basename must occur exactly once and match its expected size. Uses the same
 * bounded ZIP/deflate/CRC reader as mod installation. Output changes only when
 * every requested member passes; the caller validates retail content hashes. */
bool read_zip_inputs(const std::filesystem::path& archive,
                     const std::map<std::string,uint32_t>& required,
                     std::map<std::string,std::vector<uint8_t>>& output,
                     std::string* error);
}
#endif
