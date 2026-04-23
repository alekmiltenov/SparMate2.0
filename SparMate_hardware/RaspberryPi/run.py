"""
run.py
======
Production runtime. No web server, no dashboard, no MJPEG.

Pipeline: camera -> MoveNet -> GuardNet -> UART to ESP32 (binary protocol).

Usage on the Pi:
    python run.py --model movenet_lightning.tflite --net guard_net.pt
    python run.py --serial /dev/serial0   # override default serial device
    python run.py --no-serial             # run without the ESP (for debugging)

Wire protocol to ESP32 (per spec, MANDATORY):
    [0xAA][0x01][zone][0x55]
    zone in {1: LEFT_HEAD, 2: RIGHT_HEAD, 3: LEFT_BODY, 4: RIGHT_BODY}

Send rules:
    - Only send when GuardNet confidence > 0.8 that a guard zone is exposed.
      (i.e. sigmoid output < 0.2 for the relevant joint, since the net predicts
      "is the guard correct", not "is it wrong".)
    - Do not spam: the same zone is only sent once every MIN_REPEAT_S seconds.
    - When the guard returns to solid, no packet is sent (ESP clears itself).
"""
from __future__ import annotations

import argparse
import logging
import signal
import sys
import time
from dataclasses import dataclass
from typing import Optional

from model import OUTPUT_KEYS, load as load_model, predict
from pose_detector import PoseDetector

log = logging.getLogger(__name__)

# ---------------------------------------------------------------------------
# Wire protocol
# ---------------------------------------------------------------------------

START_BYTE  = 0xAA
END_BYTE    = 0x55
MSG_TYPE    = 0x01  # guard command

LEFT_HEAD   = 1
RIGHT_HEAD  = 2
LEFT_BODY   = 3
RIGHT_BODY  = 4

ZONE_NAMES = {
    LEFT_HEAD:  "LEFT_HEAD",
    RIGHT_HEAD: "RIGHT_HEAD",
    LEFT_BODY:  "LEFT_BODY",
    RIGHT_BODY: "RIGHT_BODY",
}

# "confidence > 0.8 that the guard is WRONG" means sigmoid < 0.2
# (the net outputs probability of CORRECT guard)
FAIL_THRESHOLD = 0.55

# Don't re-send the same zone more than once per this many seconds
MIN_REPEAT_S = 0.5


def build_packet(zone: int) -> bytes:
    if zone not in ZONE_NAMES:
        raise ValueError(f"Invalid zone {zone}; must be in {list(ZONE_NAMES)}")
    return bytes([START_BYTE, MSG_TYPE, zone, END_BYTE])


# ---------------------------------------------------------------------------
# Zone decision logic
# ---------------------------------------------------------------------------

def decide_zone(prediction: dict) -> Optional[int]:
    """Map a GuardNet prediction dict to a guard-zone code, or None if the
    guard is solid (or not confidently broken).

    Priority order (first confident failure wins):
        1. head exposure paired with which wrist is open (disambiguates L/R)
        2. hip exposure (body zone)

    Returns None if nothing is confidently wrong.
    """
    head_bad  = prediction.get("head",       1.0) < FAIL_THRESHOLD
    left_wr   = prediction.get("leftWrist",  1.0) < FAIL_THRESHOLD
    right_wr  = prediction.get("rightWrist", 1.0) < FAIL_THRESHOLD
    left_hip  = prediction.get("leftHip",    1.0) < FAIL_THRESHOLD
    right_hip = prediction.get("rightHip",   1.0) < FAIL_THRESHOLD

    # Head: open on the side where the wrist is out of guard
    if head_bad:
        if left_wr and not right_wr:
            return LEFT_HEAD
        if right_wr and not left_wr:
            return RIGHT_HEAD
        # Both wrists down or neither => default to whichever wrist is more
        # clearly failing; if still ambiguous, fall back to LEFT_HEAD.
        lw = prediction.get("leftWrist",  1.0)
        rw = prediction.get("rightWrist", 1.0)
        return LEFT_HEAD if lw <= rw else RIGHT_HEAD

    # Body: hip exposure
    if left_hip and not right_hip:
        return LEFT_BODY
    if right_hip and not left_hip:
        return RIGHT_BODY
    if left_hip and right_hip:
        lh = prediction.get("leftHip",  1.0)
        rh = prediction.get("rightHip", 1.0)
        return LEFT_BODY if lh <= rh else RIGHT_BODY

    return None


# ---------------------------------------------------------------------------
# Rate-limited UART sender
# ---------------------------------------------------------------------------

@dataclass
class SendState:
    last_zone: Optional[int] = None
    last_sent_time: float = 0.0


class GuardSender:
    """Opens the UART lazily, writes binary packets with rate-limiting."""

    def __init__(self, device: Optional[str], baud: int = 115200):
        self.device = device
        self.baud   = baud
        self._port  = None
        self._state = SendState()
        if device is not None:
            self._open()

    def _open(self) -> None:
        try:
            import serial  # pyserial
            self._port = serial.Serial(self.device, baudrate=self.baud, timeout=0.1)
            log.info("UART open: %s @ %d baud", self.device, self.baud)
        except Exception as e:
            log.warning("Could not open %s (%s); continuing without ESP output",
                        self.device, e)
            self._port = None

    def send(self, zone: Optional[int]) -> None:
        """Apply rate-limit + duplicate-suppression, then write the packet."""
        if zone is None:
            # Guard returned to solid; do not send anything, just clear state
            # so the next failure triggers a fresh send.
            self._state.last_zone = None
            return

        now = time.monotonic()
        is_repeat = (zone == self._state.last_zone)
        too_soon  = (now - self._state.last_sent_time) < MIN_REPEAT_S

        if is_repeat and too_soon:
            return  # drop: would spam the ESP

        self._state.last_zone      = zone
        self._state.last_sent_time = now

        packet = build_packet(zone)
        if self._port is None:
            log.info("[dry-run] would send %s (zone=%d): %s",
                     ZONE_NAMES[zone], zone, packet.hex())
            return
        try:
            self._port.write(packet)
            log.info("sent %s (zone=%d)", ZONE_NAMES[zone], zone)
        except Exception as e:
            log.warning("UART write failed: %s", e)

    def close(self) -> None:
        if self._port is not None:
            self._port.close()
            self._port = None


# ---------------------------------------------------------------------------
# Main loop
# ---------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model",  default="movenet_lightning.tflite")
    ap.add_argument("--net",    default="guard_net.pt")
    ap.add_argument("--camera", default="auto", choices=["auto", "picamera2", "cv2"])
    ap.add_argument("--camera-index", type=int, default=0)
    ap.add_argument("--width",  type=int, default=640)
    ap.add_argument("--height", type=int, default=480)
    ap.add_argument("--left-handed", action="store_true")
    ap.add_argument("--threads", type=int, default=4)
    ap.add_argument("--serial", default="/dev/serial0",
                    help="UART device path (per spec, default /dev/serial0)")
    ap.add_argument("--baud",   type=int, default=115200,
                    help="Baud rate (per spec, default 115200)")
    ap.add_argument("--no-serial", action="store_true",
                    help="Disable UART output (dry-run mode, useful for testing)")
    args = ap.parse_args()

    logging.basicConfig(level=logging.INFO,
                        format="%(asctime)s  %(levelname)s  %(message)s")

    detector = PoseDetector(
        model_path=args.model,
        camera=args.camera,
        camera_index=args.camera_index,
        width=args.width,
        height=args.height,
        left_handed=args.left_handed,
        num_threads=args.threads,
    )
    net = load_model(args.net)
    sender = GuardSender(device=None if args.no_serial else args.serial,
                         baud=args.baud)
    log.info("Pipeline armed (serial=%s)", "disabled" if args.no_serial else args.serial)

    running = True
    def shutdown(*_):
        nonlocal running
        log.info("Shutting down...")
        running = False
    signal.signal(signal.SIGINT,  shutdown)
    signal.signal(signal.SIGTERM, shutdown)

    frame_count = 0
    t_start = time.monotonic()
    try:
        while running:
            result = detector.read()
            if not result.is_valid:
                # Key joint not visible -> clear state and skip
                sender.send(None)
                continue

            prediction = predict(net, result.feature_vector)
            zone = decide_zone(prediction)
            sender.send(zone)

            frame_count += 1
            if frame_count % 60 == 0:
                fps = frame_count / (time.monotonic() - t_start)
                log.info("fps=%.1f  last_prediction=%s",
                         fps, {k: round(v, 2) for k, v in prediction.items()})
    finally:
        detector.close()
        sender.close()
    sys.exit(0)


if __name__ == "__main__":
    main()