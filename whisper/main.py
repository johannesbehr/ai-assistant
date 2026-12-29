import os
import tempfile

from fastapi import FastAPI, UploadFile, HTTPException, Query
from faster_whisper import WhisperModel

app = FastAPI(
    title="AI Assistant - Speech Recognition",
    version="1.0.0"
)

MODEL_NAME = os.getenv("WHISPER_MODEL", "base")
MODEL_PATH = "/models"

print(f"Lade Whisper-Modell: {MODEL_NAME}", flush=True)

model = WhisperModel(
    MODEL_NAME,
    device="cpu",
    compute_type="int8",
    download_root=MODEL_PATH
)

print("Whisper-Modell erfolgreich geladen.", flush=True)


@app.get("/health")
def health():
    return {
        "status": "ok",
        "model": MODEL_NAME,
        "device": "cpu",
        "compute_type": "int8"
    }


@app.post("/transcribe")
def transcribe(
    file: UploadFile,
    language: str = Query(default="de")
):
    if not file.filename:
        raise HTTPException(status_code=400, detail="Keine Datei angegeben")

    suffix = os.path.splitext(file.filename)[1] or ".wav"
    temp_path = None

    try:
        data = file.file.read(25 * 1024 * 1024 + 1)

        if not data:
            raise HTTPException(status_code=400, detail="Datei ist leer")

        if len(data) > 25 * 1024 * 1024:
            raise HTTPException(status_code=413, detail="Datei ist zu groß")

        with tempfile.NamedTemporaryFile(
            suffix=suffix,
            delete=False
        ) as temp:
            temp.write(data)
            temp_path = temp.name

        selected_language = None if language == "auto" else language

        segments, info = model.transcribe(
            temp_path,
            language=selected_language,
            beam_size=5,
            vad_filter=True
        )

        text = " ".join(
            segment.text.strip()
            for segment in segments
        ).strip()

        return {
            "text": text,
            "language": info.language,
            "language_probability": info.language_probability,
            "duration": info.duration
        }

    except HTTPException:
        raise

    except Exception as error:
        raise HTTPException(
            status_code=500,
            detail=f"Fehler bei der Spracherkennung: {str(error)}"
        )

    finally:
        if temp_path and os.path.exists(temp_path):
            os.remove(temp_path)

        file.file.close()
