#!/usr/bin/env python3
from __future__ import annotations

from collections import deque
import json
import os
import sys
import urllib.error
import urllib.request

try:
    import gi

    gi.require_version("Gtk", "4.0")
    from gi.repository import GLib, Gtk
except Exception as exc:  # pragma: no cover
    print("Missing GTK bindings (PyGObject / Gtk4):", exc, file=sys.stderr)
    print("Install system packages like: python3-gi gir1.2-gtk-4.0", file=sys.stderr)
    raise


def format_hms(seconds: float) -> str:
    total = max(0, int(seconds))
    hours = total // 3600
    minutes = (total % 3600) // 60
    secs = total % 60
    return f"{hours}h{minutes:02d}m{secs:02d}s"


def fetch_json(url: str, timeout_s: float = 1.5) -> dict:
    req = urllib.request.Request(url, method="GET")
    with urllib.request.urlopen(req, timeout=timeout_s) as resp:
        if resp.status != 200:
            raise RuntimeError(f"HTTP {resp.status}")
        return json.loads(resp.read().decode("utf-8"))


class GreenBenchWindow(Gtk.ApplicationWindow):
    def __init__(self, app: Gtk.Application) -> None:
        super().__init__(application=app)
        self.set_title("GreenBench CO2")
        self.set_default_size(620, 520)

        self.api_url = os.getenv("GREENBENCH_API_URL", "http://127.0.0.1:8080")
        self.refresh_ms = int(os.getenv("GREENBENCH_GUI_REFRESH_MS", "2000"))
        self.window_s = int(os.getenv("GREENBENCH_GUI_WINDOW_S", "60"))
        base = self.api_url.rstrip("/")
        self.current_endpoint = f"{base}/api/stats/current"
        self.proc_endpoint_base = f"{base}/api/stats/proc"
        self.rate_history: deque[float] = deque(maxlen=90)

        root = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        root.set_margin_top(14)
        root.set_margin_bottom(14)
        root.set_margin_start(14)
        root.set_margin_end(14)
        self.set_child(root)

        title = Gtk.Label(label="GreenBench Live Monitor")
        title.set_xalign(0.0)
        title.add_css_class("title-2")
        root.append(title)

        self.status_label = Gtk.Label(label="API: connecting...")
        self.status_label.set_xalign(0.0)
        self.status_label.add_css_class("dim-label")
        root.append(self.status_label)

        controls = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        root.append(controls)

        controls.append(Gtk.Label(label="Window (s):"))
        self.window_spin = Gtk.SpinButton.new_with_range(5, 600, 5)
        self.window_spin.set_value(float(self.window_s))
        controls.append(self.window_spin)

        controls.append(Gtk.Label(label="Refresh (s):"))
        self.refresh_spin = Gtk.SpinButton.new_with_range(1, 10, 1)
        self.refresh_spin.set_value(float(max(1, self.refresh_ms // 1000)))
        controls.append(self.refresh_spin)

        btn_apply = Gtk.Button(label="Apply")
        btn_apply.connect("clicked", self.on_apply_clicked)
        controls.append(btn_apply)

        btn_refresh = Gtk.Button(label="Refresh now")
        btn_refresh.connect("clicked", self.on_refresh_clicked)
        controls.append(btn_refresh)

        self.current_label = Gtk.Label(label="0.0000 g/s")
        self.current_label.set_xalign(0.0)
        self.current_label.add_css_class("title-1")
        root.append(self.current_label)

        self.total_label = Gtk.Label(label="0.00 gCO2e")
        self.total_label.set_xalign(0.0)
        root.append(self.total_label)

        self.uptime_label = Gtk.Label(label="Uptime: 0h00m00s")
        self.uptime_label.set_xalign(0.0)
        root.append(self.uptime_label)

        self.average_label = Gtk.Label(label="Average: 0.0000 g/s")
        self.average_label.set_xalign(0.0)
        root.append(self.average_label)

        self.graph_area = Gtk.DrawingArea()
        self.graph_area.set_content_width(580)
        self.graph_area.set_content_height(120)
        self.graph_area.set_draw_func(self.draw_rate_graph)
        root.append(self.graph_area)

        proc_title = Gtk.Label(label="Top Processes (window)")
        proc_title.set_xalign(0.0)
        proc_title.add_css_class("title-4")
        root.append(proc_title)

        self.proc_list = Gtk.ListBox()
        self.proc_list.set_selection_mode(Gtk.SelectionMode.NONE)
        root.append(self.proc_list)

        self.last_update_label = Gtk.Label(label="Last update: -")
        self.last_update_label.set_xalign(0.0)
        self.last_update_label.add_css_class("dim-label")
        root.append(self.last_update_label)

        self.timer_id: int | None = None
        self.start_timer()
        self.refresh_once()

    def start_timer(self) -> None:
        if self.timer_id is not None:
            GLib.source_remove(self.timer_id)
        self.timer_id = GLib.timeout_add(self.refresh_ms, self.refresh_once)

    def on_apply_clicked(self, _button: Gtk.Button) -> None:
        self.window_s = int(self.window_spin.get_value_as_int())
        self.refresh_ms = int(self.refresh_spin.get_value_as_int() * 1000)
        self.start_timer()
        self.refresh_once()

    def on_refresh_clicked(self, _button: Gtk.Button) -> None:
        self.refresh_once()

    def set_proc_rows(self, rows: list[dict]) -> None:
        child = self.proc_list.get_first_child()
        while child is not None:
            next_child = child.get_next_sibling()
            self.proc_list.remove(child)
            child = next_child

        for row in rows[:8]:
            rank = row.get("rank", "-")
            proc = str(row.get("process", "-"))
            co2 = float(row.get("total_co2_g", 0.0))
            cpu = float(row.get("avg_cpu_share", 0.0)) * 100.0

            line = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
            line.set_margin_top(2)
            line.set_margin_bottom(2)

            l_rank = Gtk.Label(label=f"#{rank}")
            l_rank.set_xalign(0.0)
            l_rank.set_width_chars(4)
            line.append(l_rank)

            l_proc = Gtk.Label(label=proc)
            l_proc.set_xalign(0.0)
            l_proc.set_hexpand(True)
            line.append(l_proc)

            l_metrics = Gtk.Label(label=f"{co2:.3f} g | {cpu:.1f}%")
            l_metrics.set_xalign(1.0)
            line.append(l_metrics)

            self.proc_list.append(line)

    def draw_rate_graph(self, _area: Gtk.DrawingArea, cr, width: int, height: int) -> None:
        cr.set_source_rgb(0.12, 0.12, 0.12)
        cr.rectangle(0, 0, width, height)
        cr.fill()

        if len(self.rate_history) < 2:
            return

        values = list(self.rate_history)
        vmax = max(values)
        if vmax <= 0.0:
            return

        padx = 8.0
        pady = 8.0
        w = max(1.0, float(width) - 2.0 * padx)
        h = max(1.0, float(height) - 2.0 * pady)

        cr.set_source_rgb(0.3, 0.8, 0.35)
        cr.set_line_width(2.0)

        for i, v in enumerate(values):
            x = padx + w * (float(i) / float(len(values) - 1))
            y = pady + h * (1.0 - min(1.0, v / vmax))
            if i == 0:
                cr.move_to(x, y)
            else:
                cr.line_to(x, y)

        cr.stroke()

    def refresh_once(self) -> bool:
        try:
            payload = fetch_json(self.current_endpoint)
            proc_payload = fetch_json(
                (
                    f"{self.proc_endpoint_base}?window_s={self.window_s}"
                    "&group_by=process&sort=co2&top=8&format=json"
                    "&exclude_system=true&min_samples=1"
                )
            )

            current = float(payload.get("current_g_per_s", 0.0))
            average = float(payload.get("avg_g_per_s", 0.0))
            total = float(payload.get("total_co2_g", 0.0))
            uptime = float(payload.get("uptime_s", 0.0))
            last_ts = str(payload.get("last_ts", "-"))
            rows = list(proc_payload.get("rows", []))

            self.current_label.set_text(f"{current:.4f} g/s")
            self.total_label.set_text(f"{total:.2f} gCO2e")
            self.uptime_label.set_text(f"Uptime: {format_hms(uptime)}")
            self.average_label.set_text(f"Average: {average:.4f} g/s")
            self.last_update_label.set_text(f"Last update: {last_ts}")
            self.status_label.set_text(f"API: connected ({self.api_url})")

            self.rate_history.append(current)
            self.graph_area.queue_draw()
            self.set_proc_rows(rows)
        except (urllib.error.URLError, TimeoutError, ValueError, RuntimeError, json.JSONDecodeError) as exc:
            self.status_label.set_text(f"API error: {exc}")
        return True


class GreenBenchApp(Gtk.Application):
    def __init__(self) -> None:
        super().__init__(application_id="io.greenbench.gui")

    def do_activate(self) -> None:  # type: ignore[override]
        win = self.props.active_window
        if win is None:
            win = GreenBenchWindow(self)
        win.present()


def main() -> int:
    app = GreenBenchApp()
    return app.run(sys.argv)


if __name__ == "__main__":
    raise SystemExit(main())
