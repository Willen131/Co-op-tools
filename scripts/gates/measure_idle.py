# Purpose: supplemental 10-second idle and tray check for Windows x64.
# Entry: py -3 -B scripts/gates/measure_idle.py --pid N [--pid M ...]
# Scope: explicitly selected portable executables in this repository's .build trees.
# Ownership: caller puts targets in the tray and keeps them alive throughout.
# Thread: single observer, no target interaction or global process scan.
# Exit: 0 passed, 1 exceeded a limit, 2 rejected or incomplete measurement.
"""Measure combined CPU, GPU engine time and resident private bytes. JSON on stdout."""

import sys

sys.dont_write_bytecode = True

import argparse
import ctypes as c
import json
import stat
import sysconfig
import time
from contextlib import ExitStack, contextmanager
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
WINDOW = 10
LIMIT = 0.05
# U4 applies this budget only after the UI process exits. The warm shell
# has a separate 70 MiB budget in the full interaction test.
TRAY_BYTES = 15 * 1024**2
PDH_MORE_DATA = 0x800007D2
PERF_100NSEC_TIMER = 0x20510500
DWORD, HANDLE, TEXT = c.c_uint32, c.c_void_p, c.c_wchar_p
ref = c.byref


class CounterInfo(c.Structure):
    # Fixed prefix of PDH_COUNTER_INFO_W.
    _fields_ = [('length', DWORD), ('type', DWORD), ('version', DWORD),
                ('status', DWORD), ('scales', DWORD * 2), ('data', c.c_size_t * 2),
                ('path', TEXT), ('machine', TEXT), ('object', TEXT)]


class RawCounter(c.Structure):
    _fields_ = [('status', DWORD), ('filetime', DWORD * 2),
                ('busy', c.c_int64), ('clock', c.c_int64), ('count', DWORD)]


class Memory(c.Structure):
    # PROCESS_MEMORY_COUNTERS_EX2, including the older EX prefix.
    _fields_ = [('cb', DWORD), ('faults', DWORD), ('peak', c.c_size_t),
                ('resident', c.c_size_t), ('quotas_pagefile_private_usage', c.c_size_t * 7),
                ('private_ws', c.c_size_t), ('shared_commit', c.c_uint64)]


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def api(lib, name, result, *args):
    fn = getattr(lib, name)
    fn.restype, fn.argtypes = result, args
    return fn


def check(result):
    if not result:
        raise c.WinError(c.get_last_error())
    return result


def kernel():
    k = c.WinDLL('kernel32.dll', use_last_error=True)
    api(k, 'OpenProcess', HANDLE, DWORD, DWORD, DWORD)
    api(k, 'CloseHandle', DWORD, HANDLE)
    api(k, 'WaitForSingleObject', DWORD, HANDLE, DWORD)
    api(k, 'QueryFullProcessImageNameW', DWORD, HANDLE, DWORD, TEXT, HANDLE)
    api(k, 'GetProcessTimes', DWORD, HANDLE, HANDLE, HANDLE, HANDLE, HANDLE)
    api(k, 'K32GetProcessMemoryInfo', DWORD, HANDLE, HANDLE, DWORD)
    return k


def validate_image(image):
    try:
        relative = Path(image).relative_to(ROOT)
        require('.build' in relative.parts[:-1] and relative.suffix.lower() == '.exe',
                'expected .build executable')
        current = ROOT
        for part in relative.parts:
            require(part != '..' and ':' not in part, 'invalid path')
            current = current / part
            info = current.lstat()
            require(not info.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                    'reparse point')
        require(stat.S_ISREG(info.st_mode), 'invalid executable')
        flag = current.with_name('portable.flag').lstat()
        require(stat.S_ISREG(flag.st_mode) and
                not flag.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT, 'invalid flag')
    except (OSError, ValueError):
        raise ValueError('expected repository .build executable with adjacent portable.flag') from None
    return str(relative)


def alive(k, handle):
    require(k.WaitForSingleObject(handle, 0) == 258, 'target exited or wait failed')


def open_target(k, stack, pid):
    # SYNCHRONIZE | PROCESS_QUERY_INFORMATION | PROCESS_VM_READ (PSAPI).
    handle = check(k.OpenProcess(0x100410, False, pid))
    stack.callback(k.CloseHandle, handle)
    name = c.create_unicode_buffer(32768)
    check(k.QueryFullProcessImageNameW(handle, 0, name, ref(DWORD(len(name)))))
    image = validate_image(name.value)
    alive(k, handle)
    return handle, image


def process_sample(k, handle):
    creation, exit_time, system, user = (c.c_uint64() for _ in range(4))
    check(k.GetProcessTimes(handle, ref(creation), ref(exit_time), ref(system), ref(user)))
    now = time.perf_counter_ns()
    memory = Memory(cb=c.sizeof(Memory))
    # Old systems may succeed while writing only the shorter EX structure.
    memory.private_ws = 2**64 - 1
    check(k.K32GetProcessMemoryInfo(handle, ref(memory), memory.cb))
    require(0 < memory.private_ws <= memory.resident, 'invalid or unsupported private working set')
    return dict(monotonic_ns=now, kernel_100ns=system.value, user_100ns=user.value,
                private_ws_bytes=memory.private_ws)


def pdh_check(status, action):
    require(status == 0, f'{action}: PDH 0x{status:08x}')


class GPU:
    def __init__(self, pids):
        p = self.p = c.WinDLL('pdh.dll')
        api(p, 'PdhOpenQueryW', DWORD, TEXT, c.c_size_t, HANDLE)
        api(p, 'PdhCloseQuery', DWORD, HANDLE)
        for name in ('PdhAddEnglishCounterW', 'PdhAddCounterW'):
            api(p, name, DWORD, HANDLE, TEXT, c.c_size_t, HANDLE)
        api(p, 'PdhGetCounterInfoW', DWORD, HANDLE, DWORD, HANDLE, HANDLE)
        api(p, 'PdhValidatePathW', DWORD, TEXT)
        api(p, 'PdhEnumObjectItemsW', DWORD, TEXT, TEXT, TEXT, HANDLE, HANDLE,
            HANDLE, HANDLE, DWORD, DWORD)
        api(p, 'PdhExpandWildCardPathW', DWORD, TEXT, TEXT, TEXT, HANDLE, DWORD)
        api(p, 'PdhCollectQueryData', DWORD, HANDLE)
        api(p, 'PdhGetRawCounterValue', DWORD, HANDLE, HANDLE, HANDLE)
        self.paths = {}
        with self.query() as query:
            for pid in pids:
                path = rf'\GPU Engine(pid_{pid}_*)\Utilization Percentage'
                counter = HANDLE()
                pdh_check(p.PdhAddEnglishCounterW(query, path, 0, ref(counter)), 'add English')
                size = DWORD()
                status = p.PdhGetCounterInfoW(counter, False, ref(size), None)
                require(status == PDH_MORE_DATA and size.value >= c.sizeof(CounterInfo),
                        f'counter metadata 0x{status:08x}')
                buf = c.create_string_buffer(size.value)
                pdh_check(p.PdhGetCounterInfoW(counter, False, ref(size), buf), 'localize')
                info = CounterInfo.from_buffer(buf)
                require(info.type == PERF_100NSEC_TIMER and info.object and info.path
                        and f'(pid_{pid}_*)' in info.path, 'unexpected GPU counter metadata')
                self.object = info.object
                self.paths[pid] = info.path
                pdh_check(p.PdhValidatePathW(info.path), 'validate GPU path')

    @contextmanager
    def query(self):
        query = HANDLE()
        pdh_check(self.p.PdhOpenQueryW(None, 0, ref(query)), 'open query')
        try:
            yield query
        finally:
            pdh_check(self.p.PdhCloseQuery(query), 'close query')

    def expand(self, pid):
        # Expand only pid_N_* in PDH. Never collect the wildcard query itself.
        capacity = 16384
        while capacity <= 1048576:
            names = c.create_unicode_buffer(capacity)
            size = DWORD(capacity)
            status = self.p.PdhExpandWildCardPathW(None, self.paths[pid], names, ref(size), 4)
            if status == PDH_MORE_DATA:
                capacity = max(2 * capacity, size.value)
                continue
            pdh_check(status, 'expand PID')
            require(size.value <= capacity, 'invalid expansion length')
            paths = {}
            for path in names[:size.value].rstrip('\0').split('\0') if size.value else ():
                # Discard the local machine name. Verify every instance before adding it.
                instance = path.rpartition('(')[2].partition(')')[0]
                require(instance.startswith(f'pid_{pid}_') and '*' not in path
                        and ')' in path and instance not in paths, 'invalid GPU path expansion')
                paths[instance] = path
            return paths
        raise ValueError('GPU expansion too large')

    def sample(self):
        # Request buffer sizes only. An absent provider must never look like
        # an empty target. No system-wide instance names or values are read.
        counters, instances = DWORD(), DWORD()
        status = self.p.PdhEnumObjectItemsW(None, None, self.object, None, ref(counters),
                                            None, ref(instances), 400, 0)
        require(status == PDH_MORE_DATA and counters.value > 2 and instances.value > 2,
                f'GPU Engine provider unavailable or globally empty (0x{status:08x})')
        values = {pid: {} for pid in self.paths}
        with self.query() as query:
            handles = []
            for pid in self.paths:
                for instance, path in self.expand(pid).items():
                    counter = HANDLE()
                    pdh_check(self.p.PdhAddCounterW(query, path, 0, ref(counter)), 'add PID engine')
                    handles.append((pid, instance, counter))
            if handles:
                pdh_check(self.p.PdhCollectQueryData(query), 'collect GPU')
            for pid, instance, counter in handles:
                kind, raw = DWORD(), RawCounter()
                pdh_check(self.p.PdhGetRawCounterValue(counter, ref(kind), ref(raw)), 'read GPU')
                require(kind.value == PERF_100NSEC_TIMER and raw.status in (0, 1)
                        and raw.busy >= 0 and raw.clock > 0, f'invalid GPU raw 0x{raw.status:08x}')
                values[pid][instance] = [raw.busy, raw.clock]
        return values


def evaluate(rows):
    samples = [row['samples'] for row in rows]
    for points in samples:
        require(len(points) == WINDOW + 1, 'incomplete samples')
        for prev, cur in zip(points, points[1:]):
            require(cur['monotonic_ns'] > prev['monotonic_ns'] and
                    all(cur[k] >= prev[k] for k in ('kernel_100ns', 'user_100ns')),
                    'CPU timer reset')
            require(prev['gpu'].keys() == cur['gpu'].keys(), 'GPU instances changed')
            for name, (busy, clock) in cur['gpu'].items():
                old_busy, old_clock = prev['gpu'][name]
                require(busy >= old_busy and clock > old_clock, 'GPU counter reset or stale sample')
        start, end = points[0], points[-1]
        elapsed = end['monotonic_ns'] - start['monotonic_ns']
        require(elapsed >= WINDOW * 10**9, 'short CPU window')
        delta = sum(end[k] - start[k] for k in ('kernel_100ns', 'user_100ns'))
        gpu = {}
        for name, (busy, clock) in end['gpu'].items():
            base, then = start['gpu'][name]
            require(clock - then >= WINDOW * 10**7 and
                    abs((clock - then) * 100 - elapsed) < 10**9, 'short or inconsistent GPU window')
            gpu[name] = 100 * (busy - base) / (clock - then)
        yield dict(seconds=elapsed / 1e9, cpu_percent=delta * 10000 / elapsed,
                   gpu_state='sampled' if gpu else 'empty', gpu_engine_percent=gpu,
                   gpu_percent=sum(gpu.values()) if gpu else None,
                   peak_private_ws_bytes=max(p['private_ws_bytes'] for p in points))


def summarize_report(report):
    """Derive the CLI result from the actual raw CPU, GPU and WS samples."""
    rows = report['targets']
    require(isinstance(rows,list) and rows and all(type(r['pid']) is int and 0<r['pid']<=0xffffffff
            and isinstance(r['image'],str) and r['image'] for r in rows)
            and len({r['pid'] for r in rows})==len(rows),'invalid target inventory')
    for row in rows:
        require(isinstance(row['samples'],list),'invalid raw samples')
        prefix = f"pid_{row['pid']}_"
        for point in row['samples']:
            require(type(point['monotonic_ns']) is int and point['monotonic_ns']>0
                    and all(type(point[k]) is int and point[k]>=0 for k in ('kernel_100ns','user_100ns'))
                    and type(point['private_ws_bytes']) is int and point['private_ws_bytes']>0
                    and isinstance(point['gpu'],dict),'invalid raw process counters')
            for name,reading in point['gpu'].items():
                require(isinstance(name,str) and name.startswith(prefix) and isinstance(reading,list)
                        and len(reading)==2 and all(type(k) is int for k in reading)
                        and reading[0]>=0 and reading[1]>0,'invalid raw GPU instance')
    for row, result in zip(rows, evaluate(rows)):
        row.update(result)
    cpu = sum(r['cpu_percent'] for r in rows)
    readings = [r['gpu_percent'] for r in rows if r['gpu_state'] == 'sampled']
    peak = max(sum(r['samples'][i]['private_ws_bytes'] for r in rows)
               for i in range(WINDOW + 1))
    report.update(gpu_state='sampled' if readings else 'empty',
                  combined_cpu_percent=cpu, combined_gpu_percent=sum(readings) if readings else None,
                  combined_peak_private_ws_bytes=peak)
    report['checks'] = dict(cpu=cpu < LIMIT, gpu=sum(readings) < LIMIT, tray=peak <= TRAY_BYTES)
    return 0 if all(report['checks'].values()) else 1


def measure(pids, report, *, checkpoint=None, observe=None):
    require(sys.platform == 'win32' and sysconfig.get_platform() == 'win-amd64'
            and c.sizeof(HANDLE) == 8, 'Windows x64 Python required')
    require(pids and all(type(pid) is int and 0 < pid <= 0xffffffff for pid in pids) and len(set(pids)) == len(pids),
            'provide distinct positive DWORD PIDs')
    # An embedded caller can verify its existing native supervision and Job
    # authority around every sample without launching another observer process.
    checkpoint = checkpoint or (lambda:None)
    checkpoint()
    k = kernel()
    rows = report['targets'] = []
    with ExitStack() as stack:
        targets = [open_target(k, stack, pid) for pid in pids]
        for pid, (_, image) in zip(pids, targets):
            rows.append(dict(pid=pid, image=image, samples=[]))
        report['gpu_state'] = 'unavailable'
        gpu = GPU(pids)
        time.sleep(2)
        if observe:
            observe('before')  # prior to any of the 11 formal samples
        for index in range(WINDOW + 1):
            if index:
                time.sleep(1)
            checkpoint()
            for handle, _ in targets:
                alive(k, handle)
            engines = gpu.sample()
            report['available']['gpu'] = True
            report['gpu_state'] = 'incomplete'
            for row, (handle, image) in zip(rows, targets):
                point = process_sample(k, handle)
                alive(k, handle)
                validate_image(ROOT / image)
                point['gpu'] = engines[row['pid']]
                row['samples'].append(point)
            report['available'].update(cpu=True, private_ws=True)
            checkpoint()
        if observe:
            observe('after')  # after the final guard and process sample
    return summarize_report(report)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


def new_report():
    return dict(available=dict(cpu=False, gpu=False, private_ws=False), gpu_state='unchecked',
                  warmup_s=2, minimum_window_s=WINDOW, interval_s=1,
                  normalization=dict(cpu='sum of kernel + user / wall time, one core = 100%',
                                     gpu='sum of PDH GPU Engine Utilization Percentage across PIDs and engines',
                                     gpu_raw='[busy_100ns, clock_100ns]; 100 * delta busy / delta clock',
                                     empty='provider live, no matching engine observed; passes without numeric reading',
                                     tray='peak sampled sum of PROCESS_MEMORY_COUNTERS_EX2.PrivateWorkingSetSize'),
                  percent_exclusive_limit=LIMIT, tray_max_bytes=TRAY_BYTES)


def verify_report(report):
    # Release replay never opens a process or PDH provider. Recompute every
    # derived CLI statistic from the original measured samples, not the flags.
    expected = new_report()
    expected['available'] = dict(cpu=True,gpu=True,private_ws=True)
    expected['targets'] = [dict(pid=r['pid'],image=r['image'],samples=r['samples']) for r in report['targets']]
    code = summarize_report(expected)
    expected.update(passed=code==0,exit_code=code)
    require(code==0 and 'error' not in report and all(report.get(k)==v for k,v in expected.items()),
            'idle measurement failed or raw results disagree')
    return True


def main():
    report = new_report()
    parser = Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument('--pid', type=int, action='append', required=True)
    try:
        code = measure(parser.parse_args().pid, report)
    except (ValueError, AttributeError, OSError, c.ArgumentError, KeyboardInterrupt) as exc:
        report['error'] = str(exc) or 'interrupted'
        code = 2
    report.update(passed=code == 0, exit_code=code)
    print(json.dumps(report, allow_nan=False))
    return code


if __name__ == '__main__':
    sys.exit(main())
