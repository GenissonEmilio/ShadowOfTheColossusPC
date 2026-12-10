"""Pilot the isolated QA pad from sampled native camera and actor data."""
import argparse
import math
from pathlib import Path
import re
import sys
import time

root = Path(__file__).resolve().parent
from input_basis_read_only import _from_to, _inverse_rotate

sample = re.compile(
    rb"\[combat-qa\] v=(\d+) wander=\(([^)]*)\)[^\n]*? hp=([\d.]+)[^\n]*\n"
    rb"\[combat-pad\][^\n]*\n"
    rb"\[combat-basis\][^\n]*r=\(([^)]*)\) u=\(([^)]*)\) n=\(([^)]*)\) "
    rb"q=\(([^)]*)\) parent=([0-9a-f]+) grip=([\d.]+) health=([\d.]+)[^\n]*\n"
    rb"\[temple-probe\] actor=([0-9a-f]+) pos=\(([^)]*)\)[^\n]*\n"
)
knight_pose = re.compile(rb"\[qa-knight-nodes\] v=(\d+)(?: elbow=\d+:\(([^)]*)\))?"
                         rb"(?: neck=\d+:\(([^)]*)\))?([^\n]*)")
right_hand = re.compile(rb" hand=20:\(([^)]*)\)")
weak_spot = re.compile(rb" weak=(\d+):\(([^)]*)\)")
blade_surface = re.compile(rb"\[qa-knight-blade\] v=(\d+) object=([0-9a-f]+) part=\d+ face=\d+ "
                           rb"attr=[0-9a-f]+ aim=\(([^)]*)\)")
blade_axis = re.compile(rb"\[qa-knight-blade-axis\] v=(\d+) hilt=\(([^)]*)\) tip=\(([^)]*)\)")
blade_contact = re.compile(rb"\[qa-knight-contact\] v=(\d+) owner=([0-9a-f]+) kind=(\d+) "
                           rb"face=([0-9a-f]+) attr=([0-9a-f]+)")


def numbers(raw):
    return tuple(map(float, raw.split(b",")))


def low_sword_point(player, hilt, tip):
    # Remain on the outer half of the blade, even when the tip passes below
    # the floor. Find a point close to Wander's jump and grip height.
    dx, dy, dz = (end - start for start, end in zip(tip, hilt))
    if not 8.0 <= math.hypot(dx, dy, dz) <= 22.0:
        return None
    offset = (player[1] + 0.7 - tip[1]) / dy if abs(dy) > 0.1 else 0.1
    fraction = max(0.06, min(0.55, offset))
    return tip[0] + fraction * dx, tip[1] + fraction * dy, tip[2] + fraction * dz


def bait_across_plate(player, boss, plate):
    dx, dz = plate[0] - boss[0], plate[2] - boss[2]
    distance = math.hypot(dx, dz)
    if distance < 1.0:
        return plate
    # Leave the plate between the sword and Wander. Approach the plate if
    # Gaius is out of range, then back away along the line of the attack.
    offset = max(0.0, min(15.0, 23.0 - distance))
    return plate[0] + offset * dx / distance, player[1], plate[2] + offset * dz / distance


def steering(player, target, r, u, n, q, climbing=False):
    correction = _from_to(_inverse_rotate(q, (0.0, 1.0, 0.0)), n)
    right, up = (_inverse_rotate(correction, v) for v in (r, u))
    dx, dz = target[0] - player[0], target[2] - player[2]
    if climbing:
        delta = (dx, target[1] - player[1], dz)
        stick_x = sum(a * b for a, b in zip(delta, right))
        stick_up = sum(a * b for a, b in zip(delta, up))
        scale = max(1.0, math.hypot(stick_x, stick_up))
        return stick_x / scale, -stick_up / scale
    determinant = right[0] * up[2] - right[2] * up[0]
    if abs(determinant) < 0.01:
        return 0.0, 0.0
    stick_x = (dx * up[2] - dz * up[0]) / determinant
    stick_up = (dz * right[0] - dx * right[2]) / determinant
    scale = max(1.0, math.hypot(stick_x, stick_up))
    return stick_x / scale, -stick_up / scale


def publish(path, duration, lx, ly, buttons):
    tmp = path.with_suffix(".guide-partial")
    tmp.write_text(f"{time.monotonic_ns()} {duration} {lx:.4f} {ly:.4f} 0 0 {buttons:x}\n")
    tmp.replace(path)


def guide(profile, seconds, aim_at_arm, lock_camera, lure, aim_at_blade=False, plate=None):
    log, destination = profile / "game.log", profile / "live-pad.txt"
    deadline = time.monotonic() + seconds
    previous = jump = climb_jump = 0
    previous_boss = None
    heading = None
    gripped_at = charging = None
    last_release = 0
    bracelet_broken = False
    previous_tip = None
    while time.monotonic() < deadline:
        with log.open("rb") as stream:
            stream.seek(max(0, log.stat().st_size - 16000))
            tail = stream.read()
        bracelet_broken |= b"[sotc:call] 0x139d6b0 " in tail
        matches = list(sample.finditer(tail))
        poses = {int(f): (elbow, neck, effects) for f, elbow, neck, effects in knight_pose.findall(tail)}
        if matches:
            nframe, raw_player, hp, *data = matches[-1].groups()
            frame = int(nframe)
            if frame > previous:
                previous = frame
                r, u, n, q = map(numbers, data[:4])
                parent, grip, health, boss = int(data[4], 16), float(data[5]), float(data[6]), int(data[7], 16)
                if health <= 0.0:
                    print(f"{frame} Wander defeated with Gaius HP {float(hp):.2f}", flush=True)
                    break
                player, target = numbers(raw_player), numbers(data[8])
                boss_position = target
                if previous_boss is not None:
                    motion = (target[0] - previous_boss[0], target[2] - previous_boss[2])
                    displacement = math.hypot(*motion)
                    if displacement > 0.3:
                        candidate = tuple(axis / displacement for axis in motion)
                        if heading:
                            average = tuple(a * 0.75 + b * 0.25 for a, b in zip(heading, candidate))
                            length = math.hypot(*average)
                            if length > 0.01:
                                heading = tuple(axis / length for axis in average)
                        else:
                            heading = candidate
                previous_boss = target
                elbow, neck, effects = poses.get(frame, (b"", b"", b""))
                aim = "body"
                hand = right_hand.search(effects)
                blade_candidates = []
                contact_owner = contact_kind = blade_part = 0
                sword_danger = None
                if aim_at_blade:
                    for blade_frame, blade_actor, coordinates in blade_surface.findall(tail):
                        if int(blade_frame) == frame and int(blade_actor, 16) == boss:
                            blade_candidates.append(("blade", numbers(coordinates)))
                    for blade_frame, raw_hilt, raw_tip in blade_axis.findall(tail):
                        if int(blade_frame) == frame:
                            hilt, tip = numbers(raw_hilt), numbers(raw_tip)
                            waypoint = low_sword_point(player, hilt, tip)
                            if waypoint is not None:
                                blade_candidates.append(("blade-axis", waypoint))
                            if previous_tip and tip[1] < previous_tip[1] - 0.55:
                                dx, dz = tip[0] - hilt[0], tip[2] - hilt[2]
                                reach = math.hypot(dx, dz)
                                if reach > 4.0:
                                    side_x, side_z = -dz / reach, dx / reach
                                    side = (player[0] - hilt[0]) * side_x + (player[2] - hilt[2]) * side_z
                                    forward = ((player[0] - hilt[0]) * dx + (player[2] - hilt[2]) * dz) / reach
                                    if abs(side) < 3.3 and -1.0 < forward < reach + 4.5:
                                        escape = math.copysign(4.1 - abs(side), side)
                                        sword_danger = (player[0] + side_x * escape, player[1], player[2] + side_z * escape)
                            previous_tip = tip
                    for contact_frame, owner, kind, face, _ in blade_contact.findall(tail):
                        if int(contact_frame) == frame:
                            contact_owner, contact_kind = int(owner, 16), int(kind)
                            blade_part = int(face, 16) >> 24 & 127
                if boss and contact_owner == boss:
                    parent = contact_owner
                attached = bool(boss) and parent == boss
                on_blade = aim_at_blade and attached and blade_part == 20
                if aim_at_blade and not attached:
                    approach_range = 9.0 if plate is not None and not bracelet_broken else 18.0
                    low_blade = [(kind, pose) for kind, pose in blade_candidates
                                 if -0.5 <= pose[1] - player[1] <= 4.5 and
                                 math.hypot(pose[0] - player[0], pose[2] - player[2]) < approach_range]
                    if sword_danger is not None:
                        aim, target = "dodge", sword_danger
                    elif low_blade and (bracelet_broken or plate is None):
                        aim, target = min(low_blade, key=lambda candidate:
                                          math.dist(player, candidate[1]) + (candidate[0] != "blade") * 0.5)
                    elif plate is not None:
                        target, aim = bait_across_plate(player, boss_position, plate), "plate"
                if aim_at_arm and not aim_at_blade and elbow and math.dist(player, target) < 22.0:
                    pose = numbers(hand[1]) if hand else numbers(elbow)
                    if math.dist(pose, target) < 18.0 and (not lure or pose[1] <= player[1] + 4.0):
                        target, aim = pose, "hand" if hand else "elbow"
                if parent == boss and neck and math.dist(player, numbers(neck)) < 16.0:
                    target, aim = numbers(neck), "neck"
                    nearby_spots = [(int(slot), numbers(xyz)) for slot, xyz in weak_spot.findall(effects)
                                    if math.dist(numbers(xyz), target) < 8.0]
                    if nearby_spots:
                        slot, target = min(nearby_spots, key=lambda spot: math.dist(player, spot[1]))
                        aim = f"weak{slot}"
                distance = math.hypot(target[0] - player[0], target[2] - player[2])
                buttons = 0x0400 if lock_camera else 0
                try:
                    lx, ly = steering(player, target, r, u, n, q)
                except ValueError:
                    lx = ly = 0
                if attached:
                    gripped_at = frame if gripped_at is None else gripped_at
                    lx, ly = 0, -1
                    buttons = 0x0800
                    if on_blade and hand:
                        target, aim = numbers(hand[1]), "blade-to-hand"
                        if elbow and math.dist(player, target) < 2.1:
                            target, aim = numbers(elbow), "blade-to-elbow"
                        distance = math.hypot(target[0] - player[0], target[2] - player[2])
                        climb_to_elbow = aim == "blade-to-elbow" and target[1] > player[1] + 1.2
                        lx, ly = steering(player, target, r, u, n, q, climbing=contact_kind == 4 or climb_to_elbow)
                        if climb_to_elbow and distance < 3.0 and frame > climb_jump + 90:
                            climb_jump = frame
                            buttons |= 0x1000
                    elif aim != "body" and distance < 3.0 and target[1] > player[1] + 1.2:
                        lx, ly = steering(player, target, r, u, n, q, climbing=True)
                        if frame > climb_jump + 90:
                            climb_jump = frame
                            buttons |= 0x1000
                    can_stab = aim.startswith("weak") and math.dist(player, target) < 2.0
                    if can_stab and charging is None and frame > last_release + 45 and frame - gripped_at >= 60:
                        charging = frame
                    if charging is not None:
                        lx = ly = 0
                        if frame < charging + 90:
                            buttons = 0x8800
                        else:
                            charging = None
                            last_release = frame
                            buttons = 0x0800
                else:
                    gripped_at = charging = None
                    if aim == "plate" and (distance < 0.7 or abs(target[1] - player[1]) > 4.0):
                        lx = ly = 0
                    if lure and aim == "body":
                        if heading and distance > 0.2:
                            dx, dz = player[0] - boss_position[0], player[2] - boss_position[2]
                            ahead = (dx * heading[0] + dz * heading[1]) / distance
                            if ahead < 0.66:
                                # Move around the colossus to draw it toward
                                # Wander with a clear path for the sword.
                                side = 1.0 if dx * heading[1] - dz * heading[0] > 0 else -1.0
                                ahead_point = (boss_position[0] + 12.0 * heading[0] + side * 8.0 * heading[1],
                                               player[1],
                                               boss_position[2] + 12.0 * heading[1] - side * 8.0 * heading[0])
                                lx, ly = steering(player, ahead_point, r, u, n, q)
                            elif distance < 12.0:
                                lx, ly = -lx, -ly
                            elif distance < 19.0:
                                lx = ly = 0
                        elif distance < 12.0:
                            lx, ly = -lx, -ly
                        elif distance < 19.0:
                            lx = ly = 0
                    should_grip = aim.startswith("blade") if aim_at_blade else not lure or aim == "hand"
                    grip_range = 3.4 if aim_at_blade else 5.5
                    if aim_at_blade and jump and frame < jump + 42:
                        buttons |= 0x1000 if frame < jump + 10 else 0x0800
                    elif aim_at_blade and should_grip and distance < grip_range and grip > 0.1:
                        if target[1] <= player[1] + 2.5 and frame >= jump + 55:
                            jump = frame
                            buttons |= 0x1000
                    elif not aim_at_blade and distance < grip_range and grip > 0.1 and should_grip:
                        buttons |= 0x0800
                        if aim_at_arm and distance < 0.8:
                            lx = ly = 0
                        if frame >= jump + 105:
                            jump = frame
                            buttons |= 0x1000
                    if abs(target[0]) > 10000 or abs(target[2]) > 10000:
                        lx = ly = 0
                        buttons = 0
                print(f"{frame} aim={aim} distance={distance:.2f} y_gap={target[1] - player[1]:.2f} parent={parent:08x} "
                      f"hp={float(hp):.2f} health={health:.2f} mask={buttons:04x} axes={lx:.2f},{ly:.2f}", flush=True)
                publish(destination, 45, lx, ly, buttons)
        time.sleep(0.04 if aim_at_blade else 0.12)
    publish(destination, 1, 0, 0, 0)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("profile")
    parser.add_argument("--seconds", type=float, default=60)
    parser.add_argument("--arm", action="store_true")
    parser.add_argument("--blade", action="store_true", help="aim at Gaius's lowest reachable blade surface")
    parser.add_argument("--plate", nargs=3, type=float, metavar=("X", "Y", "Z"),
                        help="lure the attack onto the impact plate, then approach the blade")
    parser.add_argument("--free-camera", action="store_true")
    parser.add_argument("--lure", action="store_true", help="stay at sword attack distance while waiting to approach")
    args = parser.parse_args()
    if not args.profile.startswith("qa-card-") or Path(args.profile).name != args.profile:
        parser.error("expected a local QA profile name")
    if args.plate is not None and not all(math.isfinite(axis) for axis in args.plate):
        parser.error("expected finite impact plate coordinates")
    guide(root / "combat-runs" / args.profile, args.seconds, args.arm, not args.free_camera, args.lure,
          args.blade or args.plate is not None, args.plate)
