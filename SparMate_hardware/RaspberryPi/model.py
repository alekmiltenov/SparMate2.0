"""
model.py
========
GuardNet: the PyTorch port of the brain.js NeuralNetwork from the original
boxing-guard tracker. Same I/O contract:

    input  : 22-dim vector = 11 keypoints x {x, y} in the fixed order from
             pose_detector.FEATURE_ORDER
    output : 7 probabilities in [0, 1] for
             [leftElbow, rightElbow, leftWrist, rightWrist, leftHip, rightHip, head]

Topology mirrors brain.js defaults (single hidden layer, sigmoid output).
Training uses BCEWithLogitsLoss with pos_weight to handle class imbalance
and horizontal-flip augmentation (the same L/R symmetry the southpaw toggle
exploits at inference time) to double the effective dataset.

CLI:
    python model.py --data trainingdata.json --out guard_net.pt

Library use:
    from model import load, predict
    net = load("guard_net.pt")
    probs = predict(net, feature_vector)    # -> {"leftElbow": 0.87, ...}
"""
from __future__ import annotations

import argparse
import json
import logging
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn
import torch.optim as optim

log = logging.getLogger(__name__)

# ---------------------------------------------------------------------------
# Schema -- must match pose_detector.FEATURE_ORDER
# ---------------------------------------------------------------------------

FEATURE_ORDER = [
    "leftElbow",  "rightElbow",
    "leftWrist",  "rightWrist",
    "leftHip",    "rightHip",
    "leftEar",    "rightEar",
    "leftJaw",    "rightJaw",
    "headCenter",
]
FEATURE_KEYS = [f"{n}_{axis}" for n in FEATURE_ORDER for axis in ("x", "y")]
OUTPUT_KEYS  = [
    "leftElbow", "rightElbow", "leftWrist", "rightWrist",
    "leftHip",   "rightHip",   "head",
]

INPUT_DIM  = len(FEATURE_KEYS)   # 22
OUTPUT_DIM = len(OUTPUT_KEYS)    # 7

# Pairs that swap under a horizontal mirror. Used for both data augmentation
# (training) and the southpaw toggle (inference, handled in pose_detector).
PAIRED_INPUTS = [
    ("leftElbow_x", "rightElbow_x"), ("leftElbow_y", "rightElbow_y"),
    ("leftWrist_x", "rightWrist_x"), ("leftWrist_y", "rightWrist_y"),
    ("leftHip_x",   "rightHip_x"),   ("leftHip_y",   "rightHip_y"),
    ("leftEar_x",   "rightEar_x"),   ("leftEar_y",   "rightEar_y"),
    ("leftJaw_x",   "rightJaw_x"),   ("leftJaw_y",   "rightJaw_y"),
]
PAIRED_OUTPUTS = [
    ("leftElbow", "rightElbow"),
    ("leftWrist", "rightWrist"),
    ("leftHip",   "rightHip"),
]


# ---------------------------------------------------------------------------
# Model
# ---------------------------------------------------------------------------

class GuardNet(nn.Module):
    """Single hidden layer feed-forward. Sigmoid applied in `predict`, not here,
    so loss can use BCEWithLogitsLoss for numerical stability."""

    def __init__(self, hidden: int = 12):
        super().__init__()
        self.hidden = hidden
        self.net = nn.Sequential(
            nn.Linear(INPUT_DIM, hidden),
            nn.Sigmoid(),                 # matches brain.js default activation
            nn.Linear(hidden, OUTPUT_DIM),
        )

    def forward(self, x):
        return self.net(x)  # logits


# ---------------------------------------------------------------------------
# Data loading + augmentation
# ---------------------------------------------------------------------------

def load_samples(data_path: str) -> list:
    with open(data_path) as f:
        return json.load(f)


def augment_mirror(samples: list) -> list:
    """For each sample, add a horizontally-mirrored version with swapped L/R.
    Teaches the net that handedness is symmetric without collecting new data."""
    augmented = []
    for s in samples:
        flipped_in = {k: (-v if k.endswith("_x") else v) for k, v in s["input"].items()}
        for a, b in PAIRED_INPUTS:
            if a in flipped_in and b in flipped_in:
                flipped_in[a], flipped_in[b] = flipped_in[b], flipped_in[a]
        flipped_out = dict(s["output"])
        for a, b in PAIRED_OUTPUTS:
            flipped_out[a], flipped_out[b] = flipped_out[b], flipped_out[a]
        augmented.append({"input": flipped_in, "output": flipped_out})
    return samples + augmented


def samples_to_tensors(samples: list) -> tuple[torch.Tensor, torch.Tensor]:
    X = np.zeros((len(samples), INPUT_DIM), dtype=np.float32)
    Y = np.zeros((len(samples), OUTPUT_DIM), dtype=np.float32)
    for i, s in enumerate(samples):
        for j, k in enumerate(FEATURE_KEYS):
            X[i, j] = s["input"].get(k, 0.0)
        for j, k in enumerate(OUTPUT_KEYS):
            Y[i, j] = s["output"].get(k, 0.0)
    return torch.from_numpy(X), torch.from_numpy(Y)


# ---------------------------------------------------------------------------
# Training
# ---------------------------------------------------------------------------

def train(
    data_path: str,
    out_path: str = "guard_net.pt",
    epochs: int = 3000,
    hidden: int = 12,
    lr: float = 3e-3,
    weight_decay: float = 1e-4,
    batch_size: int = 32,
    val_split: float = 0.15,
    augment: bool = True,
    seed: int = 42,
):
    torch.manual_seed(seed)
    np.random.seed(seed)

    samples = load_samples(data_path)
    log.info("Loaded %d raw samples from %s", len(samples), data_path)

    if augment:
        samples = augment_mirror(samples)
        log.info("Augmented to %d samples (horizontal flip)", len(samples))

    X, Y = samples_to_tensors(samples)

    # Train / val split
    idx = np.arange(len(X))
    np.random.shuffle(idx)
    n_val = max(1, int(len(idx) * val_split))
    val_idx, tr_idx = idx[:n_val], idx[n_val:]
    X_tr, Y_tr = X[tr_idx], Y[tr_idx]
    X_val, Y_val = X[val_idx], Y[val_idx]
    log.info("Train=%d  Val=%d", len(X_tr), len(X_val))

    net = GuardNet(hidden=hidden)

    # Class-imbalance-aware loss (hip/head labels are ~5:1 positive)
    pos = Y_tr.sum(0)
    neg = Y_tr.shape[0] - pos
    pos_weight = (neg / (pos + 1e-6)).clamp(min=0.1, max=20.0)
    loss_fn = nn.BCEWithLogitsLoss(pos_weight=pos_weight)
    opt = optim.Adam(net.parameters(), lr=lr, weight_decay=weight_decay)

    best_val = float("inf")
    best_state = None
    best_epoch = 0

    for epoch in range(epochs):
        net.train()
        perm = torch.randperm(len(X_tr))
        epoch_loss = 0.0
        for start in range(0, len(perm), batch_size):
            batch = perm[start:start + batch_size]
            logits = net(X_tr[batch])
            loss = loss_fn(logits, Y_tr[batch])
            opt.zero_grad()
            loss.backward()
            opt.step()
            epoch_loss += loss.item() * len(batch)
        epoch_loss /= len(X_tr)

        net.eval()
        with torch.no_grad():
            val_logits = net(X_val)
            val_loss = loss_fn(val_logits, Y_val).item()
            val_preds = (torch.sigmoid(val_logits) > 0.5).float()
            val_acc = (val_preds == Y_val).float().mean().item()

        if val_loss < best_val:
            best_val = val_loss
            best_epoch = epoch
            best_state = {k: v.detach().clone() for k, v in net.state_dict().items()}

        if epoch % 100 == 0 or epoch == epochs - 1:
            log.info(
                "epoch=%4d  train_loss=%.4f  val_loss=%.4f  val_acc=%.3f",
                epoch, epoch_loss, val_loss, val_acc,
            )

    assert best_state is not None
    net.load_state_dict(best_state)
    Path(out_path).parent.mkdir(parents=True, exist_ok=True)
    torch.save(
        {
            "state_dict": best_state,
            "hidden":     hidden,
            "feature_keys": FEATURE_KEYS,
            "output_keys": OUTPUT_KEYS,
        },
        out_path,
    )
    log.info("Best val_loss=%.4f @ epoch %d  ->  saved to %s",
             best_val, best_epoch, out_path)
    return net


# ---------------------------------------------------------------------------
# Inference helpers
# ---------------------------------------------------------------------------

def load(path: str) -> GuardNet:
    ckpt = torch.load(path, map_location="cpu", weights_only=True)
    net = GuardNet(hidden=ckpt.get("hidden", 12))
    net.load_state_dict(ckpt["state_dict"])
    net.eval()
    return net


@torch.no_grad()
def predict(net: GuardNet, feature_vector) -> dict:
    """Single-sample inference. Returns {output_name: probability}."""
    x = feature_vector
    if not isinstance(x, torch.Tensor):
        x = torch.as_tensor(x, dtype=torch.float32)
    if x.ndim == 1:
        x = x.unsqueeze(0)
    probs = torch.sigmoid(net(x))[0].numpy()
    return {k: float(p) for k, p in zip(OUTPUT_KEYS, probs)}


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

if __name__ == "__main__":
    ap = argparse.ArgumentParser(description="Train GuardNet")
    ap.add_argument("--data",   default="trainingdata.json")
    ap.add_argument("--out",    default="guard_net.pt")
    ap.add_argument("--epochs", type=int, default=3000)
    ap.add_argument("--hidden", type=int, default=12)
    ap.add_argument("--lr",     type=float, default=3e-3)
    ap.add_argument("--no-augment", action="store_true",
                    help="Disable horizontal-flip augmentation")
    args = ap.parse_args()

    logging.basicConfig(level=logging.INFO, format="%(asctime)s  %(message)s")
    train(
        data_path=args.data,
        out_path=args.out,
        epochs=args.epochs,
        hidden=args.hidden,
        lr=args.lr,
        augment=not args.no_augment,
    )