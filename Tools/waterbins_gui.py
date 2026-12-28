#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Window for editing the water files. Keep it next to waterbins.py and run:  python waterbins_gui.py"""
from __future__ import division

import colorsys, copy, math, os
try:    # Python 2
    import Tkinter as tk
    import tkColorChooser as colorchooser
    import tkFileDialog as filedialog
    import tkMessageBox as messagebox
except ImportError:    # Python 3
    import tkinter as tk
    from tkinter import colorchooser, filedialog, messagebox

import waterbins as wb

MAP_NAMES = ["Eastern Kingdoms (0)", "Kalimdor (1)", "Outland (530)", "Northrend (571)"]
MAPS = dict(zip(MAP_NAMES, [0, 1, 530, 571]))


def finite(value):
    return not (math.isnan(value) or math.isinf(value))


class Dropdown(tk.OptionMenu):
    """A read-only list of choices; Tk in Python 2.6 has no combo box."""

    def __init__(self, parent, variable, choices, command=None):
        self.variable, self.command = variable, command
        tk.OptionMenu.__init__(self, parent, variable, "")
        self.fill(choices)

    def fill(self, choices):
        menu = self["menu"]
        menu.delete(0, "end")
        for choice in choices:
            menu.add_command(label=choice, command=lambda c=choice: self.choose(c))

    def choose(self, choice):
        self.variable.set(choice)
        if self.command:
            self.command()


class App:
    def __init__(self, root):
        self.root, self.folder, self.dirty = root, None, False
        self.chunks, self.tiles, self.presets, self.undo_stack = {}, [], [], []
        self.cx, self.cy, self.scale, self.last = 0.0, 0.0, 0.03, None
        root.title("Water editor")
        root.geometry("1100x750")
        top = tk.Frame(root, padx=4, pady=4)
        top.pack(fill="x")
        tk.Button(top, text="Open data folder…", command=self.open).pack(side="left")
        tk.Button(top, text="Save", command=self.save).pack(side="left", padx=4)
        tk.Button(top, text="Undo paint", command=self.undo).pack(side="left")
        self.status = tk.Label(top, text="Open the folder that holds the three .bin files.")
        self.status.pack(side="left", padx=10)
        tabs = tk.Frame(root)
        tabs.pack(fill="x")
        self.page = tk.StringVar(value="map")
        for value, text in (("map", "Map"), ("types", "Water types")):
            tk.Radiobutton(tabs, text=text, value=value, variable=self.page, indicatoron=False, width=14,
                           command=self.show_page).pack(side="left")
        book = tk.Frame(root)
        book.pack(fill="both", expand=True)
        self.pages = {"map": self.build_map(book), "types": self.build_types(book)}
        self.show_page()
        root.protocol("WM_DELETE_WINDOW", self.close)

    # ---- layout
    def show_page(self):
        for page in self.pages.values():
            page.pack_forget()
        self.pages[self.page.get()].pack(fill="both", expand=True)

    def build_map(self, book):
        page = tk.Frame(book)
        side = tk.Frame(page, padx=6, pady=6)
        side.pack(side="left", fill="y")

        def label(text):
            tk.Label(side, text=text).pack(anchor="w", pady=(8, 0))

        label("Map")
        self.map_var = tk.StringVar(value=MAP_NAMES[0])
        Dropdown(side, self.map_var, MAP_NAMES, self.centre_on_data).pack(fill="x")
        label("Go to X, Y (from .gps)")
        self.goto = tk.Entry(side)
        self.goto.pack(fill="x")
        self.goto.bind("<Return>", self.go)
        label("Left mouse button")
        self.mode = tk.StringVar(value="type")
        for value, text in (("type", "Paint water type"), ("erase", "Remove water type"), ("flow", "Paint river flow")):
            tk.Radiobutton(side, text=text, value=value, variable=self.mode).pack(anchor="w")
        label("Water type")
        self.paint_type = tk.StringVar()
        self.type_menu = Dropdown(side, self.paint_type, [])
        self.type_menu.pack(fill="x")

        def slider(text, low, high, value):
            label(text)
            var = tk.DoubleVar(value=value)
            tk.Scale(side, from_=low, to=high, variable=var, orient="horizontal",
                     resolution=(high - low) / 100 if high <= 1 else 1, length=190).pack(fill="x")
            return var

        self.radius = slider("Brush radius (yards)", 5, 300, 50)
        self.heading = slider("Flow heading (0 north, 90 east)", 0, 359, 90)
        self.speed = slider("Flow speed (0 = still)", 0, 1, 0.3)
        label("Right-drag: move.  Wheel: zoom.\nThere is no terrain picture: find\nplaces by their .gps position.")
        self.canvas = tk.Canvas(page, bg="#14181d", highlightthickness=0)
        self.canvas.pack(side="left", fill="both", expand=True)
        c = self.canvas
        c.bind("<Button-1>", self.press)
        c.bind("<B1-Motion>", self.stroke)
        c.bind("<ButtonRelease-1>", lambda e: self.draw())
        c.bind("<Button-3>", lambda e: setattr(self, "last", (e.x, e.y)))
        c.bind("<B3-Motion>", self.pan)
        c.bind("<Button-4>", lambda e: self.zoom(1.25))
        c.bind("<Button-5>", lambda e: self.zoom(0.8))
        c.bind("<Motion>", self.hover)
        c.bind("<Configure>", lambda e: self.draw())
        root = self.root
        root.bind_all("<MouseWheel>", self.wheel)    # Windows sends the wheel to the widget with the focus
        return page

    def build_types(self, book):
        page = tk.Frame(book, padx=6, pady=6)
        left = tk.Frame(page)
        left.pack(side="left", fill="y")
        self.listbox = tk.Listbox(left, width=16, exportselection=False)
        self.listbox.bind("<<ListboxSelect>>", lambda e: self.show_preset())
        tk.Button(left, text="Duplicate as new", command=self.duplicate).pack(side="bottom", fill="x")
        self.listbox.pack(fill="y", expand=True)    # packed last, so a short window cannot hide the button
        form = tk.Frame(page, padx=12)
        form.pack(side="left", fill="both", expand=True)
        self.entries = {}
        names = [n for n, _ in wb.FIELDS] + ["tiles", "masks"]
        for row, name in enumerate(names):
            tk.Label(form, text=name).grid(row=row, column=0, sticky="w", pady=2)
            self.entries[name] = tk.Entry(form, width=60)
            self.entries[name].grid(row=row, column=1, sticky="we")
            if name in ("scatteringTop", "scatteringBottom"):
                button = tk.Button(form, text="Pick colour", command=lambda n=name: self.pick(n))
                button.grid(row=row, column=2, padx=4)
        tk.Button(form, text="Apply to this type", command=self.apply_form).grid(row=len(names), column=1,
                                                                                  sticky="w", pady=8)
        tk.Label(form, text="Apply, then Save. tiles = wave layers (-1 none); masks = foam textures (-1 none).").grid(
            row=len(names) + 1, column=0, columnspan=3, sticky="w")
        return page

    # ---- files
    def path(self, name):
        return os.path.join(self.folder, name)

    def open(self):
        folder = filedialog.askdirectory(title="Folder with waterdata.bin, watertypes.bin, waterflow.bin")
        if not folder:
            return
        self.folder = folder
        try:
            self.presets = wb.load_presets(self.path("waterdata.bin"))
            self.chunks = wb.read_types(self.path("watertypes.bin"))
            self.tiles = wb.read_flow(self.path("waterflow.bin"))
        except Exception as error:
            messagebox.showerror("Could not open", str(error))
            return
        self.undo_stack, self.dirty = [], False
        self.refresh_list()
        self.centre_on_data()
        self.status["text"] = folder

    def save(self):
        if not self.folder:
            return
        try:
            wb.apply_presets(self.path("waterdata.bin"), self.presets)
            wb.write_types(self.path("watertypes.bin"), self.chunks)
            wb.write_flow(self.path("waterflow.bin"), self.tiles)
        except Exception as error:
            messagebox.showerror("Not saved", str(error))
            return
        self.dirty = False
        self.status["text"] = "Saved (originals kept as .bak). Restart the client to load the changes."

    def close(self):
        if not self.dirty or messagebox.askyesno("Unsaved changes", "Close without saving?"):
            self.root.destroy()

    # ---- water types
    def refresh_list(self, select=0):
        self.listbox.delete(0, "end")
        for p in self.presets:
            self.listbox.insert("end", p["id"])
        self.type_menu.fill([str(p["id"]) for p in self.presets])
        if self.presets:
            if not self.paint_type.get():
                self.paint_type.set(str(self.presets[0]["id"]))
            self.listbox.selection_set(select)
            self.show_preset()

    def current(self):
        selected = self.listbox.curselection()
        return self.presets[int(selected[0])] if selected else None    # text on some Tk builds

    def show_preset(self):
        p = self.current()
        for name, entry in self.entries.items():
            entry.delete(0, "end")
            if p:
                entry.insert(0, ", ".join("%g" % v for v in p[name]))

    def apply_form(self):
        p = self.current()
        if not p:
            return
        new = {}
        try:
            for name, entry in self.entries.items():
                kind = int if name in ("tiles", "masks") else float
                new[name] = [kind(v) for v in entry.get().split(",")]
                if len(new[name]) != len(p[name]) or not all(finite(v) for v in new[name]):
                    raise ValueError("%s needs %d numbers" % (name, len(p[name])))
        except ValueError as error:
            messagebox.showerror("Check the values", str(error))
            return
        p.update(new)
        self.dirty = True
        self.status["text"] = "Water type %d changed (not saved yet)." % p["id"]

    def pick(self, name):
        p = self.current()
        if not p:
            return
        # the file holds linear colours; the picker works in screen colours
        shown = "#" + "".join("%02x" % int(round(255 * min(max(v, 0), 1) ** (1 / 2.2))) for v in p[name][:3])
        rgb = colorchooser.askcolor(shown)[0]
        if rgb:
            values = ["%g" % round((v / 255) ** 2.2, 6) for v in rgb] + ["%g" % p[name][3]]
            self.entries[name].delete(0, "end")
            self.entries[name].insert(0, ", ".join(values))

    def duplicate(self):
        p = self.current()
        if not p:
            return
        new = copy.deepcopy(p)
        new["id"] = max(q["id"] for q in self.presets) + 1
        self.presets.append(new)
        self.dirty = True
        self.refresh_list(len(self.presets) - 1)
        if len(self.presets) > 31:
            messagebox.showwarning("Limit", "Regions can only use the first 31 water types.")

    # ---- map: north is up, so game X goes up the screen and game Y to the left
    def map_id(self):
        return MAPS[self.map_var.get()]

    def screen(self, x, y):
        c = self.canvas
        return c.winfo_width() / 2 - (y - self.cy) * self.scale, c.winfo_height() / 2 - (x - self.cx) * self.scale

    def world(self, sx, sy):
        c = self.canvas
        return self.cx - (sy - c.winfo_height() / 2) / self.scale, self.cy - (sx - c.winfo_width() / 2) / self.scale

    def centre_on_data(self):
        places = [wb.place(k) for k in self.chunks if k >> 20 == self.map_id()]
        if places:
            self.cx = wb.ORIGIN - sum(r for _, _, r in places) / len(places) * wb.CHUNK
            self.cy = wb.ORIGIN - sum(c for _, c, _ in places) / len(places) * wb.CHUNK
        else:
            self.cx = self.cy = 0.0
        self.scale = 0.03
        self.draw()

    def go(self, _):
        try:
            self.cx, self.cy = [float(v) for v in self.goto.get().replace(",", " ").split()[:2]]
        except ValueError:
            return
        self.scale = 1.5
        self.draw()

    def pan(self, e):
        self.cx += (e.y - self.last[1]) / self.scale
        self.cy += (e.x - self.last[0]) / self.scale
        self.last = (e.x, e.y)
        self.draw()

    def wheel(self, e):
        if self.page.get() == "map":
            self.zoom(1.25 if e.delta > 0 else 0.8)

    def zoom(self, factor):
        self.scale = min(max(self.scale * factor, 0.015), 8)
        self.draw()

    def draw(self):
        c = self.canvas
        c.delete("all")
        width, height = c.winfo_width(), c.winfo_height()
        for k, liquid in self.chunks.items():
            if k >> 20 != self.map_id():
                continue
            _, col, row = wb.place(k)
            sx, sy = self.screen(wb.ORIGIN - row * wb.CHUNK, wb.ORIGIN - col * wb.CHUNK)
            size = wb.CHUNK * self.scale
            if -size < sx < width and -size < sy < height:
                r, g, b = colorsys.hsv_to_rgb(liquid * 0.618 % 1, 0.6, 0.75)
                c.create_rectangle(sx, sy, sx + size + 1, sy + size + 1, width=0,
                                   fill="#%02x%02x%02x" % (int(r * 255), int(g * 255), int(b * 255)))
        self.draw_flow(width, height)
        c.create_text(8, 8, anchor="nw", fill="white", tags="info")

    def draw_flow(self, width, height):
        step = max(int(24 / (wb.TILE / 255 * self.scale)), 1)    # one arrow about every 24 pixels
        yards = wb.TILE / 255
        for (map_id, tx, ty), blocks in self.tiles:
            if map_id != self.map_id():
                continue
            left, top = self.screen(wb.ORIGIN - ty * wb.TILE, wb.ORIGIN - tx * wb.TILE)
            size = wb.TILE * self.scale
            if left > width or top > height or left + size < 0 or top + size < 0:
                continue
            if step > 32:    # zoomed far out: just outline where there is flow
                self.canvas.create_rectangle(left, top, left + size, top + size, outline="#4f8fbf")
                continue
            for j in range(0, 256, step):
                for i in range(0, 256, step):
                    block = blocks.get(j // 16 * 16 + i // 16)
                    if not block:
                        continue
                    o = 2 * (j % 16 * 16 + i % 16)
                    vx, vy = block[o] * 1.9921875 / 255 - 1, block[o + 1] * 1.9921875 / 255 - 1
                    length = math.hypot(vx, vy)
                    if length > 0.02:
                        sx, sy = left + i * yards * self.scale, top + j * yards * self.scale
                        # game direction is (-vy, vx): screen right is -dy, screen up is dx
                        ux, uy = -vx / length, vy / length
                        self.canvas.create_line(sx - ux * 8, sy - uy * 8, sx + ux * 8, sy + uy * 8,
                                                fill="white", arrow="last")

    def hover(self, e):
        x, y = self.world(e.x, e.y)
        col, row = wb.chunk_at(x, y)
        liquid = self.chunks.get(wb.key(self.map_id(), col, row), "generic")
        self.canvas.itemconfigure("info", text="X %.0f  Y %.0f   type: %s" % (x, y, liquid))
        self.canvas.delete("brush")
        r = self.radius.get() * self.scale
        self.canvas.create_oval(e.x - r, e.y - r, e.x + r, e.y + r, outline="white", tags="brush")

    def press(self, e):
        if not self.folder:
            return
        self.undo_stack = self.undo_stack[-9:] + [(dict(self.chunks), copy.deepcopy(self.tiles))]
        self.last_paint = None
        self.stroke(e)

    def stroke(self, e):
        if not self.folder:
            return
        x, y = self.world(e.x, e.y)
        radius = self.radius.get()
        if self.last_paint and math.hypot(x - self.last_paint[0], y - self.last_paint[1]) < radius / 2:
            return
        self.last_paint = (x, y)
        if self.mode.get() == "flow":
            wb.paint_flow(self.tiles, self.map_id(), x, y, radius, self.heading.get(), self.speed.get())
        else:
            c0, r0 = wb.chunk_at(x, y)
            reach = int(radius / wb.CHUNK) + 1
            for row in range(max(r0 - reach, 0), min(r0 + reach + 1, 1024)):
                for col in range(max(c0 - reach, 0), min(c0 + reach + 1, 1024)):
                    dx = wb.ORIGIN - (row + .5) * wb.CHUNK - x
                    dy = wb.ORIGIN - (col + .5) * wb.CHUNK - y
                    if math.hypot(dx, dy) > radius and (col, row) != (c0, r0):
                        continue
                    k = wb.key(self.map_id(), col, row)
                    if self.mode.get() == "erase":
                        self.chunks.pop(k, None)
                    else:
                        self.chunks[k] = int(self.paint_type.get())
        self.dirty = True
        self.draw()
        self.hover(e)

    def undo(self):
        if self.undo_stack:
            self.chunks, self.tiles = self.undo_stack.pop()
            self.dirty = True
            self.draw()


if __name__ == "__main__":
    window = tk.Tk()
    App(window)
    window.mainloop()
