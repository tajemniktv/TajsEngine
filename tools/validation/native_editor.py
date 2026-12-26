"""Shared Windows UI Automation and native input helpers for editor validation."""

import base64
import ctypes
from ctypes import wintypes
import json
import subprocess
import time


user32 = ctypes.windll.user32
user32.GetForegroundWindow.restype = wintypes.HWND
user32.GetWindow.argtypes = (wintypes.HWND, wintypes.UINT)
user32.GetWindow.restype = wintypes.HWND
user32.WindowFromPoint.argtypes = (wintypes.POINT,)
user32.WindowFromPoint.restype = wintypes.HWND
user32.GetAncestor.argtypes = (wintypes.HWND, wintypes.UINT)
user32.GetAncestor.restype = wintypes.HWND
user32.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
user32.GetWindowThreadProcessId.restype = wintypes.DWORD
user32.GetDlgCtrlID.argtypes = (wintypes.HWND,)
user32.GetDlgItem.argtypes = (wintypes.HWND, ctypes.c_int)
user32.GetDlgItem.restype = wintypes.HWND
user32.IsChild.argtypes = (wintypes.HWND, wintypes.HWND)
user32.SendMessageTimeoutW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, ctypes.c_void_p,
                                       wintypes.UINT, wintypes.UINT, ctypes.POINTER(ctypes.c_size_t))
user32.SendMessageTimeoutW.restype = wintypes.LPARAM
user32.PostMessageW.argtypes = (wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
user32.SetWindowPos.argtypes = (wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int,
                                ctypes.c_int, ctypes.c_int, wintypes.UINT)
window_callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)


class ForegroundLost(RuntimeError):
    pass


class GuiThreadInfo(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("flags", wintypes.DWORD),
                ("active", wintypes.HWND), ("focus", wintypes.HWND), ("capture", wintypes.HWND),
                ("menu_owner", wintypes.HWND), ("move_size", wintypes.HWND), ("caret", wintypes.HWND),
                ("caret_bounds", wintypes.RECT)]


def gui_state(handle):
    state = GuiThreadInfo()
    state.size = ctypes.sizeof(state)
    thread = user32.GetWindowThreadProcessId(handle, None)
    assert user32.GetGUIThreadInfo(thread, ctypes.byref(state))
    return state


def wait_for(check, description, timeout=20):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if result := check():
            return result
        time.sleep(0.08)
    raise AssertionError(f"Timed out waiting for {description}")


def windows(process, kind):
    result = []

    @window_callback
    def visit(handle, _):
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(handle, ctypes.byref(pid))
        if pid.value == process and user32.IsWindowVisible(handle) and window_class(handle) == kind:
            result.append(handle)
        return True

    user32.EnumWindows(visit, 0)
    return result


def window_class(handle):
    name = ctypes.create_unicode_buffer(80)
    user32.GetClassNameW(handle, name, len(name))
    return name.value


def window_text(handle):
    text = ctypes.create_unicode_buffer(256)
    user32.GetWindowTextW(handle, text, len(text))
    return text.value


def window_pid(handle):
    pid = wintypes.DWORD()
    user32.GetWindowThreadProcessId(handle, ctypes.byref(pid))
    return pid.value


def foreground(process_id):
    handle = user32.GetForegroundWindow()
    if not handle or window_pid(handle) != process_id:
        raise ForegroundLost("The disposable editor does not own the foreground")
    return handle


def require_foreground(handle):
    if user32.GetForegroundWindow() != handle:
        raise ForegroundLost(f"Window {handle} lost foreground ownership")


def window_at(point):
    return user32.GetAncestor(user32.WindowFromPoint(wintypes.POINT(*point)), 2)


def rect(handle):
    area = wintypes.RECT()
    assert user32.GetWindowRect(handle, ctypes.byref(area))
    return area.left, area.top, area.right, area.bottom


def powershell_ui(command):
    command = """
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
""" + command
    encoded = base64.b64encode(command.encode("utf-16-le")).decode()
    result = subprocess.run(["powershell.exe", "-NoProfile", "-EncodedCommand", encoded],
                            capture_output=True, timeout=15, check=False, creationflags=subprocess.CREATE_NO_WINDOW)
    if result.returncode == 2:
        return None
    if result.returncode == 3:
        raise ForegroundLost("UI Automation target lost foreground ownership")
    if result.returncode:
        raise RuntimeError(result.stderr.decode("utf-8", errors="replace"))
    return result.stdout.decode("utf-8-sig").strip()


def _automation_root(handle):
    # Windows includes owned windows in Descendants. Identical automation
    # IDs in sibling viewports must resolve to the requested native host.
    return f"""
$root = [System.Windows.Automation.AutomationElement]::FromHandle([IntPtr]{handle})
$walker = [System.Windows.Automation.TreeWalker]::RawViewWalker
function Test-EditorWindowElement($element) {{
    while ($null -ne $element) {{
        $window = $element.Current.NativeWindowHandle
        if ($window -ne 0) {{ return $window -eq {handle} }}
        $element = $walker.GetParent($element)
    }}
    return $false
}}
"""


def widget(handle, automation_id, horizontal=0.5):
    command = _automation_root(handle) + f"""
$condition = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::AutomationIdProperty, '{automation_id.replace("'", "''")}')
$items = @($root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $condition) |
    Where-Object {{ Test-EditorWindowElement $_ }})
if ($items.Count -ne 1) {{ exit 2 }}
$r = $items[0].Current.BoundingRectangle
if ($r.IsEmpty -or $r.Width -le 0 -or $r.Height -le 0) {{ exit 2 }}
"""
    command += f'Write-Output ("{{0}},{{1}}" -f [int]($r.X + $r.Width * {horizontal}), [int]($r.Y + $r.Height * 0.5))'
    result = powershell_ui(command)
    return tuple(map(int, result.split(","))) if result else None


def automation_snapshot(handle, process_id, id_pattern="."):
    """Inspect current screen-space names, values, roles, patterns and focus."""
    data = powershell_ui(_automation_root(handle) + f"""
if ($root.Current.ProcessId -ne {process_id}) {{ throw 'UI Automation target changed process' }}
$items = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants,
    [System.Windows.Automation.Condition]::TrueCondition)
$rows = @(
  foreach ($item in $items) {{
    $current = $item.Current
    if ($current.AutomationId -notmatch '{id_pattern.replace("'", "''")}') {{ continue }}
    if (-not (Test-EditorWindowElement $item)) {{ continue }}
    $rect = $current.BoundingRectangle
    if ($current.IsOffscreen -or $rect.IsEmpty) {{ continue }}
    $patterns = @($item.GetSupportedPatterns() | ForEach-Object {{ $_.ProgrammaticName }})
    $value = $null
    if ($patterns -contains 'ValuePatternIdentifiers.Pattern') {{
      $value = $item.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value
    }}
    @{{
      id = $current.AutomationId
      name = $current.Name
      role = $current.ControlType.ProgrammaticName
      enabled = $current.IsEnabled
      focused = $current.HasKeyboardFocus
      bounds = @($rect.X, $rect.Y, $rect.Width, $rect.Height)
      patterns = $patterns
      value = $value
    }}
  }}
)
ConvertTo-Json -InputObject $rows -Compress -Depth 4
""")
    return json.loads(data)


def automation_act(handle, process_id, automation_id, operation, value=""):
    """Act via the native provider after verifying the observed host and widget."""
    require_foreground(handle)
    encoded = base64.b64encode(value.encode("utf-8")).decode()
    pattern, action = {
        "invoke": ("InvokePattern", "$pattern.Invoke()"),
        "value": ("ValuePattern", "$pattern.SetValue($value)"),
    }[operation]
    powershell_ui(_automation_root(handle) + f"""
if ($root.Current.ProcessId -ne {process_id}) {{ throw 'UI Automation target changed process' }}
$condition = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::AutomationIdProperty, '{automation_id.replace("'", "''")}')
$items = @($root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $condition) |
    Where-Object {{ Test-EditorWindowElement $_ }})
if ($items.Count -ne 1 -or $items[0].Current.IsOffscreen -or -not $items[0].Current.IsEnabled) {{
    throw 'UI Automation target is missing, disabled or ambiguous'
}}
Add-Type -Name Foreground -Namespace Native -MemberDefinition '
  [System.Runtime.InteropServices.DllImport("user32.dll")] public static extern System.IntPtr GetForegroundWindow();
'
if ([Native.Foreground]::GetForegroundWindow() -ne [IntPtr]{handle}) {{ exit 3 }}
$pattern = $items[0].GetCurrentPattern([System.Windows.Automation.{pattern}]::Pattern)
$value = [System.Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('{encoded}'))
{action}
""")


def move(point):
    assert user32.SetCursorPos(*point)


def cursor_position():
    cursor = wintypes.POINT()
    assert user32.GetCursorPos(ctypes.byref(cursor))
    return cursor.x, cursor.y


def left(down):
    user32.mouse_event(0x0002 if down else 0x0004, 0, 0, 0, 0)


def key(code, down):
    user32.keybd_event(code, 0, 0 if down else 0x0002, 0)


def press_keys(handle, *keys):
    held = []
    try:
        for code in keys:
            require_foreground(handle)
            key(code, True)
            held.append(code)
    finally:
        for code in reversed(held):
            key(code, False)


def type_text(handle, value):
    class KeyboardInput(ctypes.Structure):
        _fields_ = [("vk", wintypes.WORD), ("scan", wintypes.WORD), ("flags", wintypes.DWORD),
                    ("time", wintypes.DWORD), ("extra", ctypes.c_size_t)]

    class MouseInput(ctypes.Structure):
        _fields_ = [("x", wintypes.LONG), ("y", wintypes.LONG), ("data", wintypes.DWORD),
                    ("flags", wintypes.DWORD), ("time", wintypes.DWORD), ("extra", ctypes.c_size_t)]

    class InputData(ctypes.Union):
        _fields_ = [("keyboard", KeyboardInput), ("mouse", MouseInput)]

    class Input(ctypes.Structure):
        _fields_ = [("type", wintypes.DWORD), ("data", InputData)]

    units = value.encode("utf-16-le")
    if not units:
        return
    events = (Input * len(units))()
    for offset in range(0, len(units), 2):
        code = int.from_bytes(units[offset:offset + 2], "little")
        for index, flags in ((offset, 4), (offset + 1, 6)):  # Unicode down and up
            events[index] = Input(1, InputData(keyboard=KeyboardInput(0, code, flags, 0, 0)))
    require_foreground(handle)
    if user32.SendInput(len(events), events, ctypes.sizeof(Input)) != len(events):
        raise ctypes.WinError()


def is_filename_edit(dialog, edit):
    if window_class(edit) != "Edit":
        return False
    filename_box = user32.GetDlgItem(dialog, 0x47C)  # cmb13
    return (edit == filename_box or user32.IsChild(filename_box, edit)) if filename_box else user32.GetDlgCtrlID(edit) in (1001, 0x480)


def submit_fixture_path(process_id, owner, path, *, saving):
    """Submit an exact path to a verified process-owned Windows file picker."""
    if path.exists() == saving:
        raise ValueError(f"Unexpected fixture path state: {path}")
    def controls():
        dialogs = [handle for handle in windows(process_id, "#32770") if user32.GetWindow(handle, 4) == owner]  # GW_OWNER
        if not dialogs:
            return None
        dialog, = dialogs
        filenames = []

        @window_callback
        def find_edit(handle, _):
            if is_filename_edit(dialog, handle) and user32.IsWindowVisible(handle):
                filenames.append(handle)
            return True

        user32.EnumChildWindows(dialog, find_edit, 0)
        accept = user32.GetDlgItem(dialog, 1)  # IDOK
        if not filenames or not accept:
            return None
        filename, = filenames
        if window_pid(filename) != process_id or window_pid(accept) != process_id:
            raise RuntimeError("The file picker controls changed owner")
        return dialog, filename, accept

    try:
        dialog, filename, accept = wait_for(controls, "the disposable editor's file picker")
    except AssertionError as error:
        observed = [(window_text(handle), user32.GetWindow(handle, 4)) for handle in windows(process_id, "#32770")]
        raise RuntimeError(f"No file picker controls found for owner {owner}. Observed dialogs: {observed}") from error
    intended = ctypes.create_unicode_buffer(str(path))
    entered = ctypes.create_unicode_buffer(len(intended) + 1)
    result = ctypes.c_size_t()
    abort_if_hung = 2
    if not user32.SendMessageTimeoutW(filename, 0x000C, 0, intended, abort_if_hung, 2000, ctypes.byref(result)):  # WM_SETTEXT
        raise RuntimeError("The file picker filename field did not respond")
    if (not user32.SendMessageTimeoutW(filename, 0x000D, len(entered), entered, abort_if_hung, 2000, ctypes.byref(result))
            or entered.value != intended.value):
        raise RuntimeError("The file picker did not accept the fixture path")
    if path.exists() == saving or user32.GetWindow(dialog, 4) != owner or window_pid(dialog) != process_id:
        raise RuntimeError("The fixture path or file picker ownership changed before submission")
    if not user32.PostMessageW(dialog, 0x0111, 1, accept):  # WM_COMMAND / IDOK
        raise RuntimeError("The file picker could not be submitted")


def choose_file(dialog, process_id, path, owner=None):
    """Enter a fixture path into the foreground file dialog owned by the test editor."""
    if dialog != foreground(process_id) or dialog not in windows(process_id, "#32770") or (
        owner is not None and user32.GetAncestor(dialog, 3) != owner
    ):
        raise RuntimeError("Expected the disposable editor's foreground Windows file dialog")

    def focused_filename():
        require_foreground(dialog)
        edit = gui_state(dialog).focus
        if edit and user32.GetAncestor(edit, 2) == dialog and is_filename_edit(dialog, edit):
            return edit
        return None

    press_keys(dialog, 0x12, ord("N"))
    edit = wait_for(focused_filename, "the native file picker filename field to receive focus", timeout=4)
    press_keys(dialog, 0x11, ord("A"))
    expected = str(path)
    type_text(dialog, expected)

    def fixture_filename():
        if focused_filename() != edit:
            raise RuntimeError("The native file picker filename field lost focus")
        # Cross-process edit text requires WM_GETTEXT. Allow room to detect a suffix.
        actual = ctypes.create_unicode_buffer(len(expected.encode("utf-16-le")) // 2 + 2)
        copied = ctypes.c_size_t()
        return (user32.SendMessageTimeoutW(edit, 0x000D, len(actual), actual, 2, 500, ctypes.byref(copied))
                and actual.value == expected)

    wait_for(fixture_filename, "the native file picker to contain the exact fixture path", timeout=4)
    press_keys(dialog, 0x0D)


def begin_press(host, point):
    # An editor launched by an unattended console can start behind another app.
    # Raise only the test window and make sure the click really targets it.
    raised = user32.GetForegroundWindow() != host
    if raised:
        assert user32.SetWindowPos(host, wintypes.HWND(-1), 0, 0, 0, 0, 0x0013)  # HWND_TOPMOST, preserve bounds and activation
    try:
        move(point)
        target = window_at(point)
        assert target == host, f"Another window covers the drag source at {point} (expected {host}, found {target})."
        left(True)
        wait_for(lambda: user32.GetForegroundWindow() == host, "source window focus")
    finally:
        if raised:
            assert user32.SetWindowPos(host, wintypes.HWND(-2), 0, 0, 0, 0, 0x0013)  # HWND_NOTOPMOST


def begin_drag(host, source, after):
    begin_press(host, source)
    wait_for(lambda: gui_state(host).capture == host, "native pointer capture")
    move(tuple((start + end) // 2 for start, end in zip(source, after)))
    move(after)
