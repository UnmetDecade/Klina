"""Small, dependency-free geometry math for scene conversion.

All matrices are 3x3 row-major unless explicitly documented, points are xyz
lists, and angles are degrees at the API boundary. The renderer's Euler
convention is R = Rz * Ry * Rx, matching KhseMath.h.
"""

from __future__ import annotations

import math
from typing import Iterable, List, Sequence, Tuple


Mat3 = Tuple[Tuple[float, float, float],
              Tuple[float, float, float],
              Tuple[float, float, float]]

UNIT_SCALE = {
    "m": 1.0,
    "meter": 1.0,
    "metre": 1.0,
    "meters": 1.0,
    "cm": 0.01,
    "centimeter": 0.01,
    "centimeters": 0.01,
    "mm": 0.001,
    "millimeter": 0.001,
    "millimeters": 0.001,
    "km": 1000.0,
    "kilometer": 1000.0,
    "kilometers": 1000.0,
    "in": 0.0254,
    "inch": 0.0254,
    "inches": 0.0254,
    "ft": 0.3048,
    "foot": 0.3048,
    "feet": 0.3048,
}


def unit_scale(units: str) -> float:
    key = str(units or "m").strip().lower()
    if key not in UNIT_SCALE:
        raise ValueError("unsupported unit: {}".format(units))
    return UNIT_SCALE[key]


def is_finite_number(value) -> bool:
    return (isinstance(value, (int, float)) and not isinstance(value, bool)
            and math.isfinite(float(value)))


def clean_number(value, fallback: float = 0.0) -> float:
    return float(value) if is_finite_number(value) else float(fallback)


def vec3(value, path: str = "") -> List[float]:
    if (not isinstance(value, (list, tuple)) or len(value) != 3
            or not all(is_finite_number(item) for item in value)):
        raise ValueError("{} must be three finite numbers".format(
            path or "vector"))
    return [float(value[0]), float(value[1]), float(value[2])]


def apply_scale(point: Sequence[float], scale: float) -> List[float]:
    return [float(point[0]) * scale, float(point[1]) * scale,
            float(point[2]) * scale]


def normalize_axis(axis: str) -> str:
    key = str(axis or "y_up").strip().lower().replace("-", "_")
    if key in ("y", "y_up", "up_y", "right_handed_y_up", "gltf"):
        return "y_up"
    if key in ("z", "z_up", "up_z", "right_handed_z_up", "blender"):
        return "z_up"
    if key in ("x", "x_up", "up_x"):
        return "x_up"
    raise ValueError("unsupported axis convention: {}".format(axis))


def axis_matrix(axis: str) -> Mat3:
    key = normalize_axis(axis)
    if key == "y_up":
        return ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))
    if key == "z_up":
        # (x, y, z) -> (x, z, -y)
        return ((1.0, 0.0, 0.0), (0.0, 0.0, 1.0), (0.0, -1.0, 0.0))
    # x-up -> y-up: (x, y, z) -> (y, -x, z)
    return ((0.0, 1.0, 0.0), (-1.0, 0.0, 0.0), (0.0, 0.0, 1.0))


def apply_axis(point: Sequence[float], axis: str) -> List[float]:
    m = axis_matrix(axis)
    x, y, z = float(point[0]), float(point[1]), float(point[2])
    return [
        m[0][0] * x + m[0][1] * y + m[0][2] * z,
        m[1][0] * x + m[1][1] * y + m[1][2] * z,
        m[2][0] * x + m[2][1] * y + m[2][2] * z,
    ]


def axis_scale(scale: Sequence[float], axis: str) -> List[float]:
    key = normalize_axis(axis)
    sx, sy, sz = float(scale[0]), float(scale[1]), float(scale[2])
    if key == "z_up":
        return [sx, sz, sy]
    if key == "x_up":
        return [sy, sx, sz]
    return [sx, sy, sz]


def mat3_mul(a: Mat3, b: Mat3) -> Mat3:
    return tuple(
        tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3))
        for i in range(3))


def mat3_transpose(a: Mat3) -> Mat3:
    return tuple(tuple(a[j][i] for j in range(3)) for i in range(3))


def mat3_identity() -> Mat3:
    return ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


def euler_to_matrix(euler_deg: Sequence[float]) -> Mat3:
    ax = math.radians(float(euler_deg[0]))
    ay = math.radians(float(euler_deg[1]))
    az = math.radians(float(euler_deg[2]))
    cx, sx = math.cos(ax), math.sin(ax)
    cy, sy = math.cos(ay), math.sin(ay)
    cz, sz = math.cos(az), math.sin(az)
    rz = ((cz, -sz, 0.0), (sz, cz, 0.0), (0.0, 0.0, 1.0))
    ry = ((cy, 0.0, sy), (0.0, 1.0, 0.0), (-sy, 0.0, cy))
    rx = ((1.0, 0.0, 0.0), (0.0, cx, -sx), (0.0, sx, cx))
    return mat3_mul(mat3_mul(rz, ry), rx)


def matrix_to_euler(matrix: Mat3) -> List[float]:
    # R = Rz * Ry * Rx; see KhseMath.h EulerMatrixDegrees.
    sy = max(-1.0, min(1.0, -matrix[2][0]))
    beta = math.asin(sy)
    if abs(math.cos(beta)) > 1.0e-7:
        alpha = math.atan2(matrix[2][1], matrix[2][2])
        gamma = math.atan2(matrix[1][0], matrix[0][0])
    else:
        # Gimbal lock: choose gamma = 0 and put the remaining rotation on X.
        alpha = math.atan2(-matrix[1][2], matrix[1][1])
        gamma = 0.0
    return [math.degrees(alpha), math.degrees(beta), math.degrees(gamma)]


def convert_euler(euler_deg: Sequence[float], axis: str) -> List[float]:
    key = normalize_axis(axis)
    if key == "y_up":
        return [float(euler_deg[0]), float(euler_deg[1]),
                float(euler_deg[2])]
    c = axis_matrix(key)
    source = euler_to_matrix(euler_deg)
    target = mat3_mul(mat3_mul(c, source), mat3_transpose(c))
    return matrix_to_euler(target)


def quaternion_to_matrix(q: Sequence[float]) -> Mat3:
    x, y, z, w = (float(q[0]), float(q[1]), float(q[2]), float(q[3]))
    norm = math.sqrt(x * x + y * y + z * z + w * w)
    if norm <= 1.0e-12:
        return mat3_identity()
    x, y, z, w = x / norm, y / norm, z / norm, w / norm
    return (
        (1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y - z * w),
         2.0 * (x * z + y * w)),
        (2.0 * (x * y + z * w), 1.0 - 2.0 * (x * x + z * z),
         2.0 * (y * z - x * w)),
        (2.0 * (x * z - y * w), 2.0 * (y * z + x * w),
         1.0 - 2.0 * (x * x + y * y)),
    )


def matrix_to_quaternion(matrix: Mat3) -> List[float]:
    m = matrix
    trace = m[0][0] + m[1][1] + m[2][2]
    if trace > 0.0:
        s = math.sqrt(trace + 1.0) * 2.0
        w = 0.25 * s
        x = (m[2][1] - m[1][2]) / s
        y = (m[0][2] - m[2][0]) / s
        z = (m[1][0] - m[0][1]) / s
    elif m[0][0] > m[1][1] and m[0][0] > m[2][2]:
        s = math.sqrt(1.0 + m[0][0] - m[1][1] - m[2][2]) * 2.0
        w = (m[2][1] - m[1][2]) / s
        x = 0.25 * s
        y = (m[0][1] + m[1][0]) / s
        z = (m[0][2] + m[2][0]) / s
    elif m[1][1] > m[2][2]:
        s = math.sqrt(1.0 + m[1][1] - m[0][0] - m[2][2]) * 2.0
        w = (m[0][2] - m[2][0]) / s
        x = (m[0][1] + m[1][0]) / s
        y = 0.25 * s
        z = (m[1][2] + m[2][1]) / s
    else:
        s = math.sqrt(1.0 + m[2][2] - m[0][0] - m[1][1]) * 2.0
        w = (m[1][0] - m[0][1]) / s
        x = (m[0][2] + m[2][0]) / s
        y = (m[1][2] + m[2][1]) / s
        z = 0.25 * s
    norm = math.sqrt(x * x + y * y + z * z + w * w) or 1.0
    return [x / norm, y / norm, z / norm, w / norm]


def decompose_matrix(values: Sequence[float]) -> dict:
    """Decompose a glTF column-major 4x4 matrix into KHSE TRS parts."""
    if not isinstance(values, (list, tuple)) or len(values) != 16:
        raise ValueError("matrix must contain 16 numbers")
    m = [float(value) for value in values]
    translation = [m[12], m[13], m[14]]
    cols = [
        [m[0], m[1], m[2]],
        [m[4], m[5], m[6]],
        [m[8], m[9], m[10]],
    ]
    scales = []
    normalized = []
    for col in cols:
        length = math.sqrt(sum(item * item for item in col))
        scales.append(length if length > 1.0e-12 else 1.0)
        normalized.append([item / scales[-1] for item in col])
    # Negative determinant means one axis is mirrored; glTF stores that in the
    # X scale by convention.
    det = (
        normalized[0][0] * (normalized[1][1] * normalized[2][2]
                            - normalized[1][2] * normalized[2][1])
        - normalized[1][0] * (normalized[0][1] * normalized[2][2]
                              - normalized[0][2] * normalized[2][1])
        + normalized[2][0] * (normalized[0][1] * normalized[1][2]
                              - normalized[0][2] * normalized[1][1]))
    if det < 0.0:
        scales[0] = -scales[0]
        normalized[0] = [-item for item in normalized[0]]
    rotation = (
        (normalized[0][0], normalized[1][0], normalized[2][0]),
        (normalized[0][1], normalized[1][1], normalized[2][1]),
        (normalized[0][2], normalized[1][2], normalized[2][2]),
    )
    quaternion = matrix_to_quaternion(rotation)
    return {
        "translation": translation,
        "rotation_euler_deg": matrix_to_euler(rotation),
        "scale": scales,
        "quaternion": quaternion,
    }


def bounds_of_positions(positions: Iterable[Sequence[float]]) -> dict:
    points = list(positions)
    if not points:
        return {"min": [0.0, 0.0, 0.0], "max": [0.0, 0.0, 0.0]}
    minimum = [min(float(point[i]) for point in points) for i in range(3)]
    maximum = [max(float(point[i]) for point in points) for i in range(3)]
    return {"min": minimum, "max": maximum}


def flatten_positions(points: Iterable[Sequence[float]]) -> List[float]:
    out: List[float] = []
    for point in points:
        out.extend([float(point[0]), float(point[1]), float(point[2])])
    return out


def normalize(vector: Sequence[float]) -> List[float]:
    length = math.sqrt(sum(float(item) ** 2 for item in vector))
    if length <= 1.0e-12:
        return [0.0, 0.0, 0.0]
    return [float(item) / length for item in vector]


def cross(a: Sequence[float], b: Sequence[float]) -> List[float]:
    return [
        float(a[1]) * float(b[2]) - float(a[2]) * float(b[1]),
        float(a[2]) * float(b[0]) - float(a[0]) * float(b[2]),
        float(a[0]) * float(b[1]) - float(a[1]) * float(b[0]),
    ]


def subtract(a: Sequence[float], b: Sequence[float]) -> List[float]:
    return [float(a[i]) - float(b[i]) for i in range(3)]


def add(a: Sequence[float], b: Sequence[float]) -> List[float]:
    return [float(a[i]) + float(b[i]) for i in range(3)]


def scale_vec(value: Sequence[float], factor: float) -> List[float]:
    return [float(item) * factor for item in value]
