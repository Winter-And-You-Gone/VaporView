"""Exercise the GUI actions against the Release SDK and a paired H1/H2 fixture."""

import json
from pathlib import Path
import struct
import sys
import tempfile
import time
import tkinter as tk
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'sdk/session/python'), str(ROOT / 'sdk/session/viewer')]
import session_viewer as gui
from session_sdk_python_test import TIME_US, SEQUENCE, waveform_payload, dat_record


class ViewerTest(unittest.TestCase):
    def test_actions(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / '实采 会话'
            (source / 'raw').mkdir(parents=True)
            (source / 'sensors').mkdir()
            (source / 'session.json').write_text('{"session_format_version":1,"session_name":"fixture"}', 'utf-8')
            (source / 'sensors/devices.csv').write_text('record_timestamp_us,nav_lat_deg\n' + ''.join(
                f'{TIME_US + i},23.2\n' for i in range(225)), 'utf-8')
            (source / 'raw/waveform.dat').write_bytes(struct.pack('<8sIIHH', b'VVRAWDAT', 2, 20, 5, 0) +
                dat_record(waveform_payload(48, [(16777217, -100), (2, -101)]), SEQUENCE))
            root = tk.Tk()
            root.withdraw()
            view = gui.Viewer(root)
            self.addCleanup(view.close)
            errors = []

            def idle():
                deadline = time.monotonic() + 15
                while view.busy and time.monotonic() < deadline:
                    root.update()
                    time.sleep(.005)
                root.update()
                self.assertFalse(view.busy)
                self.assertEqual(errors, [])

            def choose(category):
                view.listbox.selection_clear(0, 'end')
                view.listbox.selection_set(view.categories.index(category))
                view.category_changed()
                idle()

            library = ROOT / 'build/Release/vaporview_session_sdk.dll'
            session_class = gui.Session
            with patch.object(gui, 'Session', side_effect=lambda path, **_: session_class(path, library=library)), \
                    patch.object(gui.messagebox, 'showerror', side_effect=lambda *a, **kw: errors.append(a)):
                view.open(source)
                idle()
                self.assertIn(view.session.version, view.version.get())
                choose('sensors')
                self.assertEqual(len(view.rows), 200)
                with patch.object(gui.filedialog, 'askdirectory', return_value=tmp):
                    view.export_btn.invoke()
                    idle()
                self.assertEqual(len((Path(tmp) / 'sensors.csv').read_text('utf-8').splitlines()), 226)
                view.first.set(str(TIME_US + 222))
                view.last.set(str(TIME_US + 223))
                view.query_btn.invoke()
                idle()
                self.assertEqual([r.ordinal for r in view.rows], [222, 223])
                view.first.set('')
                view.last.set('')
                choose('waveforms')
                view.wave_btn.invoke()
                idle()
                text = view.detail.get('1.0', 'end')
                for token in ('H1（2 点）', 'H2（2 点）', '16777217.0', '-101.0'):
                    self.assertIn(token, text)
                with patch.object(gui.filedialog, 'askdirectory', return_value=tmp):
                    view.export_btn.invoke()
                    idle()
                rows = [json.loads(s) for s in (Path(tmp) / 'waveforms.jsonl').read_text('utf-8').splitlines()]
                self.assertEqual([r['samples'] for r in rows if 'samples' in r], [[16777217, 2], [-100, -101]])


if __name__ == '__main__':
    unittest.main()
