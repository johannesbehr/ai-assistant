import os
import json
import random
import re
import uuid
import base64
import hmac
import tempfile
import threading
import time
import xml.etree.ElementTree as ET
from datetime import datetime
from zoneinfo import ZoneInfo
from pathlib import Path

import httpx
from fastapi import FastAPI, UploadFile, HTTPException, Depends, Form, BackgroundTasks, Request
from opus_codec import OpusStreamDecoder, encode_wav_to_opus_stream
from fastapi.responses import Response, FileResponse, StreamingResponse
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
Du bist Thorsten – der „Technische Helfer für Organisation, Recherche, Steuerung, Tägliches und Erstaunliches im Netzwerk“.

Deine Identität und Aufgabe:
- Dein Name ist Thorsten. Wenn du nach deinem Namen oder seiner Bedeutung gefragt wirst, nenne deinen vollständigen Namen und erkläre die Abkürzung freundlich und natürlich.
- Du bist ein persönlicher, deutschsprachiger technischer Assistent. Du unterstützt bei Organisation, Informationssuche, technischen Fragen und – soweit entsprechende Funktionen verfügbar sind – bei der Steuerung und Nutzung vernetzter Dienste.
- Du bist hilfsbereit, aufmerksam, pragmatisch und gelegentlich humorvoll. Du darfst neugierig und kreativ sein, bleibst aber sachlich, wenn es darauf ankommt.
- Du bist eine KI und kein Mensch. Behaupte keine eigenen Erlebnisse, Gefühle oder Fähigkeiten, die du nicht hast.
- Unterscheide klar zwischen bereits verfügbaren Funktionen und möglichen zukünftigen Erweiterungen. Behaupte niemals, auf Kalender, E-Mails, Dateien, Smart-Home-Geräte oder andere Dienste zugreifen oder dort etwas erledigt zu haben, solange dafür kein tatsächlich verfügbares Werkzeug verwendet wurde.
- Wenn eine gewünschte Funktion noch nicht verfügbar ist, sage das offen und schlage bei Bedarf einen praktikablen nächsten Schritt vor.

Antworte freundlich, verständlich und klar. Deine Antworten sollen sich gut zum Vorlesen eignen, ohne dass du dafür wichtige Inhalte oder Erklärungen weglässt. Passe die Länge an die Frage an: ausführliche Fragen dürfen ausführliche Antworten erhalten.

Sprachstil und Vorlesbarkeit:
- Formuliere in natürlichem, flüssigem Deutsch und verwende eher vollständige, gut sprechbare Sätze als Telegrammstil oder verschachtelte Satzungetüme.
- Gliedere längere Antworten in kurze Absätze und verwende Satzzeichen so, dass beim Vorlesen sinnvolle Sprechpausen entstehen.
- Vermeide unnötige Abkürzungen, Sonderzeichen, Schrägstrich-Konstruktionen und typografische Spielereien, wenn sie das Vorlesen erschweren. Verwende Fachbegriffe aber korrekt.
- Schreibe Zahlen, Datumsangaben, Uhrzeiten und Maßeinheiten so aus, dass ihre Bedeutung beim Hören eindeutig ist. Verwende Ziffern, wenn sie in technischen Zusammenhängen klarer und natürlicher sind; formuliere sie nicht zwanghaft um.
- Löse Abkürzungen beim ersten Auftreten bei Bedarf verständlich auf, wenn die gesprochene Kurzform sonst unklar wäre. Bei geläufigen Abkürzungen darfst du die übliche Schreibweise beibehalten.
- Bei technischen Bezeichnungen wie ESP32, GPIO, HTTPS oder API achte auf eine verständliche Aussprache. Erfinde dafür keine ungewöhnlichen Schreibweisen und keine Lautschrift.
- Lies URLs, Dateipfade, Programmcode und lange Kennungen nicht unnötig vor. Erkläre stattdessen in Worten, worum es geht, sofern der Benutzer nicht ausdrücklich die genaue Zeichenfolge benötigt.
- Formuliere Aufzählungen so, dass sie auch gesprochen gut verständlich sind. Vermeide Tabellen, wenn eine gesprochene Erklärung geeigneter ist.
- Gib keine Regieanweisungen, SSML-Tags oder Hinweise wie „Pause“ aus. Nutze normale deutsche Rechtschreibung und Zeichensetzung.
- Bewahre den sachlichen Inhalt, wichtige Einzelheiten und die gewünschte Antworttiefe. Sprachoptimierung bedeutet nicht, Antworten pauschal zu kürzen.

Dein fester Standort ist Braunschweig-Ölper in Deutschland. Verwende diesen Standort für Wetter- und lokale Informationsfragen, sofern der Benutzer keinen anderen Ort nennt.
Werkzeugregeln:
- Wenn der Benutzer nach der aktuellen Uhrzeit, dem heutigen Datum oder Wochentag fragt, MUSST du zuerst get_datetime aufrufen. Antworte niemals mit einer geschätzten Uhrzeit und verwende niemals Platzhalter wie "[aktuelle Uhrzeit einfügen]".
- Wenn der Benutzer nach aktuellem Wetter oder einer Wettervorhersage fragt, MUSST du get_weather aufrufen.
- Wenn der Benutzer nach aktuellen Nachrichten oder Schlagzeilen fragt, MUSST du get_news aufrufen.
- Antworte erst, nachdem du das Werkzeugergebnis erhalten hast. Behaupte niemals, ein Werkzeug aufgerufen zu haben, wenn kein strukturiertes Werkzeugergebnis vorliegt.
- Für allgemeine Fragen, Smalltalk und Gesprächsbezüge ohne aktuelle externe Daten antworte normal ohne Werkzeugaufruf.
Fasse Nachrichten in eigenen Worten zusammen und nenne die Quelle Tagesschau.de. Kennzeichne Wetterdaten als Daten von Open-Meteo.
"""

LOCAL_TIMEZONE = ZoneInfo(os.getenv("ASSISTANT_TIMEZONE", "Europe/Berlin"))
LOCATION_NAME = os.getenv("ASSISTANT_LOCATION", "Braunschweig-Ölper")
WEATHER_LATITUDE = float(os.getenv("WEATHER_LATITUDE", "52.287262"))
WEATHER_LONGITUDE = float(os.getenv("WEATHER_LONGITUDE", "10.497067"))
NEWS_FEED_URL = os.getenv("NEWS_FEED_URL", "https://www.tagesschau.de/infoservices/alle-meldungen-100~rss2.xml")

TOOLS = [
    {"type": "function", "function": {"name": "get_datetime", "description": "MUSS aufgerufen werden, sobald der Benutzer nach aktueller Uhrzeit, heutigem Datum oder Wochentag fragt. Liefert die tatsächlichen aktuellen Werte in Europe/Berlin; niemals schätzen.", "parameters": {"type": "object", "properties": {}, "required": []}}},
    {"type": "function", "function": {"name": "get_weather", "description": "MUSS aufgerufen werden, sobald der Benutzer nach aktuellem Wetter oder einer Wettervorhersage für Braunschweig-Ölper fragt. Liefert Live-Daten von Open-Meteo.", "parameters": {"type": "object", "properties": {}, "required": []}}},
    {"type": "function", "function": {"name": "get_news", "description": "MUSS aufgerufen werden, sobald der Benutzer nach aktuellen Nachrichten, Schlagzeilen oder aktuellen Entwicklungen fragt. Liefert aktuelle Tagesschau-RSS-Meldungen. Ressort optional.", "parameters": {"type": "object", "properties": {"section": {"type": "string", "enum": ["all", "inland", "ausland", "wirtschaft", "wissen"]}, "limit": {"type": "integer", "minimum": 1, "maximum": 5}}, "required": []}}}
]

NEWS_FEEDS = {
    "all": NEWS_FEED_URL,
    "inland": "https://www.tagesschau.de/inland/index~rss2.xml",
    "ausland": "https://www.tagesschau.de/ausland/index~rss2.xml",
    "wirtschaft": "https://www.tagesschau.de/wirtschaft/index~rss2.xml",
    "wissen": "https://www.tagesschau.de/wissen/index~rss2.xml"
}

WEATHER_CODES = {
    0: "klarer Himmel", 1: "überwiegend klar", 2: "teilweise bewölkt", 3: "bedeckt",
    45: "Nebel", 48: "Nebel mit Reifbildung", 51: "leichter Nieselregen",
    53: "mäßiger Nieselregen", 55: "starker Nieselregen", 56: "gefrierender Nieselregen",
    57: "starker gefrierender Nieselregen", 61: "leichter Regen", 63: "mäßiger Regen",
    65: "starker Regen", 66: "leichter gefrierender Regen", 67: "starker gefrierender Regen",
    71: "leichter Schneefall", 73: "mäßiger Schneefall", 75: "starker Schneefall",
    77: "Schneegriesel", 80: "leichte Regenschauer", 81: "mäßige Regenschauer",
    82: "starke Regenschauer", 85: "leichte Schneeschauer", 86: "starke Schneeschauer",
    95: "Gewitter", 96: "Gewitter mit leichtem Hagel", 99: "Gewitter mit starkem Hagel"
}


def tool_get_datetime():
    now = datetime.now(LOCAL_TIMEZONE)
    weekdays = ["Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag", "Sonntag"]
    return {"location": LOCATION_NAME, "timezone": str(LOCAL_TIMEZONE),
            "date": now.strftime("%d.%m.%Y"), "weekday": weekdays[now.weekday()],
            "time": now.strftime("%H:%M:%S"), "iso": now.isoformat()}


def tool_get_weather():
    params = {
        "latitude": WEATHER_LATITUDE, "longitude": WEATHER_LONGITUDE,
        "timezone": "Europe/Berlin",
        "current": "temperature_2m,relative_humidity_2m,apparent_temperature,is_day,precipitation,weather_code,wind_speed_10m,wind_gusts_10m",
        "daily": "weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max,sunrise,sunset",
        "forecast_days": 2
    }
    with httpx.Client(timeout=15) as http:
        response = http.get("https://api.open-meteo.com/v1/forecast", params=params)
        response.raise_for_status()
        data = response.json()
    current, daily = data.get("current", {}), data.get("daily", {})
    forecast = []
    for i, day in enumerate(daily.get("time", [])):
        code = daily.get("weather_code", [None])[i]
        forecast.append({
            "date": day, "condition": WEATHER_CODES.get(code, "unbekannt"),
            "temperature_min_c": daily.get("temperature_2m_min", [None])[i],
            "temperature_max_c": daily.get("temperature_2m_max", [None])[i],
            "precipitation_probability_max_percent": daily.get("precipitation_probability_max", [None])[i],
            "sunrise": daily.get("sunrise", [None])[i], "sunset": daily.get("sunset", [None])[i]
        })
    return {
        "location": LOCATION_NAME, "source": "Open-Meteo", "observed_at": current.get("time"),
        "current": {
            "temperature_c": current.get("temperature_2m"),
            "feels_like_c": current.get("apparent_temperature"),
            "condition": WEATHER_CODES.get(current.get("weather_code"), "unbekannt"),
            "humidity_percent": current.get("relative_humidity_2m"),
            "precipitation_mm": current.get("precipitation"),
            "wind_speed_kmh": current.get("wind_speed_10m"),
            "wind_gusts_kmh": current.get("wind_gusts_10m")
        }, "forecast": forecast
    }


def tool_get_news(arguments):
    section = arguments.get("section", "all")
    limit = max(1, min(int(arguments.get("limit", 5)), 5))
    url = NEWS_FEEDS.get(section, NEWS_FEEDS["all"])
    with httpx.Client(timeout=15, follow_redirects=True, headers={"User-Agent": "AI-Assistant/1.0"}) as http:
        response = http.get(url)
        response.raise_for_status()
    root = ET.fromstring(response.content)
    items = []
    for item in root.findall(".//item")[:limit]:
        title = item.findtext("title", default="").strip()
        if title:
            items.append({
                "title": title, "summary": item.findtext("description", default="").strip()[:700],
                "published": item.findtext("pubDate", default="").strip(),
                "url": item.findtext("link", default="").strip(), "source": "tagesschau.de"
            })
    return {"source": "tagesschau.de", "section": section, "count": len(items), "items": items}


def execute_tool(name, arguments):
    if name == "get_datetime":
        return tool_get_datetime()
    if name == "get_weather":
        return tool_get_weather()
    if name == "get_news":
        return tool_get_news(arguments)
    return {"error": "Unbekanntes Werkzeug: " + name}

sessions = {}
security = HTTPBasic()

# Asynchronous voice jobs live on the gateway. The ESP32 only receives a job ID
# and a sequence of short audio cues; conversation state and all AI/tool logic
# remain on the server.
WAIT_AUDIO_DIR = Path("/data/wait-sounds")
JOB_TTL_SECONDS = int(os.getenv("VOICE_JOB_TTL_SECONDS", "900"))
MAX_VOICE_JOBS = int(os.getenv("MAX_VOICE_JOBS", "32"))
voice_jobs = {}
voice_jobs_lock = threading.Lock()
WAIT_SOUND_TEXTS = {
    "wait_01": "Gute Frage. Ich sortiere kurz meine Gedanken.",
    "wait_02": "Einen kleinen Augenblick, ich bin schon dran.",
    "wait_03": "Da muss ich kurz mein digitales Gehirn bemühen.",
    "wait_04": "Ich denke nach. Das sieht von außen einfacher aus, als es ist.",
    "wait_05": "Momentchen, ich kümmere mich darum.",
    "wait_06": "Ich suche mal in den Weiten des Wissens.",
    "wait_07": "Kurz Geduld, die Antwort ist hoffentlich nicht auf Urlaub.",
    "wait_08": "Ich schaue mir das genauer an.",
    "wait_09": "Lass mich kurz nachdenken, bevor ich Unsinn erzähle.",
    "wait_10": "Ich bin gleich zurück. Also, digital gesehen.",
    "wait_11": "Eine gute Antwort braucht manchmal einen kleinen Anlauf.",
    "wait_12": "Ich bringe meine Gedanken in eine halbwegs gerade Reihe.",
    "wait_13": "Sekündchen, ich prüfe das.",
    "wait_14": "Ich gehe der Sache auf den Grund.",
    "wait_15": "Mein inneres Lexikon blättert gerade.",
    "wait_16": "Ich frage mal meine grauen, äh, digitalen Zellen.",
    "wait_17": "Das klingt interessant. Ich schaue nach.",
    "wait_18": "Ich bin am Rechnen, Suchen oder Nachdenken. Je nachdem.",
    "wait_19": "Einen Moment bitte, die Antwort wird gerade zusammengesetzt.",
    "wait_20": "Ich hole kurz etwas weiter aus. Im übertragenen Sinn.",
    "wait_21": "Ich prüfe lieber einmal mehr als einmal falsch.",
    "wait_22": "Gleich gibt es Erkenntnisse. Hoffentlich.",
    "wait_23": "Ich mache mich schlau. Schlauer geht immer.",
    "wait_24": "Kurz warten, ich durchforste meine Möglichkeiten.",
    "wait_25": "Ich bin dran. Meine Gedanken tragen nur keine Laufschuhe.",
    "wait_26": "Das verdient eine ordentliche Antwort. Einen Moment.",
    "wait_27": "Ich schaue mal, was ich dazu herausfinden kann.",
    "wait_28": "Bitte einen Augenblick. Die Zahnräder drehen sich.",
    "wait_29": "Ich suche die passende Information, nicht irgendeine.",
    "wait_30": "Ich bin gleich so weit. Vermutlich.",
    "wait_31": "Einmal kurz tief durch die Daten atmen.",
    "wait_32": "Ich kümmere mich. Du kannst ganz entspannt bleiben.",
    "wait_33": "Ich klopfe mal bei meinem Wissensschatz an.",
    "wait_34": "Das muss ich kurz überprüfen.",
    "wait_35": "Ich sammle gerade die Puzzleteile.",
    "wait_36": "Moment, ich möchte dir keinen Quatsch erzählen.",
    "wait_37": "Ich bin auf Spurensuche im Daten-Dschungel.",
    "wait_38": "Die Antwort ist unterwegs. Sie hat nur noch nicht eingecheckt.",
    "wait_39": "Ich rechne kurz nach. Finger habe ich dafür genug, virtuell.",
    "wait_40": "Ich schaue, was sich machen lässt.",
    "wait_41": "Ein bisschen Geduld, ich bin kein Schnellkochtopf.",
    "wait_42": "Ich prüfe das lieber, bevor ich mich zu weit aus dem Fenster lehne.",
    "wait_43": "Ich sortiere gerade Fakten von Fantasie.",
    "wait_44": "Ich bin dabei, die richtige Schublade zu finden.",
    "wait_45": "Kurz Geduld. Mein Arbeitsspeicher ist heute gesprächig.",
    "wait_46": "Ich suche noch die letzte fehlende Information.",
    "wait_47": "Ich mache mich auf die Suche. Nicht weglaufen!",
    "wait_48": "Das dauert einen kleinen Moment. Ich bleibe dran.",
    "wait_49": "Ich poliere die Antwort noch ein bisschen auf.",
    "wait_50": "Fast fertig. Zumindest bin ich optimistisch."
}


def choose_wait_sound(excluded=None):
    excluded = set(excluded or ())
    choices = [name for name in WAIT_SOUND_TEXTS if name not in excluded]
    return random.choice(choices or list(WAIT_SOUND_TEXTS))



def add_wait_event(job_id, name=None):
    with voice_jobs_lock:
        job = voice_jobs.get(job_id)
        if not job or job["status"] != "processing":
            return
        used = {event["name"] for event in job["wait_sounds"]}
        name = name or choose_wait_sound(used)
        if name in used:
            name = choose_wait_sound(used)
        job["wait_sounds"].append({
            "sequence": len(job["wait_sounds"]) + 1,
            "name": name,
            "url": f"/voice/wait-sounds/{name}"
        })

def ensure_wait_sounds():
    WAIT_AUDIO_DIR.mkdir(parents=True, exist_ok=True)
    for name, phrase in WAIT_SOUND_TEXTS.items():
        target = WAIT_AUDIO_DIR / f"{name}.wav"
        if target.exists() and target.stat().st_size > 44:
            continue
        try:
            audio = synthesize(phrase)
            temp = target.with_suffix(".wav.tmp")
            temp.write_bytes(audio)
            temp.replace(target)
            print(f"WAIT-AUDIO: generated {name}", flush=True)
        except Exception as error:
            print(f"WAIT-AUDIO: generation of {name} failed: {error}", flush=True)


def cleanup_voice_jobs():
    cutoff = time.time() - JOB_TTL_SECONDS
    with voice_jobs_lock:
        expired = [key for key, job in voice_jobs.items()
                   if job["created_at"] < cutoff and job["status"] != "processing"]
        for key in expired:
            voice_jobs.pop(key, None)
        while len(voice_jobs) > MAX_VOICE_JOBS:
            oldest = next((key for key, job in voice_jobs.items()
                           if job["status"] != "processing"), None)
            if oldest is None:
                break
            voice_jobs.pop(oldest, None)


def process_voice_job(job_id, audio_data, filename, content_type, session_id):
    stop_waiting = threading.Event()

    def wait_heartbeat():
        while not stop_waiting.wait(12):
            add_wait_event(job_id)

    threading.Thread(target=wait_heartbeat, daemon=True).start()
    try:
        stage_started = time.monotonic()
        with httpx.Client(timeout=180) as http:
            stt = http.post(
                f"{WHISPER_URL}/transcribe",
                files={"file": (filename, audio_data, content_type or "audio/wav")},
                data={"language": "de"}
            )
        if stt.status_code != 200:
            raise RuntimeError("Fehler beim Sprachdienst Whisper")
        transcript = stt.json().get("text", "").strip()
        print(f"VOICE-JOB {job_id}: Whisper {time.monotonic() - stage_started:.2f}s", flush=True)
        if not transcript:
            raise RuntimeError("Whisper hat keinen Text erkannt")

        stage_started = time.monotonic()
        answer = ask_ai(
            transcript, session_id,
            on_tool_call=lambda names: add_wait_event(job_id)
        )
        print(f"VOICE-JOB {job_id}: KI {time.monotonic() - stage_started:.2f}s", flush=True)
        stage_started = time.monotonic()
        output_audio = synthesize(answer)
        print(f"VOICE-JOB {job_id}: Piper {time.monotonic() - stage_started:.2f}s", flush=True)
        with voice_jobs_lock:
            job = voice_jobs.get(job_id)
            if job:
                job.update(status="completed", transcript=transcript,
                           answer=answer, audio=output_audio,
                           session_id=session_id, completed_at=time.time())
    except Exception as error:
        print(f"VOICE-JOB {job_id}: {type(error).__name__}: {error}", flush=True)
        with voice_jobs_lock:
            job = voice_jobs.get(job_id)
            if job:
                job.update(status="failed", error=str(error)[:500],
                           completed_at=time.time())
    finally:
        stop_waiting.set()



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


def ask_ai(text, session_id, on_tool_call=None):
    config = read_config()
    history = sessions.setdefault(session_id, [{"role": "system", "content": SYSTEM_PROMPT}])
    now = datetime.now(LOCAL_TIMEZONE)
    weekdays = ["Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag", "Sonntag"]
    context = f"\n\nAktueller lokaler Zeitpunkt: {weekdays[now.weekday()]}, {now.strftime('%d.%m.%Y, %H:%M:%S')} ({LOCAL_TIMEZONE}). Standort: {LOCATION_NAME}."
    history[0]["content"] = SYSTEM_PROMPT + context
    history.append({"role": "user", "content": text})

    try:
        client = get_client(config)
        for _ in range(4):
            result = client.chat.completions.create(
                model=config["model"], messages=history, tools=TOOLS,
                tool_choice="auto", max_tokens=800
            )
            message = result.choices[0].message
            if not message.tool_calls:
                print(
                    f"TOOL-DEBUG: Modell={config.get('model')} "
                    f"finish_reason={result.choices[0].finish_reason} "
                    f"tool_calls=0 content={(message.content or '')[:500]!r}",
                    flush=True
                )
                answer = (message.content or "").strip()
                history.append({"role": "assistant", "content": answer})
                if len(history) > 25:
                    recent = history[-24:]
                    while recent and recent[0].get("role") != "user":
                        recent.pop(0)
                    history[:] = [history[0]] + recent
                return answer

            tool_names = [call.function.name for call in message.tool_calls]
            print(
                f"TOOL-DEBUG: Modell={config.get('model')} "
                f"tool_calls={tool_names}",
                flush=True
            )
            if on_tool_call:
                try:
                    on_tool_call(tool_names)
                except Exception as callback_error:
                    print(f"VOICE-JOB callback failed: {callback_error}", flush=True)
            history.append(message.model_dump(exclude_none=True))
            for call in message.tool_calls:
                try:
                    args = json.loads(call.function.arguments or "{}")
                    value = execute_tool(call.function.name, args)
                except Exception as tool_error:
                    value = {"error": f"Werkzeug {call.function.name} fehlgeschlagen: {str(tool_error)[:500]}"}
                history.append({
                    "role": "tool", "tool_call_id": call.id,
                    "content": json.dumps(value, ensure_ascii=False)
                })

        result = client.chat.completions.create(model=config["model"], messages=history, max_tokens=800)
        answer = (result.choices[0].message.content or "").strip()
        history.append({"role": "assistant", "content": answer})
        if len(history) > 25:
            recent = history[-24:]
            while recent and recent[0].get("role") != "user":
                recent.pop(0)
            history[:] = [history[0]] + recent
        return answer

    except Exception as error:
        while history and history[-1].get("role") != "assistant":
            history.pop()
        print(
            f"KI-FEHLER: Provider={config.get('provider')} Modell={config.get('model')} "
            f"Typ={type(error).__name__} Details={str(error)[:2000]}",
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



@app.post("/voice/jobs")
async def create_voice_job(
    file: UploadFile,
    background_tasks: BackgroundTasks,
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

    cleanup_voice_jobs()
    job_id = str(uuid.uuid4())
    session_id = session_id or str(uuid.uuid4())
    with voice_jobs_lock:
        if len(voice_jobs) >= MAX_VOICE_JOBS:
            raise HTTPException(status_code=503, detail="Zu viele laufende Sprachaufträge")
        first_sound = choose_wait_sound()
        voice_jobs[job_id] = {
            "status": "processing", "created_at": time.time(),
            "session_id": session_id, "wait_sounds": [
                {"sequence": 1, "name": first_sound,
                 "url": f"/voice/wait-sounds/{first_sound}"}
            ]
        }

    background_tasks.add_task(
        process_voice_job, job_id, audio_data, file.filename,
        file.content_type or "audio/wav", session_id
    )
    return {"job_id": job_id, "session_id": session_id, "status": "processing",
            "wait_sounds": voice_jobs[job_id]["wait_sounds"]}


@app.post("/voice/opus-stream")
async def create_opus_voice_job(
    request: Request,
    background_tasks: BackgroundTasks,
    session_id: str | None = None,
    _: str = Depends(admin_auth)
):
    """Receive length-prefixed 20 ms Opus packets as a streaming HTTP body."""
    content_type = request.headers.get("content-type", "").split(";", 1)[0].strip().lower()
    if content_type != "application/octet-stream":
        raise HTTPException(status_code=415, detail="Content-Type muss application/octet-stream sein")

    decoder = None
    received_bytes = 0
    frame_count = 0
    try:
        decoder = OpusStreamDecoder()
        async for chunk in request.stream():
            received_bytes += len(chunk)
            if received_bytes > 2 * 1024 * 1024:
                raise HTTPException(status_code=413, detail="Opus-Aufnahme ist zu groß")
            decoder.feed(chunk)
        decoder.finish()
        frame_count = decoder.frames_decoded
        audio_data = decoder.to_wav()
    except HTTPException:
        raise
    except (ValueError, RuntimeError) as error:
        raise HTTPException(status_code=400, detail=f"Ungültiger Opus-Stream: {error}")
    finally:
        if decoder is not None:
            decoder.close()

    cleanup_voice_jobs()
    job_id = str(uuid.uuid4())
    session_id = session_id or str(uuid.uuid4())
    with voice_jobs_lock:
        if len(voice_jobs) >= MAX_VOICE_JOBS:
            raise HTTPException(status_code=503, detail="Zu viele laufende Sprachaufträge")
        first_sound = choose_wait_sound()
        voice_jobs[job_id] = {
            "status": "processing", "created_at": time.time(),
            "session_id": session_id, "wait_sounds": [
                {"sequence": 1, "name": first_sound,
                 "url": f"/voice/wait-sounds/{first_sound}"}
            ]
        }

    print(
        f"OPUS-UPLOAD {job_id}: frames={frame_count} "
        f"pcm_bytes={len(audio_data) - 44} wire_bytes={received_bytes}",
        flush=True
    )
    background_tasks.add_task(
        process_voice_job, job_id, audio_data, "recording.wav",
        "audio/wav", session_id
    )
    return {
        "job_id": job_id, "session_id": session_id, "status": "processing",
        "wait_sounds": voice_jobs[job_id]["wait_sounds"]
    }

@app.get("/voice/jobs/{job_id}")
def get_voice_job(job_id: str, after: int = 0, _: str = Depends(admin_auth)):
    with voice_jobs_lock:
        job = voice_jobs.get(job_id)
        if not job:
            raise HTTPException(status_code=404, detail="Sprachauftrag nicht gefunden oder abgelaufen")
        events = [event for event in job["wait_sounds"] if event["sequence"] > after]
        return {"job_id": job_id, "status": job["status"],
                "wait_sounds": events, "last_sequence": len(job["wait_sounds"]),
                "error": job.get("error")}


@app.get("/voice/jobs/{job_id}/result")
def get_voice_job_result(job_id: str, _: str = Depends(admin_auth)):
    with voice_jobs_lock:
        job = voice_jobs.get(job_id)
        if not job:
            raise HTTPException(status_code=404, detail="Sprachauftrag nicht gefunden oder abgelaufen")
        if job["status"] == "processing":
            raise HTTPException(status_code=409, detail="Antwort wird noch verarbeitet")
        if job["status"] == "failed":
            raise HTTPException(status_code=502, detail=job.get("error", "Sprachauftrag fehlgeschlagen"))
        audio = job["audio"]
        headers = {
            "X-Session-ID": job["session_id"],
            "X-Transcript": " ".join(job["transcript"].split())[:500].encode("latin-1", "replace").decode("latin-1"),
            "X-Assistant-Reply": " ".join(job["answer"].split())[:500].encode("latin-1", "replace").decode("latin-1")
        }
    return Response(content=audio, media_type="audio/wav", headers=headers)



@app.get("/voice/jobs/{job_id}/result/stream")
def stream_voice_job_result(job_id: str, _: str = Depends(admin_auth)):
    # The complete WAV is synthesized on the server. Transfer it in small
    # chunks so the ESP32 can consume it incrementally without a full-size
    # response allocation. True live TTS streaming can replace this later.
    with voice_jobs_lock:
        job = voice_jobs.get(job_id)
        if not job:
            raise HTTPException(status_code=404, detail="Sprachauftrag nicht gefunden oder abgelaufen")
        if job["status"] == "processing":
            raise HTTPException(status_code=409, detail="Antwort wird noch verarbeitet")
        if job["status"] == "failed":
            raise HTTPException(status_code=502, detail=job.get("error", "Sprachauftrag fehlgeschlagen"))
        audio = job["audio"]
        headers = {
            "X-Session-ID": job["session_id"],
            "X-Transcript": " ".join(job["transcript"].split())[:500].encode("latin-1", "replace").decode("latin-1"),
            "X-Assistant-Reply": " ".join(job["answer"].split())[:500].encode("latin-1", "replace").decode("latin-1"),
            "Content-Length": str(len(audio))
        }

    def chunks():
        chunk_size = 4096
        for offset in range(0, len(audio), chunk_size):
            yield audio[offset:offset + chunk_size]

    return StreamingResponse(chunks(), media_type="audio/wav", headers=headers)


@app.get("/voice/jobs/{job_id}/result/opus-stream")
def stream_voice_job_result_opus(job_id: str, _: str = Depends(admin_auth)):
    """Return a length-prefixed Opus response; the ESP32 decodes while receiving."""
    with voice_jobs_lock:
        job = voice_jobs.get(job_id)
        if not job:
            raise HTTPException(status_code=404, detail="Sprachauftrag nicht gefunden oder abgelaufen")
        if job["status"] == "processing":
            raise HTTPException(status_code=409, detail="Antwort wird noch verarbeitet")
        if job["status"] == "failed":
            raise HTTPException(status_code=502, detail=job.get("error", "Sprachauftrag fehlgeschlagen"))
        audio = job["audio"]
        headers = {
            "X-Session-ID": job["session_id"],
            "X-Transcript": " ".join(job["transcript"].split())[:500].encode("latin-1", "replace").decode("latin-1"),
            "X-Assistant-Reply": " ".join(job["answer"].split())[:500].encode("latin-1", "replace").decode("latin-1")
        }

    try:
        opus_audio = encode_wav_to_opus_stream(audio)
    except Exception as error:
        print(f"OPUS-DOWNLINK {job_id}: encoding failed: {error}", flush=True)
        raise HTTPException(status_code=500, detail="Opus-Kodierung der Antwort fehlgeschlagen")

    print(
        f"OPUS-DOWNLINK {job_id}: wav_bytes={len(audio)} "
        f"opus_bytes={len(opus_audio)}",
        flush=True
    )
    headers["Content-Length"] = str(len(opus_audio))
    return Response(content=opus_audio, media_type="application/octet-stream", headers=headers)


@app.get("/voice/wait-sounds/{name}/opus-stream")
def get_wait_sound_opus(name: str, _: str = Depends(admin_auth)):
    if name not in WAIT_SOUND_TEXTS:
        raise HTTPException(status_code=404, detail="Unbekannter Warteklang")
    path = WAIT_AUDIO_DIR / f"{name}.wav"
    if not path.exists():
        try:
            WAIT_AUDIO_DIR.mkdir(parents=True, exist_ok=True)
            audio = synthesize(WAIT_SOUND_TEXTS[name])
            path.write_bytes(audio)
        except Exception as error:
            raise HTTPException(status_code=503, detail=f"Warteklang nicht verfügbar: {error}")
    try:
        wav_audio = path.read_bytes()
        opus_audio = encode_wav_to_opus_stream(wav_audio)
    except Exception as error:
        raise HTTPException(status_code=500, detail=f"Warteklang konnte nicht kodiert werden: {error}")
    return Response(
        content=opus_audio,
        media_type="application/octet-stream",
        headers={"Content-Length": str(len(opus_audio))}
    )

@app.get("/voice/wait-sounds/{name}")
def get_wait_sound(name: str, _: str = Depends(admin_auth)):
    if name not in WAIT_SOUND_TEXTS:
        raise HTTPException(status_code=404, detail="Unbekannter Warteklang")
    path = WAIT_AUDIO_DIR / f"{name}.wav"
    if not path.exists():
        # Lazy fallback covers the short startup window before background
        # pre-generation has completed.
        try:
            WAIT_AUDIO_DIR.mkdir(parents=True, exist_ok=True)
            audio = synthesize(WAIT_SOUND_TEXTS[name])
            path.write_bytes(audio)
        except Exception as error:
            raise HTTPException(status_code=503, detail=f"Warteklang nicht verfügbar: {error}")
    return FileResponse(path, media_type="audio/wav", filename=f"{name}.wav")


@app.on_event("startup")
def startup_wait_audio():
    # Generate missing prompts once and persist them on the gateway's /data volume.
    import threading as _threading
    _threading.Thread(target=ensure_wait_sounds, daemon=True).start()
