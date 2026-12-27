#!/usr/bin/env python3
"""Opens every page and the main windows of the program and saves a picture of each.
Run by tests/look/compare_look.sh, once for each of the two programs to compare."""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "render_equiv"))
from clip_common import GcsApi, T, settle, snap  # noqa: E402

WINDOWS = ("settingsWindow", "aboutWindow", "gpuInfoDialog", "updateDialog", "reportDialog", "timelineExportDialog")


def main():
    api = GcsApi(timeout=90)
    api.wait_for("!!editingWorkspaceLoader.item", 60)
    snap("00_start.png")
    T.load_fixture(api, "look")
    api.exec("root.timelinePanelRef.selectClipById ? root.timelinePanelRef.selectClipById('c1') : 0; return true;")
    for n, name in enumerate(api.eval("[root.currentWorkspace].concat(['Logging', 'Editing', 'Effects', 'Colour', 'Render'])")[1:]):
        api.exec(f"root.currentWorkspace = '{name}'; return true;"); settle()
        snap(f"1{n}_{name}.png")
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    for n, w in enumerate(WINDOWS):
        api.exec(f"{w}.show(); return true;"); settle()
        snap(f"2{n}_{w}.png")
        if w == "aboutWindow":
            for p in (1, 2):
                api.exec(f"{w}.page = {p}; return true;"); settle()
                snap(f"2{n}_{w}_{p}.png")
        api.exec(f"{w}.close(); return true;"); settle()
    api.exec("openProjectDialog.open(); return true;")
    time.sleep(2)              # (another process may draw it: there is nothing to ask)
    snap("30_file_dialog.png")
    api.exec("openProjectDialog.close(); return true;"); settle()
    # how the program itself says it looks
    print("LOOK", api.eval("JSON.stringify([Theme.windowBackground, Theme.panelBackground, Theme.textPrimary, Theme.accent].map(String)"
                           ".concat([root.font.family, root.font.pixelSize, Backend.platformName, root.palette.window, root.palette.button, root.palette.buttonText].map(String)))"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
