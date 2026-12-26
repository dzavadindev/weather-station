"""Read the existing Pi uploader .conf without interpreting it as shell code."""

import os
from dataclasses import dataclass, field
from pathlib import Path
from urllib.parse import urlsplit


@dataclass(frozen=True)
class Settings:
    backend_url: str
    token: str = field(repr=False)
    database: Path
    timeout_seconds: int = 120


def load_settings() -> Settings:
    path = Path(os.environ.get("UPLOADER_CONFIG", ".conf"))
    keys = {"BACKEND_URL", "COLLECTOR_TOKEN", "DATABASE_PATH"}
    values: dict[str, str] = {}
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, separator, value = line.partition("=")
        key, value = key.strip(), value.strip()
        if not separator or key not in keys or key in values or not value:
            raise ValueError(f"Invalid uploader setting at {path}:{number}")
        values[key] = value
    if missing := keys - values.keys():
        raise ValueError(f"Missing uploader settings: {', '.join(sorted(missing))}")

    url = values["BACKEND_URL"]
    try:
        parsed = urlsplit(url)
        port = parsed.port
        if (
            parsed.scheme not in {"http", "https"} or not parsed.hostname
            or parsed.username is not None or port == 0
            or any(char.isspace() for char in url) or any(char in url for char in "?#")
        ):
            raise ValueError
    except ValueError:
        raise ValueError("BACKEND_URL must be an HTTP(S) URL without credentials, query, or fragment") from None
    token = values["COLLECTOR_TOKEN"]
    if not all(33 <= ord(char) <= 126 for char in token):
        raise ValueError("COLLECTOR_TOKEN must contain only printable ASCII without spaces")
    try:
        timeout = int(os.environ.get("UPLOAD_TIMEOUT_SECONDS", "120"))
        if not 1 <= timeout <= 3600:
            raise ValueError
    except ValueError:
        raise ValueError("UPLOAD_TIMEOUT_SECONDS must be an integer from 1 to 3600") from None
    return Settings(url.rstrip("/"), token, Path(values["DATABASE_PATH"]).resolve(), timeout)
