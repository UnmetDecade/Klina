import os
import numpy as np
import soundfile as sf
from kokoro import KPipeline

text = "你好，我是你的智能助手。系统已经就绪，随时可以为你服务。"
pipeline = KPipeline(lang_code="z", repo_id="hexgrad/Kokoro-82M-v1.1-zh")

for voice in ["zf_004", "zf_017", "zf_027"]:
    chunks = [audio for _, _, audio in pipeline(text, voice=voice, speed=1.0)]
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                       f"voice_{voice}.wav")
    sf.write(out, np.concatenate(chunks), 24000)
    print("saved", out)
