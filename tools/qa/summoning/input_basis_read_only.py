"""Private SCUS control-basis observation; read_guest is the only capability.

The corrected basis is approximate host geometry for the QA harness, not an EE
math replacement. No calls, input or writes occur. See input-basis-proof.md.
"""
import math
import struct


def _cross(a, b):
    return [a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]]


def _unit(v):
    length = math.sqrt(sum(x*x for x in v))
    if not math.isfinite(length) or length < 1e-8:
        raise ValueError('degenerate direction')
    return [x/length for x in v]


def _inverse_rotate(q, vector):
    # The quaternion/vector sequence at 0x10CB0DC uses the inverse rotation.
    u = [-q[0], -q[1], -q[2]]
    t = [2*x for x in _cross(u, vector)]
    second = _cross(u, t)
    return [vector[i]+q[3]*t[i]+second[i] for i in range(3)]


def _from_to(a, b):
    a, b = _unit(a), _unit(b)
    dot = max(-1.0, min(1.0, sum(a[i]*b[i] for i in range(3))))
    if dot > 1-1e-10:
        return [0.0, 0.0, 0.0, 1.0]
    if dot < -1+1e-7:
        # The original has an explicit fallback axis. Do not manufacture a
        # navigation orientation at its antiparallel singularity.
        raise ValueError('antiparallel control-up/camera-back; inspect manually')
    cross = _cross(a, b)
    scale = math.sqrt(2*(1+dot))
    return [cross[0]/scale, cross[1]/scale, cross[2]/scale, scale/2]


def snapshot(read_guest, player_object=None):
    def read(address, count):
        if not 0 <= address <= 0x2000000-count:
            raise ValueError('outside EE RAM')
        data = read_guest(address, count)
        if len(data) != count:
            raise ValueError('short guest read')
        return data

    def u32(address): return struct.unpack('<I', read(address, 4))[0]
    def pointer(address, count=4):
        if not 0x100000 <= address <= 0x2000000-count:
            raise ValueError('invalid object/pose pointer')
        return address
    def floats(address, count=4):
        values = list(struct.unpack('<'+'f'*count, read(address, 4*count)))
        if not all(math.isfinite(x) for x in values):
            raise ValueError('non-finite control/pose value')
        return values
    def address_from_lui_addiu(hi_pc, lo_pc):
        hi, lo = u32(hi_pc), u32(lo_pc)
        if hi >> 26 != 15 or lo >> 26 != 9:
            raise ValueError('SCUS LUI/addiu signature mismatch')
        return (((hi & 65535) << 16)+struct.unpack('<h', struct.pack('<H', lo & 65535))[0]) & 0xffffffff
    def xz_unit(v):
        length = math.hypot(v[0], v[2])
        return [v[0]/length, v[2]/length] if length > 1e-8 else None

    try:
        signatures = {
            0x1162f0c: 0x24820020,  # camera Layout = camera object+0x20
            0x10cb020: 0x8d020158,  # current global camera matrix pointer
            0x10cb08c: 0x8d22013c,  # character root/control quaternion pointer
            0x10cb15c: 0x7e220010,  # processed vector -> CtrlStatus+0x10
            0x10c0e48: 0x24a50470,  # GetCharacterClassControlFrontDirection
            0x10caf7c: 0xe6200004,  # negated stickY -> CtrlStatus+4
        }
        if any(u32(a) != instruction for a, instruction in signatures.items()):
            raise ValueError('SCUS control getter signature mismatch')
        table = pointer(address_from_lui_addiu(0x141d370, 0x141d374), 12)
        index = u32(table)
        if index >= 16:
            raise ValueError('unexpected main cameraman index')
        cameraman = pointer(u32(table+8+4*index))
        camera = pointer(u32(cameraman), 0x200)
        if read(camera+8, 1) != b'\x11':
            raise ValueError('main camera object is not type17')
        camera_layout = camera+0x20
        matrix_pointer = pointer(u32(camera_layout+0x158), 64)
        matrix = floats(matrix_pointer, 16)
        camera_right, camera_up = matrix[0:3], matrix[4:7]
        negative_z = [-matrix[8], -matrix[9], -matrix[10]]
        constant = address_from_lui_addiu(0x10cb04c, 0x10cb054)
        if floats(constant) != [0.0, 0.0, -1.0, 0.0]:
            raise ValueError('camera alignment source vector differs from SCUS')
        player = pointer(player_object or u32(0x1465ea4), 0x900)
        if read(player+8, 1) != b'\x09':
            raise ValueError('Wander is not type9')
        chara = player+0x90
        root_q_pointer = pointer(u32(chara+0x13c), 16)
        root_q, facing_q = floats(root_q_pointer), floats(chara+0x470)
        for q in (root_q, facing_q):
            if abs(sum(x*x for x in q)-1) > .01:
                raise ValueError('control quaternion is not approximately unit')
        root_up = _inverse_rotate(root_q, [0.0, 1.0, 0.0])
        facing = _inverse_rotate(facing_q, [0.0, 0.0, 1.0])
        raw = floats(chara+0x760)
        processed = floats(chara+0x770)
        result = {
            'ready': True, 'camera_object': hex(camera),
            'camera_layout': hex(camera_layout), 'camera_matrix_pointer': hex(matrix_pointer),
            'camera_world_matrix': matrix, 'camera_right_raw': camera_right,
            'camera_up_raw': camera_up, 'camera_negative_z': negative_z,
            'player_character_class': hex(chara),
            'control_status_pointer': hex(chara+0x760),
            'input_length_squared': raw[0], 'stick_up': raw[1], 'stick_right': raw[2],
            'processed_vector_pointer': hex(chara+0x770),
            'processed_vector': processed[:3], 'processed_xz_unit': xz_unit(processed),
            'processed_active': raw[0] > struct.unpack('<f', struct.pack('<I', 0x3c23d708))[0],
            'processed_scope': 'CtrlStatus+0x10; may retain an old vector at neutral. Compare only with active input, mode, and measured displacement.',
            'control_front_quaternion_pointer': hex(chara+0x470),
            'control_front_quaternion': facing_q,
            'control_front': facing, 'control_front_xz_unit': xz_unit(facing),
            'root_quaternion_pointer': hex(root_q_pointer), 'root_quaternion': root_q,
            'root_control_up': root_up,
            'velocity_world': None,
            'velocity_scope': 'No stored world-velocity getter established here; use normal observed position differences across known frames.',
            'scope': 'Read-only original SCUS input metadata. Host basis math is approximate, not bit-exact EE or proof of the historic jump cause. Map/camera transitions still require normal gameplay observation.',
        }
        try:
            correction = _from_to(root_up, negative_z)
            right = _inverse_rotate(correction, camera_right)
            up = _inverse_rotate(correction, camera_up)
            result['corrected_basis'] = {
                'ready': True, 'right': right, 'up': up,
                'right_xz_unit': xz_unit(right), 'up_xz_unit': xz_unit(up),
                'correction_quaternion': correction,
                'scope': 'Approximate inverse of GetDifferencialQuaternionWithNoRegularize(controlUp, camera*(-Z)); right*stickX + up*(-stickY), before any later mode-specific script transforms.',
            }
        except ValueError as error:
            result['corrected_basis'] = {'ready': False, 'reason': str(error)}
        return result
    except (ValueError, OSError, struct.error) as error:
        return {'ready': False, 'reason': str(error)}
