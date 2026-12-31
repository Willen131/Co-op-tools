# Purpose: bind the cold GPUI main entry to an independent compositor observation.
# Entry: build (capture) and audit (replay) from ST01, WU02 and release packaging.
# Thread: serialized capture or read-only evidence replay.
# Scope: staged, exclusive application receipt; no process, desktop, input or network access.
# Ownership: caller supplies independently retained shell identity and observer QPC.
# Failure: reject inconsistent identity, absent original span or late application frame.
import hashlib
from pathlib import Path
import re
import stat


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def positive(value):
    return type(value) is int and 0 < value < (1 << 63)


def tick(ns, frequency):
    """Undo CPython's QPC tick -> integer ns truncation without floating-point."""
    require(positive(ns) and positive(frequency) and frequency <= 1_000_000_000, 'invalid cold QPC scale')
    value = (ns * frequency + 999_999_999) // 1_000_000_000
    require(value * 1_000_000_000 // frequency == ns, 'observer ns not on the QPC clock')
    return value


def frequency_for_ns():
    """Reject clocks with a different epoch instead of rebasing the launch."""
    import ctypes as c
    import time
    kernel = c.WinDLL('kernel32', use_last_error=True)
    raw, freq = c.c_longlong(), c.c_longlong()
    before = time.perf_counter_ns()
    require(kernel.QueryPerformanceCounter(c.byref(raw)) and
            kernel.QueryPerformanceFrequency(c.byref(freq)) and freq.value > 0, 'system QPC unavailable')
    after = time.perf_counter_ns()
    require(before <= raw.value * 1_000_000_000 // freq.value <= after, 'observer clock epoch mismatch')
    return freq.value


def build(stage_path, shell_pid, shell_creation_100ns, launch_qpc, first_frame_qpc, qpc_frequency):
    """Return raw metrics even when the duration exceeds the gate: do not hide failures."""
    require(all(positive(v) for v in (shell_pid, shell_creation_100ns, launch_qpc, first_frame_qpc,
                                        qpc_frequency)), 'invalid retained cold identity or time')
    name = f'gpui-entry-{shell_pid}.txt'
    stage = Path(stage_path)
    path = stage / name
    require(stage.is_absolute() and path.resolve(strict=True) == path, 'redirected cold entry witness')
    info = path.stat()
    require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and 0 < info.st_size <= 192,
            'invalid cold entry witness')
    raw = path.read_bytes()
    fields = re.fullmatch(rb'pid=([1-9][0-9]{0,9})\ncreation_100ns=([1-9][0-9]{0,18})\n'
                          rb'entry_qpc=([1-9][0-9]{0,18})\nqpc_frequency=([1-9][0-9]{0,18})\n', raw)
    require(fields is not None, 'malformed cold application entry witness')
    pid, born, entry, freq = map(int, fields.groups())
    require((pid,born,freq) == (shell_pid,shell_creation_100ns,qpc_frequency)
            and launch_qpc < entry < first_frame_qpc, 'cold process identity or QPC ordering mismatch')
    return dict(protocol='gpui-main-to-composed-v1', shell_pid=pid, shell_creation_100ns=born,
                launch_qpc=launch_qpc, entry_qpc=entry, first_frame_qpc=first_frame_qpc, qpc_frequency=freq,
                fresh_copy_total_ms=(first_frame_qpc-launch_qpc)*1000/freq,
                app_cold_first_frame_ms=(first_frame_qpc-entry)*1000/freq,
                entry_file=name,entry_sha256=hashlib.sha256(raw).hexdigest())


def audit(proof, stage_path, shell_pid, shell_creation_100ns, launch_qpc, first_frame_qpc, qpc_frequency,
          limit=True):
    expected = build(stage_path,shell_pid,shell_creation_100ns,launch_qpc,first_frame_qpc,qpc_frequency)
    require(type(proof) is dict and proof.keys() == expected.keys()
            and all(type(proof[k]) is type(v) and proof[k] == v for k,v in expected.items()),
            'cold launch evidence does not replay from retained identity, clock and entry receipt')
    require(not limit or (first_frame_qpc-expected['entry_qpc'])*1000 <= 600*qpc_frequency,
            'application cold composed first frame exceeded 600ms')
    return expected
