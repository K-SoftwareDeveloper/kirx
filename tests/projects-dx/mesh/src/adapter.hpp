#pragma once
#include <cstdlib>
inline bool use_hardware() { return std::getenv("KIRX_DX_HARDWARE") != nullptr; }
