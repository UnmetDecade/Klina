"""Long-lived Kokoro synthesis worker.

The desktop used to start a fresh Python process for every reply, so each
answer paid the import/model cost again (several seconds). This worker loads
the pipeline once and answers one JSON request per line on stdin:

    {"text": "...", "wav": "/tmp/x.wav", "voice": "zf_001"}
    {"ok": true, "seconds": 3.2}
    {"ok": false, "error": "..."}

The protocol uses a private copy of stdout; library output (model loading,
warnings) is redirected to stderr so it cannot corrupt the protocol.
"""

import os
import sys

# 默认使用 Hugging Face 官方源；网络受限时由用户显式设置 HF_ENDPOINT。

_response = os.fdopen(os.dup(1), "w", encoding="utf-8", buffering=1)
os.dup2(2, 1)

import json  # noqa: E402

import numpy as np  # noqa: E402
import soundfile as sf  # noqa: E402
from kokoro import KPipeline  # noqa: E402

import chunking  # noqa: E402

_pipeline = None
_default_voice = sys.argv[1] if len(sys.argv) > 1 else os.environ.get(
    "KOKORO_VOICE", "zf_001")


def _pipeline_instance():
    global _pipeline
    if _pipeline is None:
        _pipeline = KPipeline(
            lang_code="z", repo_id="hexgrad/Kokoro-82M-v1.1-zh")
    return _pipeline


def _speed():
    try:
        return max(0.7, min(1.3, float(os.environ.get("KLINA_TTS_SPEED", "0.95"))))
    except ValueError:
        return 0.95


def synthesize(text, wav, voice):
    # Kokoro's Chinese chunker only splits on ASCII punctuation and silently
    # truncates anything past 510 phonemes (~170 characters), so the end of a
    # long reply was simply never spoken. Split on Chinese sentence marks
    # first, synthesize each part, and join with real pauses: a breath after a
    # sentence, a shorter one after a comma clause.
    speed = _speed()
    pieces = []
    for part, pause_seconds in chunking.split_with_pauses(text):
        produced = [audio for _, _, audio in
                    _pipeline_instance()(part, voice=voice, speed=speed)]
        if not produced:
            continue
        audio = produced[0] if len(produced) == 1 else np.concatenate(produced)
        pieces.append(audio)
        if pause_seconds > 0.0:
            pieces.append(np.zeros(int(pause_seconds * 24000),
                                   dtype=np.float32))
    if not pieces:
        raise RuntimeError("Kokoro produced no audio")
    samples = np.concatenate(pieces)
    sf.write(wav, samples, 24000)
    return len(samples) / 24000.0


def main():
    # Load the pipeline before serving. The desktop pre-warms this worker at
    # start-up, so the first spoken reply does not wait several seconds for
    # the model while the user is already listening.
    try:
        _pipeline_instance()
    except Exception as error:  # a later request retries the load
        print("warm-up failed:", error, file=sys.stderr)

    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            request = json.loads(line)
            seconds = synthesize(
                request["text"], request["wav"],
                request.get("voice") or _default_voice)
            reply = {"ok": True, "seconds": round(seconds, 3)}
        except Exception as error:  # keep serving after a bad request
            reply = {"ok": False, "error": str(error)}
        _response.write(json.dumps(reply) + "\n")
        _response.flush()


if __name__ == "__main__":
    main()
