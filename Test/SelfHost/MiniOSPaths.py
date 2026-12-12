"""Match the source identities embedded by the host and MiniOS compilers."""
from pathlib import PurePosixPath


def guest_source_path(path):
    """Check RAMFS limits before building the guest or writing the init header."""
    path = PurePosixPath(path)
    if (path.parts[:2] != ("/", "home") or ".." in path.parts or len(path.parts) > 9
            or len(str(path).encode()) >= 256 or any(len(p.encode()) > 31 for p in path.parts)
            or any(c.isspace() for c in str(path))):
        raise ValueError(f"MiniOS cannot store {path}. Choose a short --guest-source-root such as /home/krt")
    return path
