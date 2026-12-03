import os
import sys

# 默认使用 Hugging Face 官方源；网络受限时由用户显式设置 HF_ENDPOINT。

import numpy as np
import soundfile as sf
from kokoro import KPipeline

import chunking

text = sys.argv[1] if len(sys.argv) > 1 else "你好，我是你的智能助手。系统已经准备就绪，随时可以为你服务。"
out = sys.argv[2] if len(sys.argv) > 2 else "sample.wav"
voice = sys.argv[3] if len(sys.argv) > 3 else os.environ.get("KOKORO_VOICE", "zf_001")

pipeline = KPipeline(lang_code="z", repo_id="hexgrad/Kokoro-82M-v1.1-zh")
try:
    speed = max(0.7, min(1.3, float(os.environ.get("KLINA_TTS_SPEED", "0.95"))))
except ValueError:
    speed = 0.95
pieces = []
for part, pause_seconds in chunking.split_with_pauses(text):
    produced = [audio for _, _, audio in
                pipeline(part, voice=voice, speed=speed)]
    if produced:
        pieces.append(produced[0] if len(produced) == 1
                      else np.concatenate(produced))
        if pause_seconds > 0.0:
            pieces.append(np.zeros(int(pause_seconds * 24000),
                                   dtype=np.float32))
samples = np.concatenate(pieces)
sf.write(out, samples, 24000)
print("saved", out, "voice", voice, "seconds", len(samples) / 24000.0)
