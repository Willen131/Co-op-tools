# Purpose: capture eight real home views with synthetic data on hidden desktops.
# Entry: python -B tests/auxiliary_windows/themes.py
# Scope: verified release shell, no foreground input or clipboard operations.
# Thread: one launcher per private desktop, serialized for attribution.
# Ownership: Session controls the job, process, timer and desktop.
# Failure: reject a blank frame, changed isolation state or a stale release.
import sys

sys.dont_write_bytecode = True

import hashlib
import itertools
import json
import uuid
from contextlib import ExitStack

from PIL import ImageStat

import verify as v


def main():
    sys.path.insert(0, str(v.ROOT / "scripts"))
    import release_build
    import numpy as np
    sys.path[:0] = [str(v.ROOT/"tests"/name) for name in ("ux_capture","stability_soak")]
    from session import theme_pixels

    v.checked(v.USER.SetProcessDpiAwarenessContext(v.ctypes.c_void_p(-4)))
    source, baseline, _ = release_build.verify(v.ROOT)
    verified = v.validate(source, v.ROOT / release_build.BASELINE)
    out = v.BUILD / "themes" / uuid.uuid4().hex
    out.mkdir(parents=True)
    v.inspect_path(out, True)
    print(out, flush=True)
    before = v.isolation_state()
    report = {"baseline": baseline.sha256, "cases": {}}
    for lang, theme, mode in itertools.product(("zh", "en"), ("clay", "blue"), ("light", "dark")):
        name = f"{lang}-{theme}-{mode}"
        case = report["cases"][name] = {}
        folder = out / name
        env = v.prepare(source, folder, verified)
        files = v.fixtures(folder)
        try:
            with ExitStack() as stack:
                app = v.Session(stack, case, before)
                pipes = v.Pipes(stack, files, case)
                env.update(pipes.env)
                app.launch(folder, pipes.args, env, files["alpha"], lang=lang, theme=theme, mode=mode)
                scene = v.Scenario(app, pipes, folder, case)
                case.update(theme=theme, mode=mode, lang=lang)
                scene.wait(lambda w: v.HOME in w and pipes.event.connected, "home startup", 15)
                scene.pump(.85)
                frame = v.capture(app, scene.seen[v.HOME])
                v.require(max(ImageStat.Stat(frame).stddev) > 5, "blank home frame")
                actual_dpi = v.checked(v.dpi(scene.seen[v.HOME]))
                proof = theme_pixels(np.asarray(frame)[:,:,::-1],theme+"-"+mode,actual_dpi)
                case.update(dpi=actual_dpi,marker=proof)
                v.require(proof['matches'], "wrong home indicator or neutral row "+name)
                frame.save(out / (name + ".png"))
                case["pixels_sha256"] = hashlib.sha256(frame.tobytes()).hexdigest()
                app.quit(pipes)
            v.require(case["exit"] == "0x00000000" and case["active_after_cleanup"] == 0, "dirty exit")
            v.require(v.isolation_state() == before, "input desktop changed")
            case["ok"] = True
        finally:
            (out / "evidence.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    v.require(len({c["pixels_sha256"] for c in report["cases"].values()}) == 8, "duplicate frame")
    release_build.verify(v.ROOT)
    print("8 distinct home frames captured")


if __name__ == "__main__":
    main()
