"""Sentence-aware text splitting for the Kokoro Chinese pipeline.

Kokoro's own non-English chunker only recognises ASCII punctuation, so a
Chinese paragraph becomes one chunk; any chunk longer than 510 phonemes is
silently truncated (about 170 Chinese characters). Splitting here keeps every
synthesis request far below that limit and gives us a place to insert the
inter-sentence pauses Kokoro's concatenation drops.

The desktop concatenates the returned parts with `pause_after` seconds of
silence. A sentence ends with a longer breath than a comma clause, which is
what keeps a long answer from sounding like one accelerating run-on.
"""

import re

SENTENCE = re.compile(r'(?<=[。！？；!?;\n])')
COMMA = re.compile(r'(?<=[，、,；;])')

DEFAULT_MAX_CHARS = 120

# Seconds of silence after a part, keyed by why the part ended. The last part
# of a reply gets a short tail so a player that stops on the final frame does
# not clip the final syllable.
SENTENCE_PAUSE = 0.32
CLAUSE_PAUSE = 0.13
TAIL_PAUSE = 0.18


def split_text(text, max_chars=DEFAULT_MAX_CHARS):
    """Split into sentence-sized parts, then at commas if a sentence is long.

    Never returns an empty list; whitespace-only input comes back as itself.
    """
    parts = [part.strip() for part in SENTENCE.split(text) if part.strip()]
    if not parts:
        parts = [text.strip()] if text.strip() else [""]
    out = []
    for part in parts:
        if len(part) <= max_chars:
            out.append(part)
            continue
        buffer = ""
        for piece in COMMA.split(part):
            if buffer and len(buffer) + len(piece) > max_chars:
                out.append(buffer)
                buffer = ""
            buffer += piece
        if buffer.strip():
            out.append(buffer.strip())
    return out or parts


def pause_after(part):
    """Seconds of silence that should follow one synthesized part."""
    stripped = part.rstrip()
    if not stripped:
        return 0.0
    if stripped[-1] in "。！？!?；;\n":
        return SENTENCE_PAUSE
    if stripped[-1] in "，、,：:":
        return CLAUSE_PAUSE
    return CLAUSE_PAUSE


def split_with_pauses(text, max_chars=DEFAULT_MAX_CHARS, tail=TAIL_PAUSE):
    """[(part, seconds_of_silence_after_part), ...] for one reply.

    The final part always gets `tail` seconds instead of its punctuation
    pause, so the clip ends on a clean tail rather than a hard cut.
    """
    parts = split_text(text, max_chars)
    out = [(part, pause_after(part)) for part in parts]
    if out:
        out[-1] = (out[-1][0], tail)
    return out
