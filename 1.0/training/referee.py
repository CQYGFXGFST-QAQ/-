"""?????????????? referee.py????????????"""
import os
import queue
import subprocess
import sys
import threading
import time
MOVE_MS = 50          # per-turn time limit announced to bots
INIT_MS = 2000        # time limit for turn 0 (includes process start-up)
GRACE_MS = 15         # tolerance added by the referee, do not rely on it
MAX_ERRORS = 10       # timeouts + malformed replies allowed per game before forfeiting
MEM_MB = 512
if sys.platform == 'win32':
    # Windows 默认计时精度约 15.6 ms，会让响应时间测量失真；调到 1 ms
    try:
        import ctypes
        ctypes.WinDLL('winmm').timeBeginPeriod(1)
    except Exception:
        pass
def _limit_memory():
    try:
        import resource
        b = MEM_MB * 1024 * 1024
        resource.setrlimit(resource.RLIMIT_AS, (b, b))
    except Exception:
        pass
class Bot:
    def __init__(self, command, stderr_path=None):
        self.stderr_file = open(stderr_path, 'wb') if stderr_path else subprocess.DEVNULL
        kw = {}
        if sys.platform != 'win32':
            kw['preexec_fn'] = _limit_memory
        else:
            kw['creationflags'] = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
        self.p = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=self.stderr_file, bufsize=0, **kw)
        self.q = queue.Queue()
        self.out = queue.Queue()
        self.crashed = False
        self.errors = 0
        self.timeouts = 0
        self.max_ms = 0.0
        self.over_nominal = 0
        threading.Thread(target=self._reader, daemon=True).start()
        threading.Thread(target=self._writer, daemon=True).start()
    def _reader(self):
        try:
            for line in self.p.stdout:
                self.q.put((time.perf_counter(), line))  # 记录到达时刻，超时按到达时刻判定
        except Exception:
            pass
        self.q.put((time.perf_counter(), None))
    def _writer(self):
        # a separate thread, so a bot that stops reading stdin cannot block the referee
        while True:
            data = self.out.get()
            if data is None:
                return
            try:
                self.p.stdin.write(data)
                self.p.stdin.flush()
            except (BrokenPipeError, OSError, ValueError):
                self.crashed = True
                return
    def send(self, text):
        if not self.crashed:
            self.out.put(text.encode())
    def receive(self, turn, sent_at, limit_ms):
        """Return a direction, or None on timeout / malformed reply (counted as errors)."""
        # 两个 bot 按顺序检查，但是否超时只看回复的到达时刻，所以检查顺序不影响结果
        deadline = sent_at + (limit_ms + GRACE_MS) / 1000.0
        while not self.crashed:
            remaining = deadline - time.perf_counter()
            try:
                if remaining > 0:
                    arrived, line = self.q.get(timeout=remaining)
                else:
                    arrived, line = self.q.get_nowait()
            except queue.Empty:
                if remaining > 0:
                    continue
                self.timeouts += 1
                self.errors += 1
                return None
            if line is None:
                if arrived <= deadline:
                    self.crashed = True
                    return None
                self.q.put((arrived, None))  # 进程在时限后才退出：本回合先按超时处理
                self.timeouts += 1
                self.errors += 1
                return None
            parts = line.decode(errors='replace').split()
            if len(parts) == 2 and parts[0].lstrip('-').isdigit() and parts[1] in ('U', 'D', 'L', 'R'):
                t = int(parts[0])
                if t < turn:
                    continue  # 对之前回合的迟到回复，丢弃
                if t == turn:
                    if arrived > deadline:
                        self.timeouts += 1
                        self.errors += 1
                        return None
                    if turn > 0:  # 第 0 回合含进程启动时间，不计入
                        elapsed_ms = (arrived - sent_at) * 1000
                        self.max_ms = max(self.max_ms, elapsed_ms)
                        self.over_nominal += elapsed_ms > limit_ms
                    return parts[1]
            if arrived > deadline:
                self.timeouts += 1
            self.errors += 1
            return None
        return None
    def close(self):
        self.out.put(None)
        try:
            self.p.kill()
        except Exception:
            pass
        try:
            self.p.wait(timeout=2)
        except Exception:
            pass
        if self.stderr_file is not subprocess.DEVNULL:
            self.stderr_file.close()
