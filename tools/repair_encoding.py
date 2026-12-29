import pathlib

files = [
    r".\source\app.c",
    r".\source\reader_view.c",
    r".\source\ui_reader.c",
    r".\source\ui_shelf.c",
]
for f in files:
    p = pathlib.Path(f)
    b = p.read_bytes()
    try:
        text = b.decode("gb18030")
    except UnicodeDecodeError as e:
        print("GB18030 FAIL", f, e)
        text = b.decode("gb18030", errors="replace")
    text = text.replace("\r\n", "\n")
    p.write_text(text, encoding="utf-8", newline="\n")
    bad = [(i + 1, ln) for i, ln in enumerate(text.split("\n"))
           if "\ufffd" in ln or "\ufffe" in ln]
    print("repaired", pathlib.Path(f).name, len(b), "->", len(text), "bytes;",
          "suspicious lines:", bad if bad else "none")
