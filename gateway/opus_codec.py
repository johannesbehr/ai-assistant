import ctypes
import ctypes.util
import io
import wave


SAMPLE_RATE = 16000
CHANNELS = 1
SAMPLES_PER_PACKET = 320  # 20 ms at 16 kHz
MAX_PACKET_BYTES = 1275
MAX_DECODED_SAMPLES = 30 * SAMPLE_RATE


class OpusStreamDecoder:
    """Incrementally decodes [2-byte big-endian length][Opus packet] records."""

    def __init__(self):
        library_name = ctypes.util.find_library("opus") or "libopus.so.0"
        self._lib = ctypes.CDLL(library_name)

        self._lib.opus_decoder_create.argtypes = [
            ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int)
        ]
        self._lib.opus_decoder_create.restype = ctypes.c_void_p
        self._lib.opus_decode.argtypes = [
            ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int,
            ctypes.POINTER(ctypes.c_int16), ctypes.c_int, ctypes.c_int
        ]
        self._lib.opus_decode.restype = ctypes.c_int
        self._lib.opus_decoder_destroy.argtypes = [ctypes.c_void_p]
        self._lib.opus_decoder_destroy.restype = None

        error = ctypes.c_int()
        self._decoder = self._lib.opus_decoder_create(
            SAMPLE_RATE, CHANNELS, ctypes.byref(error)
        )
        if not self._decoder or error.value != 0:
            raise RuntimeError(f"Could not create Opus decoder: {error.value}")

        self._pending = bytearray()
        self._pcm = bytearray()
        self.frames_decoded = 0
        self.closed = False

    def feed(self, data: bytes):
        if self.closed:
            raise RuntimeError("Decoder is already closed")
        self._pending.extend(data)

        while len(self._pending) >= 2:
            packet_length = int.from_bytes(self._pending[:2], "big")
            if packet_length < 1 or packet_length > MAX_PACKET_BYTES:
                raise ValueError(f"Invalid Opus packet length: {packet_length}")
            if len(self._pending) < packet_length + 2:
                break

            packet = bytes(self._pending[2:packet_length + 2])
            del self._pending[:packet_length + 2]

            output = (ctypes.c_int16 * 1920)()
            packet_buffer = ctypes.create_string_buffer(packet)
            decoded = self._lib.opus_decode(
                self._decoder, packet_buffer, packet_length,
                output, 1920, 0
            )
            if decoded != SAMPLES_PER_PACKET:
                raise ValueError(
                    f"Unexpected Opus frame duration: {decoded} samples"
                )

            if (self.frames_decoded + 1) * decoded > MAX_DECODED_SAMPLES:
                raise ValueError("Opus stream exceeds 30 seconds")
            self._pcm.extend(ctypes.string_at(
                ctypes.addressof(output), decoded * ctypes.sizeof(ctypes.c_int16)
            ))
            self.frames_decoded += 1

    def finish(self):
        if self._pending:
            raise ValueError("Incomplete Opus packet at end of upload")
        if self.frames_decoded == 0:
            raise ValueError("Opus stream contains no audio packets")

    def to_wav(self) -> bytes:
        output = io.BytesIO()
        with wave.open(output, "wb") as wav:
            wav.setnchannels(CHANNELS)
            wav.setsampwidth(2)
            wav.setframerate(SAMPLE_RATE)
            wav.writeframes(self._pcm)
        return output.getvalue()

    def close(self):
        if not self.closed:
            self._lib.opus_decoder_destroy(self._decoder)
            self._decoder = None
            self.closed = True


class OpusStreamEncoder:
    """Encodes mono 16 kHz PCM into length-prefixed 20 ms Opus packets."""

    def __init__(self, bitrate=24000):
        library_name = ctypes.util.find_library("opus") or "libopus.so.0"
        self._lib = ctypes.CDLL(library_name)
        self._lib.opus_encoder_create.argtypes = [
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int)
        ]
        self._lib.opus_encoder_create.restype = ctypes.c_void_p
        self._lib.opus_encode.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(ctypes.c_int16), ctypes.c_int,
            ctypes.c_void_p, ctypes.c_int
        ]
        self._lib.opus_encode.restype = ctypes.c_int
        # The function is variadic; declare the fixed pointer and request
        # arguments so ctypes does not truncate the encoder pointer.
        self._lib.opus_encoder_ctl.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self._lib.opus_encoder_ctl.restype = ctypes.c_int
        self._lib.opus_encoder_destroy.argtypes = [ctypes.c_void_p]
        self._lib.opus_encoder_destroy.restype = None

        error = ctypes.c_int()
        # OPUS_APPLICATION_VOIP = 2048
        self._encoder = self._lib.opus_encoder_create(
            SAMPLE_RATE, CHANNELS, 2048, ctypes.byref(error)
        )
        if not self._encoder or error.value != 0:
            raise RuntimeError(f"Could not create Opus encoder: {error.value}")
        self.closed = False
        # OPUS_SET_BITRATE_REQUEST = 4002
        if self._lib.opus_encoder_ctl(self._encoder, 4002, ctypes.c_int(bitrate)) != 0:
            self.close()
            raise RuntimeError("Could not configure Opus bitrate")

    def encode_frame(self, pcm):
        if self.closed or len(pcm) != SAMPLES_PER_PACKET:
            raise ValueError("Invalid Opus encoder frame")
        samples = (ctypes.c_int16 * SAMPLES_PER_PACKET)(*pcm)
        packet = ctypes.create_string_buffer(MAX_PACKET_BYTES)
        size = self._lib.opus_encode(
            self._encoder, samples, SAMPLES_PER_PACKET,
            packet, MAX_PACKET_BYTES
        )
        if size < 1:
            raise RuntimeError(f"Opus encoding failed: {size}")
        return size.to_bytes(2, "big") + packet.raw[:size]

    def close(self):
        if not self.closed:
            self._lib.opus_encoder_destroy(self._encoder)
            self._encoder = None
            self.closed = True


def encode_wav_to_opus_stream(audio_data: bytes) -> bytes:
    """Convert a Piper WAV response to framed mono 16 kHz Opus."""
    import struct

    with wave.open(io.BytesIO(audio_data), "rb") as wav:
        channels = wav.getnchannels()
        sample_width = wav.getsampwidth()
        sample_rate = wav.getframerate()
        if sample_width != 2 or channels not in (1, 2) or sample_rate <= 0:
            raise ValueError("Piper WAV must be 16-bit mono or stereo with a valid sample rate")
        raw = wav.readframes(wav.getnframes())

    total_frames = len(raw) // (sample_width * channels)
    if total_frames == 0:
        raise ValueError("Piper WAV contains no audio")

    source = struct.unpack("<" + "h" * (total_frames * channels), raw)
    mono = []
    for i in range(total_frames):
        if channels == 1:
            mono.append(source[i])
        else:
            mono.append((source[i * 2] + source[i * 2 + 1]) // 2)

    output_samples = max(1, round(total_frames * SAMPLE_RATE / sample_rate))
    resampled = []
    for i in range(output_samples):
        position = i * sample_rate / SAMPLE_RATE
        left = min(int(position), total_frames - 1)
        right = min(left + 1, total_frames - 1)
        fraction = position - left
        resampled.append(int(mono[left] * (1.0 - fraction) + mono[right] * fraction))

    encoder = OpusStreamEncoder()
    result = bytearray()
    try:
        for offset in range(0, len(resampled), SAMPLES_PER_PACKET):
            frame = resampled[offset:offset + SAMPLES_PER_PACKET]
            if len(frame) < SAMPLES_PER_PACKET:
                frame.extend([0] * (SAMPLES_PER_PACKET - len(frame)))
            result.extend(encoder.encode_frame(frame))
    finally:
        encoder.close()
    return bytes(result)
