#pragma once

#include <ghostmedia/gm_core.h>

#include <string>
#include <vector>

namespace ghostmedia::win {

// This computer's monitors: the main one first, then from left to right. Call it on a thread
// that is aware of each monitor's scale. Empty if Windows reports none.
std::vector<gm_monitor> read_monitors();

// One nonzero ID per name, all different, and the same whenever the names are the same.
std::vector<uint32_t> monitor_ids(const std::vector<std::wstring> &names);

}
