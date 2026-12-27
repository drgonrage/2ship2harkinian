"""Run the real helpers and server against the mock Steam API on loopback."""
import socket
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace

from steam_link_test import Side, HOST_ID, FRIEND_ID, REPO, free_port
from mmo_proxy_test import WorldClient, PROTOCOL_VERSION, new_inflater


class SteamProfiles(unittest.TestCase):
    def test_identity(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        build = Path(REPO, "steam", "build")
        args = SimpleNamespace(helper=str(build / "MMSteamLink"), mock=str(build / "libsteam_api_mock.so"))
        host = Side(temp.name, "Hosty", HOST_ID, args)
        guest = Side(temp.name, "Friendo", FRIEND_ID, args)
        server, bridge = free_port(), free_port()
        host.env.pop("MMO_PROFILES", None)  # on by default
        host.env.update(MMO_ROOM_KEY="loopback host key")
        host.start(["host", "--no-game", "--port", str(server), "--server-exe",
                    str(Path(REPO, "server", "build", "MMOnlineServer"))])
        self.addCleanup(host.out.close)
        self.addCleanup(host.stop)
        match = host.wait_for(r"\n    (\d+)\n")
        self.assertTrue(match, host.output())
        guest.start(["join", match.group(1), "--no-game", "--local-port", str(bridge)])
        self.addCleanup(guest.out.close)
        self.addCleanup(guest.stop)
        self.assertTrue(guest.wait_for("Start the game yourself"), guest.output())

        def join(port, name, **fields):
            c = WorldClient.__new__(WorldClient)
            c.sock = socket.create_connection(("127.0.0.1", port), timeout=5)
            self.addCleanup(c.sock.close)
            c.inflater = new_inflater()
            c.send(dict(type="HANDSHAKE", state=dict(name=name, version=PROTOCOL_VERSION), **fields))
            return c

        fake = join(server, "Hosty", steamId=str(HOST_ID))
        self.assertIsNone(fake.expect("ROOM_INFO"))
        owner = join(server, "Hosty", roomOwner=True, roomKey=host.env["MMO_ROOM_KEY"])
        self.assertIsNone(owner.expect("PROFILE")["save"])
        friend = join(bridge, "Hosty", steamId=str(HOST_ID))
        self.assertIsNone(friend.expect("PROFILE")["save"])
        save = dict(slot=0, name=[0] * 8, health=48, magic=0, cycle=1, rupees=7, ammo=[0] * 5)
        friend.send(dict(type="PROFILE_SAVE", save=save))
        self.assertEqual(friend.expect("PROFILE_SAVED")["save"], save)
        friend.sock.close()
        time.sleep(0.5)
        back = join(bridge, "ChangedName")
        self.assertEqual(back.expect("PROFILE")["save"], save)
        back.send(dict(type="STEAM_IDENTITY", id=str(HOST_ID), key="ignored"))
        self.assertIsNone(back.expect("PROFILE"))
        self.assertNotIn(host.env["MMO_ROOM_KEY"], host.session_log("server.log"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
