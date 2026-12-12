"""Explore import, placement, editing, reopen, and native document docking."""

import argparse
from dataclasses import dataclass
import ctypes
import json
import os
from pathlib import Path
import subprocess
import time

from diagnostics_editor import capture_client, digest
from native_editor import (ForegroundLost, automation_act, automation_snapshot, begin_press, choose_file, foreground,
                           gui_state, left, move, press_keys, rect, require_foreground, type_text, user32, wait_for,
                           window_at, window_class, window_text, windows)


MODEL = "ExplorationTriangle"
EDITED = "Edited exploration instance"
EDITOR = "TajsEngineEditor"
SOURCE_LABEL = "Source: " + MODEL
RELEVANT = (r"^(command\.(100|101\.menu|108\.menu|126)$|content\.(asset\.|asset_search$)|document\.tab\.|"
            r"workspace\.(title|documents)$|viewport\.image$|details\.(field\.0|composition\.source)$|outliner\.entity\.|"
            r"asset\.place$|status\.(message|save)$|modal\.)")
INVOKE = "InvokePatternIdentifiers.Pattern"
VALUE = "ValuePatternIdentifiers.Pattern"
CONTROL = 0x11


class Ambiguous(RuntimeError):
    pass


@dataclass(frozen=True)
class Action:
    kind: str
    reason: str
    host: int
    target: str = ""
    value: str = ""
    point: tuple[int, int] | None = None
    destination: tuple[int, int] | None = None
    destination_host: int | None = None


def one(nodes, match, description):
    matches = [node for node in nodes if match(node)]
    if len(matches) > 1:
        raise Ambiguous(f"Multiple visible {description}: {[node['id'] for node in matches]}")
    return matches[0] if matches else None


def point(widget, horizontal=0.5):
    x, y, width, height = widget["bounds"]
    return round(x + width * horizontal), round(y + height * 0.5)


def guarded_click(host, position, right=False):
    require_foreground(host)
    if window_at(position) != host:
        raise RuntimeError(f"Native click is obscured at {position}")
    move(position)
    require_foreground(host)
    if right:
        user32.mouse_event(0x0008 | 0x0010, 0, 0, 0, 0)
    else:
        left(True)
        left(False)


def guarded_drag(action):
    host, source, target = action.host, action.point, action.destination
    if action.destination_host and window_at(target) != action.destination_host:
        raise RuntimeError("The observed drop target is obscured")
    require_foreground(host)
    if window_at(source) != host:
        raise RuntimeError("The observed drag source is obscured")
    move(source)
    require_foreground(host)
    left(True)
    try:
        wait_for(lambda: gui_state(host).capture == host, "disposable editor mouse capture", timeout=4)
        for numerator in range(1, 13):
            require_foreground(host)
            if gui_state(host).capture != host:
                raise RuntimeError("Disposable editor lost mouse capture during drag")
            move(tuple(a + (b - a) * numerator // 12 for a, b in zip(source, target)))
            time.sleep(0.03)
        require_foreground(host)
        if gui_state(host).capture != host or (action.destination_host and window_at(target) != action.destination_host):
            raise RuntimeError("The drop target or mouse capture changed during drag")
    finally:
        left(False)


class Exploration:
    def __init__(self, exe, directory, warp, driver):
        self.exe = exe
        self.directory = directory
        self.warp = ["--warp"] if warp else []
        self.driver = driver
        self.project = directory / "Project" / "Exploration.tproject"
        self.level = self.project.parent / "Content" / "Scenes" / "Main.tscene"
        self.source = directory / (MODEL + ".obj")
        self.env = dict(os.environ, LOCALAPPDATA=str(directory / "Profile"))
        self.trace = directory / "trace.jsonl"
        self.main: int | None = None
        self.process: subprocess.Popen | None = None
        self.screen = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)

    def record(self, **event):
        with self.trace.open("a", encoding="utf-8") as file:
            print(json.dumps(event), file=file)

    def start_fixture(self):
        self.source.write_text(f"o {MODEL}\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n", encoding="utf-8")
        subprocess.run([self.exe, "--project", self.project, "--init-project", "Adaptive exploration"],
                       env=self.env, stdout=subprocess.DEVNULL, check=True, timeout=30)
        self.record(input={"exe": str(self.exe), "exe_sha256": digest(self.exe), "source_sha256": digest(self.source),
                           "project": str(self.project), "initial_level_sha256": digest(self.level),
                           "profile": self.env["LOCALAPPDATA"], "driver": self.driver, "backend": self.warp or "hardware",
                           "monitor_count": user32.GetSystemMetrics(80)})

    def launch(self, name):
        with (self.directory / f"{name}.log").open("wb") as file:
            self.process = subprocess.Popen([self.exe, "--open", self.project, *self.warp], env=self.env,
                                            stdout=file, stderr=subprocess.STDOUT)
        pid = self.process.pid
        self.main = wait_for(lambda: next(iter(windows(pid, EDITOR)), None), "reopened editor window")
        width, height = self.screen
        if not user32.SetWindowPos(self.main, None, 16, 16, int(width * 0.66), height - 90, 0x0014):
            raise ctypes.WinError()
        if user32.GetForegroundWindow() != self.main:
            main_rect = rect(self.main)
            try:
                begin_press(self.main, (main_rect[0] + (main_rect[2] - main_rect[0]) // 2, main_rect[1] + 20))
            finally:
                left(False)
        require_foreground(self.main)

    def close(self):
        if self.process is None or self.process.poll() is not None:
            return
        require_foreground(self.main)
        if self.main not in windows(self.process.pid, EDITOR):
            raise RuntimeError("The tested main window disappeared before close")
        if not user32.PostMessageW(self.main, 0x10, 0, 0):  # WM_CLOSE, verified fixture HWND only
            raise ctypes.WinError()
        if self.process.wait(timeout=15):
            raise RuntimeError("Editor failed to close cleanly")

    def cleanup(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            self.process.wait(timeout=15)

    def screenshot(self, label):
        host = foreground(self.process.pid)
        path = self.directory / f"{label}.png"
        self.record(screenshot=label, evidence=capture_client(host, self.process.pid, path))

    def observe(self):
        pid = self.process.pid
        host = foreground(pid)
        editors = windows(pid, EDITOR)
        dialogs = windows(pid, "#32770")
        if host in editors:
            nodes = automation_snapshot(host, pid, RELEVANT)
        elif window_class(host) == "#32770" and user32.GetAncestor(host, 3) == self.main:
            if host not in dialogs:
                wait_for(lambda: host in windows(pid, "#32770"), "owned file picker visibility", timeout=4)
            nodes = []
        else:
            raise Ambiguous(f"Unrecognized fixture foreground window: {window_class(host)} {window_text(host)!r}")
        return {"host": host, "editors": editors, "dialog": window_text(host) if host not in editors else None,
                "nodes": nodes}

    def widget(self, obs, automation_id):
        return one(obs["nodes"], lambda node: node["id"] == automation_id, automation_id)

    def use(self, obs, widget, reason, value=None, native=None):
        if not widget["enabled"]:
            return None
        direct = not native and self.driver == "uia"
        if direct:
            pattern = INVOKE if value is None else VALUE
            if pattern in widget["patterns"]:
                return Action("invoke" if value is None else "value", reason, obs["host"], widget["id"], value or "")
        return Action("click" if value is None else "type", reason, obs["host"], widget["id"], value or "", point(widget))

    def execute(self, action):
        if action.kind in ("invoke", "value"):
            automation_act(action.host, self.process.pid, action.target, action.kind, action.value)
        elif action.kind in ("click", "type", "right"):
            guarded_click(action.host, action.point, action.kind == "right")
            if action.kind == "type":
                press_keys(action.host, CONTROL, ord("A"))
                type_text(action.host, action.value)
                press_keys(action.host, 0x0D)
        elif action.kind == "choose_file":
            choose_file(action.host, self.process.pid, self.source, self.main)
        elif action.kind == "drag":
            guarded_drag(action)
        elif action.kind == "save_key":
            press_keys(action.host, CONTROL, ord("S"))
        elif action.kind == "focus_window":
            try:
                begin_press(action.host, action.point)
            finally:
                left(False)
        elif action.kind == "position_tool":
            if action.host not in windows(self.process.pid, EDITOR) or action.host == self.main:
                raise RuntimeError("Detached editor target changed before positioning")
            width, height = self.screen
            if not user32.SetWindowPos(action.host, None, *action.point, int(width * 0.30), int(height * 0.7), 0x0014):
                raise ctypes.WinError()
        elif action.kind == "focus_mode":
            press_keys(action.host, 0x7A)  # F11
        else:
            raise AssertionError(action)

    def imported(self):
        records = [json.loads(path.read_bytes()) for path in (*self.project.parent.rglob("*.tasset"), *self.project.parent.rglob("*.tscene"))]
        return one(records, lambda record: record["kind"] == "scene" and record["name"] == MODEL, "imported Composition")

    def saved_entity(self, record):
        entities = json.loads(self.level.read_bytes())["payload"]["graph"]["entities"]
        return one(entities, lambda entity: entity.get("scene_instance", {}).get("source") == record["id"], "saved model instance")

    def author(self, obs):
        getter = lambda id: self.widget(obs, id)
        host, dialog = obs["host"], obs["dialog"]
        if dialog is not None:
            if dialog != "Open":
                raise Ambiguous(f"Unrecognized native dialog: {dialog!r}")
            return Action("choose_file", "Open picker already visible for the known fixture model", host)
        if modal := getter("modal.title"):
            raise Ambiguous(f"Unrecognized editor modal: {modal['name']}")
        record = self.imported()
        if record is None:
            if status := getter("status.message"):
                if MODEL in status["name"]:
                    return None  # The import worker is busy or has reported an error.
            if open_command := getter("command.108.menu"):
                return self.use(obs, open_command, "File menu offers Open")
            if file_menu := getter("status.save"):
                return self.use(obs, file_menu, "No model has been imported and the file picker is closed")
            return None
        if (saved := self.saved_entity(record)) and saved["name"] == EDITED:
            return "complete"
        if (source := getter("details.composition.source")) and source["name"] == SOURCE_LABEL:
            if editor := getter("details.field.0"):
                if editor["value"] != EDITED:
                    return self.use(obs, editor, "Selected instance identifies the imported source", EDITED)
                if save := getter("command.101.menu"):
                    return self.use(obs, save, "Edited instance is visible and the File menu offers Save All")
                if self.driver == "native":
                    return Action("save_key", "Edited instance is visible and has not been published", host)
                if file_menu := getter("status.save"):
                    return self.use(obs, file_menu, "Edited instance needs publishing")
            return None
        if place := getter("asset.place"):
            return self.use(obs, place, "Visible asset menu offers linked placement")
        if asset := getter(f"content.asset.{record['id']}"):
            if self.driver == "native" and (viewport := getter("viewport.image")):
                return Action("drag", "The Composition tile and Level viewport are visible", host, asset["id"],
                              point=point(asset), destination=point(viewport), destination_host=host)
            return Action("right", "Observed imported Composition tile offers context actions", host, asset["id"], point=point(asset))
        if search := getter("content.asset_search"):
            if search["value"] != MODEL:
                return self.use(obs, search, "Imported asset is outside the visible Content results", MODEL)
        elif content := getter("command.126"):
            return self.use(obs, content, "Imported asset is saved and Content is hidden")
        return None

    def reopen_and_dock(self, obs, history):
        if obs["dialog"] is not None or self.widget(obs, "modal.title"):
            raise Ambiguous("A modal appeared while verifying the reopened Level")
        edited = self.saved_entity(self.imported())
        host = obs["host"]
        tab = one(obs["nodes"], lambda node: node["id"].startswith("document.tab.") and node["name"] == "Main", "Main tabs")
        selected = self.widget(obs, "details.field.0")
        source = self.widget(obs, "details.composition.source")
        selection_ok = selected and selected["value"] == EDITED and source and source["name"] == SOURCE_LABEL
        if len(obs["editors"]) > 2:
            raise Ambiguous(f"Unexpected native editor windows: {obs['editors']}")
        completed = {action.target: action for action in history}
        floated = completed.get("float")
        if floated and tab and tab["id"] != floated.value:
            raise Ambiguous(f"Main changed tab identity during rehosting: {floated.value} to {tab['id']}")
        if tool := next((handle for handle in obs["editors"] if handle != self.main), None):
            if not floated:
                raise Ambiguous("An unfamiliar native tool window appeared")
            if host != tool:
                tool_tab = one(automation_snapshot(tool, self.process.pid, RELEVANT),
                               lambda node: node["id"].startswith("document.tab.") and node["name"] == "Main", "floating Main tabs")
                return (Action("focus_window", "Detached Level exists and focus stayed on main", tool, point=point(tool_tab))
                        if tool_tab else None)
            if "floating" in completed and "focus-restore" not in completed:
                if "focus-detached" not in completed:
                    return Action("focus_mode", "Send F11 to the focused detached Level", tool, "focus-detached")
                if selected is None and source is None:
                    return Action("focus_mode", "Detached Details disappeared after F11; restore that host's layout", tool, "focus-restore")
                return None
            if not tab or not selection_ok:
                return None
            if "floating" not in completed:
                return "floating"
            strips = automation_snapshot(self.main, self.process.pid, r"^workspace\.documents$")
            # Windows UIA may also enumerate the owned floating window under
            # the main HWND. The native hit test resolves the actual destination.
            drop_points = []
            for strip in strips:
                drop = point(strip, 0.25)
                drop_points.append({"id": strip["id"], "bounds": strip["bounds"], "point": drop, "hit": window_at(drop)})
            self.record(observed_main_dock={"host": self.main, "drop_points": drop_points})
            strip = one(drop_points, lambda candidate: candidate["hit"] == self.main, "main Documents drop points")
            if not strip:
                if not strips:
                    return None
                position = int(self.screen[0] * 0.68), int(self.screen[1] * 0.15)
                return Action("position_tool", "Main Documents drop point is obscured", tool, point=position)
            return Action("drag", "Floating host received F11 and retained the selected instance", tool, "redock",
                          point=point(tab), destination=strip["point"], destination_host=self.main)
        if host != self.main:
            return None
        if "redock" in completed:
            if not selection_ok or not tab:
                return None
            if "redock-save" not in completed:
                return Action("save_key", "Redocked editor regained foreground and kept the same tab and selection", host, "redock-save")
            message = self.widget(obs, "status.message")
            return "complete" if message and message["name"] == "Saved project" else None
        if floated:
            return None  # Wait for the new native window. A failed float must not be reissued.
        if not selection_ok:
            widget = self.widget(obs, f"outliner.entity.{edited['id']}")
            return self.use(obs, widget, "Reopened Outliner contains the published instance") if widget else None
        if tab:
            outside = int(self.screen[0] * 0.82), int(self.screen[1] * 0.28)
            return Action("drag", "Main tab and reopened edited instance are both visible", host, "float", tab["id"],
                          point=point(tab), destination=outside)
        return None

    def run_goal(self, goal, name):
        history = []
        previous = None
        repeated = 0
        deadline = time.monotonic() + 150
        while len(history) < 30 and time.monotonic() < deadline:
            last = self.observe()
            self.record(goal=name, observation=last)
            action = goal(last, history)
            if action == "complete":
                self.screenshot(name)
                self.record(goal=name, result="complete", actions=len(history))
                return
            if action == "floating":
                self.screenshot("floating")
                history.append(Action("checkpoint", "Verified floating selection", last["host"], "floating"))
                repeated = 0
                continue
            if action is None or action == previous:
                repeated += 1
                if repeated >= 4:
                    raise RuntimeError(f"No progress toward {name} after {repeated} observations; see trace.jsonl")
                time.sleep(0.45)
                continue
            self.record(goal=name, action=action.__dict__)
            self.execute(action)
            history.append(action)
            previous, repeated = action, 0
            time.sleep(0.25)
        raise RuntimeError(f"Action or time budget reached while pursuing {name}")

    def run(self):
        self.start_fixture()
        self.launch("author")
        if self.driver == "native":
            # Start the second run at a different observed state. The goal loop
            # will skip the editor menus if the owned file picker is already open.
            press_keys(self.main, CONTROL, ord("O"))
            wait_for(lambda: windows(self.process.pid, "#32770"), "benign fixture Open dialog", timeout=10)
        self.run_goal(lambda obs, _: self.author(obs), "authored")
        self.close()
        self.launch("reopen")
        self.run_goal(self.reopen_and_dock, "reopened-and-redocked")
        self.close()


def engine_executable(value):
    path = Path(value).resolve()
    if path.suffix.lower() != ".exe" or not path.is_file():
        raise argparse.ArgumentTypeError("Select the built TajsEngine .exe file")
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=engine_executable)
    parser.add_argument("--artifacts", type=lambda value: Path(value).resolve(), required=True, help="New evidence directory")
    parser.add_argument("--warp", action="store_true")
    parser.add_argument("--driver", choices=["uia", "native", "both"], default="both")
    args = parser.parse_args()
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # PER_MONITOR_AWARE_V2
    if user32.GetSystemMetrics(0) < 1200 or user32.GetSystemMetrics(1) < 720:
        parser.error("The primary display needs at least 1200 x 720 physical pixels for two visible editor windows.")
    args.artifacts.mkdir(parents=True)
    results = []
    passed = True
    for driver in ("uia", "native") if args.driver == "both" else (args.driver,):
        directory = args.artifacts / driver
        directory.mkdir()
        run = Exploration(args.exe, directory, args.warp, driver)
        try:
            run.run()
            results.append(f"- **{driver}** passed import, placement, edit, save, reopen, float, redock, and keyboard focus. "
                           f"[Trace]({driver}/trace.jsonl) · [Authored]({driver}/authored.png) · "
                           f"[Floating]({driver}/floating.png) · [Redocked]({driver}/reopened-and-redocked.png)")
        except (RuntimeError, OSError, subprocess.SubprocessError, AssertionError, ValueError) as error:
            passed = False
            run.record(blocker=str(error))
            if run.process is not None and not isinstance(error, ForegroundLost):
                try:
                    run.screenshot("blocker")
                except (RuntimeError, OSError) as screenshot_error:
                    run.record(screenshot_error=str(screenshot_error))
            results.append(f"- **{driver}** stopped. {error} [Trace]({driver}/trace.jsonl)")
            if isinstance(error, ForegroundLost):
                break
        finally:
            run.cleanup()
    report = ["# Adaptive editor exploration", "", *results, "",
              "UIA discovers visible controls, selection and values. The runner uses Invoke and Value where exposed.",
              "The native run uses the same decision logic and real clicks, typing, and viewport drag. It starts with an Open dialog.",
              "Both routes use native pointer input for moving tabs, then F11 in the detached host and Ctrl+S after redocking.",
              "Each run includes an isolated project and profile, a JSONL action/observation trace, and verified client screenshots.",
              "Cross-monitor mixed-DPI dragging is untested by this single-monitor scenario."]
    (args.artifacts / "findings.md").write_text("\n".join(report) + "\n", encoding="utf-8")
    print("\n".join(results), flush=True)
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
