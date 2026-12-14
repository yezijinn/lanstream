"""Offline mirror of com.jinn.aim AimController.

The phone control law is deterministic; replaying it here lets the tuner
score parameter sets without moving a real mouse. Keep this file in sync
with app/src/main/java/com/jinn/aim/control/AimController.java.
"""
from __future__ import annotations

import math
from dataclasses import dataclass

DEAD_ZONE = 0.5
PACED_DEAD_ZONE = 1.35
PACED_FULL_GAIN = 2.5
TRACKING_HOLD = 0.2


@dataclass
class Detection:
    x: float
    y: float
    width: float
    height: float

    @property
    def left(self) -> float:
        return self.x - self.width * 0.5

    @property
    def top(self) -> float:
        return self.y - self.height * 0.5

    @property
    def right(self) -> float:
        return self.x + self.width * 0.5

    @property
    def bottom(self) -> float:
        return self.y + self.height * 0.5


def _clamp(value: float, low: float, high: float) -> float:
    return min(high, max(low, value))


class Axis:
    def __init__(self) -> None:
        self.position = self.velocity = self.acceleration = 0.0
        self.integral = self.error = self.derivative = 0.0
        self.travel = self.lead_time = self.remainder = 0.0
        self.previous_motion = 0.0
        self.tracking_until = 0.0
        self.initialized = self.has_error = False

    def lead(self, next_position: float, dt: float, box: float, cap: float,
             settings: dict) -> float:
        if not settings.get("lead", False):
            self.initialized = False
            self.velocity = self.acceleration = self.travel = self.lead_time = 0.0
            return 0.0
        if not self.initialized or dt <= 0:
            self.initialized = True
            self.position = next_position
            return 0.0
        movement = next_position - self.position
        self.position = next_position
        old_velocity = self.velocity
        alpha_v = 1 - math.pow(1 - settings["alphaVel"], dt * 120)
        self.velocity += alpha_v * (movement / dt - self.velocity)
        alpha_a = 1 - math.pow(1 - settings["alphaAcc"], dt * 120)
        self.acceleration += alpha_a * ((self.velocity - old_velocity) / dt - self.acceleration)
        if movement != 0:
            if math.copysign(1, movement) != math.copysign(1, self.travel or 1):
                self.travel = self.lead_time = 0.0
            self.travel += movement
        if abs(self.travel) < settings.get("leadActivation", 30) or abs(self.velocity) < 1:
            return 0.0
        self.lead_time += dt
        ramp = settings.get("leadRamp", 200) / 1000.0
        factor = 1.0 if ramp <= 0 else _clamp(self.lead_time / ramp, 0, 1)
        limit = cap * box
        return _clamp(self.velocity * 0.08 + self.acceleration * 0.0032, -limit, limit) * factor

    def pid(self, next_error: float, dt: float, ramp: float, weight: float,
            settings: dict, time_based: bool, now: float) -> float:
        magnitude = abs(next_error)
        if time_based and magnitude >= PACED_FULL_GAIN:
            self.tracking_until = now + TRACKING_HOLD
        quiet = time_based and now >= self.tracking_until
        dead = PACED_DEAD_ZONE if quiet else DEAD_ZONE
        if magnitude <= dead or weight == 0 or settings["sens"] == 0:
            self.integral = self.derivative = self.remainder = 0.0
            self.has_error = False
            return 0.0
        if quiet and magnitude < PACED_FULL_GAIN:
            next_error *= (magnitude - PACED_DEAD_ZONE) / (PACED_FULL_GAIN - PACED_DEAD_ZONE)
        limit = settings.get("imax", 30)
        self.integral = _clamp(self.integral + next_error * dt, -limit, limit)
        slope = (next_error - self.error) / dt if self.has_error and dt > 0 else 0.0
        self.derivative += dt / (0.025 + dt) * (slope - self.derivative)
        self.error = next_error
        self.has_error = True
        gain = (settings["kp"] * self.error + settings["ki"] * self.integral
                + settings["kd"] * self.derivative)
        return gain * ramp * weight * settings["sens"]

    def accumulate(self, motion: float, time_based: bool) -> float:
        if time_based and motion != 0:
            if motion * self.previous_motion < 0 and motion * self.remainder < 0:
                self.remainder = 0.0
            self.previous_motion = motion
        return motion + self.remainder

    def reset(self) -> None:
        self.__init__()


class Simulator:
    def __init__(self, settings: dict) -> None:
        self.settings = dict(settings)
        self.horizontal = Axis()
        self.vertical = Axis()
        self.last_capture = 0.0
        self.last_command = 0.0
        self.acquired_at = 0.0
        self.target: Detection | None = None

    def step(self, detection: Detection | None, now: float, dt: float) -> tuple[float, float]:
        if self.last_command and now - self.last_command > 0.1:
            self.reset()
        self.last_capture = now
        self.last_command = now
        if detection is None:
            self.horizontal.reset()
            self.vertical.reset()
            self.target = None
            return 0.0, 0.0
        if self.target is None:
            self.acquired_at = now
        self.target = detection
        ramp_s = self.settings.get("ramp", 0.1)
        ramp = 1.0 if ramp_s == 0 else _clamp((now - self.acquired_at) / ramp_s, 0, 1)
        error_x = detection.x - 320.0
        error_y = detection.y - 320.0
        dx = self.horizontal.pid(error_x, dt, ramp, self.settings.get("weightX", 1),
                                 self.settings, True, now)
        dy = self.vertical.pid(error_y, dt, ramp, self.settings.get("weightY", 1),
                               self.settings, True, now)
        x = self.horizontal.accumulate(dx, True)
        y = self.vertical.accumulate(dy, True)
        limit = self.settings.get("outputMax", 64)
        length = math.hypot(x, y)
        scale = limit / length if length > limit else 1.0
        mx = round(x * scale)
        my = round(y * scale)
        if mx * mx + my * my > limit * limit:
            mx, my = int(x), int(y)
            scale = 0.0
        self.horizontal.remainder = x - mx if scale == 1 else 0.0
        self.vertical.remainder = y - my if scale == 1 else 0.0
        return float(mx), float(my)

    def reset(self) -> None:
        self.horizontal.reset()
        self.vertical.reset()
        self.last_capture = self.last_command = self.acquired_at = 0.0
        self.target = None
