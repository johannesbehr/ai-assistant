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
