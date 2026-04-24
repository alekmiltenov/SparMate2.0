"""
pose_detector.py
================
Camera capture + TFLite MoveNet SinglePose Lightning + keypoint extraction and
spatial normalization. This is the Python port of the TF.js / MoveNet portion
of the original boxing-guard tracker.

The "centering" the original JS was doing is NOT image cropping -- it's
coordinate normalization of the keypoints around the hip center, scaled by an
estimated body depth (the average pixel distance across shoulders, hips, and
elbows). That behavior is preserved here byte-for-byte.

Typical use:
    from pose_detector import PoseDetector
    det = PoseDetector(model_path="movenet_lightning.tflite")
    while True:
        result = det.read()
        if result.is_valid:
            feed result.feature_vector into the NN
"""
from __future__ import annotations

import logging
from dataclasses import dataclass
from typing import Optional

import cv2
import numpy as np

log = logging.getLogger(__name__)

# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------

# MoveNet Lightning keypoint indices (COCO order)
KP = {
    "nose": 0,
    "left_eye": 1, "right_eye": 2,
    "left_ear": 3, "right_ear": 4,
    "left_shoulder": 5, "right_shoulder": 6,
    "left_elbow": 7, "right_elbow": 8,
    "left_wrist": 9, "right_wrist": 10,
    "left_hip": 11, "right_hip": 12,
    "left_knee": 13, "right_knee": 14,
    "left_ankle": 15, "right_ankle": 16,
}

MODEL_INPUT_SIZE = 192    # MoveNet Lightning expects 192x192
CONF_THRESHOLD = 0.4      # matches the JS `score > 0.4` check
DEFAULT_DEPTH_SCALE = 200.0  # fallback when no pairs are visible

# Keypoint order used for NN feature flattening. MUST match model.py.
FEATURE_ORDER = [
    "leftElbow",  "rightElbow",
    "leftWrist",  "rightWrist",
    "leftHip",    "rightHip",
    "leftEar",    "rightEar",
    "leftJaw",    "rightJaw",
    "headCenter",
]

# Pairs that get swapped under a left-handed (southpaw) mirror.
LR_SWAP_PAIRS = [
    ("leftElbow", "rightElbow"),
    ("leftWrist", "rightWrist"),
    ("leftHip",   "rightHip"),
]


# ---------------------------------------------------------------------------
# Data classes
# ---------------------------------------------------------------------------

@dataclass
class Keypoint:
    x: float
    y: float
    score: float

    def to_dict(self) -> dict:
        return {"x": self.x, "y": self.y, "score": self.score}


@dataclass
class PoseResult:
    frame: np.ndarray            # raw BGR frame (un-mirrored)
    width: int
    height: int
    raw: dict                    # {name: Keypoint} in pixel coords of `frame`
    normalized: dict             # {name: Keypoint | None} hip-centered, depth-scaled
    feature_vector: Optional[np.ndarray]  # shape (22,) or None if any kp missing
    is_valid: bool               # True iff feature_vector is not None


# ---------------------------------------------------------------------------
# Main detector
# ---------------------------------------------------------------------------

class PoseDetector:
    """Stateful camera+MoveNet pipeline. Instantiate once, call read() in a loop."""

    def __init__(
        self,
        model_path: str,
        camera: str = "auto",         # "auto" | "picamera2" | "cv2"
        camera_index: int = 0,        # only used for cv2 backend
        width: int = 640,
        height: int = 480,
        left_handed: bool = False,
        num_threads: int = 4,         # TFLite interpreter CPU threads (Pi has 4 cores)
    ):
        self.width = width
        self.height = height
        self.left_handed = left_handed
        self._num_threads = num_threads
        self._load_model(model_path)
        self._open_camera(camera, camera_index)

    # ---- setup ----

    def _load_model(self, path: str) -> None:
        # Try the three LiteRT runtimes in order of preference:
        #   1. ai_edge_litert  -- current official package (Python 3.9+, inc. 3.13)
        #   2. tflite_runtime  -- legacy name, still works on older Python
        #   3. tensorflow.lite -- heavy fallback, only if neither above is present
        Interpreter = None
        for mod, path_ in (
            ("ai_edge_litert.interpreter", "ai_edge_litert"),
            ("tflite_runtime.interpreter", "tflite_runtime"),
            ("tensorflow.lite.python.interpreter", "tensorflow.lite"),
        ):
            try:
                Interpreter = __import__(mod, fromlist=["Interpreter"]).Interpreter
                log.info("Using LiteRT backend: %s", path_)
                break
            except ImportError:
                continue
        if Interpreter is None:
            raise ImportError(
                "No LiteRT runtime found. Install one of: "
                "`pip install ai-edge-litert` (recommended), "
                "`pip install tflite-runtime`, or `pip install tensorflow`."
            )
        try:
            self.interp = Interpreter(model_path=path, num_threads=self._num_threads)
            log.info("TFLite interpreter using %d threads", self._num_threads)
        except TypeError:
            # Very old runtimes didn't accept num_threads in the constructor
            self.interp = Interpreter(model_path=path)
            log.warning("Interpreter does not accept num_threads; running single-threaded")
        self.interp.allocate_tensors()
        self._in_details = self.interp.get_input_details()
        self._out_details = self.interp.get_output_details()
        self._in_dtype = self._in_details[0]["dtype"]
        log.info("MoveNet loaded from %s (input dtype=%s)", path, self._in_dtype.__name__)

    def _open_camera(self, kind: str, index: int) -> None:
        if kind == "auto":
            try:
                import picamera2  # noqa: F401
                kind = "picamera2"
            except ImportError:
                kind = "cv2"
        self._camera_kind = kind
        if kind == "picamera2":
            from picamera2 import Picamera2
            self._cam = Picamera2()
            cfg = self._cam.create_preview_configuration(
                main={"size": (self.width, self.height), "format": "RGB888"}
            )
            self._cam.configure(cfg)
            self._cam.start()
        else:
            self._cam = cv2.VideoCapture(index)
            self._cam.set(cv2.CAP_PROP_FRAME_WIDTH,  self.width)
            self._cam.set(cv2.CAP_PROP_FRAME_HEIGHT, self.height)
            if not self._cam.isOpened():
                raise RuntimeError(f"Could not open camera index {index} with cv2 backend")
        log.info("Camera backend: %s (%dx%d)", kind, self.width, self.height)

    # ---- capture ----

    def _grab_frame(self) -> np.ndarray:
        """Return a BGR frame at the configured resolution."""
        if self._camera_kind == "picamera2":
            rgb = self._cam.capture_array()
            return cv2.cvtColor(rgb, cv2.COLOR_RGB2BGR)
        ok, bgr = self._cam.read()
        if not ok:
            raise RuntimeError("USB camera read failed")
        # normalize size in case cv2 ignored our hints
        if bgr.shape[1] != self.width or bgr.shape[0] != self.height:
            bgr = cv2.resize(bgr, (self.width, self.height))
        return bgr

    # ---- inference ----

    def _infer(self, bgr_frame: np.ndarray) -> np.ndarray:
        """Run MoveNet. Returns (17, 3) array of (y_norm, x_norm, score) where
        normalized coords are relative to the *original* frame (letterboxing
        undone internally)."""
        rgb = cv2.cvtColor(bgr_frame, cv2.COLOR_BGR2RGB)
        h, w = rgb.shape[:2]
        # Letterbox to square
        side = max(h, w)
        top = (side - h) // 2
        left = (side - w) // 2
        square = np.zeros((side, side, 3), dtype=rgb.dtype)
        square[top:top + h, left:left + w] = rgb
        resized = cv2.resize(square, (MODEL_INPUT_SIZE, MODEL_INPUT_SIZE))

        inp = np.expand_dims(resized, 0)
        inp = inp.astype(np.uint8) if self._in_dtype == np.uint8 else inp.astype(np.float32)

        self.interp.set_tensor(self._in_details[0]["index"], inp)
        self.interp.invoke()
        # shape (1, 1, 17, 3), entries: y, x, score  -- all in [0, 1] over the square
        out = self.interp.get_tensor(self._out_details[0]["index"])[0, 0]

        # Unletterbox to original frame coords (still normalized to [0,1])
        fixed = np.empty_like(out)
        fixed[:, 2] = out[:, 2]
        y_px = out[:, 0] * side - top
        x_px = out[:, 1] * side - left
        fixed[:, 0] = y_px / h
        fixed[:, 1] = x_px / w
        return fixed

    # ---- geometry helpers ----

    @staticmethod
    def _dist(a: Optional[Keypoint], b: Optional[Keypoint]) -> Optional[float]:
        if a is None or b is None:
            return None
        if a.score <= CONF_THRESHOLD or b.score <= CONF_THRESHOLD:
            return None
        return float(np.hypot(a.x - b.x, a.y - b.y))

    def _to_px(self, kp_norm: np.ndarray, idx: int) -> Keypoint:
        y, x, s = kp_norm[idx]
        return Keypoint(x=float(x) * self.width, y=float(y) * self.height, score=float(s))

    # ---- main processing pipeline ----

    def _process(self, kp_norm: np.ndarray):
        """Given MoveNet output, produce (raw, normalized, feature_vector)."""
        # 1. Pull the real keypoints we care about
        raw: dict = {
            "leftElbow":  self._to_px(kp_norm, KP["left_elbow"]),
            "rightElbow": self._to_px(kp_norm, KP["right_elbow"]),
            "leftWrist":  self._to_px(kp_norm, KP["left_wrist"]),
            "rightWrist": self._to_px(kp_norm, KP["right_wrist"]),
            "leftHip":    self._to_px(kp_norm, KP["left_hip"]),
            "rightHip":   self._to_px(kp_norm, KP["right_hip"]),
            "leftEar":    self._to_px(kp_norm, KP["left_ear"]),
            "rightEar":   self._to_px(kp_norm, KP["right_ear"]),
        }

        # 2. Derived keypoints (jaws = ears shifted down; headCenter if both ears good)
        le, re = raw["leftEar"], raw["rightEar"]
        raw["leftJaw"]  = Keypoint(le.x, le.y + 35, le.score)
        raw["rightJaw"] = Keypoint(re.x, re.y + 35, re.score)
        if le.score > CONF_THRESHOLD and re.score > CONF_THRESHOLD:
            raw["headCenter"] = Keypoint(
                x=(le.x + re.x) / 2,
                y=min(le.y, re.y) - 50,
                score=1.0,
            )
        else:
            raw["headCenter"] = None

        # 3. Depth scale = average of visible torso/arm spans
        ls = self._to_px(kp_norm, KP["left_shoulder"])
        rs = self._to_px(kp_norm, KP["right_shoulder"])
        spans = [
            self._dist(ls, rs),
            self._dist(raw["leftHip"],   raw["rightHip"]),
            self._dist(raw["leftElbow"], raw["rightElbow"]),
        ]
        spans = [s for s in spans if s is not None]
        depth_scale = sum(spans) / len(spans) if spans else DEFAULT_DEPTH_SCALE

        # 4. Hip-centered normalization
        hip_cx = (raw["leftHip"].x + raw["rightHip"].x) / 2
        hip_cy = (raw["leftHip"].y + raw["rightHip"].y) / 2
        normalized = {}
        for name in FEATURE_ORDER:
            p = raw.get(name)
            normalized[name] = None if p is None else Keypoint(
                x=(p.x - hip_cx) / depth_scale,
                y=(p.y - hip_cy) / depth_scale,
                score=p.score,
            )

        # 5. Optional southpaw mirror
        if self.left_handed:
            for name, p in list(normalized.items()):
                if p is not None:
                    normalized[name] = Keypoint(-p.x, p.y, p.score)
            for a, b in LR_SWAP_PAIRS:
                normalized[a], normalized[b] = normalized[b], normalized[a]

        # 6. Flatten to fixed-order feature vector (None if any kp missing)
        vec = []
        for name in FEATURE_ORDER:
            p = normalized.get(name)
            if p is None:
                return raw, normalized, None
            vec.extend([p.x, p.y])
        return raw, normalized, np.asarray(vec, dtype=np.float32)

    # ---- public API ----

    def read(self) -> PoseResult:
        frame = self._grab_frame()
        kp_norm = self._infer(frame)
        raw, normalized, feature_vector = self._process(kp_norm)
        return PoseResult(
            frame=frame,
            width=self.width,
            height=self.height,
            raw=raw,
            normalized=normalized,
            feature_vector=feature_vector,
            is_valid=feature_vector is not None,
        )

    def close(self) -> None:
        if self._camera_kind == "picamera2":
            self._cam.stop()
        else:
            self._cam.release()

    # Context-manager sugar
    def __enter__(self):  return self
    def __exit__(self, *exc): self.close()