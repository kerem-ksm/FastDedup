"""Generate the synthetic tree used for the README benchmark (~1.1 GB).

Usage: python bench/make_tree.py <empty-target-dir>

Contents: 3000 small unique files, 30 duplicate groups of 3 x 4 MiB,
150 same-size 4 MiB files with distinct content (rejected by the 8 KiB
partial hash), and 200 small duplicate pairs (<= 8 KiB).
"""
import os, random, sys
root = sys.argv[1]
rnd = random.Random(42)
MiB = 1 << 20
def w(rel, data):
    p = os.path.join(root, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as f: f.write(data)
# 1) 3000 small unique files, random sizes 1-64 KiB (stage 1 eliminates most)
for i in range(3000):
    w(f"docs/d{i % 50:02d}/f{i:04d}.dat", os.urandom(rnd.randint(1024, 64 * 1024)))
# 2) 30 duplicate groups x 3 copies x 4 MiB (must be fully hashed)
for g in range(30):
    data = os.urandom(4 * MiB)
    for c in range(3):
        w(f"media/set{c}/clip{g:02d}.bin", data)
# 3) 150 same-size (4 MiB) files with different content: stage 2 rejects
#    them after reading only 8 KiB each
for i in range(150):
    w(f"raw/r{i:03d}.bin", os.urandom(4 * MiB))
# 4) 200 small duplicate pairs (<= 8 KiB: final after stage 2)
for i in range(200):
    data = os.urandom(rnd.randint(100, 8192))
    w(f"cfg/a/c{i:03d}.ini", data); w(f"cfg/b/c{i:03d}.ini", data)
