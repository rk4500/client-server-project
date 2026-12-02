#!/usr/bin/env python3
"""Draws the sequence diagrams (login, sendmessage, shutdown) as SVG files.

Graphviz can't lay out sequence diagrams, so this small script does it.
Standard library only. Run from docs/diagrams/:  python3 src/sequences.py
"""
from xml.sax.saxutils import escape

FONT = "Helvetica, Arial, sans-serif"
COL_W = 220          # distance between participant lifelines
LEFT = 40            # left margin
HEAD_H = 52          # participant box height
CHAR_W = 6.6         # rough width of one character at 12px

COLORS = {           # fill, stroke (same palette as the Graphviz diagrams)
    "client": ("#dbeafe", "#2563eb"),
    "thread": ("#dcfce7", "#16a34a"),
    "main":   ("#bbf7d0", "#16a34a"),
    "state":  ("#fffbeb", "#d97706"),
    "db":     ("#ede9fe", "#7c3aed"),
    "user":   ("#f1f5f9", "#64748b"),
}


def text(x, y, s, size=12, weight="normal", color="#0f172a", anchor="middle",
         italic=False):
    """SVG text; '\n' in s starts a new line."""
    lines = s.split("\n")
    style = ' font-style="italic"' if italic else ""
    out = [f'<text x="{x}" y="{y}" font-family="{FONT}" font-size="{size}" '
           f'font-weight="{weight}" fill="{color}" text-anchor="{anchor}"{style}>']
    for i, line in enumerate(lines):
        dy = 0 if i == 0 else size * 1.3
        out.append(f'<tspan x="{x}" dy="{dy}">{escape(line)}</tspan>')
    out.append("</text>")
    return "".join(out)


def draw(filename, title, participants, steps):
    """participants: list of (key, name, subtitle, color_key)
    steps: ("msg", a, b, label[, "reply"]) · ("self", a, label)
           ("note", a, b, label) · ("alt", label) · ("else", label) · ("end",)
           ("gap", px)"""
    xs = {p[0]: LEFT + 100 + i * COL_W for i, p in enumerate(participants)}
    width = LEFT * 2 + 200 + (len(participants) - 1) * COL_W
    body, frames = [], []
    y = 60 + HEAD_H + 34

    for step in steps:
        kind = step[0]
        if kind == "msg":
            _, a, b, label, *style = step
            dashed = style == ["reply"]
            x1, x2 = xs[a], xs[b]
            n = label.count("\n")
            y += 14 * n
            color = "#64748b" if dashed else "#1e293b"
            marker = "open" if dashed else "solid"
            dash = ' stroke-dasharray="6 4"' if dashed else ""
            end = x2 - 6 if x2 > x1 else x2 + 6
            body.append(f'<line x1="{x1}" y1="{y}" x2="{end}" y2="{y}" stroke="{color}" '
                        f'stroke-width="1.6"{dash} marker-end="url(#{marker})"/>')
            body.append(text((x1 + x2) / 2, y - 7 - 15.6 * n, label, size=11.5,
                             color="#334155" if dashed else "#0f172a",
                             italic=dashed))
            y += 38
        elif kind == "self":
            _, a, label = step
            x = xs[a]
            n = label.count("\n")
            body.append(f'<path d="M{x} {y - 8} h34 v{22 + 15 * n} h-28" fill="none" '
                        f'stroke="#1e293b" stroke-width="1.6" marker-end="url(#solid)"/>')
            body.append(text(x + 42, y + 2, label, size=11.5, anchor="start"))
            y += 40 + 15 * n
        elif kind == "note":
            _, a, b, label = step
            n = label.count("\n") + 1
            text_w = max(len(line) for line in label.split("\n")) * 6.2 + 28
            mid = (xs[a] + xs[b]) / 2
            half = max(abs(xs[b] - xs[a]) / 2 + 90, text_w / 2)
            half = min(half, mid - LEFT + 20, width - LEFT + 20 - mid)  # stay on canvas
            x1, x2 = mid - half, mid + half
            h = 14 + 15 * n
            body.append(f'<rect x="{x1}" y="{y - 14}" width="{x2 - x1}" height="{h}" rx="6" '
                        f'fill="#fefce8" stroke="#ca8a04" stroke-width="1.2"/>')
            body.append(text((x1 + x2) / 2, y + 1, label, size=11, color="#713f12"))
            y += h + 16
        elif kind == "alt":
            frames.append({"top": y - 8, "label": step[1], "elses": []})
            y += 26
        elif kind == "else":
            frames[-1]["elses"].append((y - 4, step[1]))
            y += 30
        elif kind == "end":
            f = frames.pop()
            fx1, fx2 = LEFT + 10, width - LEFT - 10
            g = [f'<rect x="{fx1}" y="{f["top"]}" width="{fx2 - fx1}" height="{y - f["top"]}" '
                 f'rx="8" fill="#f8fafc" fill-opacity="0.55" stroke="#94a3b8" stroke-width="1.3"/>',
                 f'<path d="M{fx1} {f["top"]} h44 v12 l-8 10 h-36 z" fill="#e2e8f0" stroke="#94a3b8"/>',
                 text(fx1 + 20, f["top"] + 16, "alt", size=11, weight="bold", color="#334155"),
                 text(fx1 + 54, f["top"] + 16, f["label"], size=11, color="#475569",
                      anchor="start", italic=True)]
            for ey, elabel in f["elses"]:
                g.append(f'<line x1="{fx1}" y1="{ey}" x2="{fx2}" y2="{ey}" stroke="#94a3b8" '
                         f'stroke-dasharray="5 4" stroke-width="1.2"/>')
                g.append(text(fx1 + 12, ey + 15, elabel, size=11, color="#475569",
                              anchor="start", italic=True))
            body = g + body   # frames go underneath the arrows
            y += 14
        elif kind == "gap":
            y += step[1]

    height = y + 30
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
             f'viewBox="0 0 {width} {height}">',
             '<defs>'
             '<marker id="solid" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="8" '
             'markerHeight="8" orient="auto"><path d="M0 0 L10 5 L0 10 z" fill="#1e293b"/></marker>'
             '<marker id="open" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="8" '
             'markerHeight="8" orient="auto"><path d="M0 0 L10 5 L0 10" fill="none" '
             'stroke="#64748b" stroke-width="1.5"/></marker>'
             '</defs>',
             f'<rect width="{width}" height="{height}" fill="white"/>',
             text(width / 2, 34, title, size=17, weight="bold", color="#0f172a")]

    for key, name, sub, ckey in participants:
        x = xs[key]
        fill, stroke = COLORS[ckey]
        parts.append(f'<line x1="{x}" y1="{60 + HEAD_H}" x2="{x}" y2="{height - 20}" '
                     f'stroke="{stroke}" stroke-opacity="0.45" stroke-width="1.5" '
                     f'stroke-dasharray="4 5"/>')
        parts.append(f'<rect x="{x - 92}" y="60" width="184" height="{HEAD_H}" rx="10" '
                     f'fill="{fill}" stroke="{stroke}" stroke-width="1.8"/>')
        parts.append(text(x, 82, name, size=13, weight="bold"))
        parts.append(text(x, 99, sub, size=10.5, color="#475569"))

    parts += body
    parts.append("</svg>")
    with open(filename, "w") as f:
        f.write("\n".join(parts))
    print("wrote", filename)


# ---------------------------------------------------------------- login
draw("seq_login.svg", "Login: connect, check user, deliver unread messages",
     [("user", "User", "types at keyboard", "user"),
      ("client", "Client", "./build/client", "client"),
      ("main", "Server main thread", "poll() + accept()", "main"),
      ("thread", "Client thread", "one per connection", "thread"),
      ("db", "SQLite", "chat.db", "db")],
     [("msg", "user", "client", "connect 192.168.1.5 krish"),
      ("self", "client", "connect_to(): getaddrinfo() + connect()"),
      ("msg", "client", "main", "TCP connection"),
      ("self", "main", "accept() → start_client_thread(fd)"),
      ("msg", "main", "thread", "std::thread(...).detach()", "reply"),
      ("msg", "client", "thread", 'first line: "krish\\n"'),
      ("note", "thread", "db", "lock g_mu  (std::lock_guard)"),
      ("msg", "thread", "db", "db_user_exists(\"krish\")"),
      ("alt", "unknown user, or krish already in g_online"),
      ("msg", "thread", "client", "[server] Invalid username / already logged in"),
      ("msg", "thread", "client", "close socket", "reply"),
      ("self", "client", "receiver thread: print, exit"),
      ("else", "valid and not online"),
      ("self", "thread", "g_online[\"krish\"] = fd"),
      ("msg", "thread", "client", "[server] Logged in as krish."),
      ("msg", "thread", "db", "db_pending(\"krish\")"),
      ("msg", "db", "thread", "rows with delivered = 0", "reply"),
      ("msg", "thread", "client", "Message from bob: …  (each unread)"),
      ("msg", "thread", "db", "db_mark_delivered(id)"),
      ("end",),
      ("note", "thread", "db", "unlock g_mu  (lock_guard goes out of scope)")])

# ---------------------------------------------------------------- sendmessage
draw("seq_sendmessage.svg", "sendmessage: store first, then deliver if online",
     [("krish", "krish's client", "sender", "client"),
      ("thread", "krish's thread", "on the server", "thread"),
      ("state", "g_online", "username → socket", "state"),
      ("db", "SQLite", "chat.db", "db"),
      ("bob", "bob's client", "recipient", "client")],
     [("msg", "krish", "thread", "sendmessage bob hi there"),
      ("note", "thread", "db", "lock g_mu"),
      ("msg", "thread", "db", "db_user_exists(\"bob\")   (else: Invalid user)"),
      ("msg", "thread", "db", "db_store(krish, bob, \"hi there\")"),
      ("msg", "db", "thread", "new id   (delivered = 0)", "reply"),
      ("msg", "thread", "state", "find(\"bob\")"),
      ("alt", "bob is online"),
      ("msg", "thread", "bob", "Message from krish: hi there"),
      ("msg", "thread", "db", "db_mark_delivered(id)"),
      ("msg", "thread", "krish", "[server] Delivered to bob."),
      ("else", "bob is offline, or the send fails / times out (5 s)"),
      ("self", "thread", "if the send failed: shutdown(bob's fd)"),
      ("msg", "thread", "krish", "[server] bob is offline. Saved."),
      ("note", "db", "db", "row stays delivered = 0\n→ sent at bob's next login"),
      ("end",),
      ("note", "thread", "db", "unlock g_mu"),
      ("note", "bob", "bob", "bob's own server thread is not involved:\nkrish's thread writes to bob's socket")])

# ---------------------------------------------------------------- shutdown
draw("seq_shutdown.svg", "Server shutdown: Ctrl+C → broadcast → wait → close",
     [("op", "Operator", "presses Ctrl+C", "user"),
      ("main", "Server main thread", "server.cpp", "main"),
      ("threads", "Client threads", "session.cpp", "thread"),
      ("clients", "Clients", "every connected user", "client"),
      ("db", "SQLite", "chat.db", "db")],
     [("msg", "op", "main", "SIGINT"),
      ("self", "main", "on_signal(): g_stop = 1   (only this,\nit is all a handler may safely do)"),
      ("self", "main", "poll() wakes (≤ 500 ms), accept loop ends"),
      ("self", "main", "close(listening socket): no new clients"),
      ("note", "main", "main", "lock g_mu"),
      ("msg", "main", "clients", "Server shutting down...   (to every fd)"),
      ("msg", "main", "clients", "shutdown(fd, SHUT_RDWR)"),
      ("self", "clients", "print, \"[disconnected from server]\",\nexit"),
      ("msg", "main", "threads", "recv() returns 0 in every thread", "reply"),
      ("self", "main", "g_cv.wait_for(5 s): releases g_mu while waiting"),
      ("self", "threads", "cleanup: erase, close(fd), --g_active"),
      ("msg", "threads", "main", "g_cv.notify_all()", "reply"),
      ("self", "main", "g_active == 0 → stop waiting"),
      ("msg", "main", "db", "db_close()"),
      ("self", "main", "print \"Bye.\", exit")])
