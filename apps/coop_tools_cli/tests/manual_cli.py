# Purpose: Exercise the actual CLI, WAL and manual offline pack flow
# Entry: py -3 -B manual_cli.py <cli executable> <sandbox parent>
# Layer: L5 CLI integration tests
# Thread: Single synchronous child process per action
# Ownership: Self-created portable temporary sandbox, no network
# License: GPL-3.0
import sys

sys.dont_write_bytecode = True

import base64
import hashlib
import re
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def run(exe, root):
    data = root / "data"
    profile = root / "profile"
    roaming = profile / "roaming"
    local = profile / "local"
    tmp = root / "tmp"
    for folder in (data, profile, roaming, local, tmp):
        folder.mkdir(parents=True, exist_ok=True)
    env = dict(
        os.environ,
        COOP_DATA_ROOT=str(data),
        COOP_TODO_DIR=str(data / "todo"),
        COOP_CONFIG_PATH=str(data / "config.json"),
        COOP_PURE_OFFLINE="1",
        PYTHONDONTWRITEBYTECODE="1",
        PYTHONNOUSERSITE="1",
        TEMP=str(tmp),
        TMP=str(tmp),
        USERPROFILE=str(profile),
        HOME=str(profile),
        APPDATA=str(roaming),
        LOCALAPPDATA=str(local),
    )

    def invoke(*args, fail=False, stdin=""):
        proc = subprocess.run([exe, *args, "--json"], input=stdin, cwd=root, env=env,
                              timeout=15, capture_output=True, encoding="utf-8")
        assert (proc.returncode != 0) == fail, (args, proc.returncode, proc.stdout, proc.stderr)
        return json.loads(proc.stdout) if proc.stdout else {}

    def todo(*args, **kwargs):
        return invoke("todo", *args, **kwargs)

    help_text = subprocess.check_output([exe, "pack", "--help"], cwd=root, env=env)
    assert b"--secrets-stdin" in help_text and b"--prompt-passphrase" in help_text
    for args, code in [(("search", "sample"), 3), (("content", "sample"), 3), (("status",), 3),
                       (("content", "sample", "--root", "--json"), 2), (("search",), 2),
                       (("status", "--write"), 2), (("mcp", "--write"), 2)]:
        proc = subprocess.run([exe, *args], cwd=root, env=env, input=b"", capture_output=True, timeout=5)
        assert proc.returncode == code, (args, proc.returncode, proc.stderr)
    request = b'{"jsonrpc":"2.0","id":1,"method":"ping"}'
    frame = f"Content-Length: {len(request)}\r\n\r\n".encode() + request
    reply = subprocess.check_output([exe, "mcp"], input=frame,
                                    cwd=root, env=env, timeout=10)
    header, body = reply.split(b"\r\n\r\n")
    assert header == f"Content-Length: {len(body)}".encode() and json.loads(body) == {
        "jsonrpc": "2.0", "id": 1, "result": {}}
    messages = [request, b'{"jsonrpc":"2.0","id":2,"method":"tools/list"}',
                b'{"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"get_index_status"}}']
    lines = subprocess.check_output([exe, "mcp"], input=b"\n".join(messages) + b"\n",
                                    cwd=root, env=env, timeout=5).splitlines()
    ping, listing, blocked = map(json.loads, lines)
    assert ping == json.loads(body)
    tools = listing["result"]["tools"]
    assert {t["name"] for t in tools} == {"search_files", "search_content", "get_index_status"}
    assert all(t["annotations"]["readOnlyHint"] for t in tools)
    assert blocked["result"]["structuredContent"]["errorCode"] == "API_DISABLED"

    group = todo("group", "create", "Engineering")["group"]["id"]
    todo("group", "rename", group, "Dev")
    ref = todo("list-create", "Sprint", "--group", "Dev", "--icon", "work")["list"]["id"]
    assert todo("groups")["groups"][0]["list_count"] == 1
    todo("list", "rename", ref, "Work")
    assert not todo("list", "move", ref, "--group", "none")["list"]["group_id"]
    assert todo("list", "move", "Work", "--group", group)["list"]["group_id"] == group
    task = todo("add", "Build", "--list", "Work", "--step", "One", "--step", "Two",
                "--important", "--tag-add", "old", "--due", "today")["task"]
    key = task["id"]
    assert task["steps_total"] == 2
    assert todo("step", "done", key, "1")["task"]["steps_done"] == 1
    assert todo("step", "done", key, "1")["already_completed"]
    assert not todo("step", "reopen", key, task["steps"][0]["id"])["step"]["completed"]
    assert todo("step", "rename", key, "2", "Test")["step"]["title"] == "Test"
    todo("step", "add", key, "Temp")
    assert todo("step", "rm", key, "3")["removed_step"]["title"] == "Temp"
    todo("step", "rm", key, "0", fail=True)
    todo("update", key, "--attach", str(data / ".ssh" / "id_rsa"), fail=True)
    task = todo("update", key, "--important=false", "--title", "Rebuild", "--my-day", "true",
                "--tag-add", "new", "--tag-rm", "old", "--due", "none", "--repeat", "weekly",
                "--repeat-interval", "2", "--repeat-days", "mon,wed", "--assignee", "test")["task"]
    assert not task["important"] and task["in_my_day"] and not task["due_date"] and task["title"] == "Rebuild"
    assert task["recurrence_interval"] == 2 and task["recurrence_weekdays"] == [1, 3]
    assert todo("show", key)["task"] == task and task["tags"] == ["new"]
    todo("stats", "--bogus-flag", fail=True)
    todo("tasks", "--unknown-flag", fail=True)
    todo("tasks", "--limit", "0", fail=True)
    todo("note", key, fail=True)
    assert todo("show", key)["task"]["note"] == task["note"]
    todo("export", "--bogus", fail=True)
    todo("group", "delete", group)
    todo("list", "delete", ref)
    assert todo("show", key)["task"]["list_id"] == "tasks"
    for provider in ("s3", "webdav"):
        result = invoke("pack", "push", "--provider", provider, "--name", "test.ctpack",
                        "--allow-network", "--secrets-stdin", fail=True)
        assert result["errorCode"] == "offline"
    opts = ["--provider", "folder", "--folder", root / "folder", "--name", "test.ctpack",
            "--secrets-stdin", "--offline"]
    secret = '{"passphrase":"synthetic"}\n'
    profile = Path("profiles/work/config.json")
    cfg = data / profile
    cfg.parent.mkdir(parents=True)
    cfg.write_text('{"general":{"sample":"portable-profile"}}', encoding="utf-8")
    assert todo("show", key, "--config", profile)["task"]["id"] == key
    for path in ("profiles/../config.json", "profiles/work/other.json", root / "data2/config.json"):
        assert todo("stats", "--config", path, fail=True)["errorCode"] == "UNSAFE_PATH"
    alternate = root / "profile.ctpack"
    invoke("pack", "push", *opts, "--config", profile, stdin=secret)
    invoke("pack", "pull", *opts, "--out", alternate, "--config", cfg, stdin=secret)
    cfg.unlink()
    invoke("pack", "import", "--in", alternate, "--config", profile, "--secrets-stdin", stdin=secret)
    assert json.loads(cfg.read_bytes())["general"]["sample"] == "portable-profile"
    assert not (data / "config.json").exists()
    invoke("pack", "push", *opts, stdin=secret)
    out = root / "saved.ctpack"
    invoke("pack", "pull", *opts, "--out", out, stdin=secret)
    assert out.read_bytes() == (root / "folder/test.ctpack").read_bytes()
    assert invoke("pack", "inspect", "--in", out)["summary"]["requiresPassphrase"]
    assert invoke("pack", "sync-status", "--folder", root / "folder")["success"]
    upper = root / "mixed-copy.CTPACK"
    mixed = ["--provider", "folder", "--folder", root / "mixed", "--name", "Test.CtPaCk", "--secrets-stdin"]
    invoke("pack", "push", *mixed, stdin=secret)
    invoke("pack", "pull", *mixed, "--out", upper, stdin=secret)
    assert upper.read_bytes() == (root / "mixed/Test.CtPaCk").read_bytes()
    assert invoke("pack", "sync-status", "--folder", root / "mixed")["remoteLatestSnapshotId"] == "Test.CtPaCk"
    invoke("pack", "pull", *mixed, "--out", root / "bad.ctpack.exe", stdin=secret, fail=True)
    protected = root / "protected.ctpack"
    for op, flag, path in (("export", "--out", protected), ("inspect", "--in", out), ("import", "--in", out)):
        for flags in (["--passphrase", "synthetic"], ["--passphrase=synthetic"], ["--prompt-passphrase"],
                      ["--secrets-stdin", "--prompt-passphrase"], ["--secrets-stdin", "--secrets-stdin"]):
            proc = subprocess.run([exe, "pack", op, flag, path, *flags], input=secret, cwd=root, env=env,
                                  timeout=10, capture_output=True, encoding="utf-8")
            assert proc.returncode == 2 and "synthetic" not in proc.stdout + proc.stderr
    for invalid in ("", "{}", '{"passphrase":""}', secret.strip() + "\0junk", "x" * 17000):
        invoke("pack", "export", "--out", protected, "--secrets-stdin", stdin=invalid, fail=True)
    invoke("pack", "push", *opts, stdin=secret.strip() + "\0junk", fail=True)
    proc_lim = subprocess.run([exe, "search", "demo", "--limit", "-1"], cwd=root, env=env,
                              timeout=10, capture_output=True, encoding="utf-8")
    assert proc_lim.returncode == 2
    invoke("pack", "export", "--out", protected, "--include-api-secrets", fail=True)
    invoke("pack", "export", "--out", protected, "--config", "--secrets-stdin", fail=True)
    assert not protected.exists()
    invoke("pack", "export", "--out", protected, "--secrets-stdin", stdin=secret)
    locked = invoke("pack", "inspect", "--in", protected)["summary"]
    assert locked["requiresPassphrase"] and not locked["verified"] and "scope" not in locked
    assert locked["verification"] == "unverified_envelope_only"
    assert invoke("pack", "inspect", "--in", protected, "--secrets-stdin", stdin=secret)["summary"]["hasTodo"]
    envelope = json.loads(protected.read_bytes())
    assert envelope["cipher"] == "aes-256-gcm" and envelope["kdf"] == "pbkdf2-hmac-sha256"
    assert envelope["iterations"] == 100000
    try:
        from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    except ImportError:
        if os.environ.get("COOP_ALLOW_SKIP_CRYPTO") != "1":
            raise RuntimeError("cryptography package required (set COOP_ALLOW_SKIP_CRYPTO=1 to skip)")
        print("[SKIP] independent AES-GCM reader unavailable (explicitly allowed)")
    else:
        def decode(field):
            return base64.b64decode(envelope[field], validate=True)

        derived = hashlib.pbkdf2_hmac("sha256", b"synthetic", decode("salt"), envelope["iterations"], 32)
        plain = AESGCM(derived).decrypt(decode("nonce"), decode("ciphertext") + decode("tag"), None)
        assert json.loads(plain)["schemaVersion"] == 2 and b"Rebuild" in plain
        print("[OK] independent AES-256-GCM reader")
    malformed = root / "malformed.ctpack"
    altered = dict(envelope)
    ciphertext = altered["ciphertext"]
    altered["ciphertext"] = ("A" if ciphertext[0] != "A" else "B") + ciphertext[1:]
    malformed.write_text(json.dumps(altered), encoding="utf-8")
    assert not invoke("pack", "inspect", "--in", malformed)["summary"]["verified"]
    failed = invoke("pack", "inspect", "--in", malformed, "--secrets-stdin", stdin=secret, fail=True)
    assert failed["errorCode"] == "decrypt_auth_failed"
    for field, value in (("format", "unknown"), ("schemaVersion", None), ("schemaVersion", "2"),
                         ("schemaVersion", 2.5), ("schemaVersion", 0), ("schemaVersion", 999),
                         ("minReaderVersion", 3), ("cipher", "other"), ("kdf", "other"),
                         ("iterations", 1), ("salt", "?"), ("tag", ""), ("nonce", ""), ("ciphertext", "")):
        doc = dict(envelope)
        if value is None:
            del doc[field]
        else:
            doc[field] = value
        malformed.write_text(json.dumps(doc), encoding="utf-8")
        invoke("pack", "inspect", "--in", malformed, fail=True)
        invoke("pack", "inspect", "--in", malformed, "--secrets-stdin", stdin=secret, fail=True)
    todo("delete", key)
    invoke("pack", "import", "--in", out, "--secrets-stdin", stdin=secret)
    invoke("pack", "import", "--in", out, "--config", root / "other/config.json", "--secrets-stdin", stdin=secret, fail=True)
    assert not (root / "other/config.json").exists()
    assert todo("show", key)["task"]["steps_total"] == 2
    for version, suffix in [(1, "config-backup"), (2, "backup-pack")]:
        payload = {"config": {"general": {"scale": 1.0}, "backup": {"password": "never"}}}
        code = hashlib.sha256(json.dumps(payload, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        doc = {"format": "cooptools-" + suffix, "schemaVersion": version, "payload": payload, "sha256": code}
        fixture = root / "fixture.json"
        fixture.write_text(json.dumps(doc), encoding="utf-8")
        assert invoke("pack", "inspect", "--in", fixture)["summary"]["schemaVersion"] == version
        doc["sha256"] = "0" * 64
        fixture.write_text(json.dumps(doc), encoding="utf-8")
        invoke("pack", "inspect", "--in", fixture, fail=True)
    if len(sys.argv) > 3:
        # Optional read-only compatibility check. Only public schema constants are used.
        check_upstream(invoke, root, Path(sys.argv[3]))
    print("[OK] portable CLI workflow, offline consent, encrypted folder and schema checks")


def check_upstream(invoke, root, schema):
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM

    constants = dict(re.findall(r'const char\* (\w+) = "([^"]+)"', schema.read_text(encoding="utf-8")))

    def encode(obj):
        return json.dumps(obj, sort_keys=True, ensure_ascii=False, separators=(",", ":")).encode()

    def b64(value):
        return base64.b64encode(value).decode()

    for version in (1, 2):
        for encrypted in (False, True):
            target = root / f"legacy-{version}-{encrypted}"
            target.mkdir()
            cfg = target / "config.json"
            cfg.write_text('{"general":{"offline":true},"backup":{"password":"local"}}', encoding="utf-8")
            payload = {"config": {"general": {"scale": 1.0, "value": "测试"}, "backup": {"password": "foreign"},
                                  "translate": {"openaiApiKey": "external"}, "search": {"externalApiEnabled": True}}}
            doc = {"format": constants[f"kBackupFormatV{version}"], "schemaVersion": version,
                   "payload": payload, "sha256": hashlib.sha256(encode(payload)).hexdigest()}
            if encrypted:
                salt, nonce = os.urandom(16), os.urandom(12)
                key = hashlib.pbkdf2_hmac("sha256", b"synthetic", salt, 100000, 32)
                body = AESGCM(key).encrypt(nonce, encode(doc), None)
                doc = {"format": constants["kBackupEnvelopeFormat"], "schemaVersion": 2, "encrypted": True,
                       "cipher": "aes-256-gcm", "kdf": "pbkdf2-hmac-sha256", "iterations": 100000,
                       "salt": b64(salt), "nonce": b64(nonce), "tag": b64(body[-16:]), "ciphertext": b64(body[:-16])}
            field = "k" + ("Legacy" if version == 1 else "") + ("Encrypted" if encrypted else "") + "BackupFileExtension"
            source = root / ("input" + constants[field])
            source.write_bytes(encode(doc))
            for op in ("inspect", "import"):
                result = invoke("pack", op, "--in", source, "--data-dir", target, "--secrets-stdin",
                                stdin='{"passphrase":"synthetic"}\n')
                assert result["summary"]["schemaVersion"] == version
            merged = json.loads(cfg.read_text(encoding="utf-8"))
            assert merged["general"] == {"scale": 1.0, "value": "测试", "offline": True}
            assert merged["backup"]["password"] == "local" and "external" not in str(merged)
            print("[OK] upstream schema", version, "encrypted" if encrypted else "plain")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as tmp:
        sandbox = Path(tmp).resolve()
        (sandbox / "portable.flag").touch()
        run(shutil.copy2(sys.argv[1], sandbox), sandbox)
