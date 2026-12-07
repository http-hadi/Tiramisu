// trt_msvcp140_core.inc — shared msvcp140 iostream/locale/MP core for the
// Wine-port "having" engine (module 2).
//
// Included by src/trt/bridge_msvcrt.cpp (compiled into libtrt.a). DEFINES
// every trt_msvcp140_* function declared in src/trt/bridge_msvcrt.h — the
// single shared host implementation used by BOTH lanes:
//   - PE64 bridge table (k_msvcp140_fns in bridge_msvcrt.cpp)
//   - PE32 trap lane (x86_special_msvcp140 in x86_bridge.cpp / x86_msvcp140.inc)
// One implementation, two calling conventions; never duplicate logic.
//
// Wine source: dlls/msvcp90/{ios.c, locale.c, exception.c, msvcp90.h}
// compiled for _MSVCP_VER=140 per dlls/msvcp140/Makefile.in at pinned
// commit 42c95e676ec8 (wine-mirror/wine, Release 12.0-rc1, 2026-12-04).
// Attribution: see THIRD-PARTY.md and THIRD_PARTY_NOTICES.md (LGPL-2.1).
//
// POSIX->UWP adapter mapping (~/workspace/wine-port-design.md section 3):
// - pthreads/locks: Wine mutex/lock -> env->mtx_lock/unlock (PE32 shares
//   x86_crt_state::guest_mtx used by _Mtx_*; PE64 uses host recursive_mutex).
//   No pthread_* in ported code.
// - Heap/pointers: Wine operator_new/delete -> env->alloc/free_mem (PE64 uses
//   budgeted crt_malloc/crt_free; PE32 uses x86_guest_alloc/x86_guest_free).
//   No host pointers ever appear in PE32 guest memory.
// - C++ EH throw: Wine _CxxThrowException -> existing crt__CxxThrowException
//   (PE64) / x86_raise_guest_or_halt 0xE06D7363 (PE32). Catch/unwind out of scope.
// - Locale/facets: Wine locale.c -> C-locale pass-through for codecvt<char>,
//   locale pointer management for imbue, portable snprintf for operator<<(double).
//   Full dynamic locale facet registry excluded (out of scope).
// - _MP_*: Wine msvcp140.spec @ 42c95e676ec8 marks these @ stub; implemented
//   as pure 5x32-bit-limb arithmetic matching MSVC STL <random> _MP_arr.

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

enum msvcp140_fmtflags : i32 {
  kFmtSkipws = 0x0001,
  kFmtUnitbuf = 0x0002,
  kFmtUppercase = 0x0004,
  kFmtShowbase = 0x0008,
  kFmtShowpoint = 0x0010,
  kFmtShowpos = 0x0020,
  kFmtLeft = 0x0040,
  kFmtRight = 0x0080,
  kFmtInternal = 0x0100,
  kFmtDec = 0x0200,
  kFmtFixed = 0x2000,
  kFmtScientific = 0x1000,
  kFmtAdjustfield = kFmtLeft | kFmtRight | kFmtInternal,
  kFmtFloatfield = kFmtFixed | kFmtScientific,
  kFmtMask = 0xffff
};

enum msvcp140_iostate : i32 {
  kIoGoodbit = 0x00,
  kIoEofbit = 0x01,
  kIoFailbit = 0x02,
  kIoBadbit = 0x04,
  kIoHardfail = 0x10,
  kIoMask = 0x17
};

enum msvcp140_openmode : i32 {
  kModeIn = 0x01,
  kModeOut = 0x02
};

enum msvcp140_seekdir : i32 {
  kSeekBeg = 0x0,
  kSeekCur = 0x1,
  kSeekEnd = 0x2
};

enum msvcp140_codecvt_res : i32 {
  kCodecvtOk = 0,
  kCodecvtPartial = 1,
  kCodecvtError = 2,
  kCodecvtNoconv = 3
};

// Exact MSVC ABI offsets verified against Wine dlls/msvcp90/msvcp90.h,
// dlls/msvcp90/ios.c, and dlls/msvcp140/Makefile.in (_MSVCP_VER=140,
// BASIC_IOS_VTORDISP=1) at pinned commit 42c95e676ec8.
// Note on 32-bit vs 64-bit offsets:
//   - msvcp90.h:29-31 defines streamsize/streamoff as INT64 when _MSVCP_VER>=100.
//   - ios.c:158-164 defines basic_istream_char as { vbtable*, streamsize count }.
//     On MSVC x86 (/Zp8), INT64 aligns to 8 bytes after the 4-byte vbptr,
//     placing count (_Chcount) at offset 8 and making sizeof(basic_istream_char)==16
//     on both 32-bit and 64-bit; hence basic_iostream_char::base2 (ios.c:174-180)
//     starts at offset 16 on both lanes.
struct msvcp140_abi_offsets {
  // basic_streambuf<char>
  u32 sb_rbuf, sb_wbuf, sb_prbuf, sb_pwbuf;
  u32 sb_rpos, sb_wpos, sb_prpos, sb_pwpos;
  u32 sb_rsize, sb_wsize, sb_prsize, sb_pwsize;
  u32 sb_loc;
  u32 sb_size;
  // ios_base
  u32 ib_stdstr, ib_state, ib_except, ib_fmtfl;
  u32 ib_prec, ib_wide, ib_arr, ib_calls, ib_loc;
  // basic_ios<char>
  u32 bios_strbuf, bios_stream, bios_fillch, bios_size;
  // basic_istream<char> & basic_iostream<char>
  u32 is_chcount;
  u32 iostream_base2;
  // locale
  u32 loc_size;
};

static inline msvcp140_abi_offsets get_abi_offsets(bool is_64) {
  if (is_64) {
    return {
        /* sb */ 8, 16, 24, 32, 40, 48, 56, 64, 72, 76, 80, 88, 96, 104,
        /* ib */ 8, 16, 20, 24, 32, 40, 48, 56, 64,
        /* bios */ 72, 80, 88, 96,
        /* is / iostream */ 8, 16,
        /* loc */ 16,
    };
  }
  return {
      /* sb */ 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56,
      /* ib */ 8, 12, 16, 20, 24, 32, 40, 44, 48,
      /* bios */ 56, 60, 64, 72,
      /* is / iostream */ 8, 16,
      /* loc */ 8,
  };
}

static inline u64 get_basic_ios_va(const trt_msvcp140_env* env, u64 stream_va) {
  if (!stream_va) return 0;
  const u64 vbtable_va = env->read_ptr(env->user, stream_va);
  if (!vbtable_va) return 0;
  const i32 disp = env->read_i32(env->user, vbtable_va + 4);
  if (disp <= 0 || disp > 4096) return 0;
  return stream_va + (u64)disp;
}

static inline void write_fpos_invalid(const trt_msvcp140_env* env, u64 ret_va) {
  if (!ret_va) return;
  env->write_i64(env->user, ret_va + 0, -1);
  env->write_i64(env->user, ret_va + 8, 0);
  env->write_i64(env->user, ret_va + 16, 0);
}

static inline bool fpos_is_invalid(const trt_msvcp140_env* env, u64 fpos_va) {
  if (!fpos_va) return true;
  return env->read_i64(env->user, fpos_va + 0) == -1 &&
         env->read_i64(env->user, fpos_va + 8) == 0 &&
         env->read_i32(env->user, fpos_va + 16) == 0;
}

static inline i64 sb_gnavail(const trt_msvcp140_env* env, const msvcp140_abi_offsets& off, u64 sb_va) {
  const u64 prpos = env->read_ptr(env->user, sb_va + off.sb_prpos);
  if (!prpos) return 0;
  if (!env->read_ptr(env->user, prpos)) return 0;
  const u64 prsize = env->read_ptr(env->user, sb_va + off.sb_prsize);
  return prsize ? (i64)env->read_i32(env->user, prsize) : 0;
}

static inline i64 sb_pnavail(const trt_msvcp140_env* env, const msvcp140_abi_offsets& off, u64 sb_va) {
  const u64 pwpos = env->read_ptr(env->user, sb_va + off.sb_pwpos);
  if (!pwpos) return 0;
  if (!env->read_ptr(env->user, pwpos)) return 0;
  const u64 pwsize = env->read_ptr(env->user, sb_va + off.sb_pwsize);
  return pwsize ? (i64)env->read_i32(env->user, pwsize) : 0;
}

static inline void sb_gbump_inline(const trt_msvcp140_env* env, const msvcp140_abi_offsets& off,
                                   u64 sb_va, i32 delta) {
  const u64 prpos = env->read_ptr(env->user, sb_va + off.sb_prpos);
  const u64 prsize = env->read_ptr(env->user, sb_va + off.sb_prsize);
  if (!prpos || !prsize) return;
  const u64 cur = env->read_ptr(env->user, prpos);
  const i32 cnt = env->read_i32(env->user, prsize);
  env->write_ptr(env->user, prpos, (u64)((i64)cur + delta));
  env->write_i32(env->user, prsize, cnt - delta);
}

static inline void sb_pbump_inline(const trt_msvcp140_env* env, const msvcp140_abi_offsets& off,
                                   u64 sb_va, i32 delta) {
  const u64 pwpos = env->read_ptr(env->user, sb_va + off.sb_pwpos);
  const u64 pwsize = env->read_ptr(env->user, sb_va + off.sb_pwsize);
  if (!pwpos || !pwsize) return;
  const u64 cur = env->read_ptr(env->user, pwpos);
  const i32 cnt = env->read_i32(env->user, pwsize);
  env->write_ptr(env->user, pwpos, (u64)((i64)cur + delta));
  env->write_i32(env->user, pwsize, cnt - delta);
}

// Wine dlls/msvcp90/ios.c (basic_ostream_char_sentry_create / destroy @ 42c95e676ec8)
static bool ostream_sentry_create(const trt_msvcp140_env* env, const msvcp140_abi_offsets& off,
                                  u64 ostr_va) {
  const u64 bios_va = get_basic_ios_va(env, ostr_va);
  if (!bios_va) return false;
  const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
  if (sb_va && env->vcall_sb_lock) env->vcall_sb_lock(env->user, sb_va);
  const i32 state = env->read_i32(env->user, bios_va + off.ib_state);
  const u64 tie_va = env->read_ptr(env->user, bios_va + off.bios_stream);
  if (state == kIoGoodbit && tie_va) trt_msvcp140_basic_ostream_flush(env, tie_va);
  return env->read_i32(env->user, bios_va + off.ib_state) == kIoGoodbit;
}

static void ostream_sentry_destroy(const trt_msvcp140_env* env, const msvcp140_abi_offsets& off,
                                   u64 ostr_va) {
  const u64 bios_va = get_basic_ios_va(env, ostr_va);
  if (!bios_va) return;
  const i32 state = env->read_i32(env->user, bios_va + off.ib_state);
  if (state == kIoGoodbit) trt_msvcp140_basic_ostream_osfx(env, ostr_va);
  const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
  if (sb_va && env->vcall_sb_unlock) env->vcall_sb_unlock(env->user, sb_va);
}

// Wine dlls/msvcp90/ios.c (basic_istream_char_sentry_create / destroy @ 42c95e676ec8)
static bool istream_sentry_create(const trt_msvcp140_env* env, const msvcp140_abi_offsets& off,
                                  u64 istr_va) {
  const u64 bios_va = get_basic_ios_va(env, istr_va);
  if (!bios_va) return false;
  const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
  if (sb_va && env->vcall_sb_lock) env->vcall_sb_lock(env->user, sb_va);
  i32 state = env->read_i32(env->user, bios_va + off.ib_state);
  if (state == kIoGoodbit) {
    const u64 tie_va = env->read_ptr(env->user, bios_va + off.bios_stream);
    if (tie_va) trt_msvcp140_basic_ostream_flush(env, tie_va);
    state = env->read_i32(env->user, bios_va + off.ib_state);
  }
  if (state != kIoGoodbit) {
    trt_msvcp140_basic_ios_setstate(env, bios_va, kIoFailbit, false);
    return false;
  }
  return true;
}

static void istream_sentry_destroy(const trt_msvcp140_env* env, const msvcp140_abi_offsets& off,
                                   u64 istr_va) {
  const u64 bios_va = get_basic_ios_va(env, istr_va);
  if (!bios_va) return;
  const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
  if (sb_va && env->vcall_sb_unlock) env->vcall_sb_unlock(env->user, sb_va);
}

// Wine dlls/msvcp90/locale.c (num_put_char__Ffmt @ 42c95e676ec8)
static void build_double_fmt(char fmt[12], i32 fmtfl) {
  const i32 type = fmtfl & kFmtFloatfield;
  char* p = fmt;
  *p++ = '%';
  if (fmtfl & kFmtShowpos) *p++ = '+';
  if (fmtfl & kFmtShowpoint) *p++ = '#';
  *p++ = '.';
  *p++ = '*';
  if (type == kFmtFixed) {
    *p++ = 'f';
  } else if (type == kFmtScientific) {
    *p++ = (fmtfl & kFmtUppercase) ? 'E' : 'e';
  } else if (type == (kFmtFixed | kFmtScientific)) {
    *p++ = (fmtfl & kFmtUppercase) ? 'A' : 'a';
  } else {
    *p++ = (fmtfl & kFmtUppercase) ? 'G' : 'g';
  }
  *p = '\0';
}

}  // namespace

// ---- Multi-precision arithmetic (_MP_*) -------------------------------------
// Note: Wine dlls/msvcp140/msvcp140.spec @ 42c95e676ec8 marks ?_MP_* as @ stub.
// Pure 5x32-bit-limb arithmetic (u[0..4], radix 2^32) matching MSVC STL <random>
// _MP_arr contract; zero POSIX/OS dependencies.
extern "C" void trt_msvcp140_mp_mul(u64* arr, u64 m0, u64 m1) {
  if (!arr) return;
  const u64 a0 = m0 & 0xffffffffULL;
  const u64 a1 = m0 >> 32;
  const u64 b0 = m1 & 0xffffffffULL;
  const u64 b1 = m1 >> 32;

  const u64 p00 = a0 * b0;
  const u64 p01 = a0 * b1;
  const u64 p10 = a1 * b0;
  const u64 p11 = a1 * b1;

  const u64 d0 = p00 & 0xffffffffULL;
  const u64 mid1 = (p00 >> 32) + (p01 & 0xffffffffULL) + (p10 & 0xffffffffULL);
  const u64 d1 = mid1 & 0xffffffffULL;
  const u64 mid2 = (mid1 >> 32) + (p01 >> 32) + (p10 >> 32) + (p11 & 0xffffffffULL);
  const u64 d2 = mid2 & 0xffffffffULL;
  const u64 d3 = (mid2 >> 32) + (p11 >> 32);

  arr[0] = d0;
  arr[1] = d1;
  arr[2] = d2;
  arr[3] = d3 & 0xffffffffULL;
  arr[4] = d3 >> 32;
}

extern "C" void trt_msvcp140_mp_add(u64* arr, u64 val) {
  if (!arr) return;
  u64 carry = val & 0xffffffffULL;
  u64 sum = arr[0] + carry;
  arr[0] = sum & 0xffffffffULL;
  carry = (sum >> 32) + (val >> 32);
  for (int i = 1; i < 5; ++i) {
    sum = arr[i] + carry;
    arr[i] = sum & 0xffffffffULL;
    carry = sum >> 32;
  }
}

extern "C" void trt_msvcp140_mp_rem(u64* arr, u64 d) {
  if (!arr) return;
  if (d == 0) {
    for (int i = 0; i < 5; ++i) arr[i] = 0;
    return;
  }
  u64 rem = 0;
  for (int limb = 4; limb >= 0; --limb) {
    const u32 w = (u32)(arr[limb] & 0xffffffffULL);
    for (int bit = 31; bit >= 0; --bit) {
      const u64 carry = rem >> 63;
      rem = (rem << 1) | ((u64)(w >> bit) & 1ULL);
      if (carry || rem >= d) rem -= d;
    }
  }
  arr[0] = rem & 0xffffffffULL;
  arr[1] = rem >> 32;
  arr[2] = 0;
  arr[3] = 0;
  arr[4] = 0;
}

extern "C" u64 trt_msvcp140_mp_get(const u64* arr) {
  if (!arr) return 0;
  return (arr[1] << 32) | (arr[0] & 0xffffffffULL);
}

// ---- codecvt<char, char, _Mbstatet> -----------------------------------------
// Wine dlls/msvcp90/locale.c:3364-3373 (codecvt_char_do_in) and 3402-3411
// (codecvt_char_do_out) @ 42c95e676ec8: both set *from_next=from, *to_next=to,
// and return CODECVT_noconv (3) without copying.
extern "C" i32 trt_msvcp140_codecvt_char_in(u64 from_va, u64 from_end_va, u64* from_next_out,
                                             u64 to_va, u64 to_end_va, u64* to_next_out) {
  (void)from_end_va;
  (void)to_end_va;
  if (from_next_out) *from_next_out = from_va;
  if (to_next_out) *to_next_out = to_va;
  return kCodecvtNoconv;
}

extern "C" i32 trt_msvcp140_codecvt_char_out(u64 from_va, u64 from_end_va, u64* from_next_out,
                                              u64 to_va, u64 to_end_va, u64* to_next_out) {
  (void)from_end_va;
  (void)to_end_va;
  if (from_next_out) *from_next_out = from_va;
  if (to_next_out) *to_next_out = to_va;
  return kCodecvtNoconv;
}

// ---- _Xlength_error log helper ----------------------------------------------
// Wine dlls/msvcp90/exception.c (_Xlength_error @ 42c95e676ec8)
extern "C" void trt_msvcp140_xlength_error_log(const char* msg) {
  char buf[256];
  snprintf(buf, sizeof(buf), "msvcp140: _Xlength_error(%s)", msg ? msg : "");
  trt_core_log(buf);
}

// ---- setprecision -----------------------------------------------------------
// Wine dlls/msvcp90/ios.c (setprecision / setprecision_func @ 42c95e676ec8)
extern "C" u64 trt_msvcp140_setprecision(const trt_msvcp140_env* env, u64 ret_va,
                                         u64 pfunc_va, i64 prec) {
  if (!env || !ret_va) return ret_va;
  env->write_ptr(env->user, ret_va + 0, pfunc_va);
  env->write_i64(env->user, ret_va + 8, prec);
  return ret_va;
}

extern "C" void trt_msvcp140_setprecision_apply(const trt_msvcp140_env* env, u64 ios_base_va,
                                                i64 prec) {
  if (!env || !ios_base_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  env->write_i64(env->user, ios_base_va + off.ib_prec, prec);
}

// ---- basic_streambuf<char> --------------------------------------------------
// Wine dlls/msvcp90/ios.c (basic_streambuf_char_* @ 42c95e676ec8)
extern "C" void trt_msvcp140_streambuf_setp(const trt_msvcp140_env* env, u64 self_va,
                                            u64 first, u64 next, u64 last) {
  if (!env || !self_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  env->write_ptr(env->user, self_va + off.sb_wbuf, first);
  env->write_ptr(env->user, self_va + off.sb_wpos, next);
  env->write_i32(env->user, self_va + off.sb_wsize, (i32)((i64)last - (i64)next));
}

extern "C" void trt_msvcp140_streambuf_setg(const trt_msvcp140_env* env, u64 self_va,
                                            u64 first, u64 next, u64 last) {
  if (!env || !self_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  env->write_ptr(env->user, self_va + off.sb_rbuf, first);
  env->write_ptr(env->user, self_va + off.sb_rpos, next);
  env->write_i32(env->user, self_va + off.sb_rsize, (i32)((i64)last - (i64)next));
}

extern "C" void trt_msvcp140_streambuf_init_empty(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  env->write_ptr(env->user, self_va + off.sb_prbuf, self_va + off.sb_rbuf);
  env->write_ptr(env->user, self_va + off.sb_pwbuf, self_va + off.sb_wbuf);
  env->write_ptr(env->user, self_va + off.sb_prpos, self_va + off.sb_rpos);
  env->write_ptr(env->user, self_va + off.sb_pwpos, self_va + off.sb_wpos);
  env->write_ptr(env->user, self_va + off.sb_prsize, self_va + off.sb_rsize);
  env->write_ptr(env->user, self_va + off.sb_pwsize, self_va + off.sb_wsize);
  trt_msvcp140_streambuf_setp(env, self_va, 0, 0, 0);
  trt_msvcp140_streambuf_setg(env, self_va, 0, 0, 0);
}

extern "C" void trt_msvcp140_streambuf_init(const trt_msvcp140_env* env, u64 self_va,
                                            u64 gf, u64 gn, u64 gc, u64 pf, u64 pn, u64 pc) {
  if (!env || !self_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  env->write_ptr(env->user, self_va + off.sb_prbuf, gf);
  env->write_ptr(env->user, self_va + off.sb_pwbuf, pf);
  env->write_ptr(env->user, self_va + off.sb_prpos, gn);
  env->write_ptr(env->user, self_va + off.sb_pwpos, pn);
  env->write_ptr(env->user, self_va + off.sb_prsize, gc);
  env->write_ptr(env->user, self_va + off.sb_pwsize, pc);
}

extern "C" u64 trt_msvcp140_streambuf_ctor(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return self_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  env->write_ptr(env->user, self_va, env->vtable_sb);
  const u64 loc_va = env->alloc(env->user, off.loc_size);
  env->write_ptr(env->user, self_va + off.sb_loc, loc_va);
  trt_msvcp140_streambuf_init_empty(env, self_va);
  return self_va;
}

extern "C" void trt_msvcp140_streambuf_dtor(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  if (env->mtx_destroy) env->mtx_destroy(env->user, self_va);
  const u64 loc_va = env->read_ptr(env->user, self_va + off.sb_loc);
  if (loc_va) {
    env->free_mem(env->user, loc_va);
    env->write_ptr(env->user, self_va + off.sb_loc, 0);
  }
}

extern "C" void trt_msvcp140_streambuf_lock(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return;
  if (env->mtx_lock) env->mtx_lock(env->user, self_va);
}

extern "C" void trt_msvcp140_streambuf_unlock(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return;
  if (env->mtx_unlock) env->mtx_unlock(env->user, self_va);
}

extern "C" i32 trt_msvcp140_streambuf_sputc(const trt_msvcp140_env* env, u64 self_va, i32 ch) {
  if (!env || !self_va) return -1;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  if (sb_pnavail(env, off, self_va) > 0) {
    const u64 pwpos = env->read_ptr(env->user, self_va + off.sb_pwpos);
    const u64 cur = env->read_ptr(env->user, pwpos);
    env->write_u8(env->user, cur, (u8)ch);
    sb_pbump_inline(env, off, self_va, 1);
    return (i32)(u8)ch;
  }
  return env->vcall_sb_overflow ? env->vcall_sb_overflow(env->user, self_va, (i32)(u8)ch) : -1;
}

extern "C" i64 trt_msvcp140_streambuf_xsputn(const trt_msvcp140_env* env, u64 self_va,
                                             u64 ptr_va, i64 count) {
  if (!env || !self_va || !ptr_va || count <= 0) return 0;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  i64 copied = 0;
  while (copied < count) {
    i64 chunk = sb_pnavail(env, off, self_va);
    if (chunk > count - copied) chunk = count - copied;
    if (chunk > 0) {
      const u64 pwpos = env->read_ptr(env->user, self_va + off.sb_pwpos);
      const u64 dst_va = env->read_ptr(env->user, pwpos);
      void* dst_h = env->host_ptr(env->user, dst_va, (size_t)chunk);
      void* src_h = env->host_ptr(env->user, ptr_va + (u64)copied, (size_t)chunk);
      if (dst_h && src_h) {
        memcpy(dst_h, src_h, (size_t)chunk);
      } else {
        for (i64 i = 0; i < chunk; ++i)
          env->write_u8(env->user, dst_va + (u64)i, env->read_u8(env->user, ptr_va + (u64)copied + (u64)i));
      }
      sb_pbump_inline(env, off, self_va, (i32)chunk);
      copied += chunk;
    } else {
      const u8 ch = env->read_u8(env->user, ptr_va + (u64)copied);
      const i32 r = env->vcall_sb_overflow ? env->vcall_sb_overflow(env->user, self_va, (i32)ch) : -1;
      if (r == -1) break;
      ++copied;
    }
  }
  return copied;
}

extern "C" i64 trt_msvcp140_streambuf_sputn(const trt_msvcp140_env* env, u64 self_va,
                                            u64 ptr_va, i64 count) {
  if (!env || !self_va) return 0;
  if (env->vcall_sb_xsputn) return env->vcall_sb_xsputn(env->user, self_va, ptr_va, count);
  return trt_msvcp140_streambuf_xsputn(env, self_va, ptr_va, count);
}

extern "C" i32 trt_msvcp140_streambuf_uflow(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return -1;
  const i32 u = env->vcall_sb_underflow ? env->vcall_sb_underflow(env->user, self_va) : -1;
  if (u == -1) return -1;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 prpos = env->read_ptr(env->user, self_va + off.sb_prpos);
  if (!prpos) return -1;
  const u64 cur = env->read_ptr(env->user, prpos);
  if (!cur) return -1;
  const i32 ret = (i32)env->read_u8(env->user, cur);
  sb_gbump_inline(env, off, self_va, 1);
  return ret;
}

extern "C" i64 trt_msvcp140_streambuf_xsgetn(const trt_msvcp140_env* env, u64 self_va,
                                             u64 ptr_va, i64 count) {
  if (!env || !self_va || !ptr_va || count <= 0) return 0;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  i64 copied = 0;
  while (copied < count) {
    i64 chunk = sb_gnavail(env, off, self_va);
    if (chunk > count - copied) chunk = count - copied;
    if (chunk > 0) {
      const u64 prpos = env->read_ptr(env->user, self_va + off.sb_prpos);
      const u64 src_va = env->read_ptr(env->user, prpos);
      void* dst_h = env->host_ptr(env->user, ptr_va + (u64)copied, (size_t)chunk);
      void* src_h = env->host_ptr(env->user, src_va, (size_t)chunk);
      if (dst_h && src_h) {
        memcpy(dst_h, src_h, (size_t)chunk);
      } else {
        for (i64 i = 0; i < chunk; ++i)
          env->write_u8(env->user, ptr_va + (u64)copied + (u64)i, env->read_u8(env->user, src_va + (u64)i));
      }
      sb_gbump_inline(env, off, self_va, (i32)chunk);
      copied += chunk;
    } else {
      const i32 c = env->vcall_sb_uflow ? env->vcall_sb_uflow(env->user, self_va)
                                        : trt_msvcp140_streambuf_uflow(env, self_va);
      if (c == -1) break;
      env->write_u8(env->user, ptr_va + (u64)copied, (u8)c);
      ++copied;
    }
  }
  return copied;
}

extern "C" i32 trt_msvcp140_streambuf_pbackfail(const trt_msvcp140_env* env, u64 self_va, i32 ch) {
  (void)env;
  (void)self_va;
  (void)ch;
  return -1;
}

extern "C" u64 trt_msvcp140_streambuf_seekoff(const trt_msvcp140_env* env, u64 self_va,
                                              u64 ret_va, i64 off, i32 way, i32 mode) {
  (void)self_va;
  (void)off;
  (void)way;
  (void)mode;
  if (env && ret_va) write_fpos_invalid(env, ret_va);
  return ret_va;
}

extern "C" u64 trt_msvcp140_streambuf_seekpos(const trt_msvcp140_env* env, u64 self_va,
                                              u64 ret_va, u64 pos_va, i32 mode) {
  (void)self_va;
  (void)pos_va;
  (void)mode;
  if (env && ret_va) write_fpos_invalid(env, ret_va);
  return ret_va;
}

extern "C" u64 trt_msvcp140_streambuf_setbuf(const trt_msvcp140_env* env, u64 self_va,
                                             u64 buf_va, i64 count) {
  (void)env;
  (void)buf_va;
  (void)count;
  return self_va;
}

extern "C" i32 trt_msvcp140_streambuf_sync(const trt_msvcp140_env* env, u64 self_va) {
  (void)env;
  (void)self_va;
  return 0;
}

extern "C" void trt_msvcp140_streambuf_imbue(const trt_msvcp140_env* env, u64 self_va,
                                             u64 loc_va) {
  // Wine ios.c:1568: base basic_streambuf::imbue is a virtual hook (pubimbue
  // updates _Plocale before calling imbue). Note: imbue only manages facet ptr.
  (void)env;
  (void)self_va;
  (void)loc_va;
}

// ---- basic_ios<char> --------------------------------------------------------
// Wine dlls/msvcp90/ios.c (basic_ios_char_* / ios_base_* @ 42c95e676ec8)
extern "C" u64 trt_msvcp140_basic_ios_ctor(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return self_va;
  env->write_ptr(env->user, self_va, env->vtable_ios);
  return self_va;
}

extern "C" void trt_msvcp140_basic_ios_init(const trt_msvcp140_env* env, u64 self_va,
                                            u64 strbuf_va, bool isstd) {
  if (!env || !self_va) return;
  (void)isstd;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  env->write_ptr(env->user, self_va + off.ib_stdstr, 0);
  env->write_i32(env->user, self_va + off.ib_state, kIoGoodbit);
  env->write_i32(env->user, self_va + off.ib_except, kIoGoodbit);
  env->write_i32(env->user, self_va + off.ib_fmtfl, kFmtSkipws | kFmtDec);
  env->write_i64(env->user, self_va + off.ib_prec, 6);
  env->write_i64(env->user, self_va + off.ib_wide, 0);
  env->write_ptr(env->user, self_va + off.ib_arr, 0);
  env->write_ptr(env->user, self_va + off.ib_calls, 0);
  const u64 loc_va = env->alloc(env->user, off.loc_size);
  env->write_ptr(env->user, self_va + off.ib_loc, loc_va);
  env->write_ptr(env->user, self_va + off.bios_strbuf, strbuf_va);
  env->write_ptr(env->user, self_va + off.bios_stream, 0);
  env->write_u8(env->user, self_va + off.bios_fillch, (u8)' ');
  if (!strbuf_va) trt_msvcp140_basic_ios_setstate(env, self_va, kIoBadbit, false);
}

extern "C" void trt_msvcp140_basic_ios_dtor(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 loc_va = env->read_ptr(env->user, self_va + off.ib_loc);
  if (loc_va) {
    env->free_mem(env->user, loc_va);
    env->write_ptr(env->user, self_va + off.ib_loc, 0);
  }
  u64 arr = env->read_ptr(env->user, self_va + off.ib_arr);
  while (arr) {
    const u64 next = env->read_ptr(env->user, arr);
    env->free_mem(env->user, arr);
    arr = next;
  }
  env->write_ptr(env->user, self_va + off.ib_arr, 0);
  u64 calls = env->read_ptr(env->user, self_va + off.ib_calls);
  while (calls) {
    const u64 next = env->read_ptr(env->user, calls);
    env->free_mem(env->user, calls);
    calls = next;
  }
  env->write_ptr(env->user, self_va + off.ib_calls, 0);
}

extern "C" void trt_msvcp140_basic_ios_clear(const trt_msvcp140_env* env, u64 self_va,
                                             i32 state, bool reraise) {
  if (!env || !self_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 strbuf_va = env->read_ptr(env->user, self_va + off.bios_strbuf);
  const i32 new_state = (state | (strbuf_va ? kIoGoodbit : kIoBadbit)) & kIoMask;
  env->write_i32(env->user, self_va + off.ib_state, new_state);
  const i32 except = env->read_i32(env->user, self_va + off.ib_except);
  const i32 active = new_state & except;
  if (!active || !env->throw_failure) return;
  if (reraise) {
    env->throw_failure(env->user, nullptr, true);
  } else if (active & kIoEofbit) {
    env->throw_failure(env->user, "eofbit is set", false);
  } else if (active & kIoFailbit) {
    env->throw_failure(env->user, "failbit is set", false);
  } else if (active & kIoBadbit) {
    env->throw_failure(env->user, "badbit is set", false);
  } else if (active & kIoHardfail) {
    env->throw_failure(env->user, "_Hardfail is set", false);
  }
}

extern "C" void trt_msvcp140_basic_ios_setstate(const trt_msvcp140_env* env, u64 self_va,
                                                i32 state, bool reraise) {
  if (!env || !self_va) return;
  if (state != kIoGoodbit) {
    const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
    const i32 cur = env->read_i32(env->user, self_va + off.ib_state);
    trt_msvcp140_basic_ios_clear(env, self_va, cur | state, reraise);
  }
}

extern "C" u64 trt_msvcp140_basic_ios_rdbuf_get(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return 0;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  return env->read_ptr(env->user, self_va + off.bios_strbuf);
}

extern "C" u64 trt_msvcp140_basic_ios_tie_get(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return 0;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  return env->read_ptr(env->user, self_va + off.bios_stream);
}

// ---- basic_istream<char> ----------------------------------------------------
// Wine dlls/msvcp90/ios.c (basic_istream_char_* @ 42c95e676ec8)
extern "C" u64 trt_msvcp140_basic_istream_ctor(const trt_msvcp140_env* env, u64 self_va,
                                               u64 strbuf_va, bool isstd, bool noinit,
                                               bool virt_init) {
  if (!env || !self_va) return self_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  u64 base_va = 0;
  if (virt_init) {
    env->write_ptr(env->user, self_va, env->vbtable_istream);
    base_va = get_basic_ios_va(env, self_va);
    if (base_va) {
      env->write_i32(env->user, base_va - 4, 0);  // vtordisp = 0
      trt_msvcp140_basic_ios_ctor(env, base_va);
    }
  } else {
    base_va = get_basic_ios_va(env, self_va);
  }
  if (base_va) env->write_ptr(env->user, base_va, env->vtable_istream);
  env->write_i64(env->user, self_va + off.is_chcount, 0);
  if (!noinit && base_va) trt_msvcp140_basic_ios_init(env, base_va, strbuf_va, isstd);
  return self_va;
}

extern "C" u64 trt_msvcp140_basic_istream_read(const trt_msvcp140_env* env, u64 self_va,
                                               u64 dst_va, i64 count) {
  if (!env || !self_va) return self_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 bios_va = get_basic_ios_va(env, self_va);
  if (!bios_va) return self_va;
  i32 state = kIoGoodbit;
  if (istream_sentry_create(env, off, self_va)) {
    const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
    const i64 n = (sb_va && env->vcall_sb_xsgetn)
                      ? env->vcall_sb_xsgetn(env->user, sb_va, dst_va, count)
                      : trt_msvcp140_streambuf_xsgetn(env, sb_va, dst_va, count);
    env->write_i64(env->user, self_va + off.is_chcount, n);
    if (n != count) state |= kIoFailbit | kIoEofbit;
  } else {
    env->write_i64(env->user, self_va + off.is_chcount, 0);
  }
  istream_sentry_destroy(env, off, self_va);
  trt_msvcp140_basic_ios_setstate(env, bios_va, state, false);
  return self_va;
}

extern "C" u64 trt_msvcp140_basic_istream_seekg(const trt_msvcp140_env* env, u64 self_va,
                                                i64 offset, i32 dir) {
  if (!env || !self_va) return self_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 bios_va = get_basic_ios_va(env, self_va);
  if (!bios_va) return self_va;
  const i32 state = env->read_i32(env->user, bios_va + off.ib_state);
  trt_msvcp140_basic_ios_clear(env, bios_va, state & ~kIoEofbit, false);
  if (istream_sentry_create(env, off, self_va)) {
    const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
    const u64 fpos_va = env->alloc(env->user, 24);
    if (fpos_va) {
      write_fpos_invalid(env, fpos_va);
      if (sb_va && env->vcall_sb_seekoff) {
        env->vcall_sb_seekoff(env->user, sb_va, fpos_va, offset, dir, kModeIn);
      }
      if (fpos_is_invalid(env, fpos_va)) {
        trt_msvcp140_basic_ios_setstate(env, bios_va, kIoFailbit, false);
      }
      env->free_mem(env->user, fpos_va);
    }
  }
  istream_sentry_destroy(env, off, self_va);
  return self_va;
}

extern "C" u64 trt_msvcp140_basic_istream_tellg(const trt_msvcp140_env* env, u64 self_va,
                                                u64 ret_va) {
  if (!env || !ret_va) return ret_va;
  write_fpos_invalid(env, ret_va);
  if (!self_va) return ret_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 bios_va = get_basic_ios_va(env, self_va);
  if (!bios_va) return ret_va;
  if (istream_sentry_create(env, off, self_va)) {
    const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
    if (sb_va && env->vcall_sb_seekoff) {
      env->vcall_sb_seekoff(env->user, sb_va, ret_va, 0, kSeekCur, kModeIn);
    }
  }
  istream_sentry_destroy(env, off, self_va);
  return ret_va;
}

// ---- basic_ostream<char> ----------------------------------------------------
// Wine dlls/msvcp90/ios.c (basic_ostream_char_* @ 42c95e676ec8)
extern "C" u64 trt_msvcp140_basic_ostream_ctor(const trt_msvcp140_env* env, u64 self_va,
                                               u64 strbuf_va, bool isstd, bool virt_init) {
  if (!env || !self_va) return self_va;
  u64 base_va = 0;
  if (virt_init) {
    env->write_ptr(env->user, self_va, env->vbtable_ostream);
    base_va = get_basic_ios_va(env, self_va);
    if (base_va) {
      env->write_i32(env->user, base_va - 4, 0);  // vtordisp = 0
      trt_msvcp140_basic_ios_ctor(env, base_va);
    }
  } else {
    base_va = get_basic_ios_va(env, self_va);
  }
  if (base_va) {
    env->write_ptr(env->user, base_va, env->vtable_ostream);
    trt_msvcp140_basic_ios_init(env, base_va, strbuf_va, isstd);
  }
  return self_va;
}

extern "C" u64 trt_msvcp140_basic_ostream_ctor_uninit(const trt_msvcp140_env* env, u64 self_va,
                                                      i32 uninit, bool addstd, bool virt_init) {
  (void)uninit;
  (void)addstd;
  if (!env || !self_va) return self_va;
  u64 base_va = 0;
  if (virt_init) {
    env->write_ptr(env->user, self_va, env->vbtable_ostream);
    base_va = get_basic_ios_va(env, self_va);
    if (base_va) {
      env->write_i32(env->user, base_va - 4, 0);
      trt_msvcp140_basic_ios_ctor(env, base_va);
    }
  } else {
    base_va = get_basic_ios_va(env, self_va);
  }
  if (base_va) env->write_ptr(env->user, base_va, env->vtable_ostream);
  return self_va;
}

extern "C" u64 trt_msvcp140_basic_ostream_flush(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return self_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 bios_va = get_basic_ios_va(env, self_va);
  if (!bios_va) return self_va;
  const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
  const i32 state = env->read_i32(env->user, bios_va + off.ib_state);
  if (sb_va && state == kIoGoodbit && env->vcall_sb_sync) {
    if (env->vcall_sb_sync(env->user, sb_va) == -1) {
      trt_msvcp140_basic_ios_setstate(env, bios_va, kIoBadbit, false);
    }
  }
  return self_va;
}

extern "C" void trt_msvcp140_basic_ostream_osfx(const trt_msvcp140_env* env, u64 self_va) {
  if (!env || !self_va) return;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 bios_va = get_basic_ios_va(env, self_va);
  if (!bios_va) return;
  if (env->read_i32(env->user, bios_va + off.ib_fmtfl) & kFmtUnitbuf) {
    trt_msvcp140_basic_ostream_flush(env, self_va);
  }
}

extern "C" u64 trt_msvcp140_basic_ostream_write(const trt_msvcp140_env* env, u64 self_va,
                                                u64 src_va, i64 count) {
  if (!env || !self_va) return self_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 bios_va = get_basic_ios_va(env, self_va);
  if (!bios_va) return self_va;
  const bool ok = ostream_sentry_create(env, off, self_va);
  const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
  i64 written = 0;
  if (ok && sb_va) {
    written = trt_msvcp140_streambuf_sputn(env, sb_va, src_va, count);
  }
  ostream_sentry_destroy(env, off, self_va);
  if (!ok || !sb_va || written != count) {
    trt_msvcp140_basic_ios_setstate(env, bios_va, kIoBadbit, false);
  }
  return self_va;
}

extern "C" u64 trt_msvcp140_basic_ostream_print_double(const trt_msvcp140_env* env, u64 self_va,
                                                       double val) {
  if (!env || !self_va) return self_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 bios_va = get_basic_ios_va(env, self_va);
  if (!bios_va) return self_va;
  i32 err_state = kIoGoodbit;
  if (ostream_sentry_create(env, off, self_va)) {
    const u64 sb_va = env->read_ptr(env->user, bios_va + off.bios_strbuf);
    if (!sb_va) {
      err_state = kIoBadbit;
    } else {
      const i32 fmtfl = env->read_i32(env->user, bios_va + off.ib_fmtfl);
      const i64 raw_prec = env->read_i64(env->user, bios_va + off.ib_prec);
      i64 prec = (raw_prec <= 0 && !(fmtfl & kFmtFixed)) ? 6 : raw_prec;
      if (prec < 0) prec = 6;
      if (prec > 1024) prec = 1024;
      char fmt[12];
      build_double_fmt(fmt, fmtfl);

      char sbuf[128];
      char* dbuf = nullptr;
      const char* out_str = sbuf;
      int len = snprintf(sbuf, sizeof(sbuf), fmt, (int)prec, val);
      if (len >= (int)sizeof(sbuf)) {
        dbuf = (char*)malloc((size_t)len + 1);
        if (dbuf) {
          snprintf(dbuf, (size_t)len + 1, fmt, (int)prec, val);
          out_str = dbuf;
        } else {
          len = (int)sizeof(sbuf) - 1;
        }
      }
      if (len < 0) len = 0;

      const i64 wide = env->read_i64(env->user, bios_va + off.ib_wide);
      i64 pad = (wide > len) ? (wide - len) : 0;
      env->write_i64(env->user, bios_va + off.ib_wide, 0);
      const u8 fill = env->read_u8(env->user, bios_va + off.bios_fillch);
      const i32 adj = fmtfl & kFmtAdjustfield;
      const char* p = out_str;
      int rem = len;

      if ((adj & kFmtInternal) && rem > 0 && (p[0] == '-' || p[0] == '+')) {
        if (trt_msvcp140_streambuf_sputc(env, sb_va, (u8)*p) == -1) err_state = kIoBadbit;
        ++p;
        --rem;
      }
      if (err_state == kIoGoodbit && adj != kFmtLeft) {
        while (pad-- > 0) {
          if (trt_msvcp140_streambuf_sputc(env, sb_va, fill) == -1) {
            err_state = kIoBadbit;
            break;
          }
        }
      }
      if (err_state == kIoGoodbit) {
        for (int i = 0; i < rem; ++i) {
          if (trt_msvcp140_streambuf_sputc(env, sb_va, (u8)p[i]) == -1) {
            err_state = kIoBadbit;
            break;
          }
        }
      }
      if (err_state == kIoGoodbit && adj == kFmtLeft) {
        while (pad-- > 0) {
          if (trt_msvcp140_streambuf_sputc(env, sb_va, fill) == -1) {
            err_state = kIoBadbit;
            break;
          }
        }
      }
      free(dbuf);
    }
  } else {
    err_state = kIoBadbit;
  }
  ostream_sentry_destroy(env, off, self_va);
  trt_msvcp140_basic_ios_setstate(env, bios_va, err_state, false);
  return self_va;
}

extern "C" u64 trt_msvcp140_basic_ostream_print_func_ios_base(const trt_msvcp140_env* env,
                                                                u64 self_va, u64 pfunc_va) {
  if (!env || !self_va) return self_va;
  const u64 bios_va = get_basic_ios_va(env, self_va);
  if (bios_va && pfunc_va && env->call_ios_pfunc) {
    env->call_ios_pfunc(env->user, pfunc_va, bios_va);
  }
  return self_va;
}

// ---- basic_iostream<char> ---------------------------------------------------
// Wine dlls/msvcp90/ios.c (basic_iostream_char_ctor @ 42c95e676ec8)
extern "C" u64 trt_msvcp140_basic_iostream_ctor(const trt_msvcp140_env* env, u64 self_va,
                                                u64 strbuf_va, bool virt_init) {
  if (!env || !self_va) return self_va;
  const msvcp140_abi_offsets off = get_abi_offsets(env->is_64);
  const u64 base2_va = self_va + off.iostream_base2;
  u64 base_va = 0;
  if (virt_init) {
    env->write_ptr(env->user, self_va, env->vbtable_iostream1);
    env->write_ptr(env->user, base2_va, env->vbtable_iostream2);
    base_va = get_basic_ios_va(env, self_va);
    if (base_va) {
      env->write_i32(env->user, base_va - 4, 0);
      trt_msvcp140_basic_ios_ctor(env, base_va);
    }
  } else {
    base_va = get_basic_ios_va(env, self_va);
  }
  trt_msvcp140_basic_istream_ctor(env, self_va, strbuf_va, false, false, false);
  trt_msvcp140_basic_ostream_ctor_uninit(env, base2_va, 0, false, false);
  if (base_va) env->write_ptr(env->user, base_va, env->vtable_iostream);
  return self_va;
}
