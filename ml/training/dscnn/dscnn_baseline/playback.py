"""Offline playback on the S3 half-second clock with silence around the recording."""
import numpy as np

RATE = 16000


def frames(audio):
    # Simulate a continuous microphone around a file playback. A half-second
    # lead and one-second tail give short chimes the actual 2-of-3 opportunity.
    padded = np.pad(audio, (RATE//2, RATE))
    return [padded[start:start+RATE] for start in range(0, len(padded)-RATE+1, RATE//2)]


def presence(scores, cuts=(190, 162)):
    winning = scores.argmax(axis=1)
    hits = (winning[:, None] == [0, 1]) & (scores[:, :2] >= cuts)
    h = np.pad(hits.astype(int), ((2, 0), (0, 0)))
    return h[:-2] + h[1:-1] + h[2:] >= 2
