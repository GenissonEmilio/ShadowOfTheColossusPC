"""Original Basalt Basin terrain layouts and native encounter dependencies.

Profile and feature positions use Blender's X/Y ground plane. Geometry is a
blockout until its associated native surfaces, actors and scripts are verified.
"""

from dataclasses import dataclass


@dataclass(frozen=True)
class Feature:
    name: str
    x: float
    y: float
    width: float
    length: float
    height: float
    ramp: bool = False


@dataclass(frozen=True)
class ArenaProfile:
    boss_id: int
    scale: tuple[float, float]
    player: tuple[float, float]
    colossus: tuple[float, float]
    native_mechanics: str
    features: tuple[Feature, ...] = ()
    basin_depth: float = 0
    wall_rise: float = 0


PROFILES = {
    "valus": ArenaProfile(1, (1, 1), (-8, -16), (5, 14),
        "Calf grip, climb route and upper sigil.",
        (Feature("Approach ramp", -19, 7, 8, 10, 2, ramp=True),
         Feature("Recovery shelf", 19, -7, 10, 6, 2))),
    "quadratus": ArenaProfile(2, (1.25, 1.25), (-3, -17), (2, 16),
        "Raised hoof vulnerability, knockdown and recovery.",
        (Feature("Left flank shelter", -22, 1, 5, 13, 2),
         Feature("Right flank shelter", 22, 1, 5, 13, 2))),
    "gaius": ArenaProfile(3, (1.5, 1.5), (-6, -16), (5, 14),
        "Sword impact surface, wrist armor break, sword grip and sigils."),
    "phaedra": ArenaProfile(4, (1.25, 1.25), (-7, -18), (6, 17),
        "Traversable concealed routes, linked entrances and head-lowering search behavior.",
        (Feature("West entrance bank", -18, 0, 12, 7, 3, ramp=True),
         Feature("East entrance bank", 18, 0, 12, 7, 3, ramp=True))),
    "avion": ArenaProfile(5, (1.5, 1.5), (0, -19), (0, 16),
        "Water, shoreline takeoff, low flight path and wing grip.",
        (Feature("West shore landing", -24, 0, 8, 8, 3),
         Feature("East shore landing", 24, 0, 8, 8, 3)),
        basin_depth=5),
    "barba": ArenaProfile(6, (1, 1), (0, -18), (0, 17),
        "Low hiding space, crouch search behavior and beard grip.",
        (Feature("West cover", -14, -7, 12, 3, 2),
         Feature("Inner cover", 0, 4, 10, 4, 3),
         Feature("East cover", 14, 12, 12, 3, 2))),
    "hydrus": ArenaProfile(7, (1.5, 1.5), (0, -20), (0, 18),
        "Water volume, underwater path and surfacing, electric spines and tail grip.",
        (Feature("West bank ramp", -24, 1, 8, 14, 2, ramp=True),),
        basin_depth=12),
    "kuromori": ArenaProfile(8, (1, 1), (0, -15), (0, 15),
        "Climbable wall, ranged attack, fall response and belly exposure.",
        (Feature("West upper gallery", -22, 0, 7, 25, 5),
         Feature("East upper gallery", 22, 0, 7, 25, 5)),
        wall_rise=5),
    "basaran": ArenaProfile(9, (1.5, 1.25), (-5, -18), (8, 18),
        "Timed geysers, hit response and shell climb route.",
        (Feature("Northwest shelter", -22, 15, 6, 7, 3),
         Feature("Southeast shelter", 22, -12, 6, 7, 3))),
    "dirge": ArenaProfile(10, (1.5, 1.5), (-8, -18), (7, 17),
        "Burrowable sand, mounted pursuit, eye hits and wall-impact response.",
        (Feature("Crash barrier", 0, 24, 21, 3, 4),)),
    "celosia": ArenaProfile(11, (0.875, 1), (-8, -16), (7, 15),
        "Fire source, fear reaction and fall-triggered armor break.",
        (Feature("High ledge", 0, 22, 15, 8, 5),
         Feature("West brazier base", -17, 0, 3, 3, 2),
         Feature("East brazier base", 17, 0, 3, 3, 2))),
    "pelagia": ArenaProfile(12, (1.5, 1.25), (0, -20), (0, 17),
        "Water traversal, tooth steering and structure-triggered underside exposure.",
        (Feature("West landing", -24, 3, 8, 9, 4),
         Feature("East landing", 24, 3, 8, 9, 4),
         Feature("North landing", 0, 23, 10, 4, 4)),
        basin_depth=7),
    "phalanx": ArenaProfile(13, (1.5, 1.5), (0, -21), (0, 20),
        "Mounted approach, large flight path, air sacs and low-flight fin grip.",
        (Feature("Perimeter ramp", -24, 10, 9, 18, 2, ramp=True),)),
    "cenobia": ArenaProfile(14, (1, 1.125), (-11, -16), (8, 16),
        "Linked destructible supports, pursuit and armor-break trigger.",
        (Feature("First support", -13, -7, 4, 4, 5),
         Feature("Second support", -4, 0, 4, 4, 6),
         Feature("Third support", 5, 8, 4, 4, 7),
         Feature("Final support", 14, 17, 4, 4, 8))),
    "argus": ArenaProfile(15, (1.25, 1.25), (-7, -18), (4, 16),
        "Impact-raised blocks, reachable galleries and arm and palm vulnerability.",
        (Feature("Left gallery", -20, 6, 10, 20, 5),
         Feature("Right gallery", 20, 6, 10, 20, 5),
         Feature("Raised block layout", 14, -12, 5, 5, 2))),
    "malus": ArenaProfile(16, (1.25, 1.5), (0, -19), (0, 18),
        "Stationary actor, projectile protection, vertical climb and hand grips.",
        (Feature("West approach ramp", -22, -10, 9, 15, 3, ramp=True),
         Feature("First projectile screen", 6, -11, 15, 3, 4),
         Feature("Second projectile screen", -8, -1, 16, 3, 4),
         Feature("Third projectile screen", 8, 9, 15, 3, 4))),
}
