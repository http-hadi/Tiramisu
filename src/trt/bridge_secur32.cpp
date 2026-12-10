// tiramisu/src/trt/bridge_secur32.cpp
// secur32 / SSPI function-table bridge. See bridge_secur32.h.
#include "bridge_secur32.h"
#include "thunk.h"
#include "trt.h"

#include <stdio.h>
#include <string.h>

namespace {

// SECURITY_STATUS values (sspi.h / winerror.h)
constexpr u32 k_sec_e_ok = 0x00000000u;
constexpr u32 k_sec_e_secpkg_not_found = 0x80090305u;
constexpr u32 k_sec_e_unsupported_function = 0x80090302u;

// SecurityFunctionTableA/W share one layout: a version DWORD followed by
// pointer-sized slots. Slot order is the public sspi.h order. Slots past the
// last defined one stay NULL (newer table versions add entries there).
constexpr u32 k_table_version = 4;  // SECURITY_SUPPORT_PROVIDER_INTERFACE_VERSION_4
constexpr int k_slot_count = 32;

struct sspi_table {
  u32 version;
  u32 pad;
  void* fn[k_slot_count];
};

// Log the first few calls to each named entry point, then go quiet so a TLS
// retry loop cannot flood the log.
constexpr unsigned k_log_cap_per_fn = 4;

void note(unsigned* counter, const char* what, const char* result) {
  if (*counter >= k_log_cap_per_fn) return;
  ++*counter;
  char line[200];
  snprintf(line, sizeof(line), "secur32: %s -> %s", what, result);
  trt_core_log(line);
}

unsigned g_n_init_a, g_n_init_w, g_n_enum, g_n_acq, g_n_qpi, g_n_unsup;

}  // namespace

extern "C" {

// ---- table entries (all honest-fail; arguments are intentionally ignored,
// except where an out-parameter must be defined so the caller never reads
// uninitialised memory) -------------------------------------------------

u32 TRT_GUEST_ABI sspi_EnumerateSecurityPackages(u32* count, void** packages) {
  if (count) *count = 0;
  if (packages) *packages = nullptr;
  note(&g_n_enum, "EnumerateSecurityPackages", "SEC_E_OK (0 packages: no SSPI provider on console)");
  return k_sec_e_ok;
}

u32 TRT_GUEST_ABI sspi_AcquireCredentialsHandle(const void* principal, const void* package,
                                                u32 use, void* logon_id, void* auth_data,
                                                void* get_key_fn, void* get_key_arg,
                                                void* credential, void* expiry) {
  (void)principal; (void)package; (void)use; (void)logon_id; (void)auth_data;
  (void)get_key_fn; (void)get_key_arg; (void)expiry;
  // CredHandle is {ULONG_PTR dwLower, dwUpper}: zero it so a caller that
  // ignores the status still holds an obviously-invalid handle.
  if (credential) memset(credential, 0, 2 * sizeof(u64));
  note(&g_n_acq, "AcquireCredentialsHandle",
       "SEC_E_SECPKG_NOT_FOUND (no Schannel provider on console)");
  return k_sec_e_secpkg_not_found;
}

u32 TRT_GUEST_ABI sspi_QuerySecurityPackageInfo(const void* package, void** info) {
  (void)package;
  if (info) *info = nullptr;
  note(&g_n_qpi, "QuerySecurityPackageInfo", "SEC_E_SECPKG_NOT_FOUND");
  return k_sec_e_secpkg_not_found;
}

// FreeCredentialsHandle / DeleteSecurityContext / FreeContextBuffer: there is
// never anything live to free, so success is truthful.
u32 TRT_GUEST_ABI sspi_free_ok(void* /*handle_or_buffer*/) { return k_sec_e_ok; }

// Every other provider call (InitializeSecurityContext, EncryptMessage,
// DecryptMessage, QueryContextAttributes, ...). The x64 Windows ABI is
// caller-cleanup, so one zero-argument function can safely serve slots of any
// arity: the caller's argument registers/stack are simply never read.
u32 TRT_GUEST_ABI sspi_unsupported(void) {
  note(&g_n_unsup, "SSPI provider call", "SEC_E_UNSUPPORTED_FUNCTION");
  return k_sec_e_unsupported_function;
}

// ---- the two exports ----------------------------------------------------

static sspi_table g_table;
static bool g_table_ready;

static sspi_table* build_table() {
  if (!g_table_ready) {
    void* const unsup = (void*)&sspi_unsupported;
    g_table.version = k_table_version;
    for (int i = 0; i < k_slot_count; ++i) g_table.fn[i] = nullptr;
    g_table.fn[0] = (void*)&sspi_EnumerateSecurityPackages;   // EnumerateSecurityPackages
    g_table.fn[1] = unsup;                                    // QueryCredentialsAttributes
    g_table.fn[2] = (void*)&sspi_AcquireCredentialsHandle;    // AcquireCredentialsHandle
    g_table.fn[3] = (void*)&sspi_free_ok;                     // FreeCredentialsHandle
    // fn[4] is Reserved2 (NULL in real tables)
    g_table.fn[5] = unsup;                                    // InitializeSecurityContext
    g_table.fn[6] = unsup;                                    // AcceptSecurityContext
    g_table.fn[7] = unsup;                                    // CompleteAuthToken
    g_table.fn[8] = (void*)&sspi_free_ok;                     // DeleteSecurityContext
    g_table.fn[9] = unsup;                                    // ApplyControlToken
    g_table.fn[10] = unsup;                                   // QueryContextAttributes
    g_table.fn[11] = unsup;                                   // ImpersonateSecurityContext
    g_table.fn[12] = unsup;                                   // RevertSecurityContext
    g_table.fn[13] = unsup;                                   // MakeSignature
    g_table.fn[14] = unsup;                                   // VerifySignature
    g_table.fn[15] = (void*)&sspi_free_ok;                    // FreeContextBuffer
    g_table.fn[16] = (void*)&sspi_QuerySecurityPackageInfo;   // QuerySecurityPackageInfo
    // fn[17], fn[18] are Reserved3/Reserved4 (NULL)
    g_table.fn[19] = unsup;                                   // ExportSecurityContext
    g_table.fn[20] = unsup;                                   // ImportSecurityContext
    g_table.fn[21] = unsup;                                   // AddCredentials
    // fn[22] is Reserved8 (NULL)
    g_table.fn[23] = unsup;                                   // QuerySecurityContextToken
    g_table.fn[24] = unsup;                                   // EncryptMessage
    g_table.fn[25] = unsup;                                   // DecryptMessage
    g_table.fn[26] = unsup;                                   // SetContextAttributes
    g_table.fn[27] = unsup;                                   // SetCredentialsAttributes
    g_table_ready = true;
  }
  return &g_table;
}

// The A and W tables have identical layout and every entry here ignores its
// string arguments, so one table serves both exports.
void* TRT_GUEST_ABI secur32_InitSecurityInterfaceW(void) {
  note(&g_n_init_w, "InitSecurityInterfaceW",
       "stub SecurityFunctionTable (every provider call fails with a named SEC_E_*)");
  return build_table();
}

void* TRT_GUEST_ABI secur32_InitSecurityInterfaceA(void) {
  note(&g_n_init_a, "InitSecurityInterfaceA",
       "stub SecurityFunctionTable (every provider call fails with a named SEC_E_*)");
  return build_table();
}

int trt_bridge_register_secur32(void) {
  static const trt_named_fn k_fns[] = {
      {"InitSecurityInterfaceW", (void*)&secur32_InitSecurityInterfaceW},
      {"InitSecurityInterfaceA", (void*)&secur32_InitSecurityInterfaceA},
  };
  trt_module_register("secur32.dll", TRT_ROUTE_BUILTIN, k_fns,
                      (int)(sizeof(k_fns) / sizeof(k_fns[0])));
  return 0;
}

}  // extern "C"
