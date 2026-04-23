"""
app.py
======
TESTING / DEBUG viewer only. No ESP output, no UART.

Serves a live dashboard on http://<pi-ip>:8000 showing:
  - the raw camera feed with pose keypoints and connections drawn
  - live GuardNet prediction probabilities
  - the computed zone code (what run.py WOULD send to the ESP, if run.py were running)
  - checkboxes + "Log sample" button to collect new training data

For production use run.py instead -- that's the actual pipeline that talks to the ESP.

Usage:
    python app.py --model movenet_lightning.tflite --net guard_net.pt
"""
from __future__ import annotations

import argparse
import json
import logging
import signal
import sys
import threading
import time
from pathlib import Path
from typing import Optional

import cv2
import numpy as np
from flask import Flask, Response, jsonify, request

from model import OUTPUT_KEYS, load as load_model, predict
from pose_detector import FEATURE_ORDER, PoseDetector, PoseResult
from run import ZONE_NAMES, decide_zone  # keep zone logic in ONE place

log = logging.getLogger(__name__)


# ---------------------------------------------------------------------------
# Shared state
# ---------------------------------------------------------------------------

class SharedState:
    def __init__(self):
        self.lock = threading.Lock()
        self.latest_jpeg: Optional[bytes] = None
        self.latest_payload: dict = {}
        self.latest_normalized: dict = {}
        self.left_handed: bool = False

STATE = SharedState()
app = Flask(__name__)


# ---------------------------------------------------------------------------
# Overlay rendering
# ---------------------------------------------------------------------------

BLUE  = (255, 100, 0)
GREEN = (0, 255, 0)
BLACK = (0, 0, 0)
WHITE = (255, 255, 255)

BLUE_KEYPOINTS  = ["leftJaw", "rightJaw", "leftHip", "rightHip", "headCenter"]
GREEN_KEYPOINTS = ["leftElbow", "rightElbow", "leftWrist", "rightWrist"]
CONNECTIONS = [
    ("leftHip",    "leftElbow"),
    ("rightHip",   "rightElbow"),
    ("leftWrist",  "leftJaw"),
    ("rightWrist", "rightJaw"),
]


def draw_overlay(result: PoseResult, prediction: dict, zone: Optional[int]) -> np.ndarray:
    frame = cv2.flip(result.frame, 1)
    W = result.width

    def fx(x): return int(W - x)
    def fy(y): return int(y)

    for a_name, b_name in CONNECTIONS:
        a = result.raw.get(a_name)
        b = result.raw.get(b_name)
        if a is None or b is None or a.score <= 0.4 or b.score <= 0.4:
            continue
        cv2.line(frame, (fx(a.x), fy(a.y)), (fx(b.x), fy(b.y)), GREEN, 3, cv2.LINE_AA)

    for name in BLUE_KEYPOINTS:
        p = result.raw.get(name)
        if p is not None and p.score > 0.4:
            cv2.circle(frame, (fx(p.x), fy(p.y)), 7, BLUE, -1, cv2.LINE_AA)
    for name in GREEN_KEYPOINTS:
        p = result.raw.get(name)
        if p is not None and p.score > 0.4:
            cv2.circle(frame, (fx(p.x), fy(p.y)), 7, GREEN, -1, cv2.LINE_AA)

    msgs = []
    if prediction.get("leftElbow",  1) < 0.5: msgs.append("Left elbow out of guard")
    if prediction.get("rightElbow", 1) < 0.5: msgs.append("Right elbow out of guard")
    if prediction.get("leftWrist",  1) < 0.5: msgs.append("Left wrist open")
    if prediction.get("rightWrist", 1) < 0.5: msgs.append("Right wrist open")
    if prediction.get("leftHip",    1) < 0.5: msgs.append("Left hip adjust")
    if prediction.get("rightHip",   1) < 0.5: msgs.append("Right hip adjust")
    if prediction.get("head",       1) < 0.5: msgs.append("Head exposed")
    if not msgs:
        msgs = ["Guard is solid"]

    zone_text = f"ZONE -> {ZONE_NAMES[zone]} ({zone})" if zone else "ZONE -> (none)"
    msgs.append(zone_text)

    for i, m in enumerate(msgs):
        y = 30 + i * 32
        cv2.putText(frame, m, (12, y), cv2.FONT_HERSHEY_SIMPLEX, 0.8, BLACK, 4, cv2.LINE_AA)
        cv2.putText(frame, m, (12, y), cv2.FONT_HERSHEY_SIMPLEX, 0.8, WHITE, 1, cv2.LINE_AA)
    return frame


# ---------------------------------------------------------------------------
# Capture thread
# ---------------------------------------------------------------------------

def capture_loop(args, stop_event: threading.Event):
    detector = PoseDetector(
        model_path=args.model,
        camera=args.camera,
        camera_index=args.camera_index,
        width=args.width,
        height=args.height,
        left_handed=args.left_handed,
        num_threads=args.threads,
    )
    STATE.left_handed = args.left_handed

    net = load_model(args.net)
    log.info("Viewer pipeline ready")

    try:
        while not stop_event.is_set():
            t0 = time.time()
            detector.left_handed = STATE.left_handed

            result = detector.read()
            if result.is_valid:
                prediction = predict(net, result.feature_vector)
                zone = decide_zone(prediction)
            else:
                prediction = {k: 1.0 for k in OUTPUT_KEYS}
                zone = None

            overlay = draw_overlay(result, prediction, zone)
            ok, jpeg = cv2.imencode(".jpg", overlay, [cv2.IMWRITE_JPEG_QUALITY, args.jpeg_quality])

            payload = {
                "fps":         round(1.0 / max(1e-6, time.time() - t0), 1),
                "valid":       result.is_valid,
                "left_handed": STATE.left_handed,
                "prediction":  prediction,
                "zone":        zone,
                "zone_name":   ZONE_NAMES.get(zone) if zone else None,
            }

            with STATE.lock:
                if ok:
                    STATE.latest_jpeg = jpeg.tobytes()
                STATE.latest_payload = payload
                STATE.latest_normalized = {
                    k: (None if v is None else v.to_dict())
                    for k, v in result.normalized.items()
                }
    finally:
        detector.close()
        log.info("Capture thread stopped")


# ---------------------------------------------------------------------------
# HTML + routes
# ---------------------------------------------------------------------------

INDEX_HTML = r"""
<!doctype html>
<html><head><meta charset="utf-8">
<title>Guard Tracker [TEST VIEWER]</title>
<style>
  body { background:#0f0f10; color:#e8e8e8; font-family: system-ui,-apple-system,Arial,sans-serif; margin:0; padding:24px; }
  h1   { margin:0 0 4px; font-size:20px; letter-spacing:.5px; color:#bbb; font-weight:600; }
  .sub { color:#666; font-size:12px; margin:0 0 16px; }
  .wrap { display:flex; gap:20px; flex-wrap:wrap; align-items:flex-start; }
  img  { border-radius:10px; box-shadow:0 0 24px rgba(0,0,0,.6); max-width:100%; }
  .col { display:flex; flex-direction:column; gap:14px; min-width:300px; }
  .panel { background:#1b1b1e; padding:14px 18px; border-radius:10px; }
  .panel h2 { margin:0 0 10px; font-size:13px; letter-spacing:1px; color:#888; text-transform:uppercase; font-weight:600; }
  .row { display:flex; justify-content:space-between; padding:5px 0; border-bottom:1px solid #2a2a2e; font-variant-numeric:tabular-nums; font-size:15px; }
  .row:last-child { border-bottom:none; }
  .good { color:#4ade80; }  .bad { color:#f87171; }
  .meta { color:#888; font-size:12px; margin-top:6px; }
  .zone { font-size:20px; font-weight:700; padding:10px 12px; border-radius:8px; text-align:center; }
  .zone.none { background:#1f3a22; color:#4ade80; }
  .zone.fire { background:#3a1f1f; color:#f87171; }
  label { display:flex; align-items:center; gap:8px; cursor:pointer; user-select:none; padding:4px 0; font-size:14px; }
  input[type=checkbox] { accent-color:#4ade80; width:16px; height:16px; }
  button { background:#2e7d32; color:#fff; border:0; border-radius:8px; padding:10px 16px; font-size:14px; font-weight:600; cursor:pointer; width:100%; }
  button:hover { background:#388e3c; }
  button:disabled { background:#555; cursor:not-allowed; }
  .grid2 { display:grid; grid-template-columns:1fr 1fr; gap:4px 16px; }
  .hint { color:#777; font-size:12px; margin-top:8px; line-height:1.4; }
</style></head>
<body>
<h1>GUARD TRACKER — TEST VIEWER</h1>
<p class="sub">No ESP output from this process. For production use <code>run.py</code>.</p>
<div class="wrap">
  <img src="/stream" alt="live stream">
  <div class="col">
    <div class="panel">
      <h2>ESP zone (would-send)</h2>
      <div id="zone" class="zone none">(none)</div>
    </div>
    <div class="panel">
      <h2>Live predictions</h2>
      <div id="rows"></div>
      <div class="meta" id="meta"></div>
    </div>
    <div class="panel">
      <h2>Collect training sample</h2>
      <div class="grid2" id="checks">
        <label><input type="checkbox" id="leftElbow">  left elbow</label>
        <label><input type="checkbox" id="rightElbow"> right elbow</label>
        <label><input type="checkbox" id="leftWrist">  left wrist</label>
        <label><input type="checkbox" id="rightWrist"> right wrist</label>
        <label><input type="checkbox" id="leftHip">    left hip</label>
        <label><input type="checkbox" id="rightHip">   right hip</label>
        <label><input type="checkbox" id="head">       head</label>
      </div>
      <div style="margin:10px 0;">
        <label><input type="checkbox" id="leftHanded"> left handed (southpaw)</label>
      </div>
      <button id="logBtn">Log sample</button>
      <div class="hint" id="logStatus">
        Checked = joint is in correct guard position. Uncheck whatever is out of place, then log.
      </div>
    </div>
  </div>
</div>

<script>
const OUTPUTS = ["leftElbow","rightElbow","leftWrist","rightWrist","leftHip","rightHip","head"];

async function refresh() {
  try {
    const s = await (await fetch('/state')).json();
    const rows = document.getElementById('rows');
    rows.innerHTML = '';
    for (const k of OUTPUTS) {
      const v = (s.prediction && s.prediction[k] != null) ? s.prediction[k] : null;
      const cls = v == null ? '' : (v >= 0.5 ? 'good' : 'bad');
      const txt = v == null ? '—' : v.toFixed(2);
      rows.insertAdjacentHTML('beforeend',
        `<div class="row"><span>${k}</span><span class="${cls}">${txt}</span></div>`);
    }
    document.getElementById('meta').textContent =
      `fps: ${s.fps ?? '-'}    valid: ${s.valid}    southpaw: ${s.left_handed}`;
    document.getElementById('leftHanded').checked = !!s.left_handed;

    const z = document.getElementById('zone');
    if (s.zone_name) {
      z.textContent = `${s.zone_name} (${s.zone})`;
      z.className = 'zone fire';
    } else {
      z.textContent = '(none)';
      z.className = 'zone none';
    }
  } catch (e) { /* ignore */ }
  setTimeout(refresh, 200);
}
refresh();

document.getElementById('leftHanded').addEventListener('change', async (ev) => {
  await fetch('/config', {
    method: 'POST',
    headers: {'Content-Type':'application/json'},
    body: JSON.stringify({left_handed: ev.target.checked})
  });
});

document.getElementById('logBtn').addEventListener('click', async () => {
  const output = {};
  for (const k of OUTPUTS) output[k] = document.getElementById(k).checked ? 1 : 0;
  const btn = document.getElementById('logBtn');
  btn.disabled = true;
  const status = document.getElementById('logStatus');
  try {
    const r = await fetch('/log', {
      method: 'POST',
      headers: {'Content-Type':'application/json'},
      body: JSON.stringify({output})
    });
    const j = await r.json();
    status.textContent = j.ok ? `Logged sample #${j.total}.` : `Error: ${j.error}`;
  } catch (e) {
    status.textContent = `Error: ${e}`;
  } finally {
    btn.disabled = false;
  }
});
</script>
</body></html>
"""


@app.route("/")
def index():
    return INDEX_HTML


@app.route("/stream")
def stream():
    boundary = b"--frame"
    def gen():
        while True:
            with STATE.lock:
                jpeg = STATE.latest_jpeg
            if jpeg is None:
                time.sleep(0.05)
                continue
            yield boundary + b"\r\nContent-Type: image/jpeg\r\n\r\n" + jpeg + b"\r\n"
            time.sleep(1 / 30)
    return Response(gen(), mimetype="multipart/x-mixed-replace; boundary=frame")


@app.route("/state")
def state_route():
    with STATE.lock:
        return jsonify(STATE.latest_payload)


@app.route("/config", methods=["POST"])
def config():
    body = request.get_json(force=True) or {}
    if "left_handed" in body:
        STATE.left_handed = bool(body["left_handed"])
    return jsonify({"ok": True, "left_handed": STATE.left_handed})


@app.route("/log", methods=["POST"])
def log_sample():
    body = request.get_json(force=True) or {}
    output = body.get("output")
    if not output:
        return jsonify({"ok": False, "error": "missing 'output'"}), 400

    with STATE.lock:
        normalized = dict(STATE.latest_normalized)

    flat_input = {}
    for name in FEATURE_ORDER:
        kp = normalized.get(name)
        if kp is None:
            return jsonify({"ok": False,
                            "error": f"keypoint '{name}' not currently visible"}), 400
        flat_input[f"{name}_x"] = kp["x"]
        flat_input[f"{name}_y"] = kp["y"]

    data_path = Path(app.config["DATA_PATH"])
    try:
        existing = json.loads(data_path.read_text()) if data_path.exists() else []
    except json.JSONDecodeError:
        existing = []
    existing.append({"input": flat_input, "output": output})
    data_path.write_text(json.dumps(existing, indent=2))
    log.info("Logged training sample -> %s (total=%d)", data_path, len(existing))
    return jsonify({"ok": True, "total": len(existing)})


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model",  default="movenet_lightning.tflite")
    ap.add_argument("--net",    default="guard_net.pt")
    ap.add_argument("--data",   default="trainingdata.json")
    ap.add_argument("--camera", default="auto", choices=["auto", "picamera2", "cv2"])
    ap.add_argument("--camera-index", type=int, default=0)
    ap.add_argument("--width",  type=int, default=640)
    ap.add_argument("--height", type=int, default=480)
    ap.add_argument("--left-handed", action="store_true")
    ap.add_argument("--threads", type=int, default=4)
    ap.add_argument("--jpeg-quality", type=int, default=60)
    ap.add_argument("--host",   default="0.0.0.0")
    ap.add_argument("--port",   type=int, default=8000)
    args = ap.parse_args()

    logging.basicConfig(level=logging.INFO,
                        format="%(asctime)s  %(levelname)s  %(message)s")
    app.config["DATA_PATH"] = args.data

    stop_event = threading.Event()

    def shutdown(*_):
        log.info("Shutting down...")
        stop_event.set()
        sys.exit(0)
    signal.signal(signal.SIGINT,  shutdown)
    signal.signal(signal.SIGTERM, shutdown)

    t = threading.Thread(target=capture_loop, args=(args, stop_event), daemon=True)
    t.start()

    log.info("Test viewer -> open http://%s:%d in your PC browser", args.host, args.port)
    app.run(host=args.host, port=args.port, threaded=True, use_reloader=False)


if __name__ == "__main__":
    main()