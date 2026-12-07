// x86_msvcp140.inc — Wine-port PE32 trap-lane msvcp140 iostream/locale/throw.
// Included from src/trt/x86_bridge.cpp alongside x86_crt_fileio.inc; all
// x86_* helpers, x86_crt_state, and trt_msvcp140_* (via bridge_msvcrt.h)
// are in scope. Wine pin: wine-mirror 42c95e676ec8 (Release 12.0-rc1).
//
// Design: x86_dispatch_import refuses 64-bit host CRT/C++ thunks for PE32
// callers, so every PE32 msvcp140 iostream call runs here on 32-bit guest VAs
// via trt_msvcp140_env (ptr_size = 4, guest memory via ctx->mem.base, guest
// alloc via x86_guest_alloc, mutexes shared with _Mtx_* in guest_mtx, C++
// throw via 0xE06D7363 x86_raise_guest_or_halt).

extern "C" u32 trt_pe32_bind_dynamic(const char* module, const char* symbol,
                                     u32 ordinal, void* host_fn);

namespace {

// PE32 MSVC ABI offsets (verified against Wine msvcp90.h / ios.c @ _MSVCP_VER=140
// and matching get_abi_offsets(false) in trt_msvcp140_core.inc).
constexpr uint32_t kX86SbPrbuf = 12u;
constexpr uint32_t kX86SbPwbuf = 16u;
constexpr uint32_t kX86SbPrpos = 28u;
constexpr uint32_t kX86SbPwpos = 32u;
constexpr uint32_t kX86SbPrsize = 44u;
constexpr uint32_t kX86SbPwsize = 48u;
constexpr uint32_t kX86SbLoc = 52u;
constexpr uint32_t kX86BiosFillch = 64u;
constexpr uint32_t kX86LocSize = 8u;

u64 pe32_read_ptr(void* user, u64 va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (!ctx || !a || !x86_span_mapped(ctx, a, 4u)) return 0;
  return static_cast<u64>(x86_mem_read32(ctx, a));
}
void pe32_write_ptr(void* user, u64 va, u64 val) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (ctx && a && x86_span_mapped(ctx, a, 4u))
    x86_mem_write32(ctx, a, static_cast<uint32_t>(val));
}
i32 pe32_read_i32(void* user, u64 va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (!ctx || !a || !x86_span_mapped(ctx, a, 4u)) return 0;
  return static_cast<i32>(x86_mem_read32(ctx, a));
}
void pe32_write_i32(void* user, u64 va, i32 val) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (ctx && a && x86_span_mapped(ctx, a, 4u))
    x86_mem_write32(ctx, a, static_cast<uint32_t>(val));
}
i64 pe32_read_i64(void* user, u64 va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (!ctx || !a || !x86_span_mapped(ctx, a, 8u)) return 0;
  const uint64_t lo = x86_mem_read32(ctx, a);
  const uint64_t hi = x86_mem_read32(ctx, a + 4u);
  return static_cast<i64>(lo | (hi << 32));
}
void pe32_write_i64(void* user, u64 va, i64 val) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (!ctx || !a || !x86_span_mapped(ctx, a, 8u)) return;
  const uint64_t bits = static_cast<uint64_t>(val);
  x86_mem_write32(ctx, a, static_cast<uint32_t>(bits & 0xffffffffULL));
  x86_mem_write32(ctx, a + 4u, static_cast<uint32_t>(bits >> 32));
}
u8 pe32_read_u8(void* user, u64 va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (!ctx || !a || !x86_span_mapped(ctx, a, 1u)) return 0;
  return x86_mem_read8(ctx, a);
}
void pe32_write_u8(void* user, u64 va, u8 val) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (ctx && a && x86_span_mapped(ctx, a, 1u)) x86_mem_write8(ctx, a, val);
}
void* pe32_host_ptr(void* user, u64 va, size_t bytes) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t a = static_cast<uint32_t>(va);
  if (!ctx || !ctx->mem.base || !a || bytes == 0 || bytes > 0x7fffffffULL) return nullptr;
  if (!x86_span_mapped(ctx, a, static_cast<uint32_t>(bytes))) return nullptr;
  return ctx->mem.base + a;
}
u64 pe32_alloc(void* user, size_t bytes) {
  auto* ctx = static_cast<x86_context*>(user);
  if (!ctx) return 0;
  const uint32_t sz = bytes ? static_cast<uint32_t>(bytes) : 1u;
  return static_cast<u64>(x86_guest_alloc(ctx, sz, 1));
}
void pe32_free(void* user, u64 va) {
  auto* ctx = static_cast<x86_context*>(user);
  if (ctx && va) x86_guest_free(ctx, static_cast<uint32_t>(va));
}

void pe32_mtx_lock(void* user, u64 key_va) {
  auto* ctx = static_cast<x86_context*>(user);
  if (!ctx || !key_va) return;
  x86_crt_state& st = x86_crt_for(ctx);
  std::shared_ptr<std::recursive_mutex> mtx;
  {
    std::lock_guard<std::mutex> lk(st.mtx_tbl_guard);
    auto& sp = st.guest_mtx[static_cast<uint32_t>(key_va)];
    if (!sp) sp = std::make_shared<std::recursive_mutex>();
    mtx = sp;
  }
  mtx->lock();
}
void pe32_mtx_unlock(void* user, u64 key_va) {
  auto* ctx = static_cast<x86_context*>(user);
  if (!ctx || !key_va) return;
  x86_crt_state& st = x86_crt_for(ctx);
  std::shared_ptr<std::recursive_mutex> mtx;
  {
    std::lock_guard<std::mutex> lk(st.mtx_tbl_guard);
    auto it = st.guest_mtx.find(static_cast<uint32_t>(key_va));
    if (it == st.guest_mtx.end()) return;
    mtx = it->second;
  }
  mtx->unlock();
}
void pe32_mtx_destroy(void* user, u64 key_va) {
  auto* ctx = static_cast<x86_context*>(user);
  if (!ctx || !key_va) return;
  x86_crt_state& st = x86_crt_for(ctx);
  std::lock_guard<std::mutex> lk(st.mtx_tbl_guard);
  st.guest_mtx.erase(static_cast<uint32_t>(key_va));
}

void pe32_throw_failure(void* user, const char* msg, bool reraise) {
  auto* ctx = static_cast<x86_context*>(user);
  if (!ctx) return;
  char buf[256];
  snprintf(buf, sizeof(buf), "msvcp140(x86): ios_base::failure(%s)",
           reraise ? "reraise" : (msg ? msg : ""));
  if (ctx->log) ctx->log(buf);
  uint32_t params[3] = {0x19930520u, 0u, 0u};
  x86_raise_guest_or_halt(ctx, 0xE06D7363u, 1u, 3u, params, "ios_base::failure");
}

void pe32_call_ios_pfunc(void* user, u64 fn_va, u64 ios_base_va) {
  auto* ctx = static_cast<x86_context*>(user);
  if (!ctx || !fn_va || !ios_base_va || !ctx->seh_sentinel || !ctx->running) return;
  const uint32_t saved_eax = ctx->regs.eax;
  const uint32_t saved_ecx = ctx->regs.ecx;
  const uint32_t saved_edx = ctx->regs.edx;
  uint32_t arg = static_cast<uint32_t>(ios_base_va);
  x86_call_guest(ctx, static_cast<uint32_t>(fn_va), &arg, 1);
  ctx->regs.eax = saved_eax;
  ctx->regs.ecx = saved_ecx;
  ctx->regs.edx = saved_edx;
}

void x86_msvcp140_ensure_tables(x86_context* ctx, x86_crt_state& st) {
  if (st.msvcp_vtable_sb || !ctx || !ctx->mem.base) return;
  static const char* const k_sb_slot_syms[15] = {
      "??_E?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEPAXI@Z",
      "?_Lock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEXXZ",
      "?_Unlock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEXXZ",
      "?overflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHH@Z",
      "?pbackfail@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHH@Z",
      "?showmanyc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JXZ",
      "?underflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ",
      "?uflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ",
      "?xsgetn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPAD_J@Z",
      "?xsputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPBD_J@Z",
      "?seekoff@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE?AV?$fpos@U_Mbstatet@@@2@_JHH@Z",
      "?seekpos@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE?AV?$fpos@U_Mbstatet@@@2@V32@H@Z",
      "?setbuf@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEPAV12@PAD_J@Z",
      "?sync@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ",
      "?imbue@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEXABVlocale@2@@Z",
  };
  const uint32_t vt_sb = x86_guest_alloc(ctx, 15u * 4u, 1);
  if (vt_sb) {
    for (size_t i = 0; i < 15; ++i) {
      const uint32_t trap =
          trt_pe32_bind_dynamic("msvcp140.dll", k_sb_slot_syms[i], 0, nullptr);
      st.msvcp_sb_traps[i] = trap;
      x86_mem_write32(ctx, vt_sb + static_cast<uint32_t>(i * 4u), trap);
    }
    st.msvcp_vtable_sb = vt_sb;
  }

  auto make_dtor_vtable = [&](const char* sym) -> uint32_t {
    const uint32_t va = x86_guest_alloc(ctx, 4u, 1);
    if (va) {
      const uint32_t trap = trt_pe32_bind_dynamic("msvcp140.dll", sym, 0, nullptr);
      x86_mem_write32(ctx, va, trap);
    }
    return va;
  };
  st.msvcp_vtable_ios =
      make_dtor_vtable("??_E?$basic_ios@DU?$char_traits@D@std@@@std@@UAEPAXI@Z");
  st.msvcp_vtable_istream =
      make_dtor_vtable("??_E?$basic_istream@DU?$char_traits@D@std@@@std@@UAEPAXI@Z");
  st.msvcp_vtable_ostream =
      make_dtor_vtable("??_E?$basic_ostream@DU?$char_traits@D@std@@@std@@UAEPAXI@Z");
  st.msvcp_vtable_iostream =
      make_dtor_vtable("??_E?$basic_iostream@DU?$char_traits@D@std@@@std@@UAEPAXI@Z");

  auto make_vbtable = [&](int32_t d1) -> uint32_t {
    const uint32_t va = x86_guest_alloc(ctx, 8u, 1);
    if (va) {
      x86_mem_write32(ctx, va, 0u);
      x86_mem_write32(ctx, va + 4u, static_cast<uint32_t>(d1));
    }
    return va;
  };
  // Wine ios.c:408-450 @ _MSVCP_VER=140 (32-bit basic_ostream=8, istream=24, iostream=32/16).
  st.msvcp_vbtable_istream = make_vbtable(24);
  st.msvcp_vbtable_ostream = make_vbtable(8);
  st.msvcp_vbtable_iostream1 = make_vbtable(32);
  st.msvcp_vbtable_iostream2 = make_vbtable(16);
  st.msvcp_setprec_trap =
      trt_pe32_bind_dynamic("msvcp140.dll", "__tiramisu_setprecision_apply", 0, nullptr);
}

trt_msvcp140_env make_pe32_msvcp_env(x86_context* ctx);

uint32_t pe32_sb_override_slot(x86_context* ctx, uint32_t sb_va, size_t slot_idx) {
  if (!ctx || !sb_va || !x86_span_mapped(ctx, sb_va, 4u)) return 0;
  x86_crt_state& st = x86_crt_for(ctx);
  const uint32_t vptr = x86_mem_read32(ctx, sb_va);
  if (!vptr || vptr == st.msvcp_vtable_sb) return 0;
  const uint32_t slot_addr = vptr + static_cast<uint32_t>(slot_idx * 4u);
  if (!x86_span_mapped(ctx, slot_addr, 4u)) return 0;
  const uint32_t slot_va = x86_mem_read32(ctx, slot_addr);
  if (!slot_va || slot_va == st.msvcp_sb_traps[slot_idx]) return 0;
  if (!ctx->seh_sentinel || !ctx->running) return 0;
  if (!trt_pe32_is_trap(slot_va) && !x86_span_mapped(ctx, slot_va, 1u)) return 0;
  return slot_va;
}

uint64_t pe32_call_thiscall(x86_context* ctx, uint32_t fn_va, uint32_t self_va,
                            const uint32_t* args, int nargs) {
  const uint32_t saved_eax = ctx->regs.eax;
  const uint32_t saved_ecx = ctx->regs.ecx;
  const uint32_t saved_edx = ctx->regs.edx;
  ctx->regs.ecx = self_va;
  const uint32_t lo = x86_call_guest(ctx, fn_va, args, nargs);
  const uint32_t hi = ctx->regs.edx;
  ctx->regs.eax = saved_eax;
  ctx->regs.ecx = saved_ecx;
  ctx->regs.edx = saved_edx;
  return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
}

void pe32_vcall_sb_lock(void* user, u64 sb_va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 1)) {
    pe32_call_thiscall(ctx, fn, sb, nullptr, 0);
    return;
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  trt_msvcp140_streambuf_lock(&env, sb_va);
}
void pe32_vcall_sb_unlock(void* user, u64 sb_va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 2)) {
    pe32_call_thiscall(ctx, fn, sb, nullptr, 0);
    return;
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  trt_msvcp140_streambuf_unlock(&env, sb_va);
}
i32 pe32_vcall_sb_overflow(void* user, u64 sb_va, i32 ch) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 3)) {
    const uint32_t a = static_cast<uint32_t>(ch);
    return static_cast<i32>(static_cast<uint32_t>(pe32_call_thiscall(ctx, fn, sb, &a, 1)));
  }
  return -1;
}
i32 pe32_vcall_sb_pbackfail(void* user, u64 sb_va, i32 ch) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 4)) {
    const uint32_t a = static_cast<uint32_t>(ch);
    return static_cast<i32>(static_cast<uint32_t>(pe32_call_thiscall(ctx, fn, sb, &a, 1)));
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  return trt_msvcp140_streambuf_pbackfail(&env, sb_va, ch);
}
i64 pe32_vcall_sb_showmanyc(void* user, u64 sb_va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 5)) {
    return static_cast<i64>(pe32_call_thiscall(ctx, fn, sb, nullptr, 0));
  }
  return 0;
}
i32 pe32_vcall_sb_underflow(void* user, u64 sb_va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 6)) {
    return static_cast<i32>(static_cast<uint32_t>(pe32_call_thiscall(ctx, fn, sb, nullptr, 0)));
  }
  return -1;
}
i32 pe32_vcall_sb_uflow(void* user, u64 sb_va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 7)) {
    return static_cast<i32>(static_cast<uint32_t>(pe32_call_thiscall(ctx, fn, sb, nullptr, 0)));
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  return trt_msvcp140_streambuf_uflow(&env, sb_va);
}
i64 pe32_vcall_sb_xsgetn(void* user, u64 sb_va, u64 dst_va, i64 count) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 8)) {
    const uint64_t c = static_cast<uint64_t>(count);
    const uint32_t a[3] = {static_cast<uint32_t>(dst_va),
                           static_cast<uint32_t>(c & 0xffffffffULL),
                           static_cast<uint32_t>(c >> 32)};
    return static_cast<i64>(pe32_call_thiscall(ctx, fn, sb, a, 3));
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  return trt_msvcp140_streambuf_xsgetn(&env, sb_va, dst_va, count);
}
i64 pe32_vcall_sb_xsputn(void* user, u64 sb_va, u64 src_va, i64 count) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 9)) {
    const uint64_t c = static_cast<uint64_t>(count);
    const uint32_t a[3] = {static_cast<uint32_t>(src_va),
                           static_cast<uint32_t>(c & 0xffffffffULL),
                           static_cast<uint32_t>(c >> 32)};
    return static_cast<i64>(pe32_call_thiscall(ctx, fn, sb, a, 3));
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  return trt_msvcp140_streambuf_xsputn(&env, sb_va, src_va, count);
}
u64 pe32_vcall_sb_seekoff(void* user, u64 sb_va, u64 ret_va, i64 off, i32 way, i32 mode) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 10)) {
    const uint64_t o = static_cast<uint64_t>(off);
    const uint32_t a[5] = {static_cast<uint32_t>(ret_va),
                           static_cast<uint32_t>(o & 0xffffffffULL),
                           static_cast<uint32_t>(o >> 32),
                           static_cast<uint32_t>(way),
                           static_cast<uint32_t>(mode)};
    return static_cast<uint32_t>(pe32_call_thiscall(ctx, fn, sb, a, 5));
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  return trt_msvcp140_streambuf_seekoff(&env, sb_va, ret_va, off, way, mode);
}
u64 pe32_vcall_sb_seekpos(void* user, u64 sb_va, u64 ret_va, u64 pos_va, i32 mode) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 11)) {
    uint32_t a[8] = {0};
    a[0] = static_cast<uint32_t>(ret_va);
    if (pos_va && x86_span_mapped(ctx, static_cast<uint32_t>(pos_va), 24u)) {
      for (int i = 0; i < 6; ++i)
        a[1 + i] = x86_mem_read32(ctx, static_cast<uint32_t>(pos_va) + static_cast<uint32_t>(i * 4));
    }
    a[7] = static_cast<uint32_t>(mode);
    return static_cast<uint32_t>(pe32_call_thiscall(ctx, fn, sb, a, 8));
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  return trt_msvcp140_streambuf_seekpos(&env, sb_va, ret_va, pos_va, mode);
}
u64 pe32_vcall_sb_setbuf(void* user, u64 sb_va, u64 buf_va, i64 count) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 12)) {
    const uint64_t c = static_cast<uint64_t>(count);
    const uint32_t a[3] = {static_cast<uint32_t>(buf_va),
                           static_cast<uint32_t>(c & 0xffffffffULL),
                           static_cast<uint32_t>(c >> 32)};
    return static_cast<uint32_t>(pe32_call_thiscall(ctx, fn, sb, a, 3));
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  return trt_msvcp140_streambuf_setbuf(&env, sb_va, buf_va, count);
}
i32 pe32_vcall_sb_sync(void* user, u64 sb_va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 13)) {
    return static_cast<i32>(static_cast<uint32_t>(pe32_call_thiscall(ctx, fn, sb, nullptr, 0)));
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  return trt_msvcp140_streambuf_sync(&env, sb_va);
}
void pe32_vcall_sb_imbue(void* user, u64 sb_va, u64 loc_va) {
  auto* ctx = static_cast<x86_context*>(user);
  const uint32_t sb = static_cast<uint32_t>(sb_va);
  if (const uint32_t fn = pe32_sb_override_slot(ctx, sb, 14)) {
    const uint32_t a = static_cast<uint32_t>(loc_va);
    pe32_call_thiscall(ctx, fn, sb, &a, 1);
    return;
  }
  const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
  trt_msvcp140_streambuf_imbue(&env, sb_va, loc_va);
}

trt_msvcp140_env make_pe32_msvcp_env(x86_context* ctx) {
  x86_crt_state& st = x86_crt_for(ctx);
  x86_msvcp140_ensure_tables(ctx, st);
  trt_msvcp140_env env{};
  env.user = ctx;
  env.is_64 = false;
  env.ptr_size = 4;
  env.read_ptr = &pe32_read_ptr;
  env.write_ptr = &pe32_write_ptr;
  env.read_i32 = &pe32_read_i32;
  env.write_i32 = &pe32_write_i32;
  env.read_i64 = &pe32_read_i64;
  env.write_i64 = &pe32_write_i64;
  env.read_u8 = &pe32_read_u8;
  env.write_u8 = &pe32_write_u8;
  env.host_ptr = &pe32_host_ptr;
  env.alloc = &pe32_alloc;
  env.free_mem = &pe32_free;
  env.mtx_lock = &pe32_mtx_lock;
  env.mtx_unlock = &pe32_mtx_unlock;
  env.mtx_destroy = &pe32_mtx_destroy;
  env.vcall_sb_lock = &pe32_vcall_sb_lock;
  env.vcall_sb_unlock = &pe32_vcall_sb_unlock;
  env.vcall_sb_overflow = &pe32_vcall_sb_overflow;
  env.vcall_sb_pbackfail = &pe32_vcall_sb_pbackfail;
  env.vcall_sb_showmanyc = &pe32_vcall_sb_showmanyc;
  env.vcall_sb_underflow = &pe32_vcall_sb_underflow;
  env.vcall_sb_uflow = &pe32_vcall_sb_uflow;
  env.vcall_sb_xsgetn = &pe32_vcall_sb_xsgetn;
  env.vcall_sb_xsputn = &pe32_vcall_sb_xsputn;
  env.vcall_sb_seekoff = &pe32_vcall_sb_seekoff;
  env.vcall_sb_seekpos = &pe32_vcall_sb_seekpos;
  env.vcall_sb_setbuf = &pe32_vcall_sb_setbuf;
  env.vcall_sb_sync = &pe32_vcall_sb_sync;
  env.vcall_sb_imbue = &pe32_vcall_sb_imbue;
  env.call_ios_pfunc = &pe32_call_ios_pfunc;
  env.throw_failure = &pe32_throw_failure;
  env.vtable_sb = st.msvcp_vtable_sb;
  env.vtable_ios = st.msvcp_vtable_ios;
  env.vtable_istream = st.msvcp_vtable_istream;
  env.vtable_ostream = st.msvcp_vtable_ostream;
  env.vtable_iostream = st.msvcp_vtable_iostream;
  env.vbtable_istream = st.msvcp_vbtable_istream;
  env.vbtable_ostream = st.msvcp_vbtable_ostream;
  env.vbtable_iostream1 = st.msvcp_vbtable_iostream1;
  env.vbtable_iostream2 = st.msvcp_vbtable_iostream2;
  return env;
}

inline i64 pe32_i64_arg(uint32_t lo, uint32_t hi) {
  return static_cast<i64>(static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32));
}

inline void pe32_ret_i64(x86_context* ctx, uint32_t* out, i64 v) {
  const uint64_t bits = static_cast<uint64_t>(v);
  ctx->regs.edx = static_cast<uint32_t>(bits >> 32);
  *out = static_cast<uint32_t>(bits & 0xffffffffULL);
}

i64 pe32_sb_gnavail(x86_context* ctx, uint32_t sb_va) {
  const uint32_t prpos = static_cast<uint32_t>(pe32_read_ptr(ctx, sb_va + kX86SbPrpos));
  if (!prpos || !pe32_read_ptr(ctx, prpos)) return 0;
  const uint32_t prsize = static_cast<uint32_t>(pe32_read_ptr(ctx, sb_va + kX86SbPrsize));
  return prsize ? static_cast<i64>(pe32_read_i32(ctx, prsize)) : 0;
}

i64 pe32_sb_pnavail(x86_context* ctx, uint32_t sb_va) {
  const uint32_t pwpos = static_cast<uint32_t>(pe32_read_ptr(ctx, sb_va + kX86SbPwpos));
  if (!pwpos || !pe32_read_ptr(ctx, pwpos)) return 0;
  const uint32_t pwsize = static_cast<uint32_t>(pe32_read_ptr(ctx, sb_va + kX86SbPwsize));
  return pwsize ? static_cast<i64>(pe32_read_i32(ctx, pwsize)) : 0;
}

void pe32_sb_gbump(x86_context* ctx, uint32_t sb_va, i32 delta) {
  const uint32_t prpos = static_cast<uint32_t>(pe32_read_ptr(ctx, sb_va + kX86SbPrpos));
  const uint32_t prsize = static_cast<uint32_t>(pe32_read_ptr(ctx, sb_va + kX86SbPrsize));
  if (!prpos || !prsize) return;
  pe32_write_ptr(ctx, prpos, pe32_read_ptr(ctx, prpos) + static_cast<u64>(static_cast<i64>(delta)));
  pe32_write_i32(ctx, prsize, pe32_read_i32(ctx, prsize) - delta);
}

void pe32_sb_pbump(x86_context* ctx, uint32_t sb_va, i32 delta) {
  const uint32_t pwpos = static_cast<uint32_t>(pe32_read_ptr(ctx, sb_va + kX86SbPwpos));
  const uint32_t pwsize = static_cast<uint32_t>(pe32_read_ptr(ctx, sb_va + kX86SbPwsize));
  if (!pwpos || !pwsize) return;
  pe32_write_ptr(ctx, pwpos, pe32_read_ptr(ctx, pwpos) + static_cast<u64>(static_cast<i64>(delta)));
  pe32_write_i32(ctx, pwsize, pe32_read_i32(ctx, pwsize) - delta);
}

}  // namespace

static int x86_special_msvcp140(x86_context* ctx, const char* module,
                                const char* symbol, const uint32_t* args,
                                uint32_t* out) {
  if (!ctx || !module || !symbol) return 0;
  const bool is_msvcp140 = strncasecmp(module, "msvcp140", 8) == 0;
  if (!is_msvcp140 && symbol[0] != '?') return 0;

  const uint32_t self = ctx->regs.ecx;

  // _Xlength_error: log + raise MSVC C++ exception (0xE06D7363).
  if (sym_eq(symbol, "?_Xlength_error@std@@YAXPBD@Z")) {
    char msg[256] = {0};
    if (args[0] && x86_span_mapped(ctx, args[0], 1u))
      x86_read_cstr(ctx, args[0], msg, sizeof(msg));
    trt_msvcp140_xlength_error_log(msg);
    uint32_t params[3] = {0x19930520u, 0u, 0u};
    x86_raise_guest_or_halt(ctx, 0xE06D7363u, 1u, 3u, params, "_Xlength_error");
    *out = 0;
    return 1;
  }

  // setprecision + internal manipulator callback trap
  if (sym_eq(symbol, "?setprecision@std@@YA?AU?$_Smanip@_J@1@_J@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    const x86_crt_state& st = x86_crt_for(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_setprecision(
        &env, args[0], st.msvcp_setprec_trap, pe32_i64_arg(args[1], args[2])));
    return 1;
  }
  if (sym_eq(symbol, "__tiramisu_setprecision_apply")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_setprecision_apply(&env, args[0], pe32_i64_arg(args[1], args[2]));
    *out = 0;
    return 1;
  }

  // codecvt<char, char, _Mbstatet>
  if (sym_eq(symbol, "?in@?$codecvt@DDU_Mbstatet@@@std@@QBEHAAU_Mbstatet@@PBD1AAPBDPAD3AAPAD@Z") ||
      sym_eq(symbol, "?out@?$codecvt@DDU_Mbstatet@@@std@@QBEHAAU_Mbstatet@@PBD1AAPBDPAD3AAPAD@Z")) {
    u64 fn_va = 0, tn_va = 0;
    const i32 res = sym_eq(symbol, "?in@?$codecvt@DDU_Mbstatet@@@std@@QBEHAAU_Mbstatet@@PBD1AAPBDPAD3AAPAD@Z")
                        ? trt_msvcp140_codecvt_char_in(args[1], args[2], &fn_va, args[4], args[5], &tn_va)
                        : trt_msvcp140_codecvt_char_out(args[1], args[2], &fn_va, args[4], args[5], &tn_va);
    if (args[3] && x86_span_mapped(ctx, args[3], 4u))
      x86_mem_write32(ctx, args[3], static_cast<uint32_t>(fn_va));
    if (args[6] && x86_span_mapped(ctx, args[6], 4u))
      x86_mem_write32(ctx, args[6], static_cast<uint32_t>(tn_va));
    *out = static_cast<uint32_t>(res);
    return 1;
  }

  // basic_ios<char>
  if (sym_eq(symbol, "??0?$basic_ios@DU?$char_traits@D@std@@@std@@IAE@XZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_basic_ios_ctor(&env, self));
    return 1;
  }
  if (sym_eq(symbol, "??1?$basic_ios@DU?$char_traits@D@std@@@std@@UAE@XZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_basic_ios_dtor(&env, self);
    *out = self;
    return 1;
  }
  if (sym_eq(symbol, "??_E?$basic_ios@DU?$char_traits@D@std@@@std@@UAEPAXI@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_basic_ios_dtor(&env, self);
    if (args[0] & 1u) x86_guest_free(ctx, self);
    *out = self;
    return 1;
  }
  if (sym_eq(symbol, "?clear@?$basic_ios@DU?$char_traits@D@std@@@std@@QAEXH_N@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_basic_ios_clear(&env, self, static_cast<i32>(args[0]), (args[1] & 0xffu) != 0);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?setstate@?$basic_ios@DU?$char_traits@D@std@@@std@@QAEXH_N@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_basic_ios_setstate(&env, self, static_cast<i32>(args[0]), (args[1] & 0xffu) != 0);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?rdbuf@?$basic_ios@DU?$char_traits@D@std@@@std@@QBEPAV?$basic_streambuf@DU?$char_traits@D@std@@@std@@XZ") ||
      sym_eq(symbol, "?rdbuf@?$basic_ios@DU?$char_traits@D@std@@@std@@QBEPAV?$basic_streambuf@DU?$char_traits@D@std@@@2@XZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_basic_ios_rdbuf_get(&env, self));
    return 1;
  }
  if (sym_eq(symbol, "?tie@?$basic_ios@DU?$char_traits@D@std@@@std@@QBEPAV?$basic_ostream@DU?$char_traits@D@std@@@std@@XZ") ||
      sym_eq(symbol, "?tie@?$basic_ios@DU?$char_traits@D@std@@@std@@QBEPAV?$basic_ostream@DU?$char_traits@D@std@@@2@XZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_basic_ios_tie_get(&env, self));
    return 1;
  }
  if (sym_eq(symbol, "?fill@?$basic_ios@DU?$char_traits@D@std@@@std@@QBEDXZ")) {
    *out = (self && x86_span_mapped(ctx, self + kX86BiosFillch, 1u))
               ? static_cast<uint32_t>(x86_mem_read8(ctx, self + kX86BiosFillch))
               : static_cast<uint32_t>(' ');
    return 1;
  }

  // basic_streambuf<char>
  if (sym_eq(symbol, "??0?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAE@XZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_streambuf_ctor(&env, self));
    return 1;
  }
  if (sym_eq(symbol, "??1?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAE@XZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_dtor(&env, self);
    *out = self;
    return 1;
  }
  if (sym_eq(symbol, "??_E?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEPAXI@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_dtor(&env, self);
    if (args[0] & 1u) x86_guest_free(ctx, self);
    *out = self;
    return 1;
  }
  if (sym_eq(symbol, "?_Init@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEXXZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_init_empty(&env, self);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?_Lock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEXXZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_lock(&env, self);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?_Unlock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UAEXXZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_unlock(&env, self);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?overflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHH@Z") ||
      sym_eq(symbol, "?underflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ")) {
    *out = static_cast<uint32_t>(-1);
    return 1;
  }
  if (sym_eq(symbol, "?pbackfail@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHH@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_streambuf_pbackfail(&env, self, static_cast<i32>(args[0])));
    return 1;
  }
  if (sym_eq(symbol, "?showmanyc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JXZ")) {
    pe32_ret_i64(ctx, out, 0);
    return 1;
  }
  if (sym_eq(symbol, "?uflow@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_streambuf_uflow(&env, self));
    return 1;
  }
  if (sym_eq(symbol, "?sputc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHD@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_streambuf_sputc(&env, self, static_cast<i32>(args[0] & 0xffu)));
    return 1;
  }
  if (sym_eq(symbol, "?sputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAE_JPBD_J@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    pe32_ret_i64(ctx, out, trt_msvcp140_streambuf_sputn(&env, self, args[0], pe32_i64_arg(args[1], args[2])));
    return 1;
  }
  if (sym_eq(symbol, "?xsputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPBD_J@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    pe32_ret_i64(ctx, out, trt_msvcp140_streambuf_xsputn(&env, self, args[0], pe32_i64_arg(args[1], args[2])));
    return 1;
  }
  if (sym_eq(symbol, "?xsgetn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE_JPAD_J@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    pe32_ret_i64(ctx, out, trt_msvcp140_streambuf_xsgetn(&env, self, args[0], pe32_i64_arg(args[1], args[2])));
    return 1;
  }
  if (sym_eq(symbol, "?seekoff@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE?AV?$fpos@U_Mbstatet@@@2@_JHH@Z") ||
      sym_eq(symbol, "?seekoff@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE?AV?$fpos@U_Mbstatet@@@2")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_streambuf_seekoff(
        &env, self, args[0], pe32_i64_arg(args[1], args[2]),
        static_cast<i32>(args[3]), static_cast<i32>(args[4])));
    return 1;
  }
  if (sym_eq(symbol, "?seekpos@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE?AV?$fpos@U_Mbstatet@@@2@V32@H@Z") ||
      sym_eq(symbol, "?seekpos@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAE?AV?$fpos@U_Mbstatet@@@2")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    const uint32_t pos_va = ctx->regs.esp + 8u;
    *out = static_cast<uint32_t>(trt_msvcp140_streambuf_seekpos(
        &env, self, args[0], pos_va, static_cast<i32>(args[7])));
    return 1;
  }
  if (sym_eq(symbol, "?setbuf@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEPAV12@PAD_J@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_streambuf_setbuf(
        &env, self, args[0], pe32_i64_arg(args[1], args[2])));
    return 1;
  }
  if (sym_eq(symbol, "?sync@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEHXZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_streambuf_sync(&env, self));
    return 1;
  }
  if (sym_eq(symbol, "?imbue@?$basic_streambuf@DU?$char_traits@D@std@@@std@@MAEXABVlocale@2@@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_imbue(&env, self, args[0]);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?setg@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEXPAD00@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_setg(&env, self, args[0], args[1], args[2]);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?setp@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEXPAD00@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_setp(&env, self, args[0], args[1], args[2]);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?setp@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEXPAD0@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_streambuf_setp(&env, self, args[0], args[0], args[1]);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?_Gnavail@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IBE_JXZ")) {
    pe32_ret_i64(ctx, out, pe32_sb_gnavail(ctx, self));
    return 1;
  }
  if (sym_eq(symbol, "?_Pnavail@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IBE_JXZ")) {
    pe32_ret_i64(ctx, out, pe32_sb_pnavail(ctx, self));
    return 1;
  }
  if (sym_eq(symbol, "?eback@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IBEPADXZ")) {
    const uint32_t p = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPrbuf));
    *out = p ? static_cast<uint32_t>(pe32_read_ptr(ctx, p)) : 0u;
    return 1;
  }
  if (sym_eq(symbol, "?gptr@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IBEPADXZ")) {
    const uint32_t p = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPrpos));
    *out = p ? static_cast<uint32_t>(pe32_read_ptr(ctx, p)) : 0u;
    return 1;
  }
  if (sym_eq(symbol, "?egptr@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IBEPADXZ")) {
    const uint32_t prpos = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPrpos));
    const uint32_t prsize = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPrsize));
    const uint32_t cur = prpos ? static_cast<uint32_t>(pe32_read_ptr(ctx, prpos)) : 0u;
    const i32 cnt = prsize ? pe32_read_i32(ctx, prsize) : 0;
    *out = prpos ? static_cast<uint32_t>(static_cast<int32_t>(cur) + cnt) : 0u;
    return 1;
  }
  if (sym_eq(symbol, "?pbase@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IBEPADXZ")) {
    const uint32_t p = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPwbuf));
    *out = p ? static_cast<uint32_t>(pe32_read_ptr(ctx, p)) : 0u;
    return 1;
  }
  if (sym_eq(symbol, "?pptr@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IBEPADXZ")) {
    const uint32_t p = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPwpos));
    *out = p ? static_cast<uint32_t>(pe32_read_ptr(ctx, p)) : 0u;
    return 1;
  }
  if (sym_eq(symbol, "?epptr@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IBEPADXZ")) {
    const uint32_t pwpos = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPwpos));
    const uint32_t pwsize = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPwsize));
    const uint32_t cur = pwpos ? static_cast<uint32_t>(pe32_read_ptr(ctx, pwpos)) : 0u;
    const i32 cnt = pwsize ? pe32_read_i32(ctx, pwsize) : 0;
    *out = pwpos ? static_cast<uint32_t>(static_cast<int32_t>(cur) + cnt) : 0u;
    return 1;
  }
  if (sym_eq(symbol, "?gbump@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEXH@Z")) {
    pe32_sb_gbump(ctx, self, static_cast<i32>(args[0]));
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?pbump@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEXH@Z")) {
    pe32_sb_pbump(ctx, self, static_cast<i32>(args[0]));
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?_Gninc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEPADXZ")) {
    const uint32_t prpos = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPrpos));
    const uint32_t cur = prpos ? static_cast<uint32_t>(pe32_read_ptr(ctx, prpos)) : 0u;
    pe32_sb_gbump(ctx, self, 1);
    *out = cur;
    return 1;
  }
  if (sym_eq(symbol, "?_Gndec@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEPADXZ")) {
    pe32_sb_gbump(ctx, self, -1);
    const uint32_t prpos = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPrpos));
    *out = prpos ? static_cast<uint32_t>(pe32_read_ptr(ctx, prpos)) : 0u;
    return 1;
  }
  if (sym_eq(symbol, "?_Pninc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IAEPADXZ")) {
    const uint32_t pwpos = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPwpos));
    const uint32_t cur = pwpos ? static_cast<uint32_t>(pe32_read_ptr(ctx, pwpos)) : 0u;
    pe32_sb_pbump(ctx, self, 1);
    *out = cur;
    return 1;
  }
  if (sym_eq(symbol, "?sgetc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHXZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    if (pe32_sb_gnavail(ctx, self) > 0) {
      const uint32_t prpos = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPrpos));
      const uint32_t cur = prpos ? static_cast<uint32_t>(pe32_read_ptr(ctx, prpos)) : 0u;
      *out = cur ? static_cast<uint32_t>(pe32_read_u8(ctx, cur)) : static_cast<uint32_t>(-1);
    } else {
      *out = static_cast<uint32_t>(env.vcall_sb_underflow ? env.vcall_sb_underflow(ctx, self) : -1);
    }
    return 1;
  }
  if (sym_eq(symbol, "?sbumpc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QAEHXZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    if (pe32_sb_gnavail(ctx, self) > 0) {
      const uint32_t prpos = static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbPrpos));
      const uint32_t cur = prpos ? static_cast<uint32_t>(pe32_read_ptr(ctx, prpos)) : 0u;
      const uint32_t ch = cur ? static_cast<uint32_t>(pe32_read_u8(ctx, cur)) : static_cast<uint32_t>(-1);
      if (cur) pe32_sb_gbump(ctx, self, 1);
      *out = ch;
    } else {
      *out = static_cast<uint32_t>(env.vcall_sb_uflow ? env.vcall_sb_uflow(ctx, self) : -1);
    }
    return 1;
  }
  if (sym_eq(symbol, "?getloc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QBE?AVlocale@2@XZ")) {
    const uint32_t ret_va = args[0];
    if (ret_va && x86_span_mapped(ctx, ret_va, kX86LocSize)) {
      const uint32_t loc_va = self ? static_cast<uint32_t>(pe32_read_ptr(ctx, self + kX86SbLoc)) : 0u;
      if (loc_va && x86_span_mapped(ctx, loc_va, kX86LocSize)) {
        memcpy(ctx->mem.base + ret_va, ctx->mem.base + loc_va, kX86LocSize);
      } else {
        memset(ctx->mem.base + ret_va, 0, kX86LocSize);
      }
    }
    *out = ret_va;
    return 1;
  }

  // basic_istream<char>
  if (sym_eq(symbol, "??0?$basic_istream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@_N@Z") ||
      sym_eq(symbol, "??0?$basic_istream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@_N1@Z") ||
      sym_eq(symbol, "??0?$basic_istream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@std@@@Z") ||
      sym_eq(symbol, "??0?$basic_istream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z") ||
      sym_eq(symbol, "??0?$basic_istream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_t")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    const bool has_noinit = strstr(symbol, "_N1@Z") != nullptr;
    const bool has_isstd = has_noinit || strstr(symbol, "_N@Z") != nullptr ||
                           sym_eq(symbol, "??0?$basic_istream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_t");
    const bool isstd = has_isstd ? ((args[1] & 0xffu) != 0) : false;
    const bool noinit = has_noinit ? ((args[2] & 0xffu) != 0) : false;
    const bool virt_init = has_noinit ? (args[3] != 0) : (has_isstd ? (args[2] != 0) : (args[1] != 0));
    *out = static_cast<uint32_t>(
        trt_msvcp140_basic_istream_ctor(&env, self, args[0], isstd, noinit, virt_init));
    return 1;
  }
  if (sym_eq(symbol, "?read@?$basic_istream@DU?$char_traits@D@std@@@std@@QAEAAV12@PAD_J@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_basic_istream_read(
        &env, self, args[0], pe32_i64_arg(args[1], args[2])));
    return 1;
  }
  if (sym_eq(symbol, "?seekg@?$basic_istream@DU?$char_traits@D@std@@@std@@QAEAAV12@_JH@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_basic_istream_seekg(
        &env, self, pe32_i64_arg(args[0], args[1]), static_cast<i32>(args[2])));
    return 1;
  }
  if (sym_eq(symbol, "?tellg@?$basic_istream@DU?$char_traits@D@std@@@std@@QAE?AV?$fpos@U_Mbstatet@@@2@XZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_basic_istream_tellg(&env, self, args[0]));
    return 1;
  }

  // basic_ostream<char>
  if (sym_eq(symbol, "??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@_N@Z") ||
      sym_eq(symbol, "??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@std@@@Z") ||
      sym_eq(symbol, "??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z") ||
      sym_eq(symbol, "??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_t")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    const bool has_isstd = strstr(symbol, "_N@Z") != nullptr ||
                           sym_eq(symbol, "??0?$basic_ostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_t");
    const bool isstd = has_isstd ? ((args[1] & 0xffu) != 0) : false;
    const bool virt_init = has_isstd ? (args[2] != 0) : (args[1] != 0);
    *out = static_cast<uint32_t>(
        trt_msvcp140_basic_ostream_ctor(&env, self, args[0], isstd, virt_init));
    return 1;
  }
  if (sym_eq(symbol, "?flush@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV12@XZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_basic_ostream_flush(&env, self));
    return 1;
  }
  if (sym_eq(symbol, "?_Osfx@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEXXZ")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    trt_msvcp140_basic_ostream_osfx(&env, self);
    *out = 0;
    return 1;
  }
  if (sym_eq(symbol, "?write@?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV12@PBD_J@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(trt_msvcp140_basic_ostream_write(
        &env, self, args[0], pe32_i64_arg(args[1], args[2])));
    return 1;
  }
  if (sym_eq(symbol, "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@N@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    const uint64_t bits = static_cast<uint64_t>(args[0]) | (static_cast<uint64_t>(args[1]) << 32);
    double d = 0.0;
    memcpy(&d, &bits, sizeof(d));
    *out = static_cast<uint32_t>(trt_msvcp140_basic_ostream_print_double(&env, self, d));
    return 1;
  }
  if (sym_eq(symbol, "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@M@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    float f = 0.0f;
    memcpy(&f, &args[0], sizeof(f));
    *out = static_cast<uint32_t>(
        trt_msvcp140_basic_ostream_print_double(&env, self, static_cast<double>(f)));
    return 1;
  }
  if (sym_eq(symbol, "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@P6AAAVios_base@1@AAV21@@Z@Z") ||
      sym_eq(symbol, "??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QAEAAV01@P6AAAVios_base@1@AAV21@@Z@")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(
        trt_msvcp140_basic_ostream_print_func_ios_base(&env, self, args[0]));
    return 1;
  }

  // basic_iostream<char>
  if (sym_eq(symbol, "??0?$basic_iostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z") ||
      sym_eq(symbol, "??0?$basic_iostream@DU?$char_traits@D@std@@@std@@QAE@PAV?$basic_streambuf@DU?$char_traits@D@std@@@std@@@Z")) {
    const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
    *out = static_cast<uint32_t>(
        trt_msvcp140_basic_iostream_ctor(&env, self, args[0], args[1] != 0));
    return 1;
  }
  if (sym_eq(symbol, "??1?$basic_istream@DU?$char_traits@D@std@@@std@@UAE@XZ") ||
      sym_eq(symbol, "??1?$basic_ostream@DU?$char_traits@D@std@@@std@@UAE@XZ") ||
      sym_eq(symbol, "??1?$basic_iostream@DU?$char_traits@D@std@@@std@@UAE@XZ")) {
    *out = self;
    return 1;
  }
  if (sym_eq(symbol, "??_E?$basic_istream@DU?$char_traits@D@std@@@std@@UAEPAXI@Z") ||
      sym_eq(symbol, "??_E?$basic_ostream@DU?$char_traits@D@std@@@std@@UAEPAXI@Z") ||
      sym_eq(symbol, "??_E?$basic_iostream@DU?$char_traits@D@std@@@std@@UAEPAXI@Z")) {
    if (self) {
      const trt_msvcp140_env env = make_pe32_msvcp_env(ctx);
      // ??_E receives the DERIVED object; basic_ios_dtor needs the virtual-base
      // subobject (vbtable displacement), else it frees fmtflags/precision as pointers.
      uint32_t ios_va = self;
      const uint32_t vptr = static_cast<uint32_t>(pe32_read_ptr(ctx, self));
      if (vptr && x86_span_mapped(ctx, vptr + 4u, 4u)) {
        const i32 disp = pe32_read_i32(ctx, vptr + 4u);
        if (disp > 0 && disp < 4096) ios_va = self + static_cast<uint32_t>(disp);
      }
      trt_msvcp140_basic_ios_dtor(&env, ios_va);
      if (args[0] & 1u) x86_guest_free(ctx, self);
    }
    *out = self;
    return 1;
  }

  return 0;
}
