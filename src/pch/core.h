// Compiled once per target and build (CMakeLists.txt, target_precompile_headers), so each .cpp doesn't read these again.
// Only standard and external/ headers: a header of our own here would rebuild everything when it changes. No windows.h
// here: its macros (near, far, min, max) break core files that don't include it.
// A .cpp still includes what it uses.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>
