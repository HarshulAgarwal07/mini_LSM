"""Run sequential Release comparisons in fresh ext4 directories. Invoke from WSL."""
import argparse
import csv
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
BUILD = ROOT / "build" / "release"
DATA = ROOT / "build" / "m5"


def scan_runs():
    with (DATA / "scans.csv").open("w") as out:
        for r in range(7):
            runs = [("overlap", "manual"), ("overlap", "auto"),
                    ("overlap", "drain"), ("single", "manual")]
            for mode, policy in runs[r % 4:] + runs[:r % 4]:
                with tempfile.TemporaryDirectory(dir=DATA) as run:
                    lines = subprocess.check_output([BUILD / "scan_bench", mode, policy],
                                                    cwd=run, text=True).splitlines()
                    if not out.tell():
                        print("round,workload,policy,tables," + lines[0], file=out)
                    tables = len(list(pathlib.Path(run).glob("sst_*.db")))
                    for row in lines[1:]:
                        print(f"{r},{mode},{policy},{tables}," + row, file=out)


def cases(suite):
    if suite == "scale":
        for r in range(3):
            for mode, n, width, generations in [
                ("random", 128000, 1024, 1),
                ("churn", 16000, 1024, 8),
                ("seq", 128000, 1024, 1),
                ("churn", 8000, 100, 20),
            ]:
                for policy in (["manual", "auto"] if r % 2 == 0 else ["auto", "manual"]):
                    yield r, 16, [mode, n, width, generations, policy, "NONE", 42 + r]
    elif suite == "large":
        for r in range(3):
            for mode, n in [("seq", 1000000), ("random", 256000)]:
                for policy in (["manual", "auto"] if r % 2 == 0 else ["auto", "manual"]):
                    yield r, 16, [mode, n, 1024, 1, policy, "NONE", 42 + r]
    elif suite == "deep":
        for r in range(3):
            for policy in (["manual", "auto"] if r % 2 == 0 else ["auto", "manual"]):
                yield r, 16, ["churn", 96000, 1024, 3, policy, "NONE", 42 + r]
    elif suite == "sync":
        for r in range(3):
            modes = ["NONE", "STANDARD", "FULL"]
            for sync in modes[r:] + modes[:r]:
                yield r, 16, ["churn", 1000, 100, 8, "auto", sync, 42 + r]
    elif suite == "size":
        for r in range(3):
            sizes = [4, 16, 64]
            for mode, generations in [("hot", 25), ("random", 1)]:
                for size in sizes[r:] + sizes[:r]:
                    yield r, size, [mode, 48000, 1024, generations, "auto", "NONE", 42 + r]


def build_size_variants():
    # Shadow only the writer header in a temporary include directory. The
    # normal binary and the checked-out engine always retain the 16 MiB target.
    header = pathlib.Path("minilsm/compaction_output.h")
    original = (ROOT / "include" / header).read_text()
    default = "TARGET_SSTABLE_SIZE = 16ULL"
    if original.count(default) != 1:
        raise RuntimeError("Check the default SSTable size before running the sweep")
    with tempfile.TemporaryDirectory(dir=DATA) as folder:
        override = pathlib.Path(folder) / header
        override.parent.mkdir()
        for size in (4, 64):
            override.write_text(original.replace(default, f"TARGET_SSTABLE_SIZE = {size}ULL"))
            subprocess.run(["clang++", "-std=c++17", "-O3", "-DNDEBUG", "-Wall", "-Wextra",
                            "-I", folder, "-I", ROOT / "include", "-I", ROOT / "build/crc32c/include",
                            ROOT / "benchmarks/compaction_bench.cpp",
                            BUILD / "_deps/google_crc32c-build/libcrc32c.a",
                            "-Wl,--wrap=write,--wrap=rename", "-o", DATA / f"bench-{size}"],
                           check=True)


def run_suite(suite):
    if suite == "size":
        build_size_variants()
    if suite == "scans":
        scan_runs()
        return
    with (DATA / (suite + ".csv")).open("w", newline="") as out:
        writer = None
        for r, size, args in cases(suite):
            exe = BUILD / "compaction_bench" if size == 16 else DATA / f"bench-{size}"
            with tempfile.TemporaryDirectory(dir=DATA) as run:
                result = subprocess.check_output([exe, *map(str, args)], cwd=run, text=True)
            row = dict(round=r, **dict(x.split("=") for x in result.split()))
            if int(row["target_mib"]) != size:
                raise RuntimeError("Unexpected output size")
            if writer is None:
                writer = csv.DictWriter(out, fieldnames=list(row), lineterminator="\n")
                writer.writeheader()
            writer.writerow(row)
            out.flush()
            print(suite, r, size, *args, row["layout"], row["write_amp"], flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("suites", nargs="+", choices=["scale", "large", "deep", "sync", "size", "scans"])
    DATA.mkdir(exist_ok=True)
    for name in parser.parse_args().suites:
        run_suite(name)
