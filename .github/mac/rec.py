# 直接跟录制子进程对话：rec.py 程序 输出 左 上 宽 高 帧率 秒数，打印帧数、丢帧、CPU 时间、内存峰值
import json, os, subprocess, sys, threading, time
exe, out = sys.argv[1:3]; left, top, width, height, fps, secs = map(int, sys.argv[3:9])
if os.path.exists(out): os.remove(out)
p = subprocess.Popen([exe, "--video-recorder-worker", "--output", out, "--left", str(left), "--top", str(top), "--width", str(width), "--height", str(height), "--fps", str(fps),
                      "--bitrate", "20000000", "--audio", "none", "--encoder", "auto", "--cursor", "off", "--capture", "gdi"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
events, ready = [], threading.Event()
def read():
    for line in p.stdout:
        events.append(line.decode("utf-8", "replace").strip())
        if '"ready"' in events[-1]: ready.set()
t = threading.Thread(target=read); t.start(); ready.wait(15)
peak = 0.0
end = time.time() + secs
while time.time() < end:
    r = subprocess.run(["./tm", "fp", str(p.pid)], capture_output=True, text=True).stdout.strip()
    peak = max(peak, float(r or 0)); time.sleep(0.4)
cpu = subprocess.run(["ps", "-o", "time=", "-p", str(p.pid)], capture_output=True, text=True).stdout.strip()
p.stdin.write((json.dumps({"protocol": 1, "command": "stop"}) + "\n").encode()); p.stdin.flush()
code = p.wait(30); t.join(3)
print(f"  exit {code}, cpu {cpu}, footprint peak {peak:.0f} MB, {events[-1][:300] if events else 'no events'} {p.stderr.read()[-200:]!r}")
