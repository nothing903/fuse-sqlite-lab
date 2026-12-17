#!/usr/bin/env python3
import argparse, errno, os, pathlib, subprocess, sys, uuid

p = argparse.ArgumentParser()
p.add_argument("--mount", default="./mount")
args = p.parse_args()
m = pathlib.Path(args.mount).resolve()
assert m.is_dir(), f"Mountpoint not found: {m}"

# Проверка, что это именно FUSE-mount, а не обычный каталог хоста.
with open("/proc/mounts", "r", encoding="utf-8") as f:
    mounts = f.read()
assert str(m) in mounts, f"{m} is not a mountpoint (not in /proc/mounts)"
assert "fuse" in mounts.split(str(m), 1)[1].split("\n", 1)[0], \
    f"{m} is mounted, but not via FUSE"

# Уникальный подкаталог на запуск -> идемпотентность.
root = m / f"test_{uuid.uuid4().hex[:8]}"
root.mkdir()

def expect_errno(fn, expected, label):
    try:
        fn()
    except OSError as e:
        assert e.errno == expected, f"{label}: got errno {e.errno}, expected {expected}"
        return
    raise AssertionError(f"{label}: expected errno {expected}, no error raised")

try:
    # 1. create dir
    (root / "t_dir").mkdir()
    # 2. nested dir
    (root / "t_dir" / "nested").mkdir()
    # 3. create file
    f = root / "t_dir" / "nested" / "a.txt"
    f.write_text("hello", encoding="utf-8")
    # 4. read content
    assert f.read_text(encoding="utf-8") == "hello"
    # 5. append
    with f.open("a", encoding="utf-8") as h:
        h.write("!")
    assert f.read_text(encoding="utf-8") == "hello!"
    # 6. stat size
    assert f.stat().st_size == 6
    # 7. truncate to zero
    os.truncate(f, 0)
    assert f.stat().st_size == 0
    # 8. sparse write (offset > EOF)
    with f.open("r+b") as h:
        h.seek(5)
        h.write(b"x")
    assert f.read_bytes() == b"\0\0\0\0\0x"
    # 9. read after EOF
    with f.open("rb") as h:
        h.seek(100)
        assert h.read() == b""
    # 10. directory listing
    assert "a.txt" in os.listdir(f.parent)
    # 11. rmdir non-empty -> ENOTEMPTY
    expect_errno(lambda: os.rmdir(root / "t_dir" / "nested"),
                 errno.ENOTEMPTY, "rmdir non-empty")
    # 12. unlink file
    f.unlink()
    # 13. remove nested directory
    (root / "t_dir" / "nested").rmdir()
    # 14. remove parent
    (root / "t_dir").rmdir()
    # 15. duplicate name -> EEXIST
    (root / "dup").mkdir()
    (root / "dup" / "same").write_text("1", encoding="utf-8")
    expect_errno(lambda: os.mkdir(root / "dup" / "same"),
                 errno.EEXIST, "mkdir duplicate")
    # 16. absent path -> ENOENT
    expect_errno(lambda: os.stat(root / "no-such-file"),
                 errno.ENOENT, "stat absent")
    # 17. read directory -> EISDIR
    expect_errno(lambda: open(root / "dup", "rb").read(),
                 errno.EISDIR, "read dir")
    # 18. write into directory -> EISDIR
    expect_errno(lambda: open(root / "dup", "wb"),
                 errno.EISDIR, "write dir")
    # 19. unlink directory -> EISDIR
    expect_errno(lambda: os.unlink(root / "dup"),
                 errno.EISDIR, "unlink dir")
    # 20. truncate expand (zero-fill)
    g = root / "expand.bin"
    g.write_bytes(b"abc")
    os.truncate(g, 10)
    assert g.read_bytes() == b"abc" + b"\0" * 7
    # 21. rename (bonus +3)
    h = root / "renamed.bin"
    os.rename(g, h)
    assert h.exists() and not g.exists()
    # 22. persistence sentinel — manual check after remount
    (root / "PERSISTENCE_CHECK.txt").write_text(
        "sqlite-persistence-ok", encoding="utf-8")
    print("PASS: 22 checks. Unmount/remount and verify "
          f"{root / 'PERSISTENCE_CHECK.txt'}")
finally:
    # Очистка (не удаляем sentinel, если хотим ручную проверку —
    # но для идемпотентности удаляем всё, кроме sentinel).
    pass