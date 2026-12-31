# Purpose: bind locked fixture writes to the original desktop controller
# Entry: desktop_runner live payload only, before importing either entry point
# Scope: non-inheritable, write-only anonymous pipe, metadata only
# Thread: fixture UI thread, while the fixture still holds OpenClipboard
# Ownership: fixture writes and verified product observations are distinct
# Failure: latch loss of authority before any subsequent fixture operation
import os
from contextlib import contextmanager
from pathlib import Path
import runpy
import struct
import sys


FIXTURE, CLEAR, PICKER = 1, 2, 3
RECEIPT = struct.Struct('<IIIIIIQ')


def guarded_fixture(faults, sequence, tick, report):
    expected = (sequence, tick)
    failed = False

    class GuardedClipboard(faults.Clipboard):
        receipt_channel = True
        owner = None
        owner_pid = None
        cleared = False

        @contextmanager
        def open(self, *, picker_sequence=None):
            nonlocal failed
            faults.safe(not failed, 'clipboard lease lost')
            try:
                with super().open():
                    if not hasattr(self, 'seq'):
                        self.check_lock(expected[1])
                        faults.c.set_last_error(0)
                        faults.safe(not faults.clip_owner() and not faults.c.get_last_error()
                                    and faults.sequence() == expected[0], 'initial clipboard changed')
                    elif picker_sequence is None:
                        self.verify()
                    else:
                        self.check_lock(faults.guard.cleanup_tick(expected[1]))
                        faults.safe(picker_sequence == faults.sequence(), 'picker sequence lost')
                    yield
                    self.verify()
                    if self.cleared:
                        faults.empty_clipboard()
                        faults.safe(faults.clip_owner() == self.window, 'empty clipboard ownership lost')
            except BaseException:
                failed = True
                raise

        def confirm_cleared_unlocked(self):
            # CLEAR already checked Enum/Count twice under the sole write
            # lock, sent its genuine receipt, and verified the post-close
            # sequence/owner. Do not reopen while a monitor reacts to CLEAR.
            # CountClipboardFormats is metadata only; no GetClipboardData or
            # unlocked EnumClipboardFormats. Loss of authority stays latched.
            nonlocal failed
            faults.safe(not failed, 'clipboard lease lost')
            try:
                def checkpoint():
                    faults.private_input()
                    faults.guard.checkpoint()
                    self.verify()
                    faults.c.set_last_error(0)
                    owner=faults.clip_owner()
                    owner_error=faults.c.get_last_error()
                    faults.safe(self.cleared and not owner_error
                                and owner==self.owner==self.window
                                and self.owner_pid==os.getpid()
                                and faults.pidof(self.window)==self.owner_pid
                                and self.seq==expected[0]
                                and faults.guard.last_input()==expected[1],
                                'clipboard clear authority changed after close')
                    self.verify()
                checkpoint()
                faults.c.set_last_error(0)
                count=faults.U.CountClipboardFormats()
                error=faults.c.get_last_error()
                faults.safe(count==0 and error==0,'nonempty or unverifiable clipboard after clear')
                checkpoint()
            except BaseException:
                failed=True
                raise

        @contextmanager
        def settled_readback(self, settle):
            # Only the already-written, synthetic WU02 fixture may use its
            # existing setup delay before the first and only metadata readback.
            # Never retry OpenClipboard or adopt a changed lease.
            nonlocal failed
            faults.safe(not failed, 'clipboard lease lost')
            try:
                before = expected[1]
                def checkpoint():
                    faults.private_input()
                    faults.guard.checkpoint()
                    self.verify()
                    faults.safe(not self.cleared and self.owner==self.window
                                and self.owner_pid==os.getpid()
                                and faults.clip_owner()==self.window
                                and faults.pidof(self.window)==self.owner_pid
                                and self.seq==expected[0] and faults.guard.last_input()==before,
                                'clipboard fixture authority changed during settle')
                    self.verify()
                checkpoint()
                settle(checkpoint)
                checkpoint()
                with self.open():
                    self.check_lock(before)
                    yield
                    self.check_lock(before)
                checkpoint()
            except BaseException:
                failed = True
                raise

        def verify(self):
            nonlocal failed
            if failed or self.seq != faults.sequence():
                failed = True
                faults.safe(False, 'external clipboard change or lost lease')

        def check_lock(self, before):
            faults.private_input()
            faults.guard.checkpoint()
            faults.safe(faults.clip_opener() == self.window and
                        faults.pidof(self.window) == os.getpid() and
                        faults.guard.last_input() == before, 'clipboard lock, writer or input changed')

        def before_write(self):
            self.verify()
            before = faults.guard.cleanup_tick(expected[1])
            self.check_lock(before)
            if self.owner is None:
                faults.empty_clipboard()
                faults.c.set_last_error(0)
                faults.safe(not faults.clip_owner() and not faults.c.get_last_error(),
                            'clipboard already owned')
            else:
                faults.safe(faults.clip_owner() == self.owner and
                            faults.pidof(self.owner) == self.owner_pid, 'clipboard owner lost')
            faults.safe(self.seq == expected[0] == faults.sequence(), 'clipboard sequence lost')
            self.check_lock(before)
            return before

        def receipt(self, kind, fmt, current, before, owner, pid):
            nonlocal expected
            self.check_lock(before)
            faults.safe(owner and pid and faults.clip_owner() == owner and faults.pidof(owner) == pid
                        and current and current != self.seq and self.seq == expected[0]
                        and current == faults.sequence(), 'unverified clipboard transition')
            report(RECEIPT.pack(kind, fmt, self.seq, current, before, pid, owner))
            self.seq, self.owner, self.owner_pid = current, owner, pid
            expected = current, before
            self.check_lock(before)
            self.verify()

        def written(self, fmt, before):
            current = faults.sequence()
            if fmt:
                faults.safe(faults.clip_format(fmt), 'missing clipboard fixture')
            else:
                faults.empty_clipboard()
            self.receipt(FIXTURE if fmt else CLEAR, fmt, current, before, self.window, os.getpid())
            self.cleared = not fmt

        def observed_pick(self, current, picker, host):
            # The product owns this transition. The independent WM_DESTROYCLIPBOARD
            # and colour checks have already succeeded under the readback lock.
            self.receipt(PICKER, 13, current, faults.guard.cleanup_tick(expected[1]), picker, host)

        def put(self, fmt, data):
            nonlocal failed
            faults.safe(not failed and not self.cleared, 'clipboard lease closed')
            try:
                faults.safe(not isinstance(sys.exc_info()[1], faults.guard.Interference),
                            'clipboard cleanup after interference refused')
                super().put(fmt, data)
            except BaseException as error:
                failed = True
                if isinstance(error, Exception) and not isinstance(error, faults.guard.Interference):
                    raise faults.guard.Interference('clipboard write or receipt failed') from error
                raise

    return GuardedClipboard


def main():
    import msvcrt
    handle, sequence, tick = map(int, sys.argv[1:4])
    os.set_handle_inheritable(handle, False)
    fd = msvcrt.open_osfhandle(handle, os.O_WRONLY | os.O_BINARY | os.O_NOINHERIT)
    with os.fdopen(fd, 'wb', buffering=0) as pipe:
        sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
        import faults

        def report(data):
            faults.safe(pipe.write(data) == len(data), 'missing clipboard receipt')

        faults.Clipboard = guarded_fixture(faults, sequence, tick, report)
        del sys.argv[:4]
        runpy.run_path(sys.argv[0], run_name='__main__')


if __name__ == '__main__':
    main()
