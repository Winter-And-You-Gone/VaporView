"""Standalone read-only Session viewer using the public Python SDK."""

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import sys
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

from vaporview_session import Session, UINT64_MAX

VERSION = "1.0.0"
LIMIT = 200
NAMES = {
    "sensors": "设备与导航汇总", "navigation_raw": "导航原始数据", "pressure_raw": "气压原始数据",
    "temperature_humidity_raw": "温湿度原始数据", "distance_raw": "测距原始数据",
    "waveforms": "波形采样 · H1/H2", "cycle_features": "周期特征与质量",
    "tcp_peaks": "TCP 峰值", "concentrations": "浓度与定标参数",
}


def time_range(first, last):
    def parse(text, default):
        text = text.strip()
        if not text:
            return default
        if not text.isascii() or not text.isdecimal() or int(text) > UINT64_MAX:
            raise ValueError("请输入有效的 Unix 微秒时间戳。")
        return int(text)

    bounds = parse(first, 0), parse(last, UINT64_MAX)
    if bounds[0] > bounds[1]:
        raise ValueError("开始时间必须小于或等于结束时间。")
    return bounds


def preview(session, category, bounds):
    rows = []

    def collect(record):
        rows.append(record)
        return len(rows) < LIMIT

    result = session.visit(category, collect, *bounds)
    return rows, '' if result.cancelled else result.message


def open_session(path):
    dll = Path(sys.executable).parent / 'bin' / 'vaporview_session_sdk.dll' if getattr(sys, 'frozen', False) else None
    session = Session(path, library=dll)
    try:
        meta = session.metadata()
        cats = session.categories()
        return session, meta.value, cats.value, ' '.join(filter(None, (session.open_warning, meta.warning, cats.warning)))
    except Exception:
        session.close()
        raise


def format_json(fields):
    return json.dumps(fields, ensure_ascii=False, indent=2)


class Viewer:
    def __init__(self, root):
        self.root = root
        self.session = None
        self.categories = []
        self.rows = []
        self.worker = ThreadPoolExecutor(max_workers=1)
        self.busy = self.closing = False
        root.title(f"VaporView Session 查看器  {VERSION}")
        root.geometry("1060x700")
        root.minsize(800, 540)
        root.protocol('WM_DELETE_WINDOW', self.close)
        root.option_add('*Font', ('Microsoft YaHei UI', 10))
        style = ttk.Style(root)
        style.configure('Treeview', rowheight=26)
        header = tk.Frame(root, bg='#183448', padx=18, pady=12)
        header.pack(fill='x')
        tk.Label(header, text='VaporView  /  Session 查看器', bg='#183448', fg='white',
                 font=('Microsoft YaHei UI', 16, 'bold')).pack(side='left')
        self.open_btn = ttk.Button(header, text='打开 Session…', command=self.choose)
        self.open_btn.pack(side='right')
        self.version = tk.StringVar(value=f'独立程序 {VERSION}')
        tk.Label(header, textvariable=self.version, bg='#183448', fg='#c5d6df', padx=16).pack(side='right')
        self.path = tk.StringVar(value='请选择采集任务的 Session 文件夹')
        ttk.Label(root, textvariable=self.path, padding=(14, 8)).pack(fill='x')
        main = ttk.Frame(root, padding=(14, 0, 14, 6))
        main.pack(fill='both', expand=True)
        side = ttk.Frame(main, padding=(0, 0, 12, 0))
        side.pack(side='left', fill='y')
        ttk.Label(side, text='数据类别').pack(anchor='w', pady=(0, 5))
        self.listbox = tk.Listbox(side, width=19, relief='flat', exportselection=False,
                                  selectbackground='#206b80', activestyle='none')
        self.listbox.pack(fill='both', expand=True)
        self.listbox.bind('<<ListboxSelect>>', self.category_changed)
        body = ttk.Frame(main)
        body.pack(fill='both', expand=True)
        ttk.Label(body, text='时间范围（Unix 微秒，留空表示不限）').pack(anchor='w')
        bar = ttk.Frame(body)
        bar.pack(fill='x', pady=(4, 8))
        self.first, self.last = tk.StringVar(), tk.StringVar()
        for label, var in [('起', self.first), ('止', self.last)]:
            ttk.Label(bar, text=label).pack(side='left')
            ttk.Entry(bar, textvariable=var, width=18).pack(side='left', padx=(4, 8))
        self.query_btn = ttk.Button(bar, text='查询', command=self.query)
        self.query_btn.pack(side='left')
        self.export_btn = ttk.Button(bar, text='导出…', command=self.export)
        self.export_btn.pack(side='right')
        panes = ttk.Panedwindow(body, orient='vertical')
        panes.pack(fill='both', expand=True)
        records = ttk.Frame(panes)
        panes.add(records, weight=3)
        self.table = ttk.Treeview(records, columns=('ord', 'ts', 'seq', 'value'), show='headings', selectmode='browse')
        for key, title, width in [('ord', '序号', 60), ('ts', '采集时间 / µs', 155), ('seq', '源序号', 110), ('value', '代表字段', 275)]:
            self.table.heading(key, text=title)
            self.table.column(key, width=width, minwidth=40, stretch=(key == 'value'))
        scroll = ttk.Scrollbar(records, command=self.table.yview)
        self.table.configure(yscrollcommand=scroll.set)
        scroll.pack(side='right', fill='y')
        self.table.pack(fill='both', expand=True)
        self.table.bind('<<TreeviewSelect>>', self.selected)
        details = ttk.Frame(panes)
        panes.add(details, weight=2)
        tools = ttk.Frame(details)
        tools.pack(fill='x', pady=4)
        ttk.Label(tools, text='记录详情').pack(side='left')
        self.wave_btn = ttk.Button(tools, text='查看选中帧采样', command=self.wave)
        self.wave_btn.pack(side='right')
        self.detail = tk.Text(details, height=7, wrap='word', relief='flat', padx=8, pady=5, state='disabled')
        scroll = ttk.Scrollbar(details, command=self.detail.yview)
        self.detail.configure(yscrollcommand=scroll.set)
        scroll.pack(side='right', fill='y')
        self.detail.pack(fill='both', expand=True)
        self.status = tk.StringVar(value='就绪')
        ttk.Label(root, textvariable=self.status, padding=(14, 6), wraplength=780).pack(fill='x')
        self.controls()

    def show_detail(self, text):
        self.detail.configure(state='normal')
        self.detail.delete('1.0', 'end')
        self.detail.insert('end', text)
        self.detail.configure(state='disabled')

    def category(self):
        selected = self.listbox.curselection()
        return self.categories[selected[0]] if selected else None

    def controls(self):
        ready = not self.busy and bool(self.category())
        for w, enabled in [(self.open_btn, not self.busy), (self.query_btn, ready), (self.export_btn, ready),
                           (self.wave_btn, ready and self.category() == 'waveforms' and self.table.selection())]:
            w.configure(state='normal' if enabled else 'disabled')
        self.listbox.configure(state='disabled' if self.busy else 'normal')

    def run(self, text, operation, done):
        if self.busy:
            return
        self.busy = True
        self.controls()
        self.status.set(text)
        future = self.worker.submit(operation)

        def finish():
            if not future.done():
                self.root.after(60, finish)
                return
            self.busy = False
            self.controls()
            try:
                done(future.result())
            except Exception as error:
                self.status.set(f'操作失败 · {error}')
                if not self.closing:
                    messagebox.showerror('Session 查看器', str(error), parent=self.root)
            if self.closing:
                self.close()
        self.root.after(20, finish)

    def close(self):
        self.closing = True
        if self.busy:
            self.status.set('当前操作结束后关闭…')
            return
        if self.session:
            self.session.close()
        self.worker.shutdown(wait=True)
        self.root.destroy()

    def choose(self):
        path = filedialog.askdirectory(title='打开 Session 目录', mustexist=True)
        if path:
            self.open(path)

    def open(self, path):
        def opened(result):
            if self.session:
                self.session.close()
            self.session, meta, self.categories, warning = result
            self.path.set(str(path))
            self.version.set(f'独立程序 {VERSION}   ·   SDK {self.session.version}')
            self.first.set('')
            self.last.set('')
            self.clear()
            self.listbox.delete(0, 'end')
            for category in self.categories:
                self.listbox.insert('end', NAMES.get(category, category))
            self.show_detail(format_json(meta))
            self.status.set(warning or f'已打开 · {len(self.categories)} 个数据类别，选择类别即可预览')
            self.controls()
        self.run('正在通过 SDK 打开 Session…', lambda: open_session(path), opened)

    def clear(self):
        self.rows = []
        self.table.delete(*self.table.get_children())
        self.show_detail('')
        self.controls()

    def category_changed(self, _event=None):
        if not self.busy and self.category():
            self.clear()
            self.query()

    def bounds(self):
        try:
            return time_range(self.first.get(), self.last.get())
        except ValueError as error:
            messagebox.showerror('时间范围', str(error), parent=self.root)

    def query(self):
        bounds, cat = self.bounds(), self.category()
        if not bounds or not cat:
            return
        self.clear()

        def loaded(result):
            self.rows, warning = result
            for i, row in enumerate(self.rows):
                fields = row.fields
                keys = [k for k in ('fpga_channel', 'initial_concentration', 'unit', 'original_points', 'peak') if k in fields]
                summary = '   '.join(f'{k}={str(fields[k])[:50]}' for k in (keys or list(fields)[:3]))
                self.table.insert('', 'end', iid=str(i), values=(row.ordinal, row.timestamp_us, row.sequence if row.sequence is not None else '—', summary))
            if self.rows:
                self.table.selection_set('0')
            self.status.set(f'预览 {len(self.rows)} 条（最多 {LIMIT} 条）  {warning}')
        self.run('正在查询…', lambda: preview(self.session, cat, bounds), loaded)

    def selected(self, _event=None):
        ids = self.table.selection()
        if ids:
            self.show_detail(format_json(self.rows[int(ids[0])].fields))
        self.controls()

    def wave(self):
        ordinal = self.rows[int(self.table.selection()[0])].ordinal

        def loaded(result):
            frame = result.value
            parts = [(name, samples) for name, samples in [('H1', frame.h1), ('H2', frame.h2), ('RAW', frame.raw), ('Harmonic', frame.harmonic)] if samples]
            lines = [f'帧 {ordinal}   ·   {frame.record.timestamp_us} µs']
            for name, samples in parts:
                lines.append(f'{name}（{len(samples)} 点） 前 {min(len(samples), 16)} 点\n' + ', '.join(map(str, samples[:16])))
            if not parts:
                lines.append('本帧无有效采样点。')
            self.show_detail('\n\n'.join(lines))
            self.status.set(result.warning or '已读取波形 · 导出可保存完整采样')
        self.run('正在读取波形…', lambda: self.session.read_waveform(ordinal), loaded)

    def export(self):
        bounds, cat = self.bounds(), self.category()
        if not bounds or not cat:
            return
        dest = filedialog.askdirectory(title='选择 Session 以外的导出目录', mustexist=True)
        if dest:
            self.run('正在导出选定时间范围的全部记录…', lambda: self.session.export(cat, dest, *bounds),
                     lambda r: self.status.set(f'已导出 {r.value} 条 · {dest}  {r.warning}'))


if __name__ == '__main__':
    root = tk.Tk()
    viewer = Viewer(root)
    if len(sys.argv) == 2:
        viewer.open(Path(sys.argv[1]).resolve())
    root.mainloop()
