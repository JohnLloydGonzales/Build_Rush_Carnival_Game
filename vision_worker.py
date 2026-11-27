"""Run the Build Rush finish-photo scorer on the booth laptop."""

import argparse
import base64
import binascii
import getpass
import io
import json
import math
import time
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener

from records import RULES


CLASSES = ("sand", "rock", "brick")
DEFAULT_MODEL = Path(__file__).resolve().parent / "models" / "buildrush-blocks-booth.onnx"
FINISH_ZONE_MODEL = DEFAULT_MODEL.with_name("buildrush-blocks-finish-zone.onnx")
FINISH_ZONE_CONFIDENCE = .35


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def post(opener, base_url, route, **fields):
    request = Request(base_url + route, data=urlencode(fields).encode(), headers={"X-BuildRush": "controller"})
    with opener.open(request, timeout=25) as response:
        return json.load(response)


def block_counts(result, confidence, roi, allow_empty):
    names = {int(key): str(name).strip().lower() for key, name in result.names.items()}
    if set(names.values()) != set(CLASSES) or len(names) != len(CLASSES):
        raise RuntimeError("The detector must use exactly the Sand, Rock, and Brick labels.")
    boxes = result.boxes
    if boxes is None:
        raise RuntimeError("The model did not return object detection boxes.")
    counts = dict.fromkeys(CLASSES, 0)
    for box, score, category in zip(boxes.xywhn.tolist(), boxes.conf.tolist(), boxes.cls.tolist(), strict=True):
        x, y = box[:2]
        if not all(map(math.isfinite, (x, y, score, category))) or category not in names:
            raise RuntimeError("The detector returned an invalid prediction.")
        if not (roi[0] <= x <= roi[2] and roi[1] <= y <= roi[3]):
            continue
        if score < confidence:
            continue
        counts[names[int(category)]] += 1
    if any(counts[kind] > stock for kind, stock in zip(CLASSES, RULES["stock"], strict=True)):
        return None
    if not allow_empty and not any(counts.values()):
        return None
    return counts


def has_green_finish_zone(image):
    import numpy as np

    red, green, blue = np.moveaxis(np.asarray(image, dtype=np.int16), 2, 0)
    tape = (green > 65) & (green - red > 12) & (green - blue > 48) & (red - blue > 13)
    if tape.mean() < .015:
        return False
    height, width = tape.shape
    rows, columns = np.where(tape)
    left, right = np.quantile(columns, [.003, .997])
    top, bottom = np.quantile(rows, [.003, .997])
    span_x, span_y = right - left, bottom - top
    # Require long tape edges in both directions to distinguish the finish zone from small green objects.
    return (span_x >= .35 * width and span_y >= .35 * height
            and tape.sum(axis=1).max() >= .3 * span_x
            and tape.sum(axis=0).max() >= .3 * span_y)


def detect_photo(model, encoded, confidence, roi, allow_empty, *, booth_model=False,
                 finish_zone_model=None, finish_zone_confidence=FINISH_ZONE_CONFIDENCE):
    from PIL import Image, ImageEnhance, UnidentifiedImageError

    try:
        raw = base64.b64decode(encoded, validate=True)
        with Image.open(io.BytesIO(raw)) as photo:
            if photo.format != "JPEG" or max(photo.size) > 640 or min(photo.size) < 120:
                return None
            image = photo.convert("RGB")
    except (binascii.Error, UnidentifiedImageError, OSError, Image.DecompressionBombError):
        return None
    if booth_model:
        if finish_zone_model is not None and has_green_finish_zone(image):
            model = finish_zone_model
            confidence = finish_zone_confidence
        image = image.transpose(Image.Transpose.ROTATE_90)
        left, top, right, bottom = roi
        roi = (top, 1 - right, bottom, 1 - left)
    else:
        image = ImageEnhance.Contrast(image).enhance(1.22)
    result, = model.predict(image, conf=confidence, device="cpu", verbose=False)
    return block_counts(result, confidence, roi, allow_empty)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, default=DEFAULT_MODEL,
                        help="ONNX block detector (defaults to the booth model)")
    parser.add_argument("--url", default="http://192.168.4.1", help="Truck URL or localhost simulator URL")
    parser.add_argument("--username", required=True, help="Existing booth admin username")
    parser.add_argument("--confidence", type=float, help="Detection threshold (defaults to 0.40 for the booth model)")
    parser.add_argument("--roi", nargs=4, type=float, default=(0, 0, 1, 1), metavar=("LEFT", "TOP", "RIGHT", "BOTTOM"),
        help="Normalized finish-zone rectangle for consistently framed photos")
    parser.add_argument("--allow-empty", action="store_true", help="Score a photo with no detections only after validating empty-zone photos")
    args = parser.parse_args()
    endpoint = urlsplit(args.url)
    if (endpoint.scheme != "http" or endpoint.hostname not in ("192.168.4.1", "127.0.0.1", "localhost")
            or endpoint.path not in ("", "/") or endpoint.query or endpoint.fragment or endpoint.username or endpoint.password):
        parser.error("Use the local truck or simulator URL.")
    if not args.model.is_file() or args.model.suffix.lower() != ".onnx":
        parser.error("Provide the existing ONNX model trained on your labeled block dataset.")
    model_path = args.model.resolve()
    booth_model = model_path == DEFAULT_MODEL
    finish_zone_confidence = FINISH_ZONE_CONFIDENCE if args.confidence is None else args.confidence
    if args.confidence is None:
        args.confidence = .40 if booth_model else .65
    if not .25 <= args.confidence <= .95:
        parser.error("--confidence must be between 0.25 and 0.95.")
    left, top, right, bottom = args.roi
    if not (0 <= left < right <= 1 and 0 <= top < bottom <= 1):
        parser.error("--roi must describe a rectangle within the image.")

    opener = build_opener(ProxyHandler({}), NoRedirect())
    base_url = args.url.rstrip("/")
    try:
        with opener.open(base_url + "/api/car", timeout=4) as response:
            controller = json.load(response)
    except (URLError, TimeoutError, ValueError) as error:
        hint = "Connect this laptop to BuildRush-Car Wi-Fi." if endpoint.hostname == "192.168.4.1" else "Start the local Build Rush simulator."
        parser.exit(1, f"Could not reach {base_url}. {hint}\n{error}\n")
    if not isinstance(controller, dict) or not controller.get("ready"):
        parser.exit(1, "The BuildRush controller is not ready. Check the truck or simulator status.\n")

    try:
        from PIL import Image
        from ultralytics import YOLO
    except ImportError as error:
        parser.exit(1, f"Install the vision dependencies before the exhibit: {error}\n")

    try:
        model = YOLO(str(model_path), task="detect")
        finish_zone_model = YOLO(str(FINISH_ZONE_MODEL), task="detect") if booth_model else None
        for detector in (model, finish_zone_model):
            if detector is not None:
                trial, = detector.predict(Image.new("RGB", (320, 320)), conf=.25, device="cpu", verbose=False)
                block_counts(trial, args.confidence, args.roi, args.allow_empty)
    except Exception as error:
        parser.exit(1, f"Could not validate the detector: {error}\n")

    password = getpass.getpass("Booth admin password: ")
    try:
        login = post(opener, base_url, "/api/admin-account", action="worker-login", username=args.username, password=password)
    except (URLError, TimeoutError) as error:
        parser.exit(1, f"Could not sign in to the local Build Rush scorer: {error}\n")
    finally:
        del password
    session = login["session"]
    print(f"AI scoring ready ({model_path.name}). Waiting for finish photos.", flush=True)

    while True:
        try:
            job = post(opener, base_url, "/api/booth", action="ai-job", session=session)["job"]
            if job:
                counts = detect_photo(
                    model, job["image"], args.confidence, args.roi, args.allow_empty,
                    booth_model=booth_model, finish_zone_model=finish_zone_model,
                    finish_zone_confidence=finish_zone_confidence,
                )
                if counts is None:
                    post(opener, base_url, "/api/booth", action="ai-retake", session=session, ticket=job["ticket"], photoId=job["photoId"])
                    print("Requested a clearer finish photo.", flush=True)
                else:
                    result = post(opener, base_url, "/api/car", action="ai-score", session=session,
                        recordId=job["ticket"], photoId=job["photoId"], savedAt=int(time.time()), **counts)
                    outcome = f"{result['score']} points" if result["mode"] == "classic" else (
                        "target matched" if result["outcome"] == "won" else "target not matched"
                    )
                    blocks = ", ".join(f"{counts[kind]} {kind.title()}" for kind in CLASSES)
                    print(f"Saved {result['mode'].title()} result: {outcome} ({blocks}).", flush=True)
        except HTTPError as error:
            if error.code == 403:
                parser.exit(1, "AI scorer session ended. Restart the scorer and sign in again.\n")
            if error.code != 409:
                print(f"Scorer request failed: HTTP {error.code}. Retrying.", flush=True)
        except (URLError, TimeoutError) as error:
            print(f"Scorer connection lost. Retrying: {error}", flush=True)
        except KeyboardInterrupt:
            return
        time.sleep(2)


if __name__ == "__main__":
    main()
