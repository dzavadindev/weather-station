FROM python:3.14-slim AS builder

COPY --from=ghcr.io/astral-sh/uv:latest /uv /bin/uv
ENV UV_PYTHON_DOWNLOADS=0 UV_NO_PROGRESS=1
WORKDIR /app

COPY pyproject.toml uv.lock README.md ./
COPY src ./src
RUN uv sync --locked --no-dev --no-editable


FROM python:3.14-slim
ENV PATH="/app/.venv/bin:$PATH" \
    DATABASE_PATH=/data/sensor_data.sqlite3
WORKDIR /app
COPY --from=builder /app/.venv /app/.venv
RUN groupadd --system app && useradd --system --gid app app \
    && mkdir -p /data && chown app:app /data

USER app
EXPOSE 8000
CMD ["uvicorn", "backend.main:app", "--host", "0.0.0.0", "--port", "8000"]
