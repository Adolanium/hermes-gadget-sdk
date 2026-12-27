"""Opus for speaker and microphone audio through the host's libopus (ctypes, no Python package).

Optional: without libopus the hub sends and takes PCM16. One encoder or decoder per stream; each
call turns one frame of mono PCM16 into one packet or back, and a packet is one binary audio frame.
"""

from __future__ import annotations

import ctypes
import ctypes.util
import logging
import sys
from typing import Optional

log = logging.getLogger(__name__)

APPLICATION_VOIP = 2048
SET_BITRATE_REQUEST = 4002
FRAME_MS = (2.5, 5, 10, 20, 40, 60)  # the frame durations Opus encodes
RATES = (8000, 12000, 16000, 24000, 48000)
MAX_PACKET = 1500
MAX_FRAME_MS = 120  # the most audio one packet can hold

_lib: Optional[ctypes.CDLL] = None
_tried = False


def _load() -> Optional[ctypes.CDLL]:
    global _lib, _tried
    if _tried:
        return _lib
    _tried = True
    # Homebrew's folders last: a standalone Python (Hermes's own) doesn't search them.
    names = (ctypes.util.find_library("opus"), "libopus.so.0", "libopus.dylib", "opus.dll")
    if sys.platform == "darwin":
        names += ("/opt/homebrew/lib/libopus.dylib", "/usr/local/lib/libopus.dylib")
    for name in names:
        if not name:
            continue
        try:
            lib = ctypes.CDLL(name)
        except OSError:
            continue
        lib.opus_encoder_create.restype = ctypes.c_void_p
        lib.opus_encoder_create.argtypes = [ctypes.c_int32, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
        lib.opus_encode.restype = ctypes.c_int32
        lib.opus_encode.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_int32]
        lib.opus_encoder_destroy.argtypes = [ctypes.c_void_p]
        lib.opus_decoder_create.restype = ctypes.c_void_p
        lib.opus_decoder_create.argtypes = [ctypes.c_int32, ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
        lib.opus_decode.restype = ctypes.c_int
        lib.opus_decode.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int32, ctypes.c_char_p, ctypes.c_int,
                                    ctypes.c_int]
        lib.opus_decoder_destroy.argtypes = [ctypes.c_void_p]
        # opus_encoder_ctl is variadic: declaring only the fixed arguments makes ctypes use
        # the variadic calling convention for the rest (it differs on Apple arm64).
        lib.opus_encoder_ctl.restype = ctypes.c_int
        lib.opus_encoder_ctl.argtypes = [ctypes.c_void_p, ctypes.c_int]
        _lib = lib
        break
    if _lib is None:
        log.info("libopus not found: gadgets send and get PCM16 audio")
    return _lib


def available() -> bool:
    return _load() is not None


class Encoder:
    """Mono VoIP encoder at ``rate`` aiming at ``bitrate`` bits per second."""

    def __init__(self, rate: int, bitrate: int):
        lib = _load()
        if lib is None:
            raise RuntimeError("libopus is not available")
        if rate not in RATES:
            raise ValueError(f"Opus cannot encode at {rate} Hz")
        err = ctypes.c_int(0)
        state = lib.opus_encoder_create(rate, 1, APPLICATION_VOIP, ctypes.byref(err))
        if err.value != 0 or not state:
            raise RuntimeError(f"opus_encoder_create failed ({err.value})")
        self._lib, self._state, self.rate = lib, state, rate
        # The variadic value goes with an explicit C type; a refused bitrate fails the stream,
        # so the hub falls back to PCM16 instead of sending at a bitrate nobody asked for.
        rc = lib.opus_encoder_ctl(state, SET_BITRATE_REQUEST, ctypes.c_int32(int(bitrate)))
        if rc != 0:
            self.close()
            raise ValueError(f"Opus refused bitrate {bitrate} ({rc})")
        self._out = ctypes.create_string_buffer(MAX_PACKET)

    def encode(self, pcm: bytes) -> bytes:
        """One frame of PCM16 (a duration in FRAME_MS) in, one packet out."""
        samples = len(pcm) // 2
        n = self._lib.opus_encode(self._state, pcm, samples, self._out, MAX_PACKET)
        if n < 0:
            raise RuntimeError(f"opus_encode failed ({n})")
        return self._out.raw[:n]

    def close(self) -> None:
        if self._state:
            self._lib.opus_encoder_destroy(self._state)
            self._state = None

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


class Decoder:
    """Mono decoder to PCM16 at ``rate``."""

    def __init__(self, rate: int):
        lib = _load()
        if lib is None:
            raise RuntimeError("libopus is not available")
        if rate not in RATES:
            raise ValueError(f"Opus cannot decode at {rate} Hz")
        err = ctypes.c_int(0)
        state = lib.opus_decoder_create(rate, 1, ctypes.byref(err))
        if err.value != 0 or not state:
            raise RuntimeError(f"opus_decoder_create failed ({err.value})")
        self._lib, self._state, self.rate = lib, state, rate
        self._max_samples = rate * MAX_FRAME_MS // 1000
        self._out = ctypes.create_string_buffer(self._max_samples * 2)

    def decode(self, packet: bytes) -> bytes:
        """One packet in, its PCM16 out. ValueError for a packet that is not Opus."""
        if not packet or len(packet) > MAX_PACKET:  # libopus takes an empty packet as a lost one
            raise ValueError(f"not an Opus packet ({len(packet)} bytes)")
        n = self._lib.opus_decode(self._state, packet, len(packet), self._out, self._max_samples, 0)
        if n < 0:
            raise ValueError(f"opus_decode failed ({n})")
        return self._out.raw[:n * 2]

    def close(self) -> None:
        if self._state:
            self._lib.opus_decoder_destroy(self._state)
            self._state = None

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass
