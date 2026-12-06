// sweep.cpp - resolve every telemetry-reported module!name against the
// bridge tables (same boot sequence as tests/test_telemetry_fixes.cpp)
// and print the ones that still do not resolve.
#include "../src/trt/trt.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <fstream>
#include <iostream>
#include <sys/mman.h>

static void* test_alloc(size_t bytes, u64) {
  void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return p == MAP_FAILED ? nullptr : p;
}
static int test_protect(void*, size_t, unsigned) { return 0; }
static void test_release(void* base, size_t bytes) {
  if (base && bytes) munmap(base, bytes);
}
static void test_log(const char*) {}

int main(int argc, char** argv) {
  trt_backend be{};
  be.alloc = test_alloc;
  be.protect = test_protect;
  be.release = test_release;
  be.log = test_log;
  trt_bridge_boot(&be);
  trt_bridge_register_kernel32();
  trt_bridge_register_user32();

  std::ifstream in(argv[1]);
  std::string line;
  int total = 0, missing = 0;
  while (std::getline(in, line)) {
    auto t1 = line.find('\t');
    if (t1 == std::string::npos) continue;
    auto t2 = line.find('\t', t1 + 1);
    std::string mod = line.substr(0, t1);
    std::string name = line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1);
    std::string vers = t2 == std::string::npos ? "" : line.substr(t2 + 1);
    ++total;
    if (!trt_resolve_module(nullptr, mod.c_str(), name.c_str(), 0)) {
      ++missing;
      printf("MISSING\t%s\t%s\t%s\n", mod.c_str(), name.c_str(), vers.c_str());
    }
  }
  printf("TOTAL %d MISSING %d\n", total, missing);
  return 0;
}
