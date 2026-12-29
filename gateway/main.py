import os
import json
import uuid
import base64
import hmac
import tempfile
from pathlib import Path

import httpx
from fastapi import FastAPI, UploadFile, HTTPException, Depends, Form
from fastapi.responses import Response, FileResponse
from fastapi.security import HTTPBasic, HTTPBasicCredentials
from pydantic import BaseModel
from openai import OpenAI

app = FastAPI(title="AI Assistant Gateway", version="2.0.0")

WHISPER_URL = os.getenv("WHISPER_URL", "http://ai-whisper:8000")
PIPER_URL = os.getenv("PIPER_URL", "http://ai-piper:5000")
CONFIG_FILE = Path("/data/config.json")
ADMIN_FILE = Path("/app/admin.html")

GEMINI_BASE_URL = "https://generativelanguage.googleapis.com/v1beta/openai/"

SYSTEM_PROMPT = """
Du bist mein persönlicher Sprachassistent.
Antworte auf Deutsch, freundlich, verständlich und möglichst knapp.
Deine Antworten sollen sich gut zum Vorlesen eignen.
"""

sessions = {}
security = HTTPBasic()


def initial_config():
    return {
        "provider": "openai",
        "model": os.getenv("OPENAI_MODEL", "gpt-4.1-mini"),
        "keys": {
            "openai": os.getenv("OPENAI_API_KEY", ""),
            "gemini": ""
        }
    }


def read_config():
    if not CONFIG_FILE.exists():
        save_config(initial_config())

    try:
        return json.loads(CONFIG_FILE.read_text())
    except Exception:
        raise HTTPException(status_code=500, detail="Konfigurationsdatei ist nicht lesbar")


def save_config(config):
    CONFIG_FILE.parent.mkdir(parents=True, exist_ok=True)

    fd, temp_path = tempfile.mkstemp(dir=str(CONFIG_FILE.parent))
    try:
        with os.fdopen(fd, "w") as f:
            json.dump(config, f, indent=2)
        os.chmod(temp_path, 0o600)
        os.replace(temp_path, CONFIG_FILE)
        os.chmod(CONFIG_FILE, 0o600)
    finally:
        if os.path.exists(temp_path):
            os.unlink(temp_path)


def admin_auth(credentials: HTTPBasicCredentials = Depends(security)):
    username = os.getenv("ADMIN_USER", "")
    password = os.getenv("ADMIN_PASSWORD", "")

    valid_user = hmac.compare_digest(credentials.username, username)
    valid_password = hmac.compare_digest(credentials.password, password)

    if not username or not password or not (valid_user and valid_password):
        raise HTTPException(
            status_code=401,
            detail="Anmeldung erforderlich",
            headers={"WWW-Authenticate": "Basic"}
        )

    return credentials.username


def get_client(config):
    provider = config["provider"]
    key = config["keys"].get(provider, "")

    if not key:
        raise HTTPException(
            status_code=400,
            detail=f"Für {provider} ist kein API-Schlüssel hinterlegt."
        )

    if provider == "gemini":
        return OpenAI(api_key=key, base_url=GEMINI_BASE_URL)

    if provider == "openai":
        return OpenAI(api_key=key)

    raise HTTPException(status_code=400, detail="Unbekannter Provider")


def ask_ai(text, session_id):
    config = read_config()
    history = sessions.setdefault(session_id, [
        {"role": "system", "content": SYSTEM_PROMPT}
    ])

    history.append({"role": "user", "content": text})

    try:
        client = get_client(config)
        result = client.chat.completions.create(
            model=config["model"],
            messages=history,
            max_tokens=800
        )

        answer = result.choices[0].message.content or ""
        answer = answer.strip()

        history.append({"role": "assistant", "content": answer})

        if len(history) > 21:
            history[:] = [history[0]] + history[-20:]

        return answer

    except Exception as error:
        history.pop()
        print(
            f"KI-FEHLER: Provider={config.get('provider')} "
            f"Modell={config.get('model')} "
            f"Typ={type(error).__name__} "
            f"Details={str(error)[:2000]}",
            flush=True
        )
        raise


def synthesize(text):
    with httpx.Client(timeout=120) as http:
        result = http.post(
            f"{PIPER_URL}/synthesize",
            json={"text": text}
        )

    if result.status_code != 200:
        raise HTTPException(status_code=502, detail="Fehler beim Sprachdienst Piper")

    return result.content


@app.get("/health")
def health():
    return {
        "status": "ok",
        "whisper": WHISPER_URL,
        "piper": PIPER_URL
    }


@app.get("/", dependencies=[Depends(admin_auth)])
def admin_page():
    if not ADMIN_FILE.exists():
        raise HTTPException(status_code=404, detail="Administrationsoberfläche fehlt")
    return FileResponse(ADMIN_FILE)


@app.get("/api/config", dependencies=[Depends(admin_auth)])
def get_admin_config():
    config = read_config()
    provider = config["provider"]
    key = config["keys"].get(provider, "")

    if len(key) >= 10:
        masked = key[:4] + "…" + key[-3:]
    elif key:
        masked = "••••••••"
    else:
        masked = ""

    return {
        "provider": provider,
        "model": config["model"],
        "key_masked": masked,
        "key_configured": bool(key)
    }


class ConfigRequest(BaseModel):
    provider: str
    model: str
    api_key: str = ""


@app.post("/api/config", dependencies=[Depends(admin_auth)])
def update_admin_config(request: ConfigRequest):
    if request.provider not in ("openai", "gemini"):
        raise HTTPException(status_code=400, detail="Ungültiger Provider")

    if not request.model.strip():
        raise HTTPException(status_code=400, detail="Modellname fehlt")

    config = read_config()

    if request.api_key.strip():
        config["keys"][request.provider] = request.api_key.strip()

    config["provider"] = request.provider
    config["model"] = request.model.strip()

    save_config(config)

    return {"status": "saved"}


@app.post("/api/test", dependencies=[Depends(admin_auth)])
def test_provider():
    config = read_config()

    try:
        client = get_client(config)
        result = client.chat.completions.create(
            model=config["model"],
            messages=[
                {"role": "user", "content": "Antworte ausschließlich mit: Verbindung erfolgreich."}
            ],
            max_tokens=30
        )

        answer = (result.choices[0].message.content or "").strip()

        return {
            "status": "success",
            "model": config["model"],
            "answer": answer
        }

    except Exception as error:
        return {
            "status": "error",
            "message": str(error)[:1000]
        }


class ChatRequest(BaseModel):
    text: str
    session_id: str | None = None


@app.post("/chat")
def chat(request: ChatRequest, _: str = Depends(admin_auth)):
    session_id = request.session_id or str(uuid.uuid4())

    try:
        answer = ask_ai(request.text, session_id)
        audio = synthesize(answer)

        return {
            "session_id": session_id,
            "transcript": request.text,
            "answer": answer,
            "audio_base64": base64.b64encode(audio).decode("ascii")
        }

    except HTTPException:
        raise
    except Exception as error:
        raise HTTPException(status_code=500, detail=f"Fehler im Assistenten: {str(error)}")


@app.post("/voice")
async def voice(
    file: UploadFile,
    session_id: str | None = Form(default=None),
    _: str = Depends(admin_auth)
):
    if not file.filename:
        raise HTTPException(status_code=400, detail="Keine Audiodatei angegeben")

    audio_data = await file.read()

    if not audio_data:
        raise HTTPException(status_code=400, detail="Audiodatei ist leer")

    if len(audio_data) > 25 * 1024 * 1024:
        raise HTTPException(status_code=413, detail="Audiodatei ist zu groß")

    session_id = session_id or str(uuid.uuid4())

    try:
        async with httpx.AsyncClient(timeout=180) as http:
            stt = await http.post(
                f"{WHISPER_URL}/transcribe",
                files={
                    "file": (
                        file.filename,
                        audio_data,
                        file.content_type or "audio/wav"
                    )
                },
                data={"language": "de"}
            )

        if stt.status_code != 200:
            raise HTTPException(status_code=502, detail="Fehler beim Sprachdienst Whisper")

        transcript = stt.json()["text"]

        if not transcript:
            raise HTTPException(status_code=422, detail="Whisper hat keinen Text erkannt")

        answer = ask_ai(transcript, session_id)
        output_audio = synthesize(answer)

        return Response(
            content=output_audio,
            media_type="audio/wav",
            headers={
                "X-Session-ID": session_id,
                "X-Transcript": " ".join(transcript.split())[:500].encode("latin-1", "replace").decode("latin-1"),
                "X-Assistant-Reply": " ".join(answer.split())[:500].encode("latin-1", "replace").decode("latin-1")
            }
        )

    except HTTPException:
        raise
    except Exception as error:
        raise HTTPException(status_code=500, detail=f"Fehler im Sprachassistenten: {str(error)}")
