"""Run with python tests/cooker_obj.py path/to/GckCooker.exe."""

import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def test_obj(cooker):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        src = root / "src"
        model = src / "model"
        model.mkdir(parents=True)
        (src / "outside.mtl").write_text("newmtl blocked\nKd 1 1 0\n")
        (model / "red.mtl").write_text("newmtl red\nKd 1 0 0\nPr 0.25\nPm 0.5\n")
        (model / "blue.mtl").write_text("newmtl blue\nKd 0 0 1\n")
        (model / "test.obj").write_text("""mtllib red.mtl
mtllib blue.mtl
mtllib ../outside.mtl
v 0 0 0
v 1 0 0
v 1 1 0
v 0 1 0
usemtl red
f 1 2 3 4
usemtl blue
f -4 -3 -2
usemtl blocked
f 1 3 4
""")
        out = root / "out"
        subprocess.run([cooker, "--src", src, "--out", out], cwd=root, check=True)
        data = (out / "model/test.gmdl").read_bytes()
        # GmdlHeader, GmdlMaterial, GmdlPart and GmdlMesh in AssetFormat.hpp.
        assert data[:4] == b"GMDL"
        assert struct.unpack_from("<3I", data, 40) == (3, 3, 3)
        materials, parts, meshes = struct.unpack_from("<3Q", data, 64)
        assert struct.unpack_from("<5f", data, materials) == (1, 0, 0, 0.5, 0.25)
        assert struct.unpack_from("<3f", data, materials + 68) == (0, 0, 1)
        assert b"OBJ_Default" in data and b"blocked" not in data
        assert [struct.unpack_from("<I", data, parts + 56*i + 8)[0] for i in range(3)] == [0, 1, 2]
        assert [struct.unpack_from("<I", data, meshes + 128*i + 4)[0] for i in range(3)] == [6, 3, 3]


if __name__ == "__main__":
    test_obj(Path(sys.argv[1]).resolve())
