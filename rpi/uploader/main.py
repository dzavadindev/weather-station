"""FastAPI entry point for the Raspberry Pi uploader."""

import asyncio
import logging
from contextlib import asynccontextmanager
from hmac import compare_digest
from typing import Annotated

import httpx
from fastapi import APIRouter, Depends, FastAPI, Header, HTTPException, Request
from pydantic import BaseModel

from config import Settings, load_settings
from upload import UploadError, drain_queue

logger = logging.getLogger(__name__)
router = APIRouter()


def require_collector_token(
    request: Request,
    authorization: Annotated[str | None, Header()] = None,
) -> Settings:
    settings: Settings = request.app.state.settings
    if not authorization or not compare_digest(authorization.encode(), f"Bearer {settings.token}".encode()):
        raise HTTPException(
            status_code=401, detail="Invalid collector credentials.",
            headers={"WWW-Authenticate": "Bearer"},
        )
    return settings


class UploadResult(BaseModel):
    uploaded: int


@router.post("/upload", response_model=UploadResult)
async def upload(
    request: Request,
    settings: Annotated[Settings, Depends(require_collector_token)],
) -> UploadResult:
    state = request.app.state
    # With one worker and no await between the check and acquisition, requests never queue.
    lock = state.upload_lock
    if lock.locked():
        raise HTTPException(status_code=409, detail="An upload is already running on the Pi.")
    async with lock:
        try:
            uploaded = await drain_queue(settings, state.backend_client)
        except UploadError as exc:
            logger.warning(
                "Upload stopped after %d readings: %s (%s)",
                exc.uploaded, exc.code, type(exc.__cause__).__name__,
            )
            status_code = {"upload_timeout": 504, "backend_error": 502, "storage_error": 500}[exc.code]
            raise HTTPException(
                status_code=status_code, detail={"error": exc.code, "uploaded": exc.uploaded},
            ) from exc
    return UploadResult(uploaded=uploaded)


def create_app(
    settings: Settings | None = None,
    transport: httpx.AsyncBaseTransport | None = None,
) -> FastAPI:
    @asynccontextmanager
    async def lifespan(app: FastAPI):
        cfg = settings if settings is not None else load_settings()
        app.state.settings = cfg
        app.state.upload_lock = asyncio.Lock()
        async with httpx.AsyncClient(
            base_url=cfg.backend_url,
            headers={"Authorization": f"Bearer {cfg.token}"},
            timeout=httpx.Timeout(30, connect=10),
            follow_redirects=False,
            trust_env=False,
            transport=transport,
        ) as client:
            app.state.backend_client = client
            yield

    app = FastAPI(title="Weather station Pi uploader", lifespan=lifespan)
    app.include_router(router)
    return app


app = create_app()
