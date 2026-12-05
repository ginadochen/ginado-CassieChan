#!/usr/bin/env python3
"""
XiaoGe (StackChan K151) Real-Time Serial Voice & Action Logger
- Auto-detects ESP32-S3 USB-Serial/JTAG COM port (VID 303A:1001)
- Opens WITHOUT resetting the board (dtr=False, rts=False)
- Streams highlighted logs to terminal AND appends timestamped logs to:
    .local/logs/xiaoge-YYYY-MM-DD.log  (gitignored, stays strictly local!)
- Press Ctrl+C to stop cleanly; type any CLI command + Enter (e.g. 'status', 'cmd show') to send.
"""

import argparse
import datetime
import os
import re
import sys
import threading
import time

import serial
import serial.tools.list_ports as list_ports

ANSI_ESCAPE_RE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")

# Enable Windows VT100 ANSI colors
if os.name == "nt":
    os.system("")

C_RESET  = "\033[0m"
C_DIM    = "\033[90m"
C_GREEN  = "\033[92m"
C_YELLOW = "\033[93m"
C_RED    = "\033[91m"
C_CYAN   = "\033[96m"
C_MAG    = "\033[95m"


def find_xiaoge_port(preferred: str | None = None) -> str | None:
    if preferred:
        return preferred
    for p in list_ports.comports():
        hwid = (p.hwid or "").upper()
        if "303A:1001" in hwid or "VID:PID=303A" in hwid:
            return p.device
    return None


def colorize(line: str) -> str:
    if "[VOICE] HIT" in line or ">>> Executing CarCommand" in line or ">>> Voice barge-in" in line:
        return f"{C_GREEN}{line}{C_RESET}"
    if "[VOICE] REJECT" in line or "[VOICE] COOLDOWN" in line or "Ignored unarmed" in line:
        return f"{C_YELLOW}{line}{C_RESET}"
    if "[VOICE] NO_MATCH" in line:
        return f"{C_MAG}{line}{C_RESET}"
    if "State ->" in line or "[RESEARCH]" in line or "Streaming MP3 started" in line:
        return f"{C_CYAN}{line}{C_RESET}"
    if " E (" in line or "ERROR" in line or "failed" in line.lower():
        return f"{C_RED}{line}{C_RESET}"
    return f"{C_DIM}{line}{C_RESET}"


def get_log_path(log_dir: str) -> str:
    day = datetime.date.today().strftime("%Y-%m-%d")
    os.makedirs(log_dir, exist_ok=True)
    return os.path.join(log_dir, f"xiaoge-{day}.log")


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    default_log_dir = os.path.join(repo_root, ".local", "logs")

    parser = argparse.ArgumentParser(description="XiaoGe real-time serial voice & action logger")
    parser.add_argument("-p", "--port", default=None, help="COM port (auto-detects ESP32-S3 if omitted)")
    parser.add_argument("-b", "--baud", type=int, default=115200, help="Baud rate (default: 115200)")
    parser.add_argument("--log-dir", default=default_log_dir, help="Directory for daily log files")
    parser.add_argument("--duration", type=float, default=0.0, help="Optional auto-exit duration in seconds (0=forever)")
    args = parser.parse_args()

    stop_evt = threading.Event()
    ser_lock = threading.Lock()
    active_ser: list[serial.Serial | None] = [None]

    def stdin_loop():
        while not stop_evt.is_set():
            try:
                cmd = sys.stdin.readline()
                if not cmd:
                    break
                cmd = cmd.strip()
                if not cmd:
                    continue
                with ser_lock:
                    s = active_ser[0]
                    if s and s.is_open:
                        s.write((cmd + "\n").encode("utf-8"))
                        s.flush()
            except Exception:
                break

    if args.duration <= 0 and sys.stdin and sys.stdin.isatty():
        t_in = threading.Thread(target=stdin_loop, daemon=True)
        t_in.start()

    log_path = get_log_path(args.log_dir)
    print(f"{C_CYAN}=== 陈小歌实时语音与执行日志录制器 ==={C_RESET}")
    print(f"日志保存路径: {log_path}")
    print("提示: 正常测试即可，按 Ctrl+C 停止录制（烧录固件前请先 Ctrl+C 关闭本窗口）。\n")

    t_start = time.monotonic()
    try:
        while not stop_evt.is_set():
            if args.duration > 0 and (time.monotonic() - t_start) >= args.duration:
                break

            port = find_xiaoge_port(args.port)
            if not port:
                print(f"{C_YELLOW}[等待连接] 未发现小歌 ESP32-S3 串口，2 秒后重试...{C_RESET}")
                time.sleep(2.0)
                continue

            ser = None
            try:
                ser = serial.Serial()
                ser.port = port
                ser.baudrate = args.baud
                ser.timeout = 0.25
                ser.dtr = False
                ser.rts = False
                ser.open()
                with ser_lock:
                    active_ser[0] = ser
                now_str = datetime.datetime.now().strftime("%H:%M:%S")
                banner = f"[{now_str}] === 已连接小歌 ({port}) ==="
                print(f"{C_GREEN}{banner}{C_RESET}")
                log_path = get_log_path(args.log_dir)
                with open(log_path, "a", encoding="utf-8") as lf:
                    lf.write(banner + "\n")
                    lf.flush()
                    buf = b""
                    while not stop_evt.is_set():
                        if args.duration > 0 and (time.monotonic() - t_start) >= args.duration:
                            stop_evt.set()
                            break
                        chunk = ser.read(512)
                        if not chunk:
                            continue
                        buf += chunk
                        while b"\n" in buf:
                            raw_line, buf = buf.split(b"\n", 1)
                            text = raw_line.decode("utf-8", errors="replace").rstrip("\r")
                            clean = ANSI_ESCAPE_RE.sub("", text).strip()
                            if not clean:
                                continue
                            ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
                            record = f"[{ts}] {clean}"
                            lf.write(record + "\n")
                            lf.flush()
                            print(colorize(record))
            except serial.SerialException as e:
                print(f"{C_YELLOW}[连接中断] {e}，2 秒后自动重连...{C_RESET}")
                time.sleep(2.0)
            finally:
                with ser_lock:
                    active_ser[0] = None
                if ser and ser.is_open:
                    try:
                        ser.close()
                    except Exception:
                        pass
    except KeyboardInterrupt:
        print(f"\n{C_CYAN}已停止录制，日志已保存在: {get_log_path(args.log_dir)}{C_RESET}")


if __name__ == "__main__":
    main()
