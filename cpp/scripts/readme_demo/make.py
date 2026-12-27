"""Draws the README's demonstrations: pages -> pictures, the program's real windows over them -> frames -> GIF.

    python scripts/readme_demo/make.py annotate [more scenes] [--language en] [--output folder]

Needs the jietuba_readme_demo target built, Pillow, NumPy, and Edge or Chrome. Nothing appears on the screen, and the program
runs in a window station of its own, so the clipboard stays as it is."""
import argparse
import ctypes
import json
import os
import shutil
import subprocess
import sys
import tempfile
from ctypes import wintypes
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
CPP = HERE.parents[1]
SIZE = (880, 660)
BROWSERS = [r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe", r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
            r"C:\Program Files\Google\Chrome\Application\chrome.exe"]


def draw_page(name: str, target: Path) -> None:
    browser = next((path for path in BROWSERS if os.path.exists(path)), None) or sys.exit("needs Edge or Chrome")
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as profile:
        # A profile of its own: with a shared one a second run hands over to the first and draws nothing.
        subprocess.run([browser, "--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=1",
                        f"--window-size={SIZE[0]},{SIZE[1]}", f"--user-data-dir={profile}", f"--screenshot={target}",
                        (HERE / "pages" / f"{name}.html").as_uri()], check=True, timeout=60, capture_output=True)
    if not target.exists():
        sys.exit(f"no picture of {name}")


class StartupInfo(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("reserved", wintypes.LPWSTR), ("desktop", wintypes.LPWSTR), ("title", wintypes.LPWSTR)] + [
        (name, wintypes.DWORD) for name in ("x", "y", "width", "height", "columns", "rows", "fill", "flags")] + [
        ("show", wintypes.WORD), ("reserved2_size", wintypes.WORD), ("reserved2", ctypes.c_void_p),
        ("input", wintypes.HANDLE), ("output", wintypes.HANDLE), ("error", wintypes.HANDLE)]


class ProcessInfo(ctypes.Structure):
    _fields_ = [("process", wintypes.HANDLE), ("thread", wintypes.HANDLE), ("process_id", wintypes.DWORD), ("thread_id", wintypes.DWORD)]


def run_apart(command: list[str], folder: Path, environment: dict[str, str], timeout: int) -> int:
    """Runs the command in a window station of its own: another clipboard, no screen and no input."""
    kernel, user = ctypes.WinDLL("kernel32", use_last_error=True), ctypes.WinDLL("user32", use_last_error=True)
    for function in (user.CreateWindowStationW, user.GetProcessWindowStation, user.CreateDesktopW):
        function.restype = wintypes.HANDLE
    user.CreateWindowStationW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
    user.SetProcessWindowStation.argtypes = [wintypes.HANDLE]
    user.CreateDesktopW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
    user.GetUserObjectInformationW.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p]
    # A missing DLL then fails instead of opening a dialog.
    kernel.SetErrorMode(0x8001)
    station = user.CreateWindowStationW(None, 0, 0xF037F, None)
    own = user.GetProcessWindowStation()
    if not station or not user.SetProcessWindowStation(station):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        name = ctypes.create_unicode_buffer(200)
        user.GetUserObjectInformationW(station, 2, name, ctypes.sizeof(name), None)
        if not user.CreateDesktopW("default", None, None, 0, 0x10000000, None):
            raise ctypes.WinError(ctypes.get_last_error())
        startup, process = StartupInfo(), ProcessInfo()
        startup.cb, startup.desktop = ctypes.sizeof(startup), f"{name.value}\\default"
        block = ctypes.create_unicode_buffer("".join(f"{key}={value}\0" for key, value in sorted(environment.items(), key=lambda item: item[0].upper())) + "\0")
        # CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW
        if not kernel.CreateProcessW(None, ctypes.create_unicode_buffer(subprocess.list2cmdline(command)), None, None, False, 0x08000400,
                                     block, str(folder), ctypes.byref(startup), ctypes.byref(process)):
            raise ctypes.WinError(ctypes.get_last_error())
    finally:
        user.SetProcessWindowStation(own)
    handle = wintypes.HANDLE(process.process)
    if kernel.WaitForSingleObject(handle, timeout * 1000):
        kernel.TerminateProcess(handle, 99)
        kernel.WaitForSingleObject(handle, 5000)
    code = wintypes.DWORD()
    kernel.GetExitCodeProcess(handle, ctypes.byref(code))
    return code.value


# Averaging greys the windows' white and dulls the toolbar's colours: these are given, and so are the colours of the
# largest plain areas.
KEPT = np.array([[255, 255, 255], [0, 0, 0], [255, 0, 0], [255, 255, 0], [0, 255, 0], [0, 0, 255], [64, 224, 208]], np.int32)


def paint_by_palette(images: list[Image.Image]) -> list[Image.Image]:
    """A palette lasts until most of the picture changes, as when the desktop dims: what stays the same between two
    frames then costs nothing, and the bright and the dimmed desktop do not share 256 colours."""
    packed = [np.asarray(image, np.uint32) @ np.array([65536, 256, 1], np.uint32) for image in images]
    changed = [packed[0].ravel()] + [frame[frame != before] for before, frame in zip(packed, packed[1:])]
    starts = [i for i, pixels in enumerate(changed) if pixels.size > 0.3 * packed[0].size]
    result = []
    for start, end in zip(starts, starts[1:] + [len(packed)]):
        used, amounts = np.unique(np.concatenate([packed[start].ravel()] + changed[start + 1:end]), return_counts=True)
        colors = np.stack([used >> 16, used >> 8 & 255, used & 255], 1).astype(np.uint8)
        # By the root of its amount, or the wallpaper takes the colours that thin lines need.
        weighted = np.repeat(colors, np.ceil(np.sqrt(amounts)).astype(int), 0)
        plain = colors[np.argsort(-amounts.astype(np.int64))[:64]]
        amount = 255 - len(KEPT) - len(plain)
        chosen = Image.fromarray(weighted[None]).quantize(amount, method=Image.Quantize.MEDIANCUT, kmeans=1).getpalette()[:amount * 3]
        palette = np.concatenate([KEPT, plain, np.array(chosen, np.int32).reshape(-1, 3)])
        nearest = np.zeros(1 << 24, np.uint8)
        for i in range(0, len(used), 20000):
            nearest[used[i:i + 20000]] = ((colors[i:i + 20000, None].astype(np.int32) - palette[None]) ** 2 @ np.array([3, 5, 2])).argmin(1)
        for frame in packed[start:end]:
            image = Image.fromarray(nearest[frame])
            image.putpalette(palette.astype(np.uint8).tobytes())
            result.append(image)
    return result


def assemble(frames: Path, target: Path) -> str:
    """GIF rather than WebP: some viewers, on phones above all, show only the first picture of an animated WebP."""
    info = json.loads((frames / "frames.json").read_text())
    # Without dithering, which would triple the size. Optimizing leaves out the pixels that stay, for which the palette keeps one place free.
    images = paint_by_palette([Image.open(frames / f"{i:04}.png").convert("RGB") for i in range(len(info["times"]))])
    # GIF counts in hundredths of a second: rounding the times, not the lengths, keeps the whole as long as it was.
    times = [round(time / 10) for time in info["times"] + [info["end"]]]
    durations = [max(2, after - before) * 10 for before, after in zip(times, times[1:])]
    images[0].save(target, save_all=True, append_images=images[1:], duration=durations, loop=0, optimize=True, disposal=1)
    return f"{target.name}: {sum(durations) / 1000:.1f} s, {len(images)} frames of {info['captured']}, {target.stat().st_size / 1e6:.2f} MB"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("scenes", nargs="+")
    parser.add_argument("--language", default="en")
    parser.add_argument("--output", type=Path, default=CPP / "notes" / "readme_demos")
    parser.add_argument("--program", type=Path, default=CPP / "build" / "msvc" / "Release" / "jietuba_readme_demo.exe")
    parser.add_argument("--work", type=Path, default=CPP / "build" / "readme_demo", help="pictures and frames")
    options = parser.parse_args()
    pictures = options.work / "pictures"
    pictures.mkdir(parents=True, exist_ok=True)
    options.output.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, QT_QPA_PLATFORM="offscreen:configfile=offscreen.json", QT_QPA_FONTDIR=r"C:\Windows\Fonts", QT_ENABLE_HIGHDPI_SCALING="0")
    for scene in options.scenes:
        draw_page(scene, pictures / f"{scene}.png")
        frames = options.work / "frames" / scene
        shutil.rmtree(frames, ignore_errors=True)
        frames.mkdir(parents=True)
        # The platform splits its arguments at colons, so the screen file is named from the working folder.
        code = run_apart([str(options.program), scene, "--language", options.language, "--pictures", str(pictures), "--output", str(frames)], HERE, environment, 120)
        if code:
            log = frames / "log.txt"
            sys.exit(f"{scene}: the program ended with {code:#x}\n{log.read_text(encoding='utf-8')[-1500:] if log.exists() else ''}")
        print(assemble(frames, options.output / f"{scene}.gif"))


if __name__ == "__main__":
    main()
