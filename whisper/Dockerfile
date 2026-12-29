FROM python:3.11-slim-bookworm

ENV PYTHONUNBUFFERED=1
ENV HF_HOME=/models

RUN apt-get update \
    && apt-get install -y --no-install-recommends libgomp1 ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

RUN pip install --no-cache-dir \
    faster-whisper==1.1.1 \
    requests \
    fastapi==0.115.12 \
    uvicorn==0.34.2 \
    python-multipart==0.0.20

COPY main.py /app/main.py

EXPOSE 8000

CMD ["uvicorn", "main:app", "--host", "0.0.0.0", "--port", "8000"]
