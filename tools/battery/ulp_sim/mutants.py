#!/usr/bin/env python3
"""Bugs put into copies of the ULP program on purpose: sim_test has to catch every one.

mutants.py <sim_test> <ulp_main.elf>
Builds with build_ulp.sh, whose output for the real source is first compared with
ulp_main.elf: the same code, byte for byte, or the mutants prove nothing.
"""
import pathlib, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LOGIC, HW = 'battery_ulp_logic.h', 'ulp/battery_ulp.c'
QUICK = ['idle', 'cat', 'step', 'threshold', 'broken', 'late', 'cut', 'not_now', 'wrong_status']
MUTANTS = [  # what, file, from, to
    ('no 25th pulse', LOGIC, 'for (int bit = 0; bit < 24; bit++) {\n    battery_ulp_hal_sck(1);', 'for (int bit = 0; bit < 23; bit++) {\n    battery_ulp_hal_sck(1);'),
    ('a 26th pulse', LOGIC, 'const uint32_t late = battery_ulp_low_cells', 'battery_ulp_hal_sck(1); battery_ulp_hal_sck(0);\n  const uint32_t late = battery_ulp_low_cells'),
    ('PD_SCK high for 70 us', LOGIC, '(void) battery_ulp_hal_inputs();  // DOUT is valid', 'if (bit == 9) for (int i = 0; i < 140; i++) (void) battery_ulp_hal_inputs();  //'),
    ('sign of a reading lost', LOGIC, 'if (d & 0x800000u) d |= 0xFF000000u;', ''),
    ('wakes above the threshold, not at it', LOGIC, 'battery_ulp_abs(delta) >= cfg->wake', 'battery_ulp_abs(delta) > cfg->wake'),
    ('a small change that lasts missed', LOGIC, 'l->wake = BATTERY_ULP_WAKE_STEP;', ''),
    ('a small change taken at once', LOGIC, 'l->step_n * side >= cfg->step_checks', 'l->step_n * side >= 1'),
    ('small changes to either side added up', LOGIC, 'l->step_n * side <= 0', 'l->step_n == 0'),
    ('small changes though not allowed', LOGIC, 'if (cfg->step_checks && ', 'if ('),
    ('baseline from a box that was moved', LOGIC, 'if (near || !cfg->has_offset) {', '{'),
    ('no confirming reading', LOGIC, 'l->has_confirm && battery_ulp_abs(d3) >= cfg->wake && (d3 > 0) == (delta > 0)', 'true'),
    ('late conversions believed', LOGIC, 'if (late == 0) {', 'if (late != 16) {'),
    ('no timeout', LOGIC, '- t0 > cfg->ready_ticks) {\n        l->missing', '- t0 > 0xFFFFFFFFu) {\n        l->missing'),
    ('results written in place', LOGIC, 'battery_ulp_live_t *next = &sh->live[cur ^ 1u];', 'battery_ulp_live_t *next = &sh->live[cur];'),
    ('switched over before the check', LOGIC, 'battery_ulp_check(&sh->cfg, next,', 'sh->cur = cur ^ 1u;\n  battery_ulp_check(&sh->cfg, next,'),
    ('HX711s left on', LOGIC, 'if (l->wake == BATTERY_ULP_NO_WAKE) battery_ulp_hal_sck(1);', ''),
    ('wake not asked for', LOGIC, 'if (next->wake != BATTERY_ULP_NO_WAKE) battery_ulp_hal_wake_main();', ''),
    ('wake asked for every check', LOGIC, 'if (next->wake != BATTERY_ULP_NO_WAKE) battery_ulp_hal_wake_main();', 'battery_ulp_hal_wake_main();'),
    ('main CPU taken for awake', HW, 'return (st & RTC_CNTL_RDY_FOR_WAKEUP) != 0 ||', 'return (st & RTC_CNTL_RDY_FOR_WAKEUP) == 0 &&'),
    ('no wake if the ready bit stays 0', HW, 'if (!battery_ulp_hal_main_asleep()) return;', 'return;'),
    ('stack overflow', LOGIC, 'uint32_t in[24];', 'volatile uint32_t big[400]; big[0] = 0;\n  uint32_t in[24];'),
    ('uninitialised variable', LOGIC, 'uint32_t in[24];\n  for (int bit = 0; bit < 24; bit++) {\n    battery_ulp_hal_sck(1);', 'uint32_t in[24];\n  for (int bit = 0; bit < 24; bit++) {\n    if (bit == 7) continue;\n    battery_ulp_hal_sck(1);'),
    ('a register not modelled', HW, 'READ_PERI_REG(RTC_CNTL_TIME1_REG)', 'READ_PERI_REG(RTC_CNTL_TIME1_REG + 8)'),
    ('another register read as the time', HW, 'READ_PERI_REG(RTC_CNTL_TIME1_REG)', 'READ_PERI_REG(RTC_CNTL_TIME1_REG + 4)'),
]


def build(tmp, i, edit=None):
    src = tmp / f'm{i}'
    (src / 'ulp').mkdir(parents=True)
    for f in (LOGIC, HW):
        shutil.copy(ROOT / f, src / f)
    if edit:
        f, a, b = edit
        text = (src / f).read_text()
        assert text.count(a) == 1, f'{a!r} is there {text.count(a)} times'
        (src / f).write_text(text.replace(a, b))
    elf = tmp / f'm{i}.elf'
    subprocess.run(['bash', HERE / 'build_ulp.sh', src, elf], check=True)
    return elf


def text_of(elf):
    d = pathlib.Path(elf).read_bytes()
    u = lambda o, n: int.from_bytes(d[o:o + n], 'little')
    for i in range(u(48, 2)):
        s = u(32, 4) + 40 * i
        if u(s + 4, 4) == 1 and u(s + 8, 4) & 4:  # PROGBITS, executable
            return d[u(s + 16, 4):u(s + 16, 4) + u(s + 20, 4)]


def try_one(sim, elf):
    try:
        r = subprocess.run([sim, elf, *QUICK], capture_output=True, text=True, timeout=50)
    except subprocess.TimeoutExpired:
        return False, 'the simulator itself took too long'
    why = [l.strip() for l in r.stdout.splitlines() if 'FAIL line' in l or 'FAULT:' in l]
    return r.returncode == 1 and bool(why), why[0] if why else 'nothing noticed'


def main():
    sim, real = sys.argv[1:3]
    missed = 0
    with tempfile.TemporaryDirectory() as t, ThreadPoolExecutor(8) as pool:
        tmp = pathlib.Path(t)
        same = text_of(build(tmp, 'same')) == text_of(real)
        print('build_ulp.sh gives', 'the same code as' if same else 'OTHER CODE than', pathlib.Path(real).name)
        elves = list(pool.map(lambda x: build(tmp, x[0], x[1][1:]), enumerate(MUTANTS)))
        for (what, *_), (caught, why) in zip(MUTANTS, pool.map(lambda e: try_one(sim, e), elves)):
            missed += not caught
            print(f'{"caught" if caught else "MISSED"}  {what}: {why[:150]}')
    print(f'{len(MUTANTS) - missed} of {len(MUTANTS)} caught')
    sys.exit(bool(missed) or not same)


main()
