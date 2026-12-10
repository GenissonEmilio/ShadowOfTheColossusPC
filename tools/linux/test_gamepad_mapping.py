#!/usr/bin/env python3
"""Local end-to-end test for automatic and manual controller mappings.

Only virtual gamepad events are sent; requires python-evdev and /dev/uinput.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import time


def wait_status(process, status, predicate):
    deadline = time.monotonic() + 5
    state = None
    while process.poll() is None and time.monotonic() < deadline:
        try:
            state = json.loads(status.read_text(encoding='utf-8'))
        except (OSError, ValueError):
            time.sleep(.03)
            continue
        if predicate(state):
            return state
        time.sleep(.03)
    raise AssertionError((process.poll(), state))


def automatic_check(tool, out, caps, UInput, e):
    out.mkdir()
    profile, status, database = (out / name for name in ('profiles.txt', 'status.json', 'database.txt'))
    known_guid = '03000000edfe00000399000007010000'
    database.write_text(f'{known_guid},Known fixture,a:b0,platform:Linux,\n')
    custom = f'{known_guid},Custom fixture,a:b1,start:b8,dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,platform:Linux,\n'.encode()
    other = b'03000000edfe00000899000007010000,Other device,a:b0,platform:Linux,\n'
    env = dict(os.environ, PS2X_GAMEPAD_DATABASE=str(database))
    env.pop('PS2X_GAMEPAD_MAPPINGS', None)
    env.pop('SDL_GAMECONTROLLERCONFIG', None)

    def pad(product, vendor=0xfeed, version=0x0107):
        return UInput(caps, name='Shadow preview fixture', vendor=vendor, product=product, version=version, bustype=e.BUS_USB)

    for saved, language, ready, missing in (
        (False, 'en', 'Automatic mapping ready', 'No automatic mapping for this controller.'),
        (True, 'pt', 'Mapeamento personalizado ativo', 'Este controle precisa de configuração manual.'),
    ):
        if saved:
            profile.write_bytes(custom)
        screenshot = out / f'automatic-{language}.png'
        status.unlink(missing_ok=True)
        with (out / f'preview-{saved}.log').open('w') as log:
            process = subprocess.Popen([str(tool.resolve()), '--output', str(profile), '--language', language,
                '--status', str(status), '--screenshot', str(screenshot), '--hidden'],
                env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                wait_status(process, status, lambda s: s['mode'] == 'waiting')
                for _ in range(2):
                    with pad(0x9903) as known:
                        state = wait_status(process, status, lambda s: s['mode'] == 'automatic')
                        assert state['step'] == -1 and state['message'] == ready and state['custom'] == saved, state
                        confirm = e.BTN_JOYSTICK + int(saved)
                        known.write(e.EV_KEY, confirm, 1)
                        known.syn()
                        wait_status(process, status, lambda s: s['active'] & 1)
                        known.write(e.EV_KEY, confirm, 0)
                        known.syn()
                        wait_status(process, status, lambda s: s['active'] == 0)
                    wait_status(process, status, lambda s: s['mode'] == 'waiting')
                with pad(0x9904):
                    state = wait_status(process, status, lambda s: s['mode'] == 'unmapped')
                    assert state['step'] == -1 and state['message'] == missing, state
                wait_status(process, status, lambda s: s['mode'] == 'waiting')
                # This is the project's built-in, calibrated Linux Zikway GUID.
                with pad(0x1041, vendor=0x3537, version=0x0111):
                    wait_status(process, status, lambda s: s['mode'] == 'automatic')
            finally:
                if process.poll() is None:
                    process.terminate()
                    process.wait(timeout=3)
        if saved:
            assert profile.read_bytes() == custom
        else:
            assert not profile.exists()
        assert screenshot.stat().st_size > 0

    def tap(device, kind, code, value=1, rest=0, duration=.12):
        device.write(kind, code, value)
        device.syn()
        time.sleep(duration)
        device.write(kind, code, rest)
        device.syn()
        time.sleep(.12)

    profile.write_bytes(custom + other)
    status.unlink(missing_ok=True)
    with pad(0x9903) as known, (out / 'reset.log').open('w') as log:
        process = subprocess.Popen([str(tool.resolve()), '--output', str(profile), '--status', str(status), '--hidden'],
                                   env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            wait_status(process, status, lambda s: s['mode'] == 'automatic' and s['custom'])
            for confirm in (False, True):
                tap(known, e.EV_ABS, e.ABS_HAT0Y, -1)
                tap(known, e.EV_KEY, e.BTN_JOYSTICK + 8, duration=.8)
                wait_status(process, status, lambda s: s['confirming_reset'])
                if confirm:
                    tap(known, e.EV_ABS, e.ABS_HAT0X)
                tap(known, e.EV_KEY, e.BTN_JOYSTICK + 8, duration=.8)
                if not confirm:
                    wait_status(process, status, lambda s: not s['confirming_reset'])
                    assert profile.read_bytes() == custom + other
                    # Return focus from Automatic Mapping to Done for the next pass.
                    tap(known, e.EV_ABS, e.ABS_HAT0Y)
            assert process.wait(timeout=5) == 4
            assert profile.read_bytes() == other
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=3)

    fixtures = ((0x045e, 'Xbox'), (0x054c, 'PlayStation'), (0x057e, 'Nintendo'))
    database.write_text(''.join(
        f'03000000{vendor.to_bytes(2, "little").hex()}00000699000007010000,Layout fixture,a:b0,leftx:a0,platform:Linux,\n'
        for vendor, _ in fixtures
    ))
    for vendor, family in fixtures:
        screenshot = out / f'{family.lower()}.png'
        status.unlink(missing_ok=True)
        with pad(0x9906, vendor=vendor) as device, (out / f'{family.lower()}.log').open('w') as log:
            process = subprocess.Popen([str(tool.resolve()), '--output', str(profile), '--status', str(status),
                                        '--screenshot', str(screenshot), '--hidden'],
                                       env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                state = wait_status(process, status, lambda s: s['mode'] == 'automatic')
                assert state['family'] == family, state
                device.write(e.EV_ABS, e.ABS_X, 255)
                device.syn()
                wait_status(process, status, lambda s: s['active'] & (1 << 15))
                assert screenshot.stat().st_size > 0
            finally:
                if process.poll() is None:
                    process.terminate()
                    process.wait(timeout=3)


def main():
    from evdev import UInput, AbsInfo, ecodes as e
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--tool', type=Path, required=True)
    p.add_argument('--probe', type=Path, required=True)
    p.add_argument('--out', type=Path, default=Path('artifacts/controller-roundtrip'))
    args = p.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    profile, status = out / 'gamecontrollerdb.txt', out / 'status.json'
    axes = [(a, AbsInfo(128, 0, 255, 0, 0, 0)) for a in (e.ABS_X, e.ABS_Y, e.ABS_Z, e.ABS_RX, e.ABS_RY, e.ABS_RZ)]
    axes += [(e.ABS_HAT0X, AbsInfo(0, -1, 1, 0, 0, 0)), (e.ABS_HAT0Y, AbsInfo(0, -1, 1, 0, 0, 0))]
    caps = {e.EV_KEY: list(range(e.BTN_JOYSTICK, e.BTN_JOYSTICK + 16)), e.EV_ABS: axes}
    automatic = out / 'prévia de controle'
    automatic.mkdir(exist_ok=True)
    automatic_check(args.tool, automatic / str(time.monotonic_ns()), caps, UInput, e)
    events = [(e.EV_KEY, e.BTN_JOYSTICK + i, 1, 0) for i in range(12)]
    events += [(e.EV_ABS, e.ABS_HAT0Y, -1, 0), (e.EV_ABS, e.ABS_HAT0Y, 1, 0),
               (e.EV_ABS, e.ABS_HAT0X, -1, 0), (e.EV_ABS, e.ABS_HAT0X, 1, 0)]
    events += [(e.EV_ABS, a, 255, 128) for a in (e.ABS_X, e.ABS_Y, e.ABS_RX, e.ABS_RY)]
    with UInput(caps, name='Shadow unmapped placeholder', vendor=0xfeed, product=0x9901,
                version=0x0107, bustype=e.BUS_USB):
        with UInput(caps, name='Shadow custom generic USB', vendor=0xfeed, product=0x9902,
                    version=0x0107, bustype=e.BUS_USB) as pad:
            time.sleep(.6)
            status.unlink(missing_ok=True)
            with (out / 'setup.log').open('w') as log:
                process = subprocess.Popen([str(args.tool.resolve()), '--output', str(profile), '--device', '1',
                    '--language', 'en', '--status', str(status), '--screenshot', str(out / 'setup.png'), '--hidden'],
                    stdout=log, stderr=subprocess.STDOUT)
                deadline, last = time.monotonic() + 35, -1
                try:
                    while process.poll() is None and time.monotonic() < deadline:
                        try:
                            state = json.loads(status.read_text(encoding='utf-8'))
                            step = state['step']
                        except (OSError, ValueError):
                            time.sleep(.03)
                            continue
                        if 0 <= step < len(events) and step != last:
                            assert state['mode'] == 'manual' and 'Solte o controle' not in state['message'], state
                            time.sleep(.4)  # release/neutral gate before the next binding
                            kind, code, value, rest = events[step]
                            pad.write(kind, code, value)
                            pad.syn()
                            time.sleep(.15)
                            pad.write(kind, code, rest)
                            pad.syn()
                            last = step
                        time.sleep(.03)
                    code = process.wait(timeout=2)
                    assert code == 0, (code, (out / 'setup.log').read_text()[-2000:])
                finally:
                    if process.poll() is None:
                        process.terminate()
                        process.wait(timeout=3)
            mapping = profile.read_text()
            assert 'Shadow custom generic USB' in mapping and 'a:b0,' in mapping, mapping
            runtime_mapping, runtime_log = out / 'runtime-mappings.txt', out / 'gamepad.log'
            runtime_mapping.write_text(mapping)
            with runtime_log.open('w') as log:
                env = dict(os.environ, PS2X_GAMEPAD_MAPPINGS=str(runtime_mapping))
                env.pop('PS2X_INPUT_SCRIPT', None)
                env.pop('PS2X_GAMEPAD_DATABASE', None)
                env.pop('SDL_GAMECONTROLLERCONFIG', None)
                process = subprocess.Popen([str(args.probe.resolve())], env=env, stdout=log, stderr=subprocess.STDOUT)
                try:
                    deadline = time.monotonic() + 5
                    while process.poll() is None and time.monotonic() < deadline:
                        if 'PAD_READY' in runtime_log.read_text():
                            break
                        time.sleep(.03)
                    else:
                        raise AssertionError(runtime_log.read_text()[-2000:])
                    # The runtime loaded the file before PAD_READY. If it
                    # reloads every frame, this button no longer yields Cross.
                    runtime_mapping.write_text(mapping.replace('a:b0,', 'a:b1,', 1))
                    pad.write(e.EV_KEY, e.BTN_JOYSTICK, 1)
                    pad.write(e.EV_ABS, e.ABS_HAT0Y, -1)
                    pad.write(e.EV_ABS, e.ABS_X, 255)
                    pad.syn()
                    time.sleep(1)
                    pad.write(e.EV_KEY, e.BTN_JOYSTICK, 0)
                    pad.write(e.EV_ABS, e.ABS_HAT0Y, 0)
                    pad.write(e.EV_ABS, e.ABS_X, 128)
                    pad.syn()
                    code = process.wait(timeout=12)
                    assert code == 0, runtime_log.read_text()[-2000:]
                finally:
                    if process.poll() is None:
                        process.terminate()
                        process.wait(timeout=3)
            result = {'passed': True, 'scope': 'automatic preview, custom overrides, replug, English, manual mapping and DualShock packet',
                      'mapping': mapping.strip(), 'last_step': last}
            (out / 'report.json').write_text(json.dumps(result, indent=2) + '\n')
            print(json.dumps(result))


if __name__ == '__main__':
    main()
