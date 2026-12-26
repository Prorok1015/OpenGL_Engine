import ctypes, os, shutil, subprocess
k = ctypes.windll.kernel32
print("ACP", k.GetACP(), "OEM", k.GetOEMCP())
folder = "C:\\caf\u00e9"
os.makedirs(folder)
open(folder + "\\bad.cpp", "w").write("int main() { return missing; }\n")
open(folder + "\\link.cpp", "w").write("int absent(); int main() { return absent(); }\n")
open(folder + "\\CMakeLists.txt", "w").write("cmake_minimum_required(VERSION 3.20)\nproject(p CXX)\nadd_executable(p bad.cpp)\n")
def shown(label, command, flags, page=None, cwd=None):
    out = subprocess.run(command, capture_output=True, creationflags=flags, cwd=cwd)
    for line in (out.stdout + out.stderr).splitlines():
        if b"caf" in line and (b"error" in line or b"LNK" in line):
            print(label, line[:170])
            break
    else:
        print(label, "no line", (out.stdout + out.stderr)[:300])
cl = shutil.which("cl")
for flags, name in ((0x08000000, "no window"), (0, "own console")):
    shown("cl, " + name, [cl, "-nologo", "-c", folder + "\\bad.cpp", "-FoC:\\x.obj"], flags)
    shown("cl /utf-8, " + name, [cl, "-nologo", "-utf-8", "-c", folder + "\\bad.cpp", "-FoC:\\x.obj"], flags)
    shown("link, " + name, [cl, "-nologo", folder + "\\link.cpp", "-FoC:\\caf\u00e9\\", "-FeC:\\caf\u00e9\\l.exe"], flags)
subprocess.run(["cmake", "-G", "Ninja", "-S", folder, "-B", folder + "\\b"], capture_output=True)
shown("ninja, no window", ["cmake", "--build", folder + "\\b"], 0x08000000)
shown("cmd chcp 65001 first, no window", ["cmd", "/c", f"chcp 65001 >nul & cl -nologo -c {folder}\\bad.cpp -FoC:\\x.obj"], 0x08000000)
