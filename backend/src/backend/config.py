"""Read the backend's small, non-shell .env configuration."""

import os
from pathlib import Path

BACKEND_DIR = Path(__file__).resolve().parents[2]
DEFAULT_ENV_FILE = BACKEND_DIR / ".env"
ALLOWED_KEYS = {"COLLECTOR_TOKEN", "DATABASE_PATH", "RPI_URL"}


class ConfigError(ValueError):
    """The backend configuration file or an override is invalid."""


def load_settings() -> dict[str, str]:
    """Read KEY=value lines; process environment overrides file values, including empty ones."""
    override = os.environ.get("BACKEND_ENV_FILE")
    if override == "":
        raise ConfigError("BACKEND_ENV_FILE cannot be empty")
    path = Path(override) if override is not None else DEFAULT_ENV_FILE
    settings: dict[str, str] = {}
    try:
        with path.open(encoding="utf-8") as file:
            for number, line in enumerate(file, 1):
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                key, separator, value = line.partition("=")
                key = key.strip()
                value = value.strip()
                if not separator or key not in ALLOWED_KEYS or not value or key in settings:
                    raise ConfigError(f"Invalid or duplicate setting at {path}:{number}")
                settings[key] = value
    except FileNotFoundError as exc:
        if override is not None or path != DEFAULT_ENV_FILE:
            raise ConfigError(f"Configuration file not found: {path}") from exc
    except (OSError, UnicodeError) as exc:
        raise ConfigError(f"Cannot read configuration file: {path}") from exc

    for key in ALLOWED_KEYS:
        if key in os.environ:
            settings[key] = os.environ[key]
    if settings.get("DATABASE_PATH") == "":
        raise ConfigError("DATABASE_PATH cannot be empty")
    return settings
