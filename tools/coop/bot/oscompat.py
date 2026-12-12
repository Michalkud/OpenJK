"""What differs between macOS/Linux and Windows for the bot tools: file locks, is-a-process-alive, stopping a
process with its children. On POSIX these are fcntl.flock, os.kill(pid, 0) and os.killpg; on Windows msvcrt
byte locks, OpenProcess and taskkill /T."""
import os
import subprocess
import time

WINDOWS = os.name == "nt"

if not WINDOWS:
    import fcntl                                  # noqa: F401  (the tools import it from here)
else:
    import msvcrt

    class _Fcntl:
        """The part of fcntl the tools use: flock(f, LOCK_EX | LOCK_NB) and flock(f, LOCK_UN)."""
        LOCK_SH, LOCK_EX, LOCK_NB, LOCK_UN = 1, 2, 4, 8

        @staticmethod
        def flock(f, op):
            fd = f if isinstance(f, int) else f.fileno()
            os.lseek(fd, 0, os.SEEK_SET)          # the lock is on the file's first byte, wherever the file is
            if op & _Fcntl.LOCK_UN:
                try:
                    msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
                except OSError:
                    pass
                return
            while True:
                try:
                    msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
                    return
                except OSError:
                    if op & _Fcntl.LOCK_NB:
                        raise
                    time.sleep(0.05)

    fcntl = _Fcntl()


def pid_alive(pid):
    try:
        pid = int(pid)
    except (TypeError, ValueError):
        return False
    if not WINDOWS:
        try:
            os.kill(pid, 0)
            return True
        except OSError:
            return False
    import ctypes                                  # (os.kill on Windows would end the process)
    k = ctypes.windll.kernel32
    h = k.OpenProcess(0x1000, False, pid)          # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:
        return False
    code = ctypes.c_ulong()
    ok = k.GetExitCodeProcess(h, ctypes.byref(code))
    k.CloseHandle(h)
    return bool(ok) and code.value == 259          # STILL_ACTIVE


def killpg(pid, hard=False):
    """Stops a process started with start_new_session=True and everything it started (SIGTERM, or SIGKILL)."""
    if not WINDOWS:
        import signal
        os.killpg(pid, signal.SIGKILL if hard else signal.SIGTERM)
        return
    r = subprocess.run(["taskkill", "/T", "/F", "/PID", str(pid)], capture_output=True)
    if r.returncode not in (0, 128):              # 128: no such process
        raise OSError(f"taskkill: {r.stderr.decode(errors='replace').strip()}")
