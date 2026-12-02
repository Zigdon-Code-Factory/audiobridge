"""Static baseline contract audit; runtime suites verify the shared behavior."""
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])
read = lambda p: (root / p).read_text(encoding="utf-8")
def compare(label, pattern, baseline, port):
    required = set(re.findall(pattern, read(baseline)))
    implemented = set(re.findall(pattern, read(port)))
    missing = sorted(required - implemented)
    assert not missing, f"{label} missing from Linux: {missing}"
    print(f"{label}: {len(required)} baseline capabilities covered")

compare("Desktop webview bindings", r'webview_->bind\("([^"]+)"', "windows/src/gui.cpp", "linux/src/gui.cpp")
compare("Server orchestration callbacks", r'gui\.(set\w+Callback)\(', "windows/src/main.cpp", "linux/src/main.cpp")
compare("Remote voice parameter commands", r'case\s+(\d+): voice\.', "windows/src/main.cpp", "linux/src/main.cpp")
compare("Remote control methods", r'Network::(setPeerAdmin|processControls)\(', "windows/src/network.cpp", "linux/src/network.cpp")
assert "../../windows/src/gui_html.h" in read("linux/src/gui_html.h"), "UI must use baseline markup"
assert "../windows/src/voice_effects.cpp" in read("linux/CMakeLists.txt"), "DSP/model implementation must be shared"
print("Baseline HTML, DSP, transport and permission contracts are shared.")
