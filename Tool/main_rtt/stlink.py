"""ST-Linkを列挙し、選んだプローブのOpenOCD RTTプロセスを管理する。"""

from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[2]
CONFIG = ROOT / "Tool/openocd/openocd_main_rtt.cfg"
SERIAL = re.compile(r"[A-Za-z0-9]+")
CREATE_NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)


@dataclass(frozen=True)
class Probe:
    serial: str
    name: str = "ST-Link"

    @property
    def label(self):
        return f"{self.name} · {self.serial}"


def resolve_tool(name, explicit, relative):
    if explicit:
        path = shutil.which(explicit)
        if path:
            return path
        raise FileNotFoundError(f"実行ファイルが見つかりません: {explicit}")
    path = shutil.which(name)
    if path:
        return path
    for parent in (Path("C:/ST"), Path("C:/Program Files/STMicroelectronics")):
        roots = sorted(parent.glob("STM32CubeCLT_*"), reverse=True,
                       key=lambda root: tuple(int(part) for part in re.findall(r"\d+", root.name.split("_")[-1])))
        for root in roots:
            candidate = root / relative
            if candidate.is_file():
                return str(candidate)
    raise FileNotFoundError(f"{name} をPATHに追加するか、起動引数で指定してください")


def parse_probes(output):
    probes = {}
    serial = None
    for line in output.splitlines():
        value = re.search(r"ST-LINK SN\s*:\s*([A-Za-z0-9]+)\s*$", line, re.IGNORECASE)
        if value:
            serial = value.group(1).upper()
            probes.setdefault(serial, Probe(serial))
        name = re.search(r"Board Name\s*:\s*(.+?)\s*$", line, re.IGNORECASE)
        if serial and name:
            if name.group(1) != "-":
                probes[serial] = Probe(serial, name.group(1))
            serial = None
    return tuple(probes.values())


def list_probes(programmer=None):
    cli = resolve_tool("STM32_Programmer_CLI", programmer, "STM32CubeProgrammer/bin/STM32_Programmer_CLI.exe")
    result = subprocess.run([cli, "-l", "st-link-only"], capture_output=True, text=True,
                            errors="replace", timeout=5, creationflags=CREATE_NO_WINDOW)
    output = result.stdout + result.stderr
    probes = parse_probes(output)
    if result.returncode and not probes and not re.search(r"no\s+st-?link", output, re.IGNORECASE):
        raise OSError(output.strip().splitlines()[-1] if output.strip() else "ST-Linkの列挙に失敗しました")
    return probes


def stop_openocd(process):
    if process.poll() is not None:
        return
    # Windowsのshimにも対応し、こちらが起動したPIDの子だけを終了する。
    if sys.platform == "win32":
        try:
            subprocess.run(["taskkill.exe", "/PID", str(process.pid), "/T", "/F"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                           timeout=2, creationflags=CREATE_NO_WINDOW)
        except (OSError, subprocess.TimeoutExpired):
            pass
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=.5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


@contextmanager
def open_main_rtt(serial, closing, openocd=None, swd_khz=1000):
    if not SERIAL.fullmatch(serial):
        raise ValueError("ST-Linkのシリアル番号が無効です")
    executable = resolve_tool("openocd", openocd, "OpenOCD/bin/openocd.exe")
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        port = listener.getsockname()[1]
    log_dir = ROOT / "build/hardware"
    log_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=log_dir, prefix="main-rtt-openocd-", suffix=".log", delete=False) as log:
        log_path = Path(log.name)
        args = [executable, "-c", f"set MAIN_STLINK_SERIAL {serial}", "-c", f"set MAIN_RTT_SWD_KHZ {int(swd_khz)}",
                "-c", f"set MAIN_RTT_PORT {port}", "-f", str(CONFIG)]
        process = subprocess.Popen(args, stdout=log, stderr=subprocess.STDOUT, creationflags=CREATE_NO_WINDOW)
        try:
            deadline = time.monotonic() + 5
            ready = f"MAIN_RTT_READY {port}".encode()
            while not closing.is_set():
                if process.poll() is not None:
                    raise OSError(f"OpenOCDが終了しました。ログ: {log_path}")
                if ready in log_path.read_bytes().splitlines():
                    with socket.create_connection(("127.0.0.1", port), timeout=1) as link:
                        yield link
                    return
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"OpenOCDがRTTの待受を開始しませんでした。ログ: {log_path}")
                closing.wait(.04)
            raise InterruptedError("RTT接続を中止しました")
        finally:
            stop_openocd(process)
