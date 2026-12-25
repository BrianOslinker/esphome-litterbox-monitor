#pragma once
// The ESP32-S3's ULP-RISC-V, enough of it to run ulp_main.elf one instruction at
// a time: RV32IMC, the RTC memory, and the RTC registers the program uses.
// Anything else (an unknown instruction, register, address, a misaligned access,
// stack that was never written) throws Fault. Nothing returns a made-up value.
//
// Sources
//  [TRM]   ESP32-S3 Technical Reference Manual v0.5, 1.6: RV32IMC, 32 registers;
//          table 1-8: MUL 34 cycles, MULH* 66, DIV/REM 34; an illegal instruction
//          or misaligned access halts it; 17.5 MHz RTC_FAST_CLK
//  [PICO]  PicoRV32 README, "Cycles per Instruction": the other instructions.
//          (ESP-IDF's ulp_riscv_interrupt_ops.h names PicoRV32 as the core.)
//  [IDF]   ESP-IDF 6.1.1: register addresses and bits from soc/rtc_cntl_reg.h and
//          soc/rtc_io_reg.h, included below; the ULP's view of the addresses from
//          ulp_riscv_register_ops.h (RISCV_REG_CONV)
// Assumed: memory and registers answer within a cycle, as [PICO] does. `wait`
// adds cycles to every access and is swept by the tests.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "soc/rtc_cntl_reg.h"
#include "soc/rtc_io_reg.h"
#include "ulp_bus.h"

class Emu {
 public:
  static const uint32_t MEM = 4096;
  alignas(16) uint8_t mem[MEM] = {};
  Bus *bus = nullptr;
  // Settings
  uint32_t wait = 0;               // extra cycles per access, see above
  bool skip = true;                // jump over whole turns of a wait loop
  bool late_latch = false;         // the RTC timer is copied at the next tick, not at once
  uint32_t first_cycle = 0;        // rdcycle at the start of a run
  uint64_t max_cycles = 87500000;  // 5 s, twice the longest possible run: an endless loop
  int64_t stop_at = -1;            // throw Stopped before this instruction of the run
  std::function<void(uint32_t)> on_store;  // after each store to .bss
  // Results
  uint64_t instret = 0, cycles = 0, skipped = 0;
  uint32_t low_sp = MEM;
  std::vector<uint8_t> ran;  // per halfword of .text

  explicit Emu(const std::string &path) { load(path); }
  uint32_t sym(const std::string &n) const {
    auto it = syms_.find(n);
    if (it == syms_.end()) throw Fault("no symbol " + n);
    return it->second;
  }
  uint32_t text_end() const { return text_end_; }
  uint32_t bss_end() const { return bss_end_; }

  /** One start by the ULP timer, until the program has halted itself. */
  void run() {
    seed_ = seed_ * 1664525 + 1013904223;
    for (int i = 1; i < 32; i++) x_[i] = seed_ ^ (0x9E3779B9u * i);  // nobody sets them
    memset(fresh_, 0, sizeof fresh_);
    pc_ = 0;
    instret = cycles = skipped = 0;
    ctrl_ = MAIN_CTRL | RTC_CNTL_COCPU_DONE | RTC_CNTL_COCPU_SHUT_RESET_EN;  // as the last halt left it
    tick_events_.clear();
    poll_ = {};
    while (step()) {}
  }

 private:
  struct Op { uint8_t kind = 0, rd = 0, rs1 = 0, rs2 = 0, len = 0; int32_t imm = 0; };
  enum K : uint8_t { BAD, LUI, AUIPC, JAL, JALR, BEQ, BNE, BLT, BGE, BLTU, BGEU, LB, LH, LW, LBU, LHU, SB, SH, SW,
    ADDI, SLTI, SLTIU, XORI, ORI, ANDI, SLLI, SRLI, SRAI, ADD, SUB, SLL, SLT, SLTU, XOR, SRL, SRA, OR, AND,
    MUL, MULH, MULHSU, MULHU, DIV, DIVU, REM, REMU, RDCYCLE };
  // What ulp_riscv_config_and_run() sets, and the program has to leave alone.
  static const uint32_t MAIN_CTRL = RTC_CNTL_COCPU_CLKGATE_EN | RTC_CNTL_COCPU_DONE_FORCE | RTC_CNTL_COCPU_CLK_FO;

  uint32_t x_[32] = {}, pc_ = 0, seed_ = 1, text_end_ = 0, bss_ = 0, bss_end_ = 0;
  uint32_t ctrl_ = 0, state0_ = RTC_CNTL_SLEEP_EN, timer_ = RTC_CNTL_ULP_CP_SLP_TIMER_EN | 0x123;
  uint64_t latched_ = 0, pending_ = 0;
  std::vector<Op> ops_;
  std::map<std::string, uint32_t> syms_;
  uint8_t fresh_[MEM];  // stack bytes written in this run
  std::vector<uint64_t> tick_events_;
  struct { uint32_t pc = 0, value = 0; uint64_t at = 0, period = 0, writes = 0; } poll_;
  uint64_t writes_ = 0;

  [[noreturn]] void fault(const std::string &what, uint32_t a = 0) const {
    char b[200];
    snprintf(b, sizeof b, "%s (0x%x) at pc 0x%x, instruction %llu of the run", what.c_str(), a, pc_, (unsigned long long) instret);
    throw Fault(b);
  }

  void load(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
    auto u16 = [&](size_t o) { if (o + 2 > d.size()) throw Fault("ELF cut short"); return (uint32_t) (d[o] | d[o + 1] << 8); };
    auto u32 = [&](size_t o) { return u16(o) | u16(o + 2) << 16; };
    if (d.size() < 52 || memcmp(d.data(), "\x7f" "ELF\1\1", 6) || u16(18) != 243) throw Fault("not a RISC-V ELF: " + path);
    const uint32_t sh = u32(32), n = u16(48), names = u32(sh + 40 * u16(50) + 16);
    for (uint32_t i = 0; i < n; i++) {
      const size_t s = sh + 40 * i;
      const std::string name = (const char *) &d.at(names + u32(s));
      const uint32_t type = u32(s + 4), flags = u32(s + 8), addr = u32(s + 12), off = u32(s + 16), size = u32(s + 20);
      if (type == 2) {
        const uint32_t str = u32(sh + 40 * u32(s + 24) + 16);
        for (uint32_t o = off; o < off + size; o += 16) syms_[(const char *) &d.at(str + u32(o))] = u32(o + 4);
      }
      if (!(flags & 2) || size == 0) continue;
      if (addr + size > MEM) throw Fault("section outside the ULP's memory: " + name);
      if (name == ".text") { memcpy(mem, &d.at(off), size); text_end_ = size; if (addr) throw Fault(".text not at 0"); }
      else if (name == ".bss") { bss_ = addr; bss_end_ = addr + size; }
      else throw Fault("a section this doesn't know: " + name);
    }
    if (!text_end_ || !bss_end_ || sym("__stack_top") != MEM) throw Fault("not the memory layout expected");
    ops_.resize(text_end_ / 2);
    ran.assign(text_end_ / 2, 0);
    for (uint32_t p = 0; p + 1 < text_end_; p += 2) ops_[p / 2] = decode(p);
  }

  static int32_t sx(uint32_t v, int bits) { return (int32_t) (v << (32 - bits)) >> (32 - bits); }

  Op decode(uint32_t p) const {
    auto h = [&](uint32_t a) { return a + 1 < text_end_ ? (uint32_t) (mem[a] | mem[a + 1] << 8) : 0u; };
    const uint32_t c = h(p);
    return (c & 3) == 3 ? decode32(c | h(p + 2) << 16) : decode16(c);
  }
  static Op op(K k, uint32_t rd, uint32_t rs1, uint32_t rs2, int32_t imm, int len) {
    Op o; o.kind = k; o.rd = rd; o.rs1 = rs1; o.rs2 = rs2; o.imm = imm; o.len = len; return o;
  }
  static Op decode32(uint32_t w) {
    const uint32_t rd = w >> 7 & 31, f3 = w >> 12 & 7, r1 = w >> 15 & 31, r2 = w >> 20 & 31, f7 = w >> 25;
    const int32_t i = (int32_t) w >> 20, s = (i & ~31) | (int32_t) rd;
    static const K br[8] = {BEQ, BNE, BAD, BAD, BLT, BGE, BLTU, BGEU}, ld[8] = {LB, LH, LW, BAD, LBU, LHU, BAD, BAD},
                   st[8] = {SB, SH, SW, BAD, BAD, BAD, BAD, BAD}, im[8] = {ADDI, BAD, SLTI, SLTIU, XORI, BAD, ORI, ANDI},
                   al[8] = {ADD, SLL, SLT, SLTU, XOR, SRL, OR, AND}, mu[8] = {MUL, MULH, MULHSU, MULHU, DIV, DIVU, REM, REMU};
    switch (w & 0x7F) {
      case 0x37: return op(LUI, rd, 0, 0, w & 0xFFFFF000, 4);
      case 0x17: return op(AUIPC, rd, 0, 0, w & 0xFFFFF000, 4);
      case 0x6F: return op(JAL, rd, 0, 0, sx((w >> 31) << 20 | (w >> 12 & 0xFF) << 12 | (w >> 20 & 1) << 11 | (w >> 21 & 0x3FF) << 1, 21), 4);
      case 0x67: return op(f3 ? BAD : JALR, rd, r1, 0, i, 4);
      case 0x63: return op(br[f3], 0, r1, r2, sx((w >> 31) << 12 | (w >> 7 & 1) << 11 | (w >> 25 & 63) << 5 | (w >> 8 & 15) << 1, 13), 4);
      case 0x03: return op(ld[f3], rd, r1, 0, i, 4);
      case 0x23: return op(st[f3], 0, r1, r2, s, 4);
      case 0x13:
        if (f3 == 1) return op(f7 ? BAD : SLLI, rd, r1, 0, r2, 4);
        if (f3 == 5) return op(f7 == 0 ? SRLI : f7 == 32 ? SRAI : BAD, rd, r1, 0, r2, 4);
        return op(im[f3], rd, r1, 0, i, 4);
      case 0x33:
        if (f7 == 1) return op(mu[f3], rd, r1, r2, 0, 4);
        if (f7 == 32) return op(f3 == 0 ? SUB : f3 == 5 ? SRA : BAD, rd, r1, r2, 0, 4);
        return op(f7 ? BAD : al[f3], rd, r1, r2, 0, 4);
      case 0x73: return op(f3 == 2 && r1 == 0 && w >> 20 == 0xC00 ? RDCYCLE : BAD, rd, 0, 0, 0, 4);
    }
    return Op{};
  }
  static Op decode16(uint32_t c) {
    const uint32_t f = c >> 13, rd = c >> 7 & 31, r2 = c >> 2 & 31, d = 8 + (c >> 2 & 7), s = 8 + (c >> 7 & 7), b12 = c >> 12 & 1;
    const int32_t i6 = sx(b12 << 5 | r2, 6);
    const uint32_t lw = (c >> 10 & 7) << 3 | (c >> 6 & 1) << 2 | (c >> 5 & 1) << 6;
    const int32_t cj = sx(b12 << 11 | (c >> 11 & 1) << 4 | (c >> 9 & 3) << 8 | (c >> 8 & 1) << 10 | (c >> 7 & 1) << 6 | (c >> 6 & 1) << 7 | (c >> 3 & 7) << 1 | (c >> 2 & 1) << 5, 12);
    const int32_t cb = sx(b12 << 8 | (c >> 10 & 3) << 3 | (c >> 5 & 3) << 6 | (c >> 3 & 3) << 1 | (c >> 2 & 1) << 5, 9);
    switch ((c & 3) << 3 | f) {
      case 0: { const uint32_t n = (c >> 11 & 3) << 4 | (c >> 7 & 15) << 6 | (c >> 6 & 1) << 2 | (c >> 5 & 1) << 3; return op(n ? ADDI : BAD, d, 2, 0, n, 2); }
      case 2: return op(LW, d, s, 0, lw, 2);
      case 6: return op(SW, 0, s, d, lw, 2);
      case 8: return op(ADDI, rd, rd, 0, i6, 2);
      case 9: return op(JAL, 1, 0, 0, cj, 2);
      case 10: return op(ADDI, rd, 0, 0, i6, 2);
      case 11:
        if (rd == 2) { const int32_t n = sx(b12 << 9 | (c >> 6 & 1) << 4 | (c >> 5 & 1) << 6 | (c >> 3 & 3) << 7 | (c >> 2 & 1) << 5, 10); return op(n ? ADDI : BAD, 2, 2, 0, n, 2); }
        return op(i6 ? LUI : BAD, rd, 0, 0, i6 * 4096, 2);
      case 12: {
        const uint32_t k = c >> 10 & 3;
        if (k == 2) return op(ANDI, s, s, 0, i6, 2);
        if (b12) return Op{};  // RV64, or a shift of 32 or more
        if (k < 2) return op(k ? SRAI : SRLI, s, s, 0, r2, 2);
        static const K a[4] = {SUB, XOR, OR, AND};
        return op(a[c >> 5 & 3], s, s, d, 0, 2);
      }
      case 13: return op(JAL, 0, 0, 0, cj, 2);
      case 14: return op(BEQ, 0, s, 0, cb, 2);
      case 15: return op(BNE, 0, s, 0, cb, 2);
      case 16: return op(b12 ? BAD : SLLI, rd, rd, 0, r2, 2);
      case 18: return op(rd ? LW : BAD, rd, 2, 0, b12 << 5 | (c >> 4 & 7) << 2 | (c >> 2 & 3) << 6, 2);
      case 20:
        if (r2) return b12 ? op(ADD, rd, rd, r2, 0, 2) : op(ADD, rd, 0, r2, 0, 2);
        return op(rd ? JALR : BAD, b12, rd, 0, 0, 2);
      case 22: return op(SW, 0, 2, r2, (c >> 9 & 15) << 2 | (c >> 7 & 3) << 6, 2);
    }
    return Op{};
  }

  void spend(uint64_t n) {
    cycles += n;
    bus->spend(n);
    if (cycles > max_cycles) fault("no end in sight");
  }

  // ---------------------------------------------------------------- memory

  void check_mem(uint32_t a, uint32_t n, bool write) {
    if (a & (n - 1)) fault("misaligned access", a);
    if (a < text_end_) fault(write ? "write to the program" : "read from the program", a);
    if (a >= bss_ && a + n <= bss_end_) return;
    if (a + n > MEM || a < bss_end_) fault("access outside the memory", a);
    if (a < x_[2]) fault("access below the stack pointer", a);
    for (uint32_t i = a; i < a + n; i++) {
      if (write) fresh_[i] = 1;
      else if (!fresh_[i]) fault("read of stack never written", a);
    }
  }
  uint32_t read(uint32_t a, uint32_t n) {
    if (a >= 0x8000) { if (n != 4) fault("register not read as a word", a); return reg_read(a); }
    check_mem(a, n, false);
    uint32_t v = 0;
    memcpy(&v, mem + a, n);
    return v;
  }
  void write(uint32_t a, uint32_t n, uint32_t v) {
    writes_++;
    if (a >= 0x8000) { if (n != 4) fault("register not written as a word", a); reg_write(a, v); return; }
    check_mem(a, n, true);
    memcpy(mem + a, &v, n);
    if (a >= bss_end_) return;
    bus->stored();
    if (on_store) on_store(a);
  }

  // ---------------------------------------------------------------- registers

  /** RISCV_REG_CONV() of ulp_riscv_register_ops.h: where the ULP sees a register. */
  static constexpr uint32_t at(uint32_t r) { return ((r & 0xffff) << 3 & 0xe000) | (r & 0x1fff) | 0x8000; }

  uint32_t reg_read(uint32_t a) {
    switch (a) {
      case at(RTC_GPIO_IN_REG): return poll(bus->inputs()) << RTC_GPIO_IN_NEXT_S;
      case at(RTC_CNTL_TIME_UPDATE_REG): return 0;  // the bit is write-only, the others are 0 by default
      case at(RTC_CNTL_TIME0_REG): settle_latch(); return (uint32_t) latched_;
      case at(RTC_CNTL_TIME1_REG): settle_latch(); return (uint32_t) (latched_ >> 32) & RTC_CNTL_TIMER_VALUE0_HIGH;
      case at(RTC_CNTL_LOW_POWER_ST_REG): return bus->low_power_state();
      case at(RTC_CNTL_STATE0_REG): return state0_;
      case at(RTC_CNTL_ULP_CP_TIMER_REG): return timer_;
      case at(RTC_CNTL_COCPU_CTRL_REG): return ctrl_;
    }
    fault("read of a register this doesn't model", a);
  }
  void reg_write(uint32_t a, uint32_t v) {
    switch (a) {
      case at(RTC_GPIO_OUT_W1TS_REG): bus->outputs(v >> RTC_GPIO_OUT_DATA_W1TS_S, 0); return;
      case at(RTC_GPIO_OUT_W1TC_REG): bus->outputs(0, v >> RTC_GPIO_OUT_DATA_W1TC_S); return;
      case at(RTC_CNTL_TIME_UPDATE_REG):
        writes_--;  // a wait loop may look at the clock
        if (v != RTC_CNTL_TIME_UPDATE) fault("RTC timer settings changed", v);
        settle_latch();
        pending_ = bus->ticks();
        if (late_latch) pending_++;
        else latched_ = pending_;
        tick_events_.push_back(pending_);
        return;
      case at(RTC_CNTL_STATE0_REG):
        if (v != (state0_ | RTC_CNTL_SW_CPU_INT)) fault("RTC_CNTL_STATE0 changed", v);
        bus->wake_main();  // taken as a trigger that clears itself
        return;
      case at(RTC_CNTL_ULP_CP_TIMER_REG):
        if ((v ^ timer_) & ~RTC_CNTL_ULP_CP_SLP_TIMER_EN) fault("ULP timer settings changed", v);
        if (!(v & RTC_CNTL_ULP_CP_SLP_TIMER_EN)) bus->timer_off();
        return;
      case at(RTC_CNTL_COCPU_CTRL_REG): {
        const uint32_t own = RTC_CNTL_COCPU_DONE | RTC_CNTL_COCPU_SHUT_RESET_EN | RTC_CNTL_COCPU_SHUT_2_CLK_DIS_M;
        if ((v ^ ctrl_) & ~own) fault("ULP settings changed", v);
        ctrl_ = v;
        return;
      }
    }
    fault("write to a register this doesn't model", a);
  }
  void settle_latch() {
    if (late_latch && pending_ && bus->ticks() >= pending_) latched_ = pending_;
  }

  /**
   * The wait for a conversion takes most of a check. Once the same look at the
   * inputs has come round three times, equally far apart, with nothing written in
   * between, go over as many whole turns as can't bring anything new: no input
   * changes, and no clock reading of this run comes to be a timeout old.
   */
 public:
  uint32_t timeout_ticks = 0;  // the timeout the program compares with
 private:
  uint32_t poll(uint32_t v) {
    if (!skip) return v;
    const uint64_t period = cycles - poll_.at;
    const bool again = poll_.pc == pc_ && poll_.value == v && poll_.writes == writes_ && period < 2000;
    if (again && period == poll_.period) {
      uint64_t room = bus->quiet_cycles();
      for (uint64_t t : tick_events_) {
        const uint64_t c = bus->cycles_until(t + timeout_ticks);
        if (c && c < room) room = c;
      }
      if (room > 4 * period) {
        const uint64_t n = (room / period - 3) * period;
        skipped += n;
        spend(n);
        if (bus->inputs() != v) fault("skipped too far");
        poll_ = {};
        return v;
      }
    }
    poll_.period = again ? period : 0;
    poll_.pc = pc_;
    poll_.value = v;
    poll_.at = cycles;
    poll_.writes = writes_;
    return v;
  }

  // ---------------------------------------------------------------- one instruction

  bool step() {
    if (stop_at >= 0 && (int64_t) instret >= stop_at) throw Stopped{};
    if (pc_ >= text_end_ || pc_ & 1) fault("ran out of the program");
    const Op o = ops_[pc_ / 2];
    ran[pc_ / 2] = 1;
    uint32_t next = pc_ + o.len, v = 0;
    const uint32_t a = x_[o.rs1], b = x_[o.rs2];
    const int32_t sa = (int32_t) a, sb = (int32_t) b;
    uint32_t cost = 3 + wait * (o.len == 4 && pc_ & 2 ? 2 : 1);  // [PICO]: ALU, jal, branch not taken
    auto shift = [&](uint32_t n) { cost += 1 + n / 4 + n % 4; return n; };  // [PICO]: 4 to 14
    bool wr = true, taken = false;
    switch (o.kind) {
      case LUI: v = o.imm; break;
      case AUIPC: v = pc_ + o.imm; break;
      case JAL:
        if (o.imm == 0) {  // while (1); after ulp_riscv_halt() has set the bits
          if (!(ctrl_ & RTC_CNTL_COCPU_DONE) || !(ctrl_ & RTC_CNTL_COCPU_SHUT_RESET_EN)) fault("endless loop");
          if ((ctrl_ & RTC_CNTL_COCPU_SHUT_2_CLK_DIS_M) >> RTC_CNTL_COCPU_SHUT_2_CLK_DIS_S != 0x3F) fault("halted without the reset delay");
          return false;
        }
        v = next; next = pc_ + o.imm; break;
      case JALR: v = next; next = (a + o.imm) & ~1u; cost += 3; break;
      case BEQ: taken = a == b; wr = false; break;
      case BNE: taken = a != b; wr = false; break;
      case BLT: taken = sa < sb; wr = false; break;
      case BGE: taken = sa >= sb; wr = false; break;
      case BLTU: taken = a < b; wr = false; break;
      case BGEU: taken = a >= b; wr = false; break;
      // Time first, so that a register is read or written at the end of its instruction.
      case LB: case LH: case LW: case LBU: case LHU:
        cost += 2 + wait;
        spend(cost);
        cost = 0;
        v = read(a + o.imm, o.kind == LW ? 4 : o.kind == LH || o.kind == LHU ? 2 : 1);
        if (o.kind == LB) v = sx(v, 8);
        if (o.kind == LH) v = sx(v, 16);
        break;
      case SB: case SH: case SW:
        cost += 2 + wait;
        spend(cost);
        cost = 0;
        write(a + o.imm, o.kind == SW ? 4 : o.kind == SH ? 2 : 1, b);
        wr = false;
        break;
      case ADDI: v = a + o.imm; break;
      case SLTI: v = sa < o.imm; break;
      case SLTIU: v = a < (uint32_t) o.imm; break;
      case XORI: v = a ^ o.imm; break;
      case ORI: v = a | o.imm; break;
      case ANDI: v = a & o.imm; break;
      case SLLI: v = a << shift(o.imm); break;
      case SRLI: v = a >> shift(o.imm); break;
      case SRAI: v = sa >> shift(o.imm); break;
      case ADD: v = a + b; break;
      case SUB: v = a - b; break;
      case SLL: v = a << shift(b & 31); break;
      case SLT: v = sa < sb; break;
      case SLTU: v = a < b; break;
      case XOR: v = a ^ b; break;
      case SRL: v = a >> shift(b & 31); break;
      case SRA: v = sa >> shift(b & 31); break;
      case OR: v = a | b; break;
      case AND: v = a & b; break;
      case MUL: v = a * b; cost += 31; break;  // [TRM]: 34
      case MULH: v = (uint32_t) (((int64_t) sa * sb) >> 32); cost += 63; break;  // [TRM]: 66
      case MULHSU: v = (uint32_t) (((int64_t) sa * (int64_t) (uint64_t) b) >> 32); cost += 63; break;
      case MULHU: v = (uint32_t) (((uint64_t) a * b) >> 32); cost += 63; break;
      case DIV: v = b == 0 ? ~0u : a == 0x80000000u && sb == -1 ? a : (uint32_t) (sa / sb); cost += 31; break;
      case DIVU: v = b == 0 ? ~0u : a / b; cost += 31; break;
      case REM: v = b == 0 ? a : a == 0x80000000u && sb == -1 ? 0 : (uint32_t) (sa % sb); cost += 31; break;
      case REMU: v = b == 0 ? a : a % b; cost += 31; break;
      case RDCYCLE: v = first_cycle + (uint32_t) cycles; break;
      default: fault("illegal instruction", mem[pc_] | mem[pc_ + 1] << 8);
    }
    if (taken) { next = pc_ + o.imm; cost += 2; }
    if (cost) spend(cost);
    if (wr && o.rd) x_[o.rd] = v;
    if (wr && o.rd == 2 && o.kind != AUIPC) {  // (start.S sets it in two steps)
      if (v & 15) fault("stack pointer not a multiple of 16", v);
      if (v < bss_end_) fault("stack overflow", v);
      if (v < low_sp) low_sp = v;
      if (v > MEM) fault("stack pointer above the stack", v);
      // What is below it now is gone.
      memset(fresh_ + bss_end_, 0, v - bss_end_);
    }
    pc_ = next;
    instret++;
    return true;
  }
};
