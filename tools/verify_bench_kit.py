"""Verify a Mapster bench kit in place against its release SHA-256."""

import argparse
from hashlib import file_digest
from pathlib import Path
import re
from zipfile import BadZipFile, ZipFile


def verify(path: Path, expected_digest: str) -> int:
    with path.open("rb") as stream:
        actual_digest = file_digest(stream, "sha256").hexdigest()
        if actual_digest != expected_digest.lower():
            raise ValueError(f"Kit SHA-256 mismatch: {actual_digest}")
        stream.seek(0)
        with ZipFile(stream) as kit:
            names = kit.namelist()
            if len(names) != len(set(names)):
                raise ValueError("Kit has duplicate ZIP members")
            manifest = {}
            for row in kit.read("SHA256SUMS").decode("ascii").splitlines():
                entry = re.fullmatch(r"([a-f0-9]{64})  (.+)", row)
                if entry is None:
                    raise ValueError(f"Malformed checksum row: {row!r}")
                digest, name = entry.groups()
                if name in manifest:
                    raise ValueError(f"Duplicate checksum entry: {name}")
                manifest[name] = digest

            if set(manifest) != set(names) - {"SHA256SUMS"}:
                raise ValueError("Checksum inventory does not match the ZIP members")
            for name, digest in manifest.items():
                with kit.open(name) as member:
                    if file_digest(member, "sha256").hexdigest() != digest:
                        raise ValueError(f"Member SHA-256 mismatch: {name}")
            return len(manifest)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kit", type=Path)
    parser.add_argument("--sha256", required=True, help="Expected outer release SHA-256")
    args = parser.parse_args()
    try:
        count = verify(args.kit, args.sha256)
    except (BadZipFile, KeyError, OSError, ValueError) as exc:
        parser.exit(1, f"Verification failed: {exc}\n")
    print(f"Verified bench kit SHA-256 and all {count} inventoried files")


if __name__ == "__main__":
    main()
