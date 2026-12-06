// tiramisu/tools/pc2xb.cpp — PC->Xbox translator CLI (Phase 3).
#include "../src/trt/pc2xb_translator.h"

#include <stdio.h>
#include <string.h>

extern "C" int x86_is_cdecl(const char* module, const char* symbol);

static int print_catalog() {
  const trt_backend be{};
  trt_bridge_boot(&be);
  puts("module\texport\tprovider\timplementation\tx86_stack_slots\tx86_call\tsource");
  for (int i = 0;; ++i) {
    char module[128], symbol[256];
    int implementation, route;
    if (!trt_module_export_at(i, module, sizeof(module), symbol, sizeof(symbol),
                              &implementation, &route)) break;
    trt_symbol_class(module, symbol, &implementation);
    const char* provider = route == TRT_ROUTE_BUILTIN ? "bridge" :
                           route == TRT_ROUTE_SYSTEM ? "host_candidate" : "placeholder";
    const int slots = route == TRT_ROUTE_BUILTIN ? trt_abi_arg_count(module, symbol) : -1;
    const char* calling = slots < 0 ? "unverified" :
                          x86_is_cdecl(module, symbol) ? "caller_cleanup" : "callee_cleanup";
    const char* behavior = "unverified";
    if (route == TRT_ROUTE_BUILTIN) {
      switch (implementation) {
        case TRT_IMPL_REAL: behavior = "implemented"; break;
        case TRT_IMPL_RECORDED: behavior = "recorded"; break;
        case TRT_IMPL_NAMED_SILENT: behavior = "named_failure_or_empty"; break;
        case TRT_IMPL_UNRESOLVED: behavior = "unresolved"; break;
      }
    }
    printf("%s\t%s\t%s\t%s\t%d\t%s\t%s\n", module, symbol, provider, behavior,
           slots, calling, "engine_registry");
  }
#define TRT_DEPOT_MODULE(name, cab, x86, x64) \
  puts(name ".dll\t\tx86_x64_depot\tunverified\t-1\tunverified\tmicrosoft_directx_june_2010");
#include "../src/trt/runtime_depot_modules.inc"
#undef TRT_DEPOT_MODULE
  return ferror(stdout) ? 1 : 0;
}

int main(int argc, char** argv) {
  if (argc == 2 && strcmp(argv[1], "--catalog") == 0) return print_catalog();
  if (argc < 3) {
    fprintf(stderr, "usage: pc2xb <game.exe> <out_prefix>\n");
    fprintf(stderr, "       pc2xb --catalog > compatibility-catalog.tsv\n");
    fprintf(stderr, "  dumps the PC import surface, translates it, and writes\n");
    fprintf(stderr, "  <out_prefix>_imports.json, <out_prefix>_imports.csv,\n");
    fprintf(stderr, "  <out_prefix>_profile.json.\n");
    return 1;
  }
  const int n = trt_pc2xb_translate_file(argv[1], argv[2]);
  if (n < 0) {
    fprintf(stderr, "pc2xb: translation failed for %s\n", argv[1]);
    return 1;
  }
  printf("pc2xb: translated %d PC imports -> %s_imports.json/.csv + "
         "%s_profile.json\n", n, argv[2], argv[2]);
  return 0;
}
