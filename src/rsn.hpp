#pragma once
#include "fmspc.hpp"
#include <memory>
#include <stdexcept>

namespace fm {
struct RsnTrack {
    std::wstring name;
    std::shared_ptr<Bytes> data;
};
std::vector<RsnTrack> readRsn(const fs::path& file);
}
