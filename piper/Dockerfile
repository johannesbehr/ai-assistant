FROM python:3.11-slim-bookworm

ENV PYTHONUNBUFFERED=1
ENV PIPER_DATA_DIR=/data

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
       ca-certificates \
       libgomp1 \
    && rm -rf /var/lib/apt/lists/*

RUN pip install --no-cache-dir "piper-tts[http]==1.9.2"

WORKDIR /app

EXPOSE 5000

CMD ["python3", "-m", "piper_tts.http_server", \
     "-m", "/data/de_DE-thorsten_cc0-medium.onnx", \
     "--data-dir", "/data", \
     "--host", "0.0.0.0", \
     "--port", "5000"]
