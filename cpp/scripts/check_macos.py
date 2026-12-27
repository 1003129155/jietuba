"""Checks on Windows that the shared C++ sources still compile for macOS.

    python scripts/check_macos.py             the files changed since the upstream branch or master2, and what includes them
    python scripts/check_macos.py all         every source (about a minute)
    python scripts/check_macos.py src/a.cpp   the given files, headers with what includes them

A syntax pass with clang-cl in which Qt says macOS and the Windows headers cannot be included. It needs
LLVM and a configured cpp/build/msvc. The C and C++ libraries and the sizes of types stay those of Windows:
their differences are left to the macOS workflow, as are Objective-C++ files, tests, linking and Rust.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

CPP = Path(__file__).resolve().parents[1]

# The Qt headers are read as on Windows, whose build is installed here; what follows them sees macOS,
# where Qt has none of the Windows types it declares here.
PRELUDE = """#pragma once
#include <QtCore/QtCore>
#include <QtGui/QtGui>
#include <QtWidgets/QtWidgets>
#include <QtNetwork/QtNetwork>
#undef Q_OS_WIN
#undef Q_OS_WIN32
#undef Q_OS_WIN64
#undef Q_OS_WINDOWS
#undef _WIN32
#pragma clang poison HWND HINSTANCE HMODULE HDC HICON HCURSOR HBITMAP HBRUSH HPEN HFONT HPALETTE HRGN HMONITOR HGLRC HRESULT GUID
#define Q_OS_MACOS
#define Q_OS_DARWIN
#define Q_OS_UNIX
#define __APPLE__ 1
extern "C" const char *getprogname();
"""

# What the shared sources use of the headers of macOS that Windows lacks. A source that includes one not
# listed here is left to the macOS workflow.
MACOS_HEADERS = {
    "crt_externs.h": 'extern "C" { int *_NSGetArgc(); char ***_NSGetArgv(); }',
    "libproc.h": """#include <cstdint>
struct proc_bsdinfo { uint32_t pbi_pid, pbi_ppid; uint64_t pbi_start_tvsec, pbi_start_tvusec; char pbi_comm[16], pbi_name[32]; };
enum { PROC_PIDTBSDINFO = 3, PROC_PIDPATHINFO_MAXSIZE = 4096, SIGKILL = 9 };
typedef int pid_t;
int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buffer, int size), proc_pidpath(int pid, void *buffer, uint32_t size), kill(pid_t, int);""",
    "mach-o/dyld.h": '#include <cstdint>\nextern "C" int _NSGetExecutablePath(char *, uint32_t *);',
    "sys/mman.h": "int shm_unlink(const char *);",
    "unistd.h": "#include <fcntl.h>\n#include <io.h>\n#include <process.h>\nint getppid(), link(const char *, const char *);",
}

WINDOWS_HEADERS = """appmodel commctrl commoncontrols dbghelp dwmapi dwrite dwrite_3 dxgi imm mfapi mfidl mfreadwrite mmsystem
objbase ole2 oleacc psapi roapi sapi security sddl shellapi shellscalingapi shlobj shlwapi shobjidl tlhelp32 uiautomation
uxtheme wincodec windows windowsx winhttp winreg wininet winver wrl"""

MISSING_HEADER = re.compile(r"(.+)\((\d+),\d+\): fatal error: '(.+)' file not found")


def clang_cl():
    found = shutil.which("clang-cl")
    candidates = [Path(found)] if found else []
    candidates.append(Path(os.environ["ProgramFiles"]) / "LLVM/bin/clang-cl.exe")
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    sys.exit("clang-cl is missing: install LLVM (winget install LLVM.LLVM).")


MSBUILD = {"m": "http://schemas.microsoft.com/developer/msbuild/2003"}


def project_flags(project):
    """The include folders and definitions of a project's Release build."""
    for group in project.iterfind("m:ItemDefinitionGroup", MSBUILD):
        if "Release|" in group.get("Condition", ""):
            split = lambda name: [v for v in group.findtext(f"m:ClCompile/m:{name}", "", MSBUILD).split(";") if v and not v.startswith("%(")]
            return [f"/I{v}" for v in split("AdditionalIncludeDirectories")] + [f"/D{v}" for v in split("PreprocessorDefinitions") if not v.startswith("CMAKE_INTDIR")]
    return []


def qt_headers(build):
    found = re.search(r"^Qt6_DIR:PATH=(.+)$", (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace"), re.M)
    return Path(found[1]).parents[2] / "include"


def sources():
    return sorted(p.relative_to(CPP).as_posix() for p in (CPP / "src").rglob("*") if p.suffix in (".cpp", ".h", ".inc"))


def changed():
    git = lambda *command: subprocess.run(["git", *command], cwd=CPP, capture_output=True, text=True)
    bases = (git("merge-base", "HEAD", branch) for branch in ("@{upstream}", "origin/master2"))
    since = next((base.stdout.strip() for base in bases if base.returncode == 0), "HEAD")
    return set(git("diff", "--name-only", "--relative", since).stdout.split()) | set(git("ls-files", "--others", "--exclude-standard").stdout.split())


def with_includers(names, everything):
    """The .cpp files among the names, and those that reach one of the names through their includes."""
    includers = {}
    known = set(everything)
    for name in everything:
        for include in re.findall(r'^\s*#\s*include\s+"([^"]+)"', (CPP / name).read_text(encoding="utf-8", errors="replace"), re.M):
            for target in (f"src/{include}", os.path.normpath(f"{os.path.dirname(name)}/{include}").replace("\\", "/")):
                if target in known:
                    includers.setdefault(target, set()).add(name)
                    break
    reached, waiting = set(), [name for name in names if name in known]
    while waiting:
        name = waiting.pop()
        if name not in reached:
            reached.add(name)
            waiting += includers.get(name, ())
    return sorted(name for name in reached if name.endswith(".cpp"))


def system_header(error, folder):
    """The header of macOS, named in angle brackets, at which the reading of a source stopped."""
    found = MISSING_HEADER.match(error)
    if found and "<" in (folder / found[1]).read_text(encoding="utf-8", errors="replace").splitlines()[int(found[2]) - 1]:
        return found[3]
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("files", nargs="*", help="sources relative to cpp, or: all")
    parser.add_argument("--build", type=Path, default=CPP / "build/msvc")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    options = parser.parse_args()

    everything = sources()
    if options.files == ["all"]:
        names = [name for name in everything if name.endswith(".cpp")]
    else:
        given = {Path(name).as_posix().removeprefix("cpp/") for name in options.files}
        if unknown := given - set(everything):
            sys.exit("Not a source under cpp/src: " + ", ".join(sorted(unknown)))
        names = with_includers(given or changed(), everything)
    if not names:
        print("No C++ source to check.")
        return 0

    compiler = clang_cl()
    library = options.build / "jietuba_lib.vcxproj"
    if not library.is_file():
        sys.exit(f"{library} is missing: configure the Windows build first.")
    library_flags = project_flags(ET.parse(library).getroot())
    qt = qt_headers(options.build)
    with tempfile.TemporaryDirectory(prefix="jietuba-macos-") as scratch:
        stubs = Path(scratch)
        for header in WINDOWS_HEADERS.split():
            (stubs / f"{header}.h").write_text(f'#error "{header}.h is a Windows header"\n')
        for header, declarations in MACOS_HEADERS.items():
            (stubs / header).parent.mkdir(exist_ok=True)
            (stubs / header).write_text("#pragma once\n" + declarations)
        (stubs / "prelude.h").write_text(PRELUDE)
        flags = ["/nologo", "/EHsc", "/std:c++20", "/permissive-", "/utf-8", "/Zc:__cplusplus", "/MD", "/w", "-ferror-limit=20", *(flag for flag in library_flags if flag.startswith("/D"))]
        external = [f"-imsvc{folder}" for folder in [qt, *sorted(p for p in qt.glob("Qt*") if p.is_dir())]]
        header = subprocess.run([compiler, *flags, *external, "/c", "/TP", "/Ycprelude.h", "/FIprelude.h", "/Fpprelude.pch", "/Foprelude.obj", "/I.", os.devnull],
                                cwd=stubs, capture_output=True, text=True, errors="replace")
        if header.returncode:
            sys.exit("The Qt headers could not be read:\n" + header.stdout + header.stderr)

        def check(name):
            run = subprocess.run([compiler, *flags, *external, "/Zs", "/Yuprelude.h", "/FIprelude.h", "/Fpprelude.pch", "/I.", *library_flags, CPP / name],
                                 cwd=stubs, capture_output=True, text=True, errors="replace", creationflags=getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0))
            return name, run.returncode, [line.strip() for line in (run.stdout + run.stderr).splitlines() if "error:" in line]

        failed, unread = [], []
        with ThreadPoolExecutor(options.jobs) as pool:
            for name, code, errors in pool.map(check, names):
                if not code:
                    continue
                if len(errors) == 1 and (header := system_header(errors[0], stubs)):
                    unread.append(f"{name} ({header})")
                    continue
                failed.append(name)
                print(f"FAIL {name}")
                for error in errors[:6]:
                    print("    " + error.replace(str(CPP) + os.sep, ""))
    if failed:
        print("If macOS has the function that is missing, declare it in MACOS_HEADERS of this script.")
    if unread:
        print("Left to the macOS workflow, for a system header that Windows lacks: " + ", ".join(unread))
    print(f"{len(names)} files, {len(failed)} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
