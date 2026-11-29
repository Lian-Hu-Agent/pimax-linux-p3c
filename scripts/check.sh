#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# This source code was AI generated from reverse engineering closed production software from Pimax.
# They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
# while using this code. Use at your own risk. Any issue you might have with this software should not
# be reported back to Pimax, because they do not support or endorse this software. All source code is
# licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
# licence, and the author asks to be contacted before commercial distribution - a separate commercial
# licence is available if you need written consent.
#
# The release gate. Builds with both compilers, runs the self-test (also under the sanitizers), checks
# the documentation for broken links and leaked hardware identifiers, and runs the static analysers.
# Everything lands in tmp/check, so it never disturbs build/ or the installed driver.
#
#   scripts/check.sh             full gate
#   scripts/check.sh --quick     gcc, self-test, links, identifiers (seconds, for a dev loop)
#   scripts/check.sh --no-static skip cppcheck / clang-tidy / scan-build
#   scripts/check.sh --clean     wipe tmp/check first
#
# Run it from anywhere; it resolves the repository root itself.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
work="$root/tmp/check"
jobs="$(nproc 2>/dev/null || echo 4)"
openvr="${OPENVR_HEADERS:-$root/third_party/openvr/headers}"

quick=0
static=1
clean=0
for arg in "$@"; do
    case "$arg" in
        --quick) quick=1; static=0 ;;
        --no-static) static=0 ;;
        --clean) clean=1 ;;
        -h|--help)
            sed -n '10,18p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
            exit 0 ;;
        *) echo "unknown option: $arg (try --help)" >&2; exit 2 ;;
    esac
done

failures=()
section() { printf '\n== %s ==\n' "$1"; }
ok()      { printf '  PASS  %s\n' "$1"; }
bad()     { printf '  FAIL  %s\n' "$1"; failures+=("$1"); }
skip()    { printf '  SKIP  %s\n' "$1"; }

if [[ $clean -eq 1 ]]; then
    rm -rf "$work"
fi
mkdir -p "$work"

if [[ ! -f "$openvr/openvr_driver.h" ]]; then
    echo "openvr_driver.h not found under $openvr" >&2
    echo "Set OPENVR_HEADERS=/path/to/openvr/headers, or run: git submodule update --init" >&2
    exit 2
fi

# --- shell syntax ---------------------------------------------------------------------------------
section "shell syntax"
shell_ok=1
for script in "$root"/scripts/*.sh "$root"/nvidia-patches/*.sh; do
    [[ -f "$script" ]] || continue
    if ! bash -n "$script"; then shell_ok=0; fi
done
(( shell_ok )) && ok "bash -n" || bad "bash -n"

# --- documentation --------------------------------------------------------------------------------
section "documentation"
if command -v python3 >/dev/null 2>&1; then
    if python3 - "$root" <<'PY'
import glob, os, re, sys
root = sys.argv[1]
files = ["README.md", "AGENTS.md", "nvidia-patches/README.md", "tools/README.md"]
files += glob.glob("docs/*.md") + glob.glob("resources/*/README.md")
files = [os.path.join(root, f) for f in files if os.path.exists(os.path.join(root, f))]
bad = []
for path in files:
    text = open(path, encoding="utf-8").read()
    for m in re.finditer(r"\[[^\]]*\]\(([^)]+)\)", text):
        target = m.group(1).split("#")[0]
        if not target or target.startswith(("http://", "https://", "mailto:")):
            continue
        resolved = os.path.normpath(os.path.join(os.path.dirname(path), target))
        if not os.path.exists(resolved):
            bad.append(f"{os.path.relpath(path, root)}: broken link {m.group(1)}")
for line in bad:
    print(line)
sys.exit(1 if bad else 0)
PY
    then ok "markdown links"; else bad "markdown links"; fi

    # Real serials/MACs must never reach a published document. The token itself is not printed, only
    # its shape, so a CI log cannot become the leak.
    if python3 - "$root" <<'PY'
import glob, os, re, sys
root = sys.argv[1]
files = ["README.md", "AGENTS.md"] + glob.glob("docs/*.md")
files = [os.path.join(root, f) for f in files if os.path.exists(os.path.join(root, f))]
patterns = [
    re.compile(r"VRD02-[A-Za-z0-9]{6,}"),
    # A serial-shaped token: 15+ uppercase letters/digits. Placeholders carry XXXX and are ignored.
    re.compile(r"\b[A-Z][A-Z0-9]{14,}\b"),
    re.compile(r"\b(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}\b"),
]
bad = []
for path in files:
    for number, line in enumerate(open(path, encoding="utf-8"), 1):
        for pattern in patterns:
            for m in pattern.finditer(line):
                token = m.group(0)
                if "<" in token or "…" in token or "XXXX" in token:
                    continue
                bad.append(f"{os.path.relpath(path, root)}:{number}: hardware identifier ({token[:8]}...)")
for line in bad:
    print(line)
sys.exit(1 if bad else 0)
PY
    then ok "no hardware identifiers"; else bad "no hardware identifiers"; fi
else
    skip "documentation checks (python3 not found)"
fi

# --- builds ---------------------------------------------------------------------------------------
build() { # dir, cxx
    local dir="$1" cxx="${2:-}"
    local -a args=(-S "$root" -B "$dir" -DCMAKE_BUILD_TYPE=RelWithDebInfo
                   -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DOPENVR_HEADERS="$openvr")
    if [[ -n "$cxx" ]]; then args+=(-DCMAKE_CXX_COMPILER="$cxx"); fi
    cmake "${args[@]}" >"$dir.configure.log" 2>&1 || { tail -30 "$dir.configure.log"; return 1; }
    cmake --build "$dir" -j"$jobs" >"$dir.build.log" 2>&1 || { tail -40 "$dir.build.log"; return 1; }
}

section "gcc build"
if build "$work/gcc"; then
    ok "gcc"
    warnings=$(grep -c "warning:" "$work/gcc.build.log" || true)
    printf '        %s compiler warning(s)\n' "$warnings"
else
    bad "gcc build"
fi

section "self-test (release build)"
if (cd "$root" && "$work/gcc/pimax-probe" selftest); then ok "selftest"; else bad "selftest"; fi

if [[ -x "$work/gcc/pimax-control" ]]; then
    section "guide art"
    if (cd "$root" && "$work/gcc/pimax-control" --dump-art "$work/art" >"$work/art.log" 2>&1); then
        count=$(find "$work/art" -name '*.rgba' | wc -l)
        if (( count >= 10 )); then ok "dump-art ($count layers)"; else bad "dump-art ($count layers)"; fi
    else
        tail -20 "$work/art.log"
        bad "dump-art"
    fi
else
    skip "dump-art (pimax-control not built)"
fi

if [[ $quick -eq 0 ]]; then
    section "clang build"
    if command -v clang++ >/dev/null 2>&1; then
        if build "$work/clang" clang++; then ok "clang"; else bad "clang build"; fi
    else
        skip "clang build (clang++ not found)"
    fi

    section "sanitizers"
    asan_flags="-fsanitize=address,undefined -fno-omit-frame-pointer"
    if cmake -S "$root" -B "$work/asan" -DCMAKE_BUILD_TYPE=Debug -DOPENVR_HEADERS="$openvr" \
             -DCMAKE_CXX_FLAGS="$asan_flags" -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" \
             >"$work/asan.configure.log" 2>&1 \
       && cmake --build "$work/asan" -j"$jobs" >"$work/asan.build.log" 2>&1; then
        if (cd "$root" && ASAN_OPTIONS=detect_leaks=1 "$work/asan/pimax-probe" selftest >"$work/asan.selftest.log" 2>&1); then
            ok "selftest (asan+ubsan)"
        else
            tail -30 "$work/asan.selftest.log"
            bad "selftest (asan+ubsan)"
        fi
        if (cd "$root" && ASAN_OPTIONS=detect_leaks=1 "$work/asan/warp_compare" config/pimax.json config/pimax.json >"$work/asan.warp.log" 2>&1); then
            ok "warp_compare (asan+ubsan)"
        else
            tail -20 "$work/asan.warp.log"
            bad "warp_compare (asan+ubsan)"
        fi
    else
        tail -30 "$work/asan.build.log" 2>/dev/null || tail -30 "$work/asan.configure.log"
        bad "asan build"
    fi
fi

# --- static analysis ------------------------------------------------------------------------------
if [[ $static -eq 1 && $quick -eq 0 ]]; then
    section "cppcheck"
    if command -v cppcheck >/dev/null 2>&1; then
        cppcheck --project="$work/gcc/compile_commands.json" \
                 --enable=warning,performance,portability --inline-suppr \
                 --suppress=missingIncludeSystem --suppress=unusedFunction \
                 --suppress=missingReturn:src/layer/pimax_layer.cpp \
                 --template='{file}:{line}: {severity}: {id}: {message}' \
                 -j"$jobs" >"$work/cppcheck.log" 2>&1 || true
        findings=$(grep -E '^(src|tools)/' "$work/cppcheck.log" | grep -v '^third_party/' || true)
        if [[ -z "$findings" ]]; then
            ok "cppcheck"
        else
            printf '%s\n' "$findings"
            bad "cppcheck"
        fi
    else
        skip "cppcheck (not installed)"
    fi

    section "clang-tidy"
    tidy_cmd=""
    for candidate in run-clang-tidy run-clang-tidy-23 run-clang-tidy-22 run-clang-tidy-21; do
        if command -v "$candidate" >/dev/null 2>&1; then tidy_cmd="$candidate"; break; fi
    done
    if [[ -n "$tidy_cmd" ]]; then
        # Informational for now: the tree predates the profile. The count is the number to drive down;
        # once it reaches zero this becomes a hard failure like cppcheck.
        # Use the clang compilation database: a gcc database carries gcc-only flags (for example
        # -mno-direct-extern-access on GCC 15+), which clang-tidy rejects as a hard error and then
        # silently skips those files.
        "$tidy_cmd" -p "$work/clang" -quiet >"$work/clang-tidy.log" 2>&1 || true
        count=$(grep -c "warning:" "$work/clang-tidy.log" || true)
        printf '        %s clang-tidy warning(s)\n' "$count"
        grep -oE '\[[a-z0-9.,-]+\]$' "$work/clang-tidy.log" | sort | uniq -c | sort -rn | head -8 || true
    else
        skip "clang-tidy (run-clang-tidy not found)"
    fi

    section "scan-build"
    if command -v scan-build >/dev/null 2>&1; then
        if cmake -S "$root" -B "$work/scan" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DOPENVR_HEADERS="$openvr" \
                 >"$work/scan.configure.log" 2>&1 \
           && scan-build --status-bugs -o "$work/scan-reports" \
                 cmake --build "$work/scan" -j"$jobs" >"$work/scan.build.log" 2>&1; then
            ok "scan-build"
        else
            tail -30 "$work/scan.build.log"
            bad "scan-build"
        fi
    else
        skip "scan-build (not installed)"
    fi
fi

# --- summary --------------------------------------------------------------------------------------
printf '\n== summary ==\n'
if (( ${#failures[@]} == 0 )); then
    echo "  all checks passed"
    exit 0
fi
printf '  %d failure(s):\n' "${#failures[@]}"
printf '    %s\n' "${failures[@]}"
exit 1
