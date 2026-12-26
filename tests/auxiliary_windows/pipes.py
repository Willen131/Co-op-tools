# Purpose: Serve local GPUI event, kernel and search test endpoints.
# Entry: Pipes, poll, send
# Scope: Only the launched shell PID can consume synthetic search data.
# Ownership: Session ExitStack closes all nonblocking pipe instances.
# Thread: Controller polls pipes while sampling windows, no detached workers.
# Failure: Malformed frames, unexpected clients or partial writes abort the case.
import sys

sys.dont_write_bytecode = True

import json
import os
import struct
import uuid

import pywintypes
import win32file
import win32pipe

from sandbox import require


def write(handle, payload):
    require(win32file.WriteFile(handle, payload) == (0, len(payload)), "short pipe write")


class Endpoint:
    def __init__(self, stack, path, first=True):
        # PIPE_REJECT_REMOTE_CLIENTS | PIPE_NOWAIT, reserve the first instance.
        flags = 3 | (0x80000 if first else 0)
        self.handle = win32pipe.CreateNamedPipe(path, flags, 8 | 1, 8, 65536, 65536, 200, None)
        stack.callback(self.handle.Close)
        self.connected = False
        self.buffer = bytearray()
        self.replied = False

    def connect(self, pid):
        if not self.connected:
            try:
                win32pipe.ConnectNamedPipe(self.handle, None)
            except pywintypes.error as err:
                if err.winerror == 536:  # ERROR_PIPE_LISTENING
                    return False
                if err.winerror != 535:  # ERROR_PIPE_CONNECTED
                    raise
            require(win32pipe.GetNamedPipeClientProcessId(self.handle) == pid, "unexpected pipe PID")
            self.connected = True
        return True

    def poll(self, pid, header_size, reply):
        if not self.connect(pid):
            return
        try:
            code, part = win32file.ReadFile(self.handle, 65536)
        except pywintypes.error as err:
            if err.winerror == 232:  # no data yet
                return
            # Search.v1 sends one optional acknowledgement after reading the
            # reply. Only accept it as the entire trailer at disconnect.
            search_ack = header_size == 4 and self.buffer == b"\x01"
            if err.winerror != 109 or not self.replied or (self.buffer and not search_ack):
                raise
            self.buffer.clear()
            win32pipe.DisconnectNamedPipe(self.handle)
            self.connected = self.replied = False
            return
        require(code == 0 and part, "bad pipe read")
        self.buffer.extend(part)
        while len(self.buffer) >= header_size:
            length = struct.unpack_from("<I", self.buffer, header_size - 4)[0]
            require(length <= 1048576, "oversized frame")
            end = header_size + length
            if len(self.buffer) < end:
                break
            write(self.handle, reply(bytes(self.buffer[:end])))
            del self.buffer[:end]
            self.replied = True


class Pipes:
    def __init__(self, stack, files, report):
        pid = os.getpid()
        # The shell validates this exact name and the event server's process ID.
        event = rf"\\.\pipe\CoopTools.Events.v1.{pid}"
        kernel = rf"\\.\pipe\CoopTools.Kernel.v1.Test.{uuid.uuid4().int % 10**10}"
        search = rf"\\.\pipe\AuxGate.Search.Test.{uuid.uuid4().hex}"
        self.event = Endpoint(stack, event)
        self.kernel = Endpoint(stack, kernel)
        self.search = [Endpoint(stack, search, i == 0) for i in range(6)]
        self.args = ["--host-pid", str(pid), "--kernel-pipe", kernel, "--event-pipe", event]
        self.env = {"COOP_SEARCH_PIPE": search}
        self.files = files
        self.requests = report["requests"] = []
        report["pipes"] = [event, kernel, search]

    def send(self, message):
        require(self.event.connected, "event pipe not connected")
        write(self.event.handle, (message + "\n").encode())

    def poll(self, pid):
        self.event.connect(pid)
        self.kernel.poll(pid, 20, self.ack)
        for endpoint in self.search:
            endpoint.poll(pid, 4, self.results)

    def ack(self, frame):
        magic, version, op, tool, _, seq, _ = struct.unpack_from("<4sHHHHII", frame)
        require(magic == b"COOP" and version == 1 and op in (1, 2, 3, 4), "bad kernel frame")
        require(op != 1 or tool != 5, "unexpected kernel QuickLook fallback")
        self.requests.append({"kernel": op, "tool": tool})
        return struct.pack("<4sHHHHII", magic, version, 0x8000, 0, 0, seq, 0)

    def results(self, frame):
        req = json.loads(frame[4:])
        op, query = req["op"], req.get("query") or ""
        require(op in ("files", "launcher", "status"), f"unexpected search operation {op}")
        result = {"ok": True, "results": []}
        if op == "status":
            result["mftVolumes"] = 1
        elif op == "files" and query in self.files:
            path = self.files[query]
            result["results"].append({"kind": "file", "name": path.name, "path": str(path)})
        self.requests.append({"op": op, "query": query, "results": result["results"]})
        body = json.dumps(result).encode()
        return struct.pack("<I", len(body)) + body
