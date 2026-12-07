#!/usr/bin/env python3
"""Camera: desktop mini app for the camlab camera.

Runs the camlab web server inside this process (this machine only, on a free port) and shows
the interface in its own GTK/WebKit window. Closing the window stops the server and the video.
Launching it again while it's open just brings the window to the front.

Usage: python3 app.py [--camera 10.0.0.140]
Needs: python3-gi with Gtk 3.0 and WebKit2 4.1 (gir1.2-webkit2-4.1), ffmpeg.
"""
import argparse
import os
import sys
import threading
from pathlib import Path

import gi

gi.require_version("Gtk", "3.0")
gi.require_version("WebKit2", "4.1")
from gi.repository import Gio, GLib, Gtk, WebKit2  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parent))
import server  # noqa: E402

APP_ID = "lab.cam.Camera"
HERE = Path(__file__).resolve().parent
ICON = HERE / "static" / "icon.svg"
SNAP_DIR = Path(GLib.get_user_special_dir(GLib.UserDirectory.DIRECTORY_PICTURES) or Path.home() / "Pictures") / "Camera"


class CameraApp(Gtk.Application):
    def __init__(self, camera):
        super().__init__(application_id=APP_ID, flags=Gio.ApplicationFlags.FLAGS_NONE)
        self.camera = camera
        self.window = None
        self.srv = None

    # Runs once, in the primary instance.
    def do_startup(self):
        Gtk.Application.do_startup(self)
        GLib.set_application_name("Camera")
        self.srv = server.make_server(camera=self.camera, port=0, bind="127.0.0.1")
        threading.Thread(target=self.srv.serve_forever, name="http", daemon=True).start()

    # Runs on every launch; a second launch only re-presents the window.
    def do_activate(self):
        if self.window:
            self.window.present()
            return
        port = self.srv.server_address[1]

        win = Gtk.ApplicationWindow(application=self, title="Camera")
        win.set_default_size(1280, 800)
        if ICON.exists():
            win.set_icon_from_file(str(ICON))

        ctx = WebKit2.WebContext.get_default()
        ctx.set_cache_model(WebKit2.CacheModel.DOCUMENT_VIEWER)
        ctx.connect("download-started", self._on_download)

        view = WebKit2.WebView.new_with_context(ctx)
        settings = view.get_settings()
        settings.set_enable_developer_extras(os.environ.get("CAMLAB_DEVTOOLS") == "1")
        settings.set_enable_back_forward_navigation_gestures(False)
        view.connect("context-menu", lambda *a: os.environ.get("CAMLAB_DEVTOOLS") != "1")  # no browser menu
        view.connect("decide-policy", self._keep_local, port)
        view.load_uri(f"http://127.0.0.1:{port}/")

        win.add(view)
        win.show_all()
        self.window = win

    def do_shutdown(self):
        if self.srv:
            server.stop_streams()
            self.srv.shutdown()
        Gtk.Application.do_shutdown(self)

    # Stay on our own page: open nothing else inside the app window.
    def _keep_local(self, view, decision, decision_type, port):
        if decision_type == WebKit2.PolicyDecisionType.NAVIGATION_ACTION:
            uri = decision.get_navigation_action().get_request().get_uri()
            if not (uri.startswith(f"http://127.0.0.1:{port}/") or uri.startswith("data:")):
                decision.ignore()
                return True
        return False

    # Snapshots: save straight to ~/Pictures/Camera, no dialog.
    def _on_download(self, ctx, download):
        def decide(dl, suggested):
            SNAP_DIR.mkdir(parents=True, exist_ok=True)
            name = Path(suggested or "camera.jpg").name
            dl.set_destination(GLib.filename_to_uri(str(SNAP_DIR / name), None))
            return True

        download.connect("decide-destination", decide)
        download.connect("finished", lambda dl: self._notify_saved(dl))

    def _notify_saved(self, dl):
        dest = dl.get_destination()
        if dest:
            path = GLib.filename_from_uri(dest)[0]
            print(f"snapshot saved: {path}", flush=True)


def main():
    ap = argparse.ArgumentParser(description="Camera mini app")
    ap.add_argument("--camera", default=os.environ.get("CAMLAB_CAMERA", "10.0.0.140"))
    a, rest = ap.parse_known_args()
    GLib.set_prgname(APP_ID)  # lets GNOME match the window to its launcher icon
    app = CameraApp(a.camera)
    import atexit, signal, time
    log = Path(GLib.get_user_cache_dir()) / "camlab-camera.log"

    def note(msg):
        with open(log, "a") as f:
            f.write(f"{time.strftime('%Y-%m-%d %H:%M:%S')} {msg}\n")

    for sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, lambda n, f: (note(f"signal {n}"), app.quit()))
    atexit.register(lambda: note("process exit"))
    note("start")
    status = app.run([sys.argv[0]] + rest)
    note(f"main loop ended (status {status})")
    # Something in GTK/WebKit teardown turns a clean exit into status 1; the server and ffmpeg
    # are already stopped (do_shutdown), so leave directly with success.
    note("exit 0")
    sys.stdout.flush(); sys.stderr.flush()
    os._exit(0)


if __name__ == "__main__":
    main()
