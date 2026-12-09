#pragma once
#include "chart_stream.hpp"
namespace gh {
bool hasGhxExtension(const std::string& path);
bool isGhxChart(const std::string& path);
ChartPeek peekGhxChart(const std::string& path);
bool loadGhxChart(const std::string& path,const std::string& difficulty,Chart& out,std::string& err,bool extraKeys=true);
}
