#pragma once
#include "app.hpp"
namespace gh {
#ifdef GH_ENABLE_GHX
std::unique_ptr<State> makeGhxEditor(const std::string& path,const SongEntry& song);
#endif
}
