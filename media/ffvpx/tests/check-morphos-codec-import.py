#!/usr/bin/env python3
"""Verify codec imports/backports and their FFmpeg 6.1.6 release bases.

The files with later maintenance fixes also record the exact Git blob reported
by the pinned official upstream commit, independently of SHA-256.  A file that
was edited after that commit names the local commit in `localPatch`; its blob
fields then describe the pre-patch file, so only the manifest's own SHA-256 and
size describe the file on disk.
"""

import hashlib
import json
from pathlib import Path, PurePosixPath
import sys


def main():
    root = Path(__file__).resolve().parents[1]
    manifest = json.loads((root / "morphos-codec-import.json").read_text())
    upstream = Path(sys.argv[1]) if len(sys.argv) == 2 else None
    if len(sys.argv) > 2:
        raise SystemExit("usage: check-morphos-codec-import.py [FFMPEG_6_1_6_TREE]")
    seen = set()
    total = 0
    patched = 0
    local_patched = 0
    for entry in manifest["files"] + manifest["backports"]:
        where = entry["path"]
        relative = PurePosixPath(where)
        assert not relative.is_absolute() and ".." not in relative.parts
        assert relative.parts[0] in ("libavcodec", "libavutil")
        assert where not in seen
        seen.add(where)
        data = (root / where).read_bytes()
        assert len(data) == entry["bytes"], f"{where}: bytes"
        digest = hashlib.sha256(data).hexdigest()
        assert digest == entry["sha256"], f"{where}: sha256"
        if "baseSourceCommit" in entry:
            commit = entry["baseSourceCommit"]
            assert any(
                c["commit"] == commit and where in c["files"]
                for c in manifest["maintenanceCommits"]
            ), f"{where}: base commit"
            assert "baseGitBlobSHA1" in entry, f"{where}: base blob"
            blob = b"blob " + str(len(data)).encode("ascii") + b"\0" + data
            base = hashlib.sha1(blob).hexdigest()
            patch = entry.get("localPatch")
            if patch:
                assert 7 <= len(patch) <= 40 and all(
                    c in "0123456789abcdef" for c in patch
                ), f"{where}: localPatch"
                # A patch that did not change the file cannot be the reason
                # the blob no longer matches.
                assert base != entry["baseGitBlobSHA1"], f"{where}: localPatch no-op"
                local_patched += 1
            else:
                assert base == entry["baseGitBlobSHA1"], f"{where}: base blob"
            patched += 1
        else:
            assert "localPatch" not in entry, f"{where}: stray localPatch"
        if upstream:
            release = (upstream / where).read_bytes()
            assert hashlib.sha256(release).hexdigest() == entry.get(
                "releaseSHA256", entry["sha256"]
            ), f"{where}: release"
        total += len(data)
    print(
        "MorphOS codec import PASS: %d imports, %d core backports, %d bytes; "
        "%d pinned maintenance blobs, %d of them locally patched%s"
        % (
            len(manifest["files"]),
            len(manifest["backports"]),
            total,
            patched,
            local_patched,
            "; release bases verified" if upstream else "",
        )
    )


if __name__ == "__main__":
    main()
