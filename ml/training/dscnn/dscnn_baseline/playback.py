"""Offline playback on the S3 half-second clock with silence around the recording."""
import numpy as np

RATE = 16000


def frames(audio):
    # Simulate a continuous microphone around a file playback. A half-second
    # lead and one-second tail allow windows that overlap the start and end.
    padded = np.pad(audio, (RATE//2, RATE))
    return [padded[start:start+RATE] for start in range(0, len(padded)-RATE+1, RATE//2)]


def presence(scores, cuts=(190, 162), required_hits=(2, 2), *, fire_requires_argmax=True, fire_window_ticks=3):
    if len(required_hits) != 2 or any(type(count) is not int or not 1 <= count <= 3 for count in required_hits):
        raise ValueError("required_hits must specify 1 to 3 windows per class")
    if type(fire_window_ticks) is not int or not required_hits[0] <= fire_window_ticks <= 3:
        raise ValueError("fire_window_ticks must be 1 to 3 and cover the required fire hits")
    winning = scores.argmax(axis=1)
    rank_ok = winning[:, None] == [0, 1]
    if not fire_requires_argmax:
        rank_ok[:, 0] = True
    hits = rank_ok & (scores[:, :2] >= cuts) & (scores[:, :2] > 0)
    h = np.pad(hits.astype(int), ((2, 0), (0, 0)))
    fire_hits = sum(h[start:start + len(scores), 0] for start in range(3 - fire_window_ticks, 3))
    bell_hits = h[:-2, 1] + h[1:-1, 1] + h[2:, 1]
    return np.column_stack((fire_hits, bell_hits)) >= required_hits
