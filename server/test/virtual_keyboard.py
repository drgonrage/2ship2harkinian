"""A keyboard for a hidden game: types into the compositor of --headless (cage).

It speaks as much of the Wayland protocol as one keyboard needs, so the tests need no
other program. It uses virtual-keyboard-unstable-v1, which cage offers.
"""

import os
import socket
import struct
import tempfile
import time

KEYMAP = b"""xkb_keymap {
xkb_keycodes { include "evdev+aliases(qwerty)" };
xkb_types { include "complete" };
xkb_compat { include "complete" };
xkb_symbols { include "pc+us+inet(evdev)" };
};\0"""

# Linux key codes. The game has the same numbers for these keys.
KEYS = {"esc": 1, "tab": 15, "enter": 28, "ctrl": 29, "/": 53, " ": 57, ":": 39}
for row, first in (("1234567890-=", 2), ("qwertyuiop[]", 16), ("asdfghjkl;'", 30), ("zxcvbnm,.", 44)):
    KEYS.update({letter: first + index for index, letter in enumerate(row)})
SHIFT, CTRL = 1, 4
HOLD = 0.06


class VirtualKeyboard:
    def __init__(self, runtime_dir, display="wayland-0"):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(5)
        self.sock.connect(os.path.join(runtime_dir, display))
        self.buffer = b""
        registry, done, seat, manager, self.keyboard = 2, 3, 4, 5, 6
        self.request(1, 1, struct.pack("<I", registry))  # wl_display.get_registry
        self.request(1, 0, struct.pack("<I", done))  # wl_display.sync
        found = {}
        while True:
            sender, opcode, body = self.event()
            if sender == registry and opcode == 0:
                name, size = struct.unpack_from("<II", body)
                found[body[8:8 + size - 1].decode()] = name
            elif sender == done:
                break
        for interface, new_id in (("wl_seat", seat), ("zwp_virtual_keyboard_manager_v1", manager)):
            text = interface.encode() + b"\0"
            text = struct.pack("<I", len(text)) + text.ljust((len(text) + 3) // 4 * 4, b"\0")
            self.request(registry, 0, struct.pack("<I", found[interface]) + text + struct.pack("<II", 1, new_id))
        self.request(manager, 0, struct.pack("<II", seat, self.keyboard))
        with tempfile.TemporaryFile() as keymap:
            keymap.write(KEYMAP)
            keymap.flush()
            self.request(self.keyboard, 0, struct.pack("<II", 1, len(KEYMAP)), keymap.fileno())

    def request(self, target, opcode, body, fd=None):
        data = struct.pack("<II", target, (8 + len(body)) << 16 | opcode) + body
        if fd is None:
            self.sock.sendall(data)
        else:
            socket.send_fds(self.sock, [data], [fd])

    def event(self):
        while True:
            if len(self.buffer) >= 8:
                sender, head = struct.unpack_from("<II", self.buffer)
                size = head >> 16
                if len(self.buffer) >= size:
                    body, self.buffer = self.buffer[8:size], self.buffer[size:]
                    if sender == 1 and head & 0xFFFF == 0:
                        raise RuntimeError("Wayland error: %r" % body)
                    return sender, head & 0xFFFF, body
            data = self.sock.recv(4096)
            if not data:
                raise RuntimeError("the compositor closed the connection")
            self.buffer += data

    def key(self, name, is_down):
        now = int(time.monotonic() * 1000) & 0xFFFFFFFF
        self.request(self.keyboard, 1, struct.pack("<III", now, KEYS[name], int(is_down)))

    def modifiers(self, mask):
        self.request(self.keyboard, 2, struct.pack("<IIII", mask, 0, 0, 0))

    def tap(self, name, modifiers=0):
        if modifiers:
            self.modifiers(modifiers)
        self.key(name, True)
        time.sleep(HOLD)
        self.key(name, False)
        if modifiers:
            self.modifiers(0)
        time.sleep(HOLD)

    def type(self, text):
        for letter in text:
            shifted = letter.isupper() or letter == ":"
            self.tap(letter.lower(), SHIFT if shifted else 0)

    def close(self):
        self.sock.close()
