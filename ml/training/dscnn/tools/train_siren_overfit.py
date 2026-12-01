"""Fit the narrow S3 DS-CNN to the private domestic siren release on CPU.

Pass the private dataset checkout, the previous domestic input raw/ directory
(for its five supplemental chimes), and an empty output directory.
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

os.environ.update(CUDA_VISIBLE_DEVICES="-1", TF_USE_LEGACY_KERAS="1")
import numpy as np
import tensorflow as tf
import tf_keras as keras
from tensorflow.python.framework.convert_to_constants import convert_variables_to_constants_v2

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from dscnn_baseline.playback import frames, presence
from dscnn_baseline.frontend import LogMel, quantize
from pursuit.stage2_student_model import build

OLD = ROOT.parents[1] / "models/domestic_overfit_20261119"
CLASSES = ["fire_alarm", "doorbell", "other"]
WIDTHS = (24, 40, 48, 72, 96, 96)
RATE = 16000


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def dump(path, value):
    path.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n")


def pcm(path):
    raw = subprocess.check_output(["ffmpeg", "-v", "error", "-i", str(path),
                                   "-ac", "1", "-ar", str(RATE), "-f", "s16le", "-"])
    return np.frombuffer(raw, dtype="<i2")


def read_data(dataset, legacy):
    release = dataset / "data/domestic_siren_20261201/recordings.json"
    for record in json.loads(release.read_text()):
        path = (dataset if record["location"] == "dataset" else legacy) / record["file"]
        if digest(path) != record["sha256"]:
            raise ValueError(f"Recording changed: {record['id']}")
        signal = pcm(path)
        end = None if record["end"] is None else round(record["end"] * RATE)
        yield record, signal[round(record["start"] * RATE):end], signal


def prepare(data, teacher, front):
    rng = np.random.default_rng(20261201)
    pools = [defaultdict(list) for _ in CLASSES]
    for rec, audio, _ in data:
        if rec["role"] == "control":
            continue
        label = CLASSES.index(rec["label"])
        group = rec["group"]
        if rec["role"] == "cycle":
            # Preserve one-second evidence for the S3. Use different phases of
            # a single short cycle, and retain natural contiguous clips too.
            if len(audio) < RATE:
                wave = np.tile(audio, 2 + RATE//len(audio))
                starts = np.linspace(0, len(audio)-1, 4, dtype=int)
            else:
                wave = audio
                starts = np.linspace(0, len(audio)-RATE, 12, dtype=int)
            candidates = [wave[i:i+RATE] for i in starts]
        elif rec["id"] == "kr-home-db-20261201":
            candidates = frames(audio)[:-1] + [audio[:RATE], audio[-RATE:]]
        else:
            stride = RATE//4 if label == 0 else RATE//2
            candidates = [audio[i:i+RATE] for i in range(0, len(audio)-RATE+1, stride)]
            if not candidates:
                candidates = [np.pad(audio, (0, RATE-len(audio)))]
            if label == 1:
                candidates += frames(audio)[:-1]
                loudness = np.array([np.mean((c.astype(float)/32768)**2) for c in candidates])
                valid = loudness > max(loudness.max() * .001, 1e-8)
                candidates = [c for c, ok in zip(candidates, valid) if ok]
                if not candidates:
                    raise ValueError(f"No active bell window: {rec['id']}")
                scores = teacher(np.stack([front(c) for c in candidates]), training=False).numpy()[:, 1]
                keep = np.argsort(scores)[-min(12, len(candidates)):]
                candidates = [candidates[i] for i in keep]
        for chunk in candidates:
            for gain in (1., .50, .20):
                x = np.clip(np.rint(chunk.astype(float)*gain), -32768, 32767).astype(np.int16)
                pools[label][group].append(front(x))
    for std in (0, 2, 20, 100, 500, 1500):
        for _ in range(4):
            pools[2]["synthetic_room"].append(front(rng.normal(0, std, RATE).astype(np.int16)))
    return [{g: np.stack(xs) for g, xs in d.items()} for d in pools]


def warm_start(model, teacher):
    """Select the same teacher channels through depthwise, BN and readout."""
    previous = np.array([0])
    for i, (conv, bn) in enumerate([("stem_conv", "stem_bn")] +
                                    [(f"pw_{j}", f"pw_bn_{j}") for j in range(6)]):
        if i:
            dw = f"dw_{i-1}"
            kernel, = teacher.get_layer(dw).get_weights()
            model.get_layer(dw).set_weights([kernel[:, :, previous, :]])
            dw_bn = f"dw_bn_{i-1}"
            model.get_layer(dw_bn).set_weights([w[previous] for w in teacher.get_layer(dw_bn).get_weights()])
        kernel, = teacher.get_layer(conv).get_weights()
        width = model.get_layer(conv).filters
        importance = np.abs(teacher.get_layer(bn).get_weights()[0])
        selected = np.sort(np.argsort(importance)[-width:])
        model.get_layer(conv).set_weights([kernel[:, :, previous, :][:, :, :, selected]])
        model.get_layer(bn).set_weights([w[selected] for w in teacher.get_layer(bn).get_weights()])
        previous = selected
    kernel, bias = teacher.get_layer("class_logits").get_weights()
    head = kernel.reshape(-1, teacher.get_layer("pw_5").filters, 3)
    model.get_layer("class_logits").set_weights([head[:, previous].reshape(-1, 3), bias])


def batch(pools, rng, per_class):
    xs, ys = [], []
    for label, groups in enumerate(pools):
        names = list(groups)
        for group in rng.choice(names, per_class):
            pool = groups[group]
            xs.append(pool[rng.integers(len(pool))])
            ys.append(label)
    return np.stack(xs), np.array(ys)


def convert(model, representative):
    @tf.function(input_signature=[tf.TensorSpec([1, 98, 40, 1], tf.float32)])
    def infer(x):
        return model(x, training=False)
    frozen = convert_variables_to_constants_v2(infer.get_concrete_function())
    converter = tf.lite.TFLiteConverter.from_concrete_functions([frozen])
    converter.optimizations = [tf.lite.Optimize.DEFAULT]
    converter.target_spec.supported_ops = [tf.lite.OpsSet.TFLITE_BUILTINS_INT8]
    converter.inference_input_type = converter.inference_output_type = tf.int8
    converter.representative_dataset = lambda: ([x[None]] for x in representative)
    return converter.convert()


def classify(interpreter, features):
    inp, = interpreter.get_input_details()
    out, = interpreter.get_output_details()
    scores = []
    for x in features:
        interpreter.set_tensor(inp["index"], quantize(x[None], *inp["quantization"]))
        interpreter.invoke()
        scores.append(interpreter.get_tensor(out["index"])[0].astype(int) + 128)
    return np.stack(scores)


def load_int8(path):
    runtime = tf.lite.Interpreter(model_path=str(path), num_threads=1,
        experimental_op_resolver_type=tf.lite.experimental.OpResolverType.BUILTIN_WITHOUT_DEFAULT_DELEGATES)
    runtime.allocate_tensors()
    return runtime


def write_contract(output):
    """Describe the trained bundle for the existing PC predictor and both S3 builds."""
    report = json.loads((output / "esp32s3/conversion_report.json").read_text())
    frontend = json.loads((OLD / "model_metadata.json").read_text())["frontend_sha256"]
    dump(output / "model_metadata.json", dict(
        name="domestic_siren_20261201", labels={label: i for i, label in enumerate(CLASSES)},
        frontend_sha256=frontend, pipeline_only=False, calibration_role="train",
        int8_model="esp32s3/model_int8.tflite", model_sha256=report["source_checkpoint_sha256"],
        board_tested=False))
    dump(output / "decision_policy.json", dict(
        kind="s3_two_of_three", integer_cuts=[190, 162], hop_samples=8000, window_samples=16000))
    files = ["classifier.keras", "decision_policy.json", "model_metadata.json",
             "esp32s3/model_int8.tflite", "esp32s3/conversion_report.json", "training.json", "evaluation.json"]
    dump(output / "release_manifest.json", {"files": {f: digest(output / f) for f in files}})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("dataset", "legacy", "out"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--steps", type=int, default=300)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    sub = args.out / "esp32s3"
    sub.mkdir()
    front = LogMel()
    data = list(read_data(args.dataset, args.legacy))
    teacher = keras.models.load_model(OLD / "classifier.keras", compile=False)
    pools = prepare(data, teacher, front)
    model = build(keras, seed=20261201, stem_width=24, widths=WIDTHS)
    warm_start(model, teacher)
    model.compile(optimizer=keras.optimizers.Adam(.0005), loss="sparse_categorical_crossentropy",
                  metrics=["accuracy"])
    rng = np.random.default_rng(20261201)
    history = []
    for step in range(1, args.steps+1):
        x, y = batch(pools, rng, 12)
        loss, acc = model.train_on_batch(x, y)
        if step % 25 == 0:
            print(step, loss, acc, flush=True)
            history.append(dict(step=step, batch_loss=loss, batch_accuracy=acc))
    checkpoint = keras.models.clone_model(model)
    checkpoint.set_weights(model.get_weights())
    checkpoint.save(args.out / "classifier.keras")
    model = keras.models.load_model(args.out / "classifier.keras", compile=False)
    representatives = [x for groups in pools for xs in groups.values() for x in xs[::max(1,len(xs)//12)]]
    path = sub / "model_int8.tflite"
    path.write_bytes(convert(model, representatives))
    new, old = load_int8(path), load_int8(OLD / "esp32s3/model_int8.tflite")
    inp, = new.get_input_details()
    out, = new.get_output_details()
    ops = sorted({op["op_name"] for op in new._get_ops_details()})
    expected = {"CONV_2D","DEPTHWISE_CONV_2D","AVERAGE_POOL_2D","RESHAPE","FULLY_CONNECTED","SOFTMAX"}
    if (set(ops) != expected or inp["shape"].tolist() != [1,98,40,1] or out["shape"].tolist() != [1,3]
        or inp["dtype"] != np.int8 or out["dtype"] != np.int8 or out["quantization"] != (1/256, -128)):
        raise ValueError("S3 tensor or operator contract changed")
    results = []
    for rec, audio, original in data:
        if rec["role"] == "cycle":
            continue
        signals = [("region", audio)]
        if rec["id"] == "kr-home-db-20261201" or rec["label"] == "fire_alarm":
            signals.append(("whole", original))
        for scope, sig in signals:
            x = np.stack([front(c) for c in frames(sig)])
            ref = model(x, training=False).numpy()
            result = dict(id=rec["id"], label=rec["label"], role=rec["role"], scope=scope, windows=len(x))
            for name, runtime in (("new",new),("previous_domestic",old)):
                scores = classify(runtime, x)
                p = presence(scores)
                result[name] = dict(fire=bool(p[:,0].any()), bell=bool(p[:,1].any()))
                if name == "new":
                    result["float_int8_same_top1"] = int((scores.argmax(1)==ref.argmax(1)).sum())
                    result["first_present_end_s"] = [round((np.flatnonzero(k)[0]+1)*.5, 3) if k.any() else None for k in p.T]
            results.append(result)
    dump(args.out/"evaluation.json",results)
    dump(args.out/"training.json",dict(steps=args.steps,batch_size=36,history=history,
         warm_start_sha256=digest(OLD/"classifier.keras"),seed=20261201,
         feature_counts=[{k:len(v) for k,v in groups.items()} for groups in pools],
         dataset_manifest_sha256=digest(args.dataset/"data/domestic_siren_20261201/recordings.json")))
    dump(sub/"conversion_report.json",dict(source_checkpoint_sha256=digest(args.out/"classifier.keras"),
         tflite_sha256=digest(path),tflite_bytes=path.stat().st_size,ops=ops,input_quantization=inp["quantization"],
         output_quantization=out["quantization"],integer_cuts=[190,162],calibration_windows=len(representatives),
         tensorflow=tf.__version__,parameters=model.count_params(),board_tested=False))
    write_contract(args.out)
    print([(r["id"],r["scope"],r["new"]) for r in results], flush=True)


if __name__ == "__main__":
    main()
