/*!
 * @file kd_budget.hpp
 *
 * @brief Kairyu-DNA kd-racon (PointerPol) advisory memory budgeting and doctor diagnostics.
 */

#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <string>
#include <sys/stat.h>
#include <thread>

#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

#include "spoa/alignment_engine.hpp"

namespace racon {
namespace kd {

struct HostInfo {
  std::string os;
  std::string arch;
  uint32_t cpu_cores = 1;
  uint64_t physical_ram_bytes = 0;
  uint64_t cgroup_limit_bytes = 0;
  uint64_t effective_ram_bytes = 0;
  bool libdeflate_compiled = false;
  bool libdeflate_active = false;
  std::string simd_backend;
};

struct BudgetPlan {
  bool enabled = false;
  uint64_t budget_bytes = 0;
  uint64_t estimated_input_bytes = 0;
  uint32_t recommended_threads = 1;
  uint32_t recommended_window = 500;
  uint32_t chunk_size_bytes = 1024u * 1024u * 1024u;
  bool threads_capped = false;
  bool window_capped = false;
  bool input_exceeds_budget = false;
};

inline uint64_t FileSizeBytes(const std::string& path) {
  struct stat st;
  if (stat(path.c_str(), &st) != 0 || st.st_size < 0) {
    return 0;
  }
  return static_cast<uint64_t>(st.st_size);
}

inline bool EndsWith(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

inline uint64_t DetectPhysicalRamBytes() {
#ifdef __APPLE__
  uint64_t memsize = 0;
  size_t len = sizeof(memsize);
  if (sysctlbyname("hw.memsize", &memsize, &len, nullptr, 0) == 0) {
    return memsize;
  }
  return 0;
#elif defined(__linux__)
  std::ifstream meminfo("/proc/meminfo");
  std::string key;
  uint64_t kb = 0;
  std::string unit;
  while (meminfo >> key >> kb >> unit) {
    if (key == "MemTotal:") {
      return kb * 1024ULL;
    }
  }
  return 0;
#else
  return 0;
#endif
}

inline uint64_t DetectCgroupLimitBytes() {
#ifdef __linux__
  {
    std::ifstream f("/sys/fs/cgroup/memory.max");
    std::string val;
    if (f >> val && val != "max") {
      try {
        uint64_t v = std::stoull(val);
        if (v > 0 && v < (1ULL << 50)) {
          return v;
        }
      } catch (...) {
      }
    }
  }
  {
    std::ifstream f("/sys/fs/cgroup/memory/memory.limit_in_bytes");
    std::string val;
    if (f >> val) {
      try {
        uint64_t v = std::stoull(val);
        if (v > 0 && v < (1ULL << 50)) {
          return v;
        }
      } catch (...) {
      }
    }
  }
#endif
  return 0;
}

inline HostInfo CollectHostInfo() {
  HostInfo info;
#ifdef __APPLE__
  info.os = "Darwin";
#elif defined(__linux__)
  info.os = "Linux";
#else
  info.os = "Unknown";
#endif

#if defined(__aarch64__) || defined(__arm64__)
  info.arch = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
  info.arch = "x86_64";
#else
  info.arch = "unknown";
#endif

  unsigned int hc = std::thread::hardware_concurrency();
  info.cpu_cores = hc > 0 ? static_cast<uint32_t>(hc) : 1u;
  info.physical_ram_bytes = DetectPhysicalRamBytes();
  info.cgroup_limit_bytes = DetectCgroupLimitBytes();
  if (info.cgroup_limit_bytes > 0 && info.physical_ram_bytes > 0) {
    info.effective_ram_bytes = std::min(info.physical_ram_bytes, info.cgroup_limit_bytes);
  } else if (info.cgroup_limit_bytes > 0) {
    info.effective_ram_bytes = info.cgroup_limit_bytes;
  } else {
    info.effective_ram_bytes = info.physical_ram_bytes;
  }

#ifdef KD_RACON_HAVE_LIBDEFLATE
  info.libdeflate_compiled = true;
  const char* fz = std::getenv("KD_RACON_FORCE_ZLIB");
  info.libdeflate_active = !(fz != nullptr && std::strcmp(fz, "1") == 0);
#else
  info.libdeflate_compiled = false;
  info.libdeflate_active = false;
#endif
  info.simd_backend = spoa::ActiveSimdBackend();
  return info;
}

inline bool ParseMemoryBudgetBytes(const std::string& raw, const HostInfo& host, uint64_t* out_bytes) {
  if (raw.empty()) {
    return false;
  }
  std::string s = raw;
  for (char& ch : s) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  if (s == "auto") {
    if (host.effective_ram_bytes == 0) {
      *out_bytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    } else {
      // Reserve 25% host headroom on unified memory laptops and containers.
      *out_bytes = (host.effective_ram_bytes * 3ULL) / 4ULL;
    }
    return true;
  }

  size_t idx = 0;
  double num = 0.0;
  try {
    num = std::stod(s, &idx);
  } catch (...) {
    return false;
  }
  if (num <= 0.0) {
    return false;
  }
  std::string unit = s.substr(idx);
  uint64_t mult = 1ULL;
  if (unit.empty() || unit == "b") {
    mult = 1ULL;
  } else if (unit == "k" || unit == "kb" || unit == "kib") {
    mult = 1024ULL;
  } else if (unit == "m" || unit == "mb" || unit == "mib") {
    mult = 1024ULL * 1024ULL;
  } else if (unit == "g" || unit == "gb" || unit == "gib") {
    mult = 1024ULL * 1024ULL * 1024ULL;
  } else if (unit == "t" || unit == "tb" || unit == "tib") {
    mult = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
  } else {
    return false;
  }
  double total = num * static_cast<double>(mult);
  if (total < 1024.0 * 1024.0 || total > static_cast<double>(std::numeric_limits<uint64_t>::max() / 2)) {
    return false;
  }
  *out_bytes = static_cast<uint64_t>(total);
  return true;
}

inline BudgetPlan PlanMemoryBudget(
    uint64_t budget_bytes,
    const std::string& sequences_path,
    const std::string& overlaps_path,
    const std::string& target_path,
    uint32_t requested_threads,
    uint32_t requested_window,
    bool window_explicit) {
  BudgetPlan plan;
  plan.enabled = true;
  plan.budget_bytes = budget_bytes;
  plan.recommended_threads = std::max(1u, requested_threads);
  plan.recommended_window = std::max(1u, requested_window);

  auto est_uncompressed = [](const std::string& path) -> uint64_t {
    uint64_t sz = FileSizeBytes(path);
    return EndsWith(path, ".gz") ? sz * 3ULL : sz;
  };

  // Resident memory includes target + reads + reverse complements for mapped reads + overlap structures.
  const uint64_t seq_est = est_uncompressed(sequences_path);
  const uint64_t ovl_est = est_uncompressed(overlaps_path);
  const uint64_t tgt_est = est_uncompressed(target_path);
  plan.estimated_input_bytes = tgt_est * 2ULL + seq_est * 2ULL + ovl_est;

  // Losslessly shrink parser chunk size (stock uses 1 GiB) so reading stays within budget.
  const uint64_t min_chunk = UINT64_C(8) * 1024 * 1024;
  const uint64_t max_chunk = UINT64_C(1024) * 1024 * 1024;
  const uint64_t scaled_chunk = std::max<uint64_t>(min_chunk, std::min<uint64_t>(max_chunk, budget_bytes / UINT64_C(8)));
  plan.chunk_size_bytes = static_cast<uint32_t>(scaled_chunk);

  // Estimate per-thread SPOA DP scratch: ~16 MiB at w=500, scaling quadratically with w.
  auto per_thread_scratch = [](uint32_t w) -> uint64_t {
    double ratio = static_cast<double>(w) / 500.0;
    double mb = std::max(8.0, 16.0 * ratio * ratio);
    return static_cast<uint64_t>(mb * 1024.0 * 1024.0);
  };

  const uint64_t base_overhead = 24ULL * 1024ULL * 1024ULL;
  const uint64_t fixed_est = plan.estimated_input_bytes + base_overhead;
  if (fixed_est >= budget_bytes) {
    plan.input_exceeds_budget = true;
  }

  uint64_t scratch_room = budget_bytes > fixed_est ? (budget_bytes - fixed_est) : 0ULL;
  uint64_t pt = per_thread_scratch(plan.recommended_window);
  uint32_t max_threads = scratch_room >= pt ? static_cast<uint32_t>(scratch_room / pt) : 1u;
  max_threads = std::max(1u, max_threads);

  if (plan.recommended_threads > max_threads) {
    plan.recommended_threads = max_threads;
    plan.threads_capped = true;
  }

  // Only lower window length if user did NOT explicitly set -w and budget is extremely tight (< 64 MiB).
  if (!window_explicit && budget_bytes < 64ULL * 1024ULL * 1024ULL && plan.recommended_window > 250u) {
    plan.recommended_window = 250u;
    plan.window_capped = true;
  }

  return plan;
}

inline void PrintDoctorReport(const HostInfo& info, const std::string& budget_raw, bool as_json) {
  uint64_t parsed_budget = 0;
  bool has_budget = false;
  if (!budget_raw.empty()) {
    has_budget = ParseMemoryBudgetBytes(budget_raw, info, &parsed_budget);
  }
  const double phys_gib = static_cast<double>(info.physical_ram_bytes) / (1024.0 * 1024.0 * 1024.0);
  const double eff_gib = static_cast<double>(info.effective_ram_bytes) / (1024.0 * 1024.0 * 1024.0);

  if (as_json) {
    std::printf(
        "{\n"
        "  \"tool\": \"kd-racon\",\n"
        "  \"codename\": \"PointerPol\",\n"
        "  \"version\": \"0.1.0rc1\",\n"
        "  \"upstream_version\": \"%s\",\n"
        "  \"os\": \"%s\",\n"
        "  \"arch\": \"%s\",\n"
        "  \"cpu_cores\": %u,\n"
        "  \"physical_ram_bytes\": %llu,\n"
        "  \"cgroup_limit_bytes\": %llu,\n"
        "  \"effective_ram_bytes\": %llu,\n"
        "  \"spoa_simd_backend\": \"%s\",\n"
        "  \"libdeflate_compiled\": %s,\n"
        "  \"libdeflate_active\": %s,\n"
        "  \"memory_budget_bytes\": %llu\n"
        "}\n",
        VERSION,
        info.os.c_str(),
        info.arch.c_str(),
        info.cpu_cores,
        static_cast<unsigned long long>(info.physical_ram_bytes),
        static_cast<unsigned long long>(info.cgroup_limit_bytes),
        static_cast<unsigned long long>(info.effective_ram_bytes),
        info.simd_backend.c_str(),
        info.libdeflate_compiled ? "true" : "false",
        info.libdeflate_active ? "true" : "false",
        static_cast<unsigned long long>(has_budget ? parsed_budget : 0ULL));
    return;
  }

  std::printf("kd-racon 0.1.0rc1 (PointerPol; upstream racon %s)\n", VERSION);
  std::printf("  OS / Arch:         %s / %s\n", info.os.c_str(), info.arch.c_str());
  std::printf("  CPU cores:         %u\n", info.cpu_cores);
  std::printf("  Physical RAM:      %.2f GiB (effective: %.2f GiB)\n", phys_gib, eff_gib);
  std::printf("  SPOA SIMD backend: %s\n", info.simd_backend.c_str());
  std::printf("  libdeflate gzip:   %s (compiled: %s)\n",
              info.libdeflate_active ? "active" : "disabled",
              info.libdeflate_compiled ? "yes" : "no");
  if (has_budget) {
    std::printf("  Memory budget:     %.2f MiB\n",
                static_cast<double>(parsed_budget) / (1024.0 * 1024.0));
  }
}

}  // namespace kd
}  // namespace racon
