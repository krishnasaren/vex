#!/usr/bin/env python3
"""VEX test runner.

  tests/integration/NAME.vex  + NAME.out   compiled, run, stdout compared byte for byte.
                                            Each program runs at -O0 and -O2 with leak checking on
                                            (VEX_LEAK_CHECK=1: the process fails if memory is still
                                            allocated at exit).
  tests/errors/NAME.vex                    must fail to compile; every `// error: TEXT` directive
                                            must appear in the diagnostics.  `// error[LINE]: TEXT`
                                            additionally pins the source line.

Directives in the first lines of a test (all optional):
  // exit: N        expected process exit status (default 0)
  // opt: O0        only run at -O0 (e.g. overflow checks exist only in debug builds)
  // flags: ...     extra compiler flags
  // stdin: TEXT    text piped to the program
"""
import argparse, os, re, subprocess, sys, tempfile, pathlib

ANSI = re.compile(r"\x1b\[[0-9;]*m")


def directives(path):
    d = {"exit": 0, "opt": None, "flags": [], "stdin": "", "errors": []}
    for line in path.read_text(encoding="utf-8").splitlines()[:40]:
        m = re.match(r"//\s*exit:\s*(-?\d+)", line)
        if m: d["exit"] = int(m.group(1))
        m = re.match(r"//\s*opt:\s*(\S+)", line)
        if m: d["opt"] = m.group(1)
        m = re.match(r"//\s*flags:\s*(.*)", line)
        if m: d["flags"] = m.group(1).split()
        m = re.match(r"//\s*stdin:\s*(.*)", line)
        if m: d["stdin"] = m.group(1).replace("\\n", "\n")
        m = re.match(r"//\s*error(?:\[(\d+)\])?:\s*(.*)", line)
        if m: d["errors"].append((int(m.group(1)) if m.group(1) else None, m.group(2).strip()))
    return d


def run_integration(vexc, path, tmp, verbose):
    d = directives(path)
    expected_file = path.with_suffix(".out")
    if not expected_file.exists():
        return [f"missing expected output {expected_file.name}"]
    expected = expected_file.read_bytes()
    failures = []
    levels = [d["opt"]] if d["opt"] else ["O0", "O2"]
    for level in levels:
        exe = tmp / f"{path.stem}.{level}"
        c = subprocess.run([vexc, str(path), f"-{level}", "-o", str(exe), *d["flags"]],
                           capture_output=True, text=True)
        if c.returncode != 0:
            failures.append(f"[{level}] compile failed:\n{ANSI.sub('', c.stdout + c.stderr)}")
            continue
        env = dict(os.environ, VEX_LEAK_CHECK="1")
        r = subprocess.run([str(exe)], input=d["stdin"].encode(), capture_output=True, env=env, timeout=60)
        if r.returncode != d["exit"]:
            failures.append(f"[{level}] exit status {r.returncode}, expected {d['exit']}\n{r.stderr.decode(errors='replace')}")
        if r.stdout != expected:
            failures.append(f"[{level}] stdout differs\n--- expected\n{expected.decode(errors='replace')}\n--- got\n{r.stdout.decode(errors='replace')}")
    return failures


def run_error(vexc, path, tmp, verbose):
    d = directives(path)
    if not d["errors"]:
        return ["no `// error:` directive"]
    c = subprocess.run([vexc, str(path), "--check", "-ferror-limit=0", *d["flags"]], capture_output=True, text=True)
    out = ANSI.sub("", c.stdout + c.stderr)
    failures = []
    if c.returncode == 0:
        failures.append("compiled successfully but an error was expected")
    for line, text in d["errors"]:
        pattern = re.escape(path.name) + (rf":{line}:\d+" if line else r":\d+:\d+") + r": error: .*" + re.escape(text)
        if not re.search(pattern, out):
            failures.append(f"missing diagnostic{f' on line {line}' if line else ''}: {text}\n--- output\n{out}")
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vexc", required=True)
    ap.add_argument("--root", default=str(pathlib.Path(__file__).parent))
    ap.add_argument("filter", nargs="?", default="")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    root = pathlib.Path(a.root)
    cases = [("integration", p, run_integration) for p in sorted((root / "integration").glob("*.vex"))]
    cases += [("errors", p, run_error) for p in sorted((root / "errors").glob("*.vex"))]
    cases = [c for c in cases if a.filter in c[1].name]
    failed = 0
    with tempfile.TemporaryDirectory() as t:
        tmp = pathlib.Path(t)
        for suite, path, fn in cases:
            try:
                problems = fn(a.vexc, path, tmp, a.verbose)
            except subprocess.TimeoutExpired:
                problems = ["timed out"]
            status = "PASS" if not problems else "FAIL"
            print(f"{status}  {suite}/{path.name}")
            if problems:
                failed += 1
                for p in problems: print("      " + p.replace("\n", "\n      "))
    print(f"\n{len(cases) - failed}/{len(cases)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
