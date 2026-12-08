from __future__ import annotations

import threading
import time
import webbrowser

import uvicorn

HOST = "127.0.0.1"
PORT = 8765
URL = f"http://{HOST}:{PORT}"


def _open_browser_soon() -> None:
    time.sleep(1.0)
    webbrowser.open(URL)


if __name__ == "__main__":
    print(f"Starting Dahua Footage Extractor at {URL}")
    threading.Thread(target=_open_browser_soon, daemon=True).start()
    uvicorn.run("app.main:app", host=HOST, port=PORT, log_level="info")
