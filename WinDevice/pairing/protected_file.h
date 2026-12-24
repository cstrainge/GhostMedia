#pragma once

#include <ghostmedia/gm_core.h>

#include <cstdint>
#include <filesystem>
#include <vector>

namespace ghostmedia::win {

// Files that DPAPI encrypts for the current Windows user on this machine. The file's name is
// part of that, so one cannot stand in for another. Errors throw.

// Returns false if the file does not exist.
bool read_protected(const std::filesystem::path &path, std::vector<uint8_t> &output);
// Writes a complete file durably, or none. Returns false if it exists and may not be replaced.
bool write_protected(const std::filesystem::path &path, gm_bytes data, bool replace);
void remove_file(const std::filesystem::path &path);

}
