import pathlib, sys

root = pathlib.Path(r".")
bad = []
for sub in ("source", "include", "tools"):
    d = root / sub
    if not d.is_dir():
        continue
    for p in sorted(d.rglob("*")):
        if p.suffix.lower() not in (".c", ".h", ".py", ".md", ".txt"):
            continue
        b = p.read_bytes()
        try:
            b.decode("utf-8")
        except UnicodeDecodeError:
            bad.append(str(p))
print("BAD:", *bad, sep="\n  ") if bad else print("all utf-8 ok")
sys.exit(1 if bad else 0)
