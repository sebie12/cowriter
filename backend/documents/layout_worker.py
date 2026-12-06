"""Page layout detection in its own process, so Paddle never loads into the Flask server.

Run as `python -m backend.documents.layout_worker`. Each stdin line is a JSON request
`{"pdf": path, "page": index}`; each reply is one JSON line on stdout, either
`{"boxes": [{"label", "score", "box": [x0, y0, x1, y1]}]}` with the box in PDF points from the
page's top-left corner, in reading order, or `{"error": message}`. The worker exits at EOF.
"""

import json
import os
import sys

RENDER_SCALE = 2
LAYOUT_MODEL = "PP-DocLayoutV3"


def _protocol_stream():
    """A private copy of stdout; fd 1 then points at stderr, so library prints can't corrupt replies."""
    stream = os.fdopen(os.dup(sys.stdout.fileno()), "w", buffering=1, encoding="utf-8")
    os.dup2(sys.stderr.fileno(), sys.stdout.fileno())
    return stream


def main() -> int:
    replies = _protocol_stream()
    os.environ.setdefault("PADDLE_PDX_DISABLE_MODEL_SOURCE_CHECK", "True")

    import pypdfium2
    from paddleocr import LayoutDetection

    model = LayoutDetection(model_name=LAYOUT_MODEL, device="cpu")
    documents: dict[str, pypdfium2.PdfDocument] = {}
    replies.write(json.dumps({"ready": True}) + "\n")

    for line in sys.stdin:
        try:
            request = json.loads(line)
            path = request["pdf"]
            if path not in documents:
                for document in documents.values():
                    document.close()
                documents = {path: pypdfium2.PdfDocument(path)}
            page = documents[path][int(request["page"])]
            image = page.render(scale=RENDER_SCALE).to_numpy()
            result = next(iter(model.predict(image)))
            boxes = [
                {
                    "label": box["label"],
                    "score": round(float(box["score"]), 4),
                    "box": [round(float(value) / RENDER_SCALE, 2) for value in box["coordinate"]],
                }
                for box in result["boxes"]
            ]
            reply = {"boxes": boxes}
        except Exception as error:  # Reported per request; the worker keeps serving.
            reply = {"error": f"{type(error).__name__}: {error}"}
        replies.write(json.dumps(reply) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
