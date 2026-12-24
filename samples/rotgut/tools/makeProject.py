#!/usr/bin/env python3
"""Writes Rotgut's project files from code: the assets' .meta files, the
shared data (.asset), the prefabs and the arena scene.

Run makeArt.py first: this gives every model and sound its .meta. Ids are
made from the file's path, so they stay the same each time it's run.
"""
import json
import math
import os
import uuid

from makeArt import (GUNS, ROAD_HALF, GUTTER, KERB, STREET_LIGHT_HEIGHT, STREET_LIGHT_REACH,
                     TILE_SIZE, BLOCKS, PROP_LOOKS, ZOMBIE_LOOKS, RECRUIT_LOOKS, PLAYER_LOOK, Model, body_parts, zombie_look,
                     CAR_COLOURS, CAR_PARTS, CAR_LIGHTS, GAS_CAN, PROPANE)

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
NAMESPACE = uuid.UUID('6f1b8c0e-5a2d-4e7b-9c3f-0d4e5f6a7b8c')


def asset_id(relative):
    return uuid.uuid5(NAMESPACE, relative).hex


def ref(relative):
    return 'asset:' + asset_id(relative)


def write(relative, data):
    path = os.path.join(ROOT, relative)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w') as out:
        json.dump(data, out, indent=1)
        out.write('\n')


# The markers in a body model's clips, in seconds: a zombie's swing connects
# as its arms come down; anyone is back on their feet at a get-up's end.
BODY_MARKERS = {'attack': [{'time': 0.47, 'name': 'hit'}],
                  'getUpBack': [{'time': 1.4, 'name': 'up'}],
                  'getUpFront': [{'time': 1.4, 'name': 'up'}]}


def meta(relative):
    settings = {}
    bodies = ('assets/models/zombies/', 'assets/models/survivors/', 'assets/models/player.gltf')
    if relative.startswith(bodies) and relative.endswith('.gltf'):
        settings = {'markers': BODY_MARKERS}
    write(relative + '.meta', {'formatVersion': 1, 'id': asset_id(relative), 'settings': settings})


def quat_z(degrees):
    """A turn about Z, as a scene saves it: [w, x, y, z]."""
    half = math.radians(degrees) / 2
    return [math.cos(half), 0.0, 0.0, math.sin(half)]


def quat_y(degrees):
    half = math.radians(degrees) / 2
    return [math.cos(half), 0.0, math.sin(half), 0.0]


def transform(position=(0, 0, 0), rotation=(1.0, 0.0, 0.0, 0.0), scale=(1, 1, 1)):
    return {'TransformComponent': {'position': list(position), 'rotation': list(rotation),
                                   'scale': list(scale)}}


def entity(name, *parts, children=None, sid=None, **extra):
    e = {'NameComponent': {'name': name}}
    for part in parts:
        e.update(part)
    e.update(extra)
    if sid:
        e['$id'] = sid
    if children:
        e['children'] = children
    return e


def model(relative, overrides=None, sid=None):
    """A model placed as a prefab instance."""
    m = {'$prefab': ref(relative)}
    if overrides:
        m['$overrides'] = {'': overrides}
    if sid:
        m['$id'] = sid
    return m


def animated(relative, controller):
    """A model's animator, its clips picked by an animator controller."""
    return {'AnimatorComponent': {'clip': '', 'loop': True, 'playing': True, 'speed': 1.0,
                                  'fade': 0.2, 'source': ref(relative),
                                  'controller': ref(controller)}}


# --- Animator controllers ---------------------------------------------------

CONTROLLER = 'assets/data/animation/%s.asset'
FADE = 0.2


def when(parameter, test, value=0.0):
    return {'parameter': parameter, 'test': test, 'value': value}


def way(source, to, *conditions, fade=FADE, exit_time=-1.0, interrupt=False):
    return {'from': source, 'to': to, 'conditions': list(conditions), 'fade': fade,
            'exitTime': exit_time, 'canInterrupt': interrupt}


def body_controller(name, walk, idle='', crawl='', attack='', falls=False):
    """What a body's model plays, from what BodyAnimationSystem says it's
    doing: walking (at `walkPace`) or standing, crawling, getting up after a
    fall (if it `falls`), or dead; and over that, its upper body (the Torso's
    branch) swinging (at `attackPace`), so it can swing as it walks in.
    Returns its path."""
    def state(state_name, clip, loop=True, pace=''):
        return {'name': state_name, 'clip': clip, 'loop': loop, 'speed': 1.0,
                'speedParameter': pace, 'blend': [], 'blendParameter': ''}
    parameters = [{'name': n, 'type': kind, 'initial': initial} for n, kind, initial in (
        ('moving', 'Bool', 0.0), ('walkPace', 'Float', 1.0), ('crawling', 'Bool', 0.0),
        ('crawlPace', 'Float', 1.0), ('attacking', 'Bool', 0.0), ('attackPace', 'Float', 1.0),
        ('dead', 'Bool', 0.0), ('getUpBack', 'Trigger', 0.0), ('getUpFront', 'Trigger', 0.0))]
    # Standing still without an idle clip, it keeps walking.
    rest = 'Idle' if idle else 'Walk'
    states = [state('Idle', idle)] if idle else []
    states += [state('Walk', walk, pace='walkPace')]
    ways = [way('', 'Die', when('dead', 'IsTrue'))]
    if falls:
        ways += [way('', 'GetUpBack', when('getUpBack', 'Triggered'), fade=0.0, interrupt=True),
                 way('', 'GetUpFront', when('getUpFront', 'Triggered'), fade=0.0,
                     interrupt=True)]
    feet = ['Walk'] + (['Idle'] if idle else [])
    layers = []
    if attack:
        # Stopped at its prey, swinging, its legs stand (no clip: its rest
        # pose) under the upper body's swing.
        if not idle:
            states.append(state('Stand', ''))
            ways += [way('Walk', 'Stand', when('moving', 'IsFalse'), when('attacking', 'IsTrue')),
                     way('Stand', 'Walk', when('moving', 'IsTrue')),
                     way('Stand', 'Walk', when('attacking', 'IsFalse'))]
            feet.append('Stand')
        swing = [state('None', ''), state('Attack', attack, pace='attackPace')]
        swing_ways = [way('', 'None', when('dead', 'IsTrue')),
                      way('', 'None', when('crawling', 'IsTrue')),
                      way('None', 'Attack', when('attacking', 'IsTrue'),
                          when('crawling', 'IsFalse'), when('dead', 'IsFalse')),
                      way('Attack', 'None', when('attacking', 'IsFalse'))]
        layers.append({'name': 'Upper Body', 'joints': ['Torso'], 'weight': 1.0,
                       'states': swing, 'transitions': swing_ways})
    if crawl:
        states.append(state('Crawl', crawl, pace='crawlPace'))
        ways += [way(s, 'Crawl', when('crawling', 'IsTrue')) for s in feet]
        ways.append(way('Crawl', 'Walk', when('crawling', 'IsFalse')))
    if idle:
        ways += [way('Walk', 'Idle', when('moving', 'IsFalse')),
                 way('Idle', 'Walk', when('moving', 'IsTrue'))]
    states.append(state('Die', 'die', loop=False))
    ways.append(way('Die', rest, when('dead', 'IsFalse')))
    if falls:
        states += [state('GetUpBack', 'getUpBack', loop=False),
                   state('GetUpFront', 'getUpFront', loop=False)]
        ways += [way('GetUpBack', rest, exit_time=1.0),
                 way('GetUpFront', rest, exit_time=1.0)]
    relative = CONTROLLER % name
    scriptable(relative, 'AnimatorController',
               {'parameters': parameters, 'states': states, 'transitions': ways,
                'layers': layers})
    return relative


def box(size, at, trigger=False):
    return {'BoxCollider3DComponent': {'size': list(size), 'offset': list(at), 'trigger': trigger}}


def character(mass):
    """A body that walks (the living): it steps up kerbs, won't climb what's
    too steep or too high, and nothing shoved into it lifts it."""
    return {'CharacterController3DComponent': {
        'velocity': [0.0, 0.0], 'gravityScale': 1.0, 'maxSlope': 45.0, 'stepHeight': 0.35,
        'stickDown': 0.5, 'mass': mass, 'pushStrength': 200.0, 'enabled': True,
        'sendsContacts': False}}


def body(mass, friction=0.5, lock=False, damping=0.05, bounce=0.0):
    return {'RigidBody3DComponent': {'mass': mass, 'kinematic': False, 'friction': friction,
                                     'bounciness': bounce, 'linearDamping': damping,
                                     'angularDamping': 0.2, 'gravityScale': 1.0,
                                     'lockRotation': lock, 'touchStatic': False}}


# --- Ragdolls ---------------------------------------------------------------

# Collider layers: ragdoll bones, and the living's capsules (the scene has
# them pass through each other); everything else is on layer 0.
RAGDOLL_LAYER = 1
CHARACTER_LAYER = 2

def node_id(name_path):
    """A model node's stable id: the engine's stableNodeId() of its name path
    ("Rig/Hips/Torso"): FNV-1a 64, splitmix64's finaliser, bit 31 set."""
    state = 14695981039346656037
    for byte in name_path.encode('utf-8'):
        state = ((state ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    state = ((state ^ (state >> 30)) * 0xBF58476D1CE4E5B9) & 0xFFFFFFFFFFFFFFFF
    state = ((state ^ (state >> 27)) * 0x94D049BB133111EB) & 0xFFFFFFFFFFFFFFFF
    state ^= state >> 31
    return str(0x80000000 | (state & 0x7FFFFFFF))


# Each bone of a body's rig (makeArt's build_body): its name path, the part
# its collider fits (body_parts), its mass in kg, and the bone it hangs from
# with its joint (twist axis along the bone, bend axis across it, in the
# bone's frame: x forward, y left, z up; limits in degrees), none for the
# root. A body weighs about 70 kg.
BONES = [
    ('Rig/Hips', 'Hips', 12.0, None),
    ('Rig/Hips/Torso', 'Torso', 22.0,
     ('Rig/Hips', (0, 0, 1), (0, 1, 0), (-20, 20), 35, 20)),
    ('Rig/Hips/Torso/Head', 'Head', 5.0,
     ('Rig/Hips/Torso', (0, 0, 1), (0, 1, 0), (-45, 45), 40, 30)),
    ('Rig/Hips/Torso/ArmL', 'ArmL', 4.0,
     ('Rig/Hips/Torso', (0, 0, -1), (0, 1, 0), (-45, 45), 85, 50)),
    ('Rig/Hips/Torso/ArmR', 'ArmR', 4.0,
     ('Rig/Hips/Torso', (0, 0, -1), (0, 1, 0), (-45, 45), 85, 50)),
    ('Rig/Hips/LegL', 'Leg', 11.0,
     ('Rig/Hips', (0, 0, -1), (0, 1, 0), (-15, 15), 60, 20)),
    ('Rig/Hips/LegR', 'LegBare', 11.0,
     ('Rig/Hips', (0, 0, -1), (0, 1, 0), (-15, 15), 60, 20)),
]


# Which part of the body each bone is (BodyPart): the hips count as the torso.
BONE_PARTS = {'Hips': 'Torso', 'Torso': 'Torso', 'Head': 'Head', 'ArmL': 'ArmL',
              'ArmR': 'ArmR', 'LegL': 'LegL', 'LegR': 'LegR'}


def ragdoll(look, root):
    """A body's ragdoll as overrides on its model instance: `root` (the
    model's own overrides) gets the RagdollComponent, and each bone a box
    fitted to its part's boxes, a dynamic body and its joint."""
    parts = body_parts(Model('fit'), look)
    overrides = {'': dict(root, RagdollComponent={'simulating': False})}
    for path, part, mass, joint in BONES:
        boxes = parts[part]
        lo = [min(c[i] - s[i] / 2 for s, c, *_ in boxes) for i in range(3)]
        hi = [max(c[i] + s[i] / 2 for s, c, *_ in boxes) for i in range(3)]
        bone = {'BoxCollider3DComponent': {
                    'size': [round(hi[i] - lo[i], 4) for i in range(3)],
                    'offset': [round((hi[i] + lo[i]) / 2, 4) for i in range(3)],
                    'trigger': False, 'layer': RAGDOLL_LAYER},
                'RigidBody3DComponent': {
                    'mass': mass, 'kinematic': False, 'friction': 0.8, 'bounciness': 0.0,
                    'linearDamping': 0.1, 'angularDamping': 0.6, 'gravityScale': 1.0,
                    'lockRotation': False, 'touchStatic': False,
                    # No thrown limb flies faster.
                    'maxSpeed': 14.0}}
        if joint:
            to, twist, bend, (twist_min, twist_max), bend_limit, side_limit = joint
            bone['CharacterJoint3DComponent'] = {
                '$target': node_id(to), 'anchor': [0, 0, 0], 'twistAxis': list(twist),
                'bendAxis': list(bend), 'twistMin': twist_min, 'twistMax': twist_max,
                'bendLimit': bend_limit, 'sideLimit': side_limit, 'friction': 1.0}
        bone['BodyPart'] = {'part': BONE_PARTS[path.rsplit('/', 1)[-1]]}
        overrides[node_id(path)] = bone
    return overrides


# A body prefab's Facing node's and model instance's $ids: its Ragdolled
# names the model, its Mover the Facing node (references take numeric ids).
FACING_ID = 2
BODY_MODEL_ID = 1
# A body's parts' bones, in Part order (Zombie.parts), and the node a gun is
# held by (Gunner.hand), as paths in its model.
PART_BONES = ['Rig/Hips/Torso/Head', 'Rig/Hips/Torso', 'Rig/Hips/Torso/ArmL',
              'Rig/Hips/Torso/ArmR', 'Rig/Hips/LegL', 'Rig/Hips/LegR']
HAND_NODE = 'Rig/Hips/Torso/ArmR/Hand'
# A body's middle: where it lies when it's down.
MIDDLE_BONE = 'Rig/Hips/Torso'


def in_model(model, path):
    """A reference to a node of a body's model: `model` names the model
    instance ("1" in a prefab, "/2" in the scene), `path` the node."""
    return '%s/%s' % (model, node_id(path))


# A car prefab's lights' $ids: its CarAlarm names them.
CAR_LIGHT_IDS = {'LightL': 2, 'LightR': 3}


def body_model(relative, look, root, sid=None):
    """A body's model placed as a prefab instance, its ragdoll set up."""
    m = {'$prefab': ref(relative), '$overrides': ragdoll(look, root)}
    if sid:
        m['$id'] = sid
    return m


def flames(at):
    """A fire burning at `at`, held back until something lights it."""
    return {'ParticleEmitterComponent': {'asset': ref(EFFECT % 'fire'), 'offset': list(at),
                                         'enabled': False, 'rate': 1.0,
                                         'turnWithEntity': False, 'inheritVelocity': 0.0,
                                         'tint': [1, 1, 1, 1], 'shapeScale': [1.6, 1.6],
                                         'maxParticles': 0}}


def cube(colour):
    return {'MeshRendererComponent': {'mesh': 'builtin:cube', 'tint': list(colour) + [1.0],
                                      'castsShadow': True}}


def prefab(relative, root):
    write(relative, {'formatVersion': 2, 'root': root})
    meta(relative)


def scriptable(relative, kind, fields):
    write(relative, {'formatVersion': 1, 'type': kind, 'fields': fields})
    meta(relative)


# --- Particle effects -----------------------------------------------------

EFFECT = 'assets/effects/%s.asset'
STOPS = 8  # the keys a curve or gradient holds (sfs::Curve::MaxStops)

BLOOD = (0.42, 0.0, 0.0)
WET_BLOOD = (0.55, 0.015, 0.01)
DARK_BLOOD = (0.16, 0.0, 0.0)


def spread(least, most=None):
    """An sfs::FloatRange: each particle draws a value in it."""
    return {'min': least, 'max': least if most is None else most}


def curve(*keys):
    """An sfs::Curve through (t, value) keys."""
    stops = [{'t': at, 'value': value} for at, value in keys]
    stops += [{'t': 0.0, 'value': 0.0}] * (STOPS - len(stops))
    return {'stops': stops, 'count': len(keys)}


def gradient(*keys):
    """An sfs::Gradient through (t, colour) keys."""
    stops = [{'t': at, 'color': list(colour)} for at, colour in keys]
    stops += [{'t': 0.0, 'color': [1.0, 1.0, 1.0]}] * (STOPS - len(stops))
    return {'stops': stops, 'count': len(keys)}


def particle_effect(name, fields):
    """A particle effect asset (sfs::ParticleEffectAsset), as the editor saves one."""
    scriptable(EFFECT % name, 'ParticleEffectAsset', {'effect': fields})


def drops(count, speed, cone, size, stretch):
    """Drops of blood that fly and fall, up to `size` across, streaking along their
    flight (`stretch` seconds of it), wet red darkening as they fly, and gone as they
    land: the stains they'd leave are laid whole (GoreService)."""
    return {'shape': 'Cone', 'coneAngleDegrees': cone, 'burstCount': count,
            'lifetime': spread(0.6, 1.4), 'speed': spread(speed * 0.35, speed),
            'launchHeightSpeed': spread(0.5, speed * 0.5), 'size': spread(size * 0.4, size),
            'stretch': stretch, 'texture': ref('assets/textures/fx/drop.png'),
            'gravityZ': -14.0, 'drag': 0.6,
            'colorOverLife': gradient((0.0, WET_BLOOD), (1.0, DARK_BLOOD)),
            'lit': True, 'ground': 'Die', 'landsOnPlane': True, 'maxParticles': 1024}


# How hard a hit sprays, by the most damage it's for (each pellet of a shotgun blast
# is its own hit, so a point-blank blast, all of them in one body, throws ten of these):
# its droplets and globs, how fast they fly and how wide they fan.
IMPACTS = [('light', 25.0, 10, 1, 4.0, 20.0), ('solid', 60.0, 24, 3, 5.5, 26.0),
           ('heavy', 110.0, 50, 6, 7.0, 32.0), ('brutal', 1e9, 95, 12, 8.5, 40.0)]


def effects():
    """The game's particle effects, and the EffectsSpec that names them."""
    smoke = ref('assets/textures/fx/smoke.png')
    flame = ref('assets/textures/fx/flame.png')
    impacts = []
    for name, most, count, globs, speed, cone in IMPACTS:
        particle_effect('spray.' + name, drops(count, speed, cone, 0.075, 0.035))
        particle_effect('globs.' + name, drops(globs, speed * 0.6, cone + 10.0, 0.17, 0.012))
        impacts.append({'upTo': most, 'spray': ref(EFFECT % ('spray.' + name)),
                        'globs': ref(EFFECT % ('globs.' + name))})
    particle_effect('burst', drops(260, 9.0, 180.0, 0.12, 0.03))
    particle_effect('chunks', drops(40, 6.0, 180.0, 0.24, 0.01))
    # A thin, dark haze where a shot goes in, there and gone.
    particle_effect('mist', {
        'shape': 'Cone', 'coneAngleDegrees': 50.0, 'burstCount': 10,
        'lifetime': spread(0.15, 0.35), 'speed': spread(0.5, 2.0), 'size': spread(0.2, 0.4),
        'sizeOverLife': curve((0.0, 0.7), (1.0, 1.5)), 'alphaOverLife': curve((0.0, 0.55), (1.0, 0.0)),
        'colorOverLife': gradient((0.0, [c * 0.6 for c in BLOOD])), 'texture': smoke, 'drag': 4.0})
    # A stump pumping blood out, in spurts.
    stump = drops(0, 2.4, 30.0, 0.07, 0.03)
    stump.update({'emitRate': 70.0, 'launchHeightSpeed': spread(1.0, 3.0),
                  'lifetime': spread(0.4, 1.0)})
    particle_effect('stump', stump)
    # A ball of fire swelling out and gone, to about the blast's reach.
    particle_effect('blast', {
        'burstCount': 26, 'lifetime': spread(0.25, 0.5), 'speed': spread(2.0, 5.0),
        'launchHeightSpeed': spread(0.5, 3.0), 'size': spread(0.6, 1.2),
        'sizeOverLife': curve((0.0, 0.6), (1.0, 1.8)),
        'colorOverLife': gradient((0.0, (6.0, 3.5, 1.0)), (1.0, (0.6, 0.15, 0.05))),
        'alphaOverLife': curve((0.0, 1.0), (1.0, 0.0)), 'drag': 5.0, 'blend': 'Additive',
        'maxParticles': 32})
    # Hot bits thrown wide, falling.
    particle_effect('sparks', {
        'burstCount': 40, 'lifetime': spread(0.3, 0.8), 'speed': spread(4.0, 10.0),
        'launchHeightSpeed': spread(1.0, 5.0), 'gravityZ': -12.0, 'size': spread(0.05, 0.1),
        'stretch': 0.04,
        'colorOverLife': gradient((0.0, (5.0, 3.0, 1.0)), (1.0, (1.5, 0.3, 0.05))),
        'alphaOverLife': curve((0.0, 1.0), (1.0, 0.0)), 'blend': 'Additive', 'maxParticles': 48})
    # A shot's streak: it crosses its path in its lifetime however long the path (a
    # long shot's streak is faster, and longer), and its streak covers 45% of it.
    flight = 0.07
    particle_effect('tracer', {
        'burstCount': 1, 'lifetime': spread(flight), 'speed': spread(0.0), 'size': spread(0.07),
        'stretch': flight * 0.45, 'colorOverLife': gradient((0.0, (4.0, 2.8, 1.2))),
        'alphaOverLife': curve((0.0, 1.0), (1.0, 0.3)), 'blend': 'Additive', 'maxParticles': 1})
    # Tongues of flame licking up the body: born white-hot, they stretch as they rise,
    # burn orange, then red, and die out.
    fire = {
        'shape': 'Circle', 'shapeRadius': 0.2, 'burstCount': 4, 'startHeight': spread(0.0, 1.3),
        'lifetime': spread(0.22, 0.45), 'speed': spread(0.0, 0.3),
        'launchHeightSpeed': spread(1.6, 3.0), 'size': spread(0.16, 0.32),
        'sizeOverLife': curve((0.0, 1.0), (1.0, 0.35)), 'stretch': 0.09,
        'rotation': spread(-3.14, 3.14), 'texture': flame,
        'colorOverLife': gradient((0.0, (2.2, 1.7, 0.9)), (0.3, (1.9, 0.75, 0.15)),
                                  (0.75, (0.8, 0.14, 0.02)), (1.0, (0.2, 0.03, 0.0))),
        'alphaOverLife': curve((0.0, 0.85), (1.0, 0.0)), 'blend': 'Additive', 'maxParticles': 12}
    particle_effect('fire', fire)
    # The same flames over a body lying down: low, spread along it.
    particle_effect('fireLying', dict(fire, shapeRadius=0.45, startHeight=spread(-0.1, 0.25)))
    # Embers: hot specks thrown up, drifting, streaking.
    particle_effect('embers', {
        'shape': 'Circle', 'shapeRadius': 0.25, 'burstCount': 1, 'lifetime': spread(0.5, 1.1),
        'speed': spread(0.3, 1.2), 'launchHeightSpeed': spread(1.5, 3.5),
        'size': spread(0.025, 0.05), 'stretch': 0.03,
        'colorOverLife': gradient((0.0, (6.0, 3.0, 0.8)), (1.0, (2.0, 0.3, 0.05))),
        'alphaOverLife': curve((0.0, 1.0), (1.0, 0.0)), 'blend': 'Additive', 'maxParticles': 4})
    named = {name: ref(EFFECT % name) for name in (
        'blast', 'burst', 'chunks', 'embers', 'fire', 'fireLying', 'mist', 'sparks', 'stump',
        'tracer')}
    scriptable('assets/data/effects.asset', 'EffectsSpec', dict(named, impacts=impacts))


# --- Assets ----------------------------------------------------------------

def metas():
    for folder in ('assets/models', 'assets/models/gibs', 'assets/models/guns',
                   'assets/models/survivors', 'assets/models/town', 'assets/textures/blocks',
                   'assets/models/zombies', 'assets/textures/body', 'assets/textures/fx',
                   'assets/textures/props',
                   'assets/sounds', 'assets/music', 'assets/textures', 'assets/textures/icons'):
        for name in sorted(os.listdir(os.path.join(ROOT, folder))):
            if name.endswith(('.gltf', '.wav', '.png')):
                meta(folder + '/' + name)


ZOMBIES = {
    # spec: (the kind of look its zombies wear (makeArt's ZOMBIE_LOOKS), spec fields)
    'zombie': ('civilian', {'speed': 1.4, 'crawlSpeed': 0.55, 'headHealth': 20.0,
                          'torsoHealth': 90.0, 'limbHealth': 30.0, 'overkill': 35.0,
                          'attackDamage': 10.0, 'attackInterval': 1.1, 'attackReach': 1.05,
                          'xp': 1, 'coins': 1}),
    'office': ('office', {'speed': 1.05, 'crawlSpeed': 0.45, 'headHealth': 45.0,
                                'torsoHealth': 170.0, 'limbHealth': 55.0, 'overkill': 45.0,
                                'attackDamage': 16.0, 'attackInterval': 1.3,
                                'attackReach': 1.1, 'xp': 3, 'coins': 3}),
    'worker': ('worker', {'speed': 2.6, 'crawlSpeed': 0.9, 'headHealth': 16.0,
                                'torsoHealth': 60.0, 'limbHealth': 22.0, 'overkill': 25.0,
                                'attackDamage': 7.0, 'attackInterval': 0.8, 'attackReach': 1.0,
                                'xp': 2, 'coins': 2}),
    # Sprinters: frail, light (thrown far), on you fast.
    'runner': ('runner', {'speed': 3.8, 'crawlSpeed': 1.0, 'headHealth': 14.0,
                          'torsoHealth': 50.0, 'limbHealth': 18.0, 'overkill': 22.0,
                          'attackDamage': 7.0, 'attackInterval': 0.7, 'attackReach': 1.0,
                          'heft': 0.7, 'special': True, 'xp': 2, 'coins': 1}),
    # Slow and swollen: they burst when they die, hurting and throwing all
    # round them.
    'bloater': ('bloater', {'speed': 0.95, 'crawlSpeed': 0.4, 'headHealth': 40.0,
                            'torsoHealth': 130.0, 'limbHealth': 45.0, 'overkill': 30.0,
                            'attackDamage': 14.0, 'attackInterval': 1.4, 'attackReach': 1.25,
                            'heft': 2.0, 'burstRadius': 3.6, 'burstDamage': 75.0,
                            'special': True, 'xp': 3, 'coins': 2}),
    # Huge: a magazine to drop, barely shoved, and their blows throw you.
    'brute': ('brute', {'speed': 1.25, 'crawlSpeed': 0.5, 'headHealth': 220.0,
                        'torsoHealth': 650.0, 'limbHealth': 180.0, 'overkill': 200.0,
                        'attackDamage': 28.0, 'attackInterval': 1.6, 'attackReach': 1.5,
                        'heft': 4.0, 'knock': 9.0, 'special': True, 'xp': 8, 'coins': 5}),
}


RECRUITS = {
    # asset: (name, gun, blurb); each has its look (makeArt's RECRUIT_LOOKS)
    'marcy': ('Marcy', 'shotgun', 'Ex-army medic. Brutal up close.'),
    'dale': ('Dale', 'sniper', 'Deer hunter. Patient.'),
    'rosa': ('Rosa', 'smg', 'Bike courier. Fast hands.'),
    'tom': ('Tom', 'rifle', 'Night guard. Steady.'),
}


WEAPONS = {
    # asset: fields; each has its model, icon and report by its name
    'handgun': {'title': 'Handgun', 'kind': 'Pistol', 'trait': 'Never misses', 'damage': 22.0, 'fireRate': 3.0,
                'pellets': 1, 'spread': 0.0, 'range': 14.0, 'kick': 0.11, 'volume': 0.45, 'critChance': 0.08, 'critDamage': 2.0, 'magazine': 12, 'reloadTime': 1.1},
    'shotgun': {'title': 'Shotgun', 'kind': 'Shotgun', 'trait': 'Ten pellets: brutal up close',
                'damage': 28.0, 'fireRate': 1.5, 'pellets': 10, 'spread': 7.0,
                'range': 12.0, 'kick': 0.45, 'volume': 0.6, 'dismembers': True, 'critChance': 0.12, 'critDamage': 2.0, 'magazine': 6, 'reloadTime': 2.2},
    'rifle': {'title': 'Assault Rifle', 'kind': 'Rifle', 'trait': 'Pierces 1, half damage after',
              'damage': 18.0, 'fireRate': 7.5, 'pellets': 1, 'spread': 3.0, 'range': 18.0,
              'pierce': 1, 'pierceDamage': 0.5, 'kick': 0.14, 'volume': 0.45, 'critChance': 0.15, 'critDamage': 2.0, 'dismembers': True, 'magazine': 30, 'reloadTime': 1.8},
    'sniper': {'title': 'Sniper Rifle', 'kind': 'Sniper', 'targeting': 'Specials',
               'trait': 'Picks off special zombies, pierces 5',
               'damage': 120.0, 'fireRate': 0.9, 'pellets': 1, 'spread': 0.5,
               'range': 32.0, 'pierce': 5, 'pierceDamage': 1.0, 'kick': 0.5,
               'volume': 0.6, 'dismembers': True, 'critChance': 0.35, 'critDamage': 2.5, 'magazine': 5, 'reloadTime': 2.4},
    'smg': {'title': 'SMG', 'kind': 'Smg', 'trait': 'Rapid fire, fast reload: stacks fire',
            'damage': 10.0, 'fireRate': 18.0, 'pellets': 1, 'spread': 7.0, 'range': 12.0,
            'kick': 0.07, 'volume': 0.3, 'critChance': 0.05, 'critDamage': 2.0, 'magazine': 32,
            'reloadTime': 0.8},
    'lmg': {'title': 'LMG', 'kind': 'Lmg', 'trait': '150-round belt, slow reload',
            'damage': 24.0, 'fireRate': 8.0, 'pellets': 1, 'spread': 5.0, 'range': 16.0,
            'pierce': 1, 'pierceDamage': 0.6, 'kick': 0.18, 'volume': 0.5, 'critChance': 0.1,
            'critDamage': 2.0, 'dismembers': True, 'magazine': 150, 'reloadTime': 5.0},
}


def stain(name):
    return {'texture': ref('assets/textures/%s.png' % name)}


def materials():
    # Each kind of block's ground (makeArt's blocks/*.png), one image over
    # the whole tile.
    for kind in BLOCKS:
        relative = 'assets/materials/blocks/%s.mat' % kind
        write(relative, {
            'formatVersion': 1, 'baseColor': [1, 1, 1, 1],
            'baseTexture': ref('assets/textures/blocks/%s.png' % kind),
            'metallicRoughnessTexture': '', 'normalTexture': '', 'normalScale': 1,
            'tiling': [1, 1], 'offset': [0, 0], 'metallic': 0.0, 'roughness': 0.88,
            'alphaMode': 'opaque', 'alphaCutoff': 0.5})
        meta(relative)


def data():
    for name, (_, fields) in ZOMBIES.items():
        scriptable('assets/data/zombies/%s.asset' % name, 'ZombieSpec', fields)
    for name, fields in WEAPONS.items():
        report = {'handgun': 'shot', 'lmg': 'rifle'}.get(name, name)
        scriptable('assets/data/weapons/%s.asset' % name, 'WeaponSpec', dict(
            fields, icon=ref('assets/textures/icons/%s.png' % name),
            model=ref('prefabs/guns/%s.prefab' % name),
            sound='assets/sounds/%s.wav' % report, reloadSound='assets/sounds/reload.wav'))
    scriptable('assets/data/arsenal.asset', 'ArsenalSpec', {
        'weapons': [ref('assets/data/weapons/%s.asset' % name) for name in WEAPONS]})
    scriptable('assets/data/survivor.asset', 'SurvivorSpec', {
        'health': 100.0, 'speed': 5.5, 'weapon': ref('assets/data/weapons/handgun.asset'),
        'hurtGrace': 0.35})
    # Companions: a little frailer than the player, as quick; their guns are
    # their RecruitSpec's.
    scriptable('assets/data/companion.asset', 'SurvivorSpec', {
        'health': 80.0, 'speed': 5.5, 'hurtGrace': 0.5})
    for name, (title, weapon, blurb) in RECRUITS.items():
        scriptable('assets/data/recruits/%s.asset' % name, 'RecruitSpec', {
            'title': title, 'blurb': blurb, 'prefab': ref('prefabs/survivors/%s.prefab' % name),
            'weapon': ref('assets/data/weapons/%s.asset' % weapon)})
    scriptable('assets/data/roster.asset', 'RosterSpec', {
        'recruits': [ref('assets/data/recruits/%s.asset' % name) for name in RECRUITS]})
    looks = lambda kind: [ref('prefabs/zombies/%s%d.prefab' % (kind, index))
                          for index in range(len(ZOMBIE_LOOKS[kind]))]
    scriptable('assets/data/arena.asset', 'ArenaSpec', {
        # Civilians three times as often as office workers or labourers, each
        # look as often as its kind's others.
        'zombies': [ref('prefabs/zombies/%s%d.prefab' % (kind, index))
                    for kind, share in (('civilian', 12), ('office', 4), ('worker', 4))
                    for index in (i % len(ZOMBIE_LOOKS[kind]) for i in range(share))],
        'runners': looks('runner'), 'bloaters': looks('bloater'), 'brutes': looks('brute'),
        'runnersFrom': 1.0, 'bloatersFrom': 2.0, 'brutesFrom': 3.0,
        'runnerShare': 0.2, 'bloaterShare': 0.08, 'bruteShare': 0.04,
        'spawnRate': 1.2, 'spawnRateGrowth': 0.9, 'maxAlive': 40, 'maxAliveGrowth': 25,
        'maxAliveCap': 220, 'speedGrowth': 0.04, 'surgeEvery': 65.0, 'surgeWarning': 3.0,
        'surgeSize': 25, 'surgeGrowth': 15, 'surgeRate': 14.0,
        'spawnNear': 17.0, 'spawnFar': 21.0, 'propReach': 20.0,
        # Gas cans three times as often as propane tanks.
        'props': [ref('prefabs/props/gasCan.prefab')] * 3 + [ref('prefabs/props/propane.prefab')],
        'mostProps': 10, 'propEvery': 6.0, 'propClearance': 7.0,
        # The horde never stops coming: levels take more each time.
        'firstLevelXp': 5, 'levelXpGrowth': 12, 'maxCompanions': 3,
        'music': 'assets/music/dread.wav', 'surgeSound': 'assets/sounds/wave.wav'})
    effects()
    scriptable('assets/data/gore.asset', 'GoreSpec', {
        'headGib': ref('prefabs/gibs/head.prefab'), 'armGib': ref('prefabs/gibs/arm.prefab'),
        'legGib': ref('prefabs/gibs/leg.prefab'), 'chunkGib': ref('prefabs/gibs/chunk.prefab'),
        'splatters': [stain('bloodSplatter%d' % i) for i in range(3)],
        'pools': [stain('bloodPool%d' % i) for i in range(6)],
        'smears': [stain('bloodSmear%d' % i) for i in range(3)],
        'stainVariance': 0.3, 'trailSpacing': 0.35, 'trailWidth': 0.9, 'trailTime': 30.0,
        'splatterSize': 1.6, 'poolSize': 1.8, 'poolSpread': 5.0,
        'stainColor': [0.2, 0.008, 0.006], 'stainRoughness': 0.08,
        'stainRim': 0.05, 'stainDepthShade': 0.35,
        'chunks': 10, 'bleedTime': 6.0, 'splat': 'assets/sounds/splat.wav',
        'splatBig': 'assets/sounds/splatBig.wav', 'crunch': 'assets/sounds/crunch.wav',
        'maxGibs': 120, 'corpseTime': 25.0, 'maxCorpses': 30, 'maxWrecks': 60})


def muzzle_tip(parts):
    """Where a gun's barrel ends, in its model's frame (barrel along +X): just
    past the part that reaches furthest forward, at its height."""
    size, centre, _ = max(parts, key=lambda p: p[1][0] + p[0][0] / 2)
    return (centre[0] + size[0] / 2 + 0.04, 0.0, centre[2])


def prefabs():
    # Each gun: its model, and the light that flashes at its muzzle.
    for name, parts in GUNS.items():
        prefab('prefabs/guns/%s.prefab' % name, entity(
            name.capitalize(), transform(),
            children=[model('assets/models/guns/%s.gltf' % name, sid='model'),
                      entity('Muzzle', transform(muzzle_tip(parts)),
                             {'PointLightComponent': {'color': [1.0, 0.75, 0.35],
                                                      'intensity': 0.0, 'radius': 5.0,
                                                      'offset': [0, 0, 0],
                                                      'castsShadow': True,
                                                      'sourceRadius': 0.05,
                                                      'spot': False}},
                             {'Muzzle': {'glow': 6.0, 'fade': 30.0}}, sid='muzzle')]))
    groans = ['assets/sounds/groan%d.wav' % i for i in (1, 2, 3)]
    for name, (kind, spec) in ZOMBIES.items():
        for index, look in enumerate(ZOMBIE_LOOKS[kind]):
            art_path = 'assets/models/zombies/%s%d.gltf' % (kind, index)
            shown = dict(animated(art_path, body_controller(
                'zombie_' + look['walk'], look['walk'], crawl='crawl', attack='attack',
                falls=True)))
            shown.update(transform(scale=look['scale']))
            # Its capsule and weight grow with its look's size.
            wide, tall = max(look['scale'][0], look['scale'][1]), look['scale'][2]
            prefab('prefabs/zombies/%s%d.prefab' % (kind, index), entity(
                'Zombie', transform(),
                {'CapsuleCollider3DComponent': {'radius': round(0.32 * wide, 3),
                                                'height': round(1.8 * tall, 3),
                                                'offset': [0, 0, round(0.9 * tall, 3)],
                                                'trigger': False, 'layer': CHARACTER_LAYER}},
                character(round(70.0 * wide * wide * tall, 1)),
                {'Zombie': {'spec': ref('assets/data/zombies/%s.asset' % name),
                            'parts': [in_model(str(BODY_MODEL_ID), bone)
                                      for bone in PART_BONES]}},
                {'Tracker': {'speed': 1.4, 'reach': 1.0}},
                {'Mover': {'turnRate': 5.0, 'facing': str(FACING_ID)}},
                {'BodyAnimation': {'walkStride': spec['speed'],
                                   'crawlStride': spec['crawlSpeed']}},
                {'Ragdolled': {'ragdoll': str(BODY_MODEL_ID),
                               'middle': in_model(str(BODY_MODEL_ID), MIDDLE_BONE)}},
                {'Voice': {'sounds': groans, 'volume': 0.55, 'nearDistance': 3.0,
                           'farDistance': 26.0, 'minGap': 4.0, 'maxGap': 11.0}},
                children=[entity('Facing', transform(), **{'$id': FACING_ID},
                                 children=[body_model(art_path, zombie_look(kind, index),
                                                      shown, BODY_MODEL_ID)])]))

    # Survivors who join the party: the player's body, run by the party's
    # systems rather than a player's hands.
    survivor_controller = body_controller('survivor', 'run', idle='idle', falls=True)
    for name in RECRUITS:
        art_path = 'assets/models/survivors/%s.gltf' % name
        prefab('prefabs/survivors/%s.prefab' % name, entity(
            'Survivor', transform(),
            {'CapsuleCollider3DComponent': {'radius': 0.32, 'height': 1.8,
                                            'offset': [0, 0, 0.9], 'trigger': False,
                                            'layer': CHARACTER_LAYER}},
            character(70.0),
            {'Survivor': {'spec': ref('assets/data/companion.asset')}},
            {'Gunner': {'hand': in_model(str(BODY_MODEL_ID), HAND_NODE)}},
            {'Companion': {}},
            {'Mover': {'turnRate': 12.0, 'facing': str(FACING_ID)}},
            {'BodyAnimation': {'walkStride': 5.5, 'crawlStride': 1.0}},
            {'Prey': {}},
            {'Ragdolled': {'ragdoll': str(BODY_MODEL_ID),
                               'middle': in_model(str(BODY_MODEL_ID), MIDDLE_BONE)}},
            children=[entity('Facing', transform(), **{'$id': FACING_ID},
                             children=[body_model(art_path, RECRUIT_LOOKS[name],
                                                  animated(art_path, survivor_controller),
                                                  BODY_MODEL_ID)])]))

    # The parts a body comes apart into: a box each, bleeding a while.
    gibs = {'head': ((0.28, 0.26, 0.3), 4.0), 'arm': ((0.14, 0.14, 0.8), 3.0),
            'leg': ((0.26, 0.18, 0.9), 6.0), 'chunk': ((0.16, 0.13, 0.12), 1.5)}
    for name, (size, mass) in gibs.items():
        prefab('prefabs/gibs/%s.prefab' % name, entity(
            'Gib', transform(), box(size, (0, 0, 0)),
            body(mass, friction=0.9, damping=0.1, bounce=0.15),
            {'Remains': {'kind': 'Gib'}},
            {'LifespanComponent': {'seconds': 25.0}},
            {'ParticleEmitterComponent': {'asset': ref(EFFECT % 'stump'), 'offset': [0, 0, 0],
                                          'enabled': True, 'rate': 0.5,
                                          'turnWithEntity': False, 'inheritVelocity': 0.3,
                                          'tint': [1, 1, 1, 1], 'shapeScale': [1, 1],
                                          'maxParticles': 0}},
            {'Bleeding': {'left': 2.0}},
            children=[model('assets/models/gibs/%s.gltf' % name, sid='model')]))

    # Cars: shot enough they burn, then blow apart, flinging their doors,
    # hood, trunk, bumpers and wheels (kinematic bodies on the car until
    # then); a shot sets the alarm off.
    for colour in CAR_COLOURS:
        art = 'assets/models/car_%s.gltf' % colour
        parts = {}
        for name, (_, boxes, mass, flies) in CAR_PARTS.items():
            if not flies:
                continue
            lo = [min(c[i] - s[i] / 2 for s, c, *_ in boxes) for i in range(3)]
            hi = [max(c[i] + s[i] / 2 for s, c, *_ in boxes) for i in range(3)]
            parts[node_id('Car/' + name)] = dict(
                box([round(hi[i] - lo[i], 3) for i in range(3)],
                    [round((hi[i] + lo[i]) / 2, 3) for i in range(3)]),
                RigidBody3DComponent={'mass': mass, 'kinematic': True, 'friction': 0.7,
                                      'bounciness': 0.2, 'linearDamping': 0.05,
                                      'angularDamping': 0.3, 'gravityScale': 1.0,
                                      'lockRotation': False, 'touchStatic': False},
                Debris={'damagePerSpeed': 7.0, 'minSpeed': 4.0})
        lights = [entity(name, transform(at, quat_y(5)),
                         {'PointLightComponent': {'color': [1.0, 0.7, 0.3], 'intensity': 0.0,
                                                  'radius': 7.0, 'offset': [0, 0, 0],
                                                  'castsShadow': False, 'sourceRadius': 0.1,
                                                  'spot': True, 'innerAngle': 20.0,
                                                  'outerAngle': 60.0}}, sid=CAR_LIGHT_IDS[name])
                  for name, at in CAR_LIGHTS.items()]
        prefab('prefabs/props/car_%s.prefab' % colour, entity(
            'Car', transform(), box((4.2, 1.8, 1.6), (0, 0, 0.8)),
            {'Explosive': {'health': 160.0, 'radius': 5.5, 'damage': 150.0, 'fuse': 2.5,
                           'leavesWreck': True}},
            {'CarAlarm': {'duration': 12.0,
                          'lights': [str(CAR_LIGHT_IDS[name]) for name in CAR_LIGHTS]}},
            flames((1.4, 0, 1.0)),
            children=[{'$prefab': ref(art), '$overrides': parts, '$id': 1}] + lights))
    # A gas can and a propane tank: knocked about, and they go up when shot.
    for name, boxes, size, mass, blast in (
            ('gasCan', GAS_CAN, (0.32, 0.18, 0.42), 6.0,
             {'health': 15.0, 'radius': 3.2, 'damage': 80.0, 'fuse': 0.15}),
            ('propane', PROPANE, (0.4, 0.4, 0.98), 18.0,
             {'health': 35.0, 'radius': 4.2, 'damage': 120.0, 'fuse': 0.8})):
        prefab('prefabs/props/%s.prefab' % name, entity(
            name[0].upper() + name[1:], transform(), box(size, (0, 0, size[2] / 2)),
            body(mass, friction=0.6, damping=0.1, bounce=0.2),
            {'Explosive': dict(blast, leavesWreck=False)},
            {'Scattered': {}},
            flames((0, 0, size[2])),
            children=[model('assets/models/%s.gltf' % name, sid='model')]))
    # A street light: its pole stops things, and its lamp shines down on the
    # road from the arm's end (a spot's +x, turned to point down).
    prefab('prefabs/props/streetLight.prefab', entity(
        'StreetLight', transform(), box((0.25, 0.25, STREET_LIGHT_HEIGHT),
                                        (0, 0, STREET_LIGHT_HEIGHT / 2)),
        children=[model('assets/models/streetLight.gltf', sid='model'),
                  entity('Lamp', transform((STREET_LIGHT_REACH, 0, STREET_LIGHT_HEIGHT - 0.25),
                                           quat_y(90)),
                         {'PointLightComponent': {'color': [1.0, 0.62, 0.3], 'intensity': 3.5,
                                                  'radius': 11.0, 'offset': [0, 0, 0],
                                                  'castsShadow': True, 'sourceRadius': 0.2,
                                                  'spot': True, 'innerAngle': 5.0,
                                                  'outerAngle': 48.0}}, sid='lamp')]))
    prefab('prefabs/props/crate.prefab', entity(
        'Crate', transform(), box((1, 1, 1), (0, 0, 0.5)),
        children=[model('assets/models/crate.gltf', sid='model')]))


# --- The town --------------------------------------------------------------

# Where a tile's walk meets its kerb, from its middle; the road beyond.
KERB_LINE = TILE_SIZE / 2 - ROAD_HALF - GUTTER - KERB
CARS = ['prefabs/props/car_%s.prefab' % colour for colour in CAR_COLOURS]


def slot(choices, at, yaw=0.0, chance=1.0, jitter=0.0):
    """A place on a tile something may stand: one of `choices` (prefab
    paths), at `at` turned `yaw` (and up to `jitter` either way), with
    `chance`."""
    if isinstance(choices, str):
        choices = [choices]
    return {'choices': [ref(c) for c in choices], 'at': [at[0], at[1], 0.0], 'yaw': yaw,
            'yawJitter': jitter, 'chance': chance}


def town_prop(name, box_parts, explosive=None):
    """A town prop: its model, a box round `box_parts` (all of it if None),
    and a blast if it goes up."""
    parts, _ = PROP_LOOKS[name]
    parts = box_parts or parts
    lo = [min(c[i] - s[i] / 2 for s, c, *_ in parts) for i in range(3)]
    hi = [max(c[i] + s[i] / 2 for s, c, *_ in parts) for i in range(3)]
    extra = []
    if explosive:
        extra = [{'Explosive': dict(explosive, leavesWreck=False)}, flames((0, 0, 1.2))]
    prefab('prefabs/town/%s.prefab' % name, entity(
        name[0].upper() + name[1:], transform(),
        box([round(hi[i] - lo[i], 3) for i in range(3)],
            [round((hi[i] + lo[i]) / 2, 3) for i in range(3)]), *extra,
        children=[model('assets/models/town/%s.gltf' % name, sid='model')]))


def town():
    """The town's props, its blocks' grounds, and what stands on each."""
    from makeArt import TREE
    for name in PROP_LOOKS:
        town_prop(name, TREE[:1] if name == 'tree' else None,
                  {'health': 60.0, 'radius': 7.0, 'damage': 220.0, 'fuse': 1.2}
                  if name == 'pump' else None)
    for kind in BLOCKS:
        prefab('prefabs/town/%sGround.prefab' % kind, entity(
            'Tile', transform(), children=[entity(
                'Ground', transform((0, 0, -0.2), scale=(TILE_SIZE, TILE_SIZE, 0.2)),
                {'MeshRendererComponent': {
                    'mesh': 'builtin:cube',
                    'materials': [ref('assets/materials/blocks/%s.mat' % kind)],
                    'tint': [1, 1, 1, 1], 'castsShadow': True}},
                box((1, 1, 1), (0, 0, 0.5)))]))

    light, crate = 'prefabs/props/streetLight.prefab', 'prefabs/props/crate.prefab'
    tree, bush, bench = 'prefabs/town/tree.prefab', 'prefabs/town/bush.prefab', \
        'prefabs/town/bench.prefab'
    fence, barrier, cone = 'prefabs/town/fence.prefab', 'prefabs/town/barrier.prefab', \
        'prefabs/town/cone.prefab'
    blocks = {
        # Two rows of bays, cars in about half, a lamp in the middle.
        'carPark': (3.0, [slot(CARS, (-14.3 + 2.6 * k, row), 90 if row > 0 else -90, 0.55, 3)
                          for row in (-9.0, 9.0) for k in range(11)] +
                    [slot(light, (0, 0)), slot(cone, (15, 0), 0, 0.5, 40)]),
        # Pumps on their islands, a kiosk, cars filling up.
        'petrol': (1.5, [slot('prefabs/town/pump.prefab', (x, side * 4.0), 0, 0.9)
                         for x in (4.0, 8.0) for side in (-1, 1)] +
                   [slot('prefabs/town/kiosk.prefab', (-10, 0)),
                    slot(CARS, (6.0, 7.2), 0, 0.5, 4), slot(CARS, (6.0, -7.2), 180, 0.5, 4),
                    slot(crate, (-15.5, 7), 0, 0.7, 30), slot(crate, (-15.5, 8.2), 0, 0.5, 30),
                    slot(barrier, (14, 12), 90, 0.6), slot(barrier, (14, -12), 90, 0.6),
                    slot(light, (12, 0))]),
        # Trees round paths crossing it, bushes, benches by the paths.
        'park': (2.0, [slot(tree, (x * sx, y * sy), 0, 0.8, 180)
                       for x, y in ((6, 6), (13, 5), (5, 13), (14, 14), (10, 10))
                       for sx in (-1, 1) for sy in (-1, 1)] +
                 [slot(bush, (x * sx, y * sy), 0, 0.6, 180)
                  for x, y in ((3, 9), (9, 3), (16, 9))
                  for sx in (-1, 1) for sy in (-1, 1)] +
                 [slot(bench, (at, -2.3), 0, 0.7) for at in (-8, 8)] +
                 [slot(bench, (at, 2.3), 180, 0.7) for at in (-4, 12)] +
                 [slot(light, (2.0, 2.0), 45, 0.8)]),
        # Two yards split by a fence, a shed and a car on each drive.
        'yards': (3.0, [slot(fence, (-16.5 + 3 * k, 0), 0, 0.85) for k in range(12)] +
                  [slot(fence, (0, sy * (1.5 + 3 * k)), 90, 0.7)
                   for k in range(5) for sy in (-1, 1)] +
                  [slot(CARS, (11.75 * s, 12 * s), 90, 0.7, 4) for s in (-1, 1)] +
                  [slot('prefabs/town/shed.prefab', (-14 * s, 13 * s), 90 * s, 0.8)
                   for s in (-1, 1)] +
                  [slot(tree, (-6 * s, 12 * s), 0, 0.6, 180) for s in (-1, 1)] +
                  [slot(bush, (x * s, y * s), 0, 0.6, 180)
                   for x, y in ((3, 15), (15, 3), (-15, 4)) for s in (-1, 1)] +
                  [slot(bench, (5 * s, 5 * s), 45, 0.6) for s in (-1, 1)]),
        # A site: barriers round it, a skip, stacks of crates, cones.
        'construction': (1.5, [slot(barrier, (16.5, -12 + 3 * k), 90, 0.8) for k in range(9)] +
                         [slot(barrier, (-12 + 3 * k, -16.5), 0, 0.8) for k in range(9)] +
                         [slot('prefabs/town/skip.prefab', (-9, 10), 15, 0.9),
                          slot(CARS, (8, 9), 35, 0.4, 20)] +
                         [slot(crate, (x, y), 0, 0.7, 45)
                          for x, y in ((-4, -6), (-5.1, -6), (-4.5, -7.1), (6, -4), (7.1, -4),
                                       (-12, -2), (-12, -3.1), (2, 12))] +
                         [slot(cone, (x, y), 0, 0.7, 60)
                          for x, y in ((12, 2), (10, 4), (8, 6), (-14, 14), (0, -12),
                                       (2, -12), (4, -12))]),
    }
    names = []
    for kind, (weight, slots) in blocks.items():
        relative = 'assets/data/blocks/%s.asset' % kind
        scriptable(relative, 'BlockSpec', {
            'title': kind, 'ground': ref('prefabs/town/%sGround.prefab' % kind),
            'weight': weight, 'slots': slots})
        names.append(ref(relative))
    # Along the +X side's road: lamps on the walk reaching out over it, cars
    # parked by the kerb.
    scriptable('assets/data/town.asset', 'TownSpec', {
        'tileSize': TILE_SIZE, 'loadDistance': 40.0, 'unloadDistance': 70.0, 'blocks': names,
        'roadside': [slot(light, (KERB_LINE - 0.35, -6.0), 0, 0.35),
                     slot(CARS, (KERB_LINE + 1.4, -13.0), 90, 0.3, 3),
                     slot(CARS, (KERB_LINE + 1.4, 3.0), -90, 0.3, 3),
                     slot(CARS, (KERB_LINE + 1.4, 12.0), 90, 0.3, 3)]})


def scene():
    survivor = ref('assets/data/survivor.asset')
    player_art = 'assets/models/player.gltf'
    entities = []

    entities.append(entity(
        'Player', transform((0, 0, 0)),
        {'CapsuleCollider3DComponent': {'radius': 0.35, 'height': 1.8, 'offset': [0, 0, 0.9],
                                        'trigger': False, 'layer': CHARACTER_LAYER}},
        character(80.0),
        {'Survivor': {'spec': survivor}},
        {'Gunner': {'hand': in_model('/2', HAND_NODE)}},
        {'Mover': {'turnRate': 14.0, 'facing': '/3'}},
        {'BodyAnimation': {'walkStride': 5.5, 'crawlStride': 1.0}},
        {'Prey': {}},
        {'Leader': {}},
        {'ScriptComponent': {'script': 'Player', 'fields': {}}},
        {'Ragdolled': {'ragdoll': '/2', 'middle': in_model('/2', MIDDLE_BONE)}},
        children=[entity('Facing', transform(), **{'$sceneId': 3}, children=[
            dict(body_model(player_art, PLAYER_LOOK,
                            animated(player_art, CONTROLLER % 'survivor')),
                 **{'$sceneId': 2})])],
        **{'$sceneId': 1}))

    # Looking down at them from behind and above, along +X.
    entities.append(entity(
        'Camera', transform((-10, 0, 16), quat_y(58)),
        {'CameraComponent': {'active': True, 'orthographic': False, 'fieldOfView': 46.0,
                             'nearPlane': 0.3, 'farPlane': 200.0, 'bloom': True,
                             'depthOfField': False}},
        {'CameraFollowComponent': {'target': '/1', 'offset': [-10, 0, 16],
                                   'smoothing': 6.0, 'shakeMaxOffset': 0.7}},
        {'AudioListenerComponent': {}}))
    entities.append(entity('Hud', transform(),
                           {'ScriptComponent': {'script': 'Hud',
                                                'fields': {'sceneFile': 'scenes/arena.scene'}}}))
    entities.append(entity('AutoPick', transform(), {'ScriptComponent': {'script': 'AutoPick'}}))

    write('scenes/arena.scene', {
        'formatVersion': 3,
        'systems': ['PhysicsSystem3D', 'CameraSystem', 'TrackingSystem', 'ZombieSystem',
                    'SurvivorSystem', 'GunnerSystem', 'CompanionSystem', 'BurningSystem',
                    'MovementSystem', 'BodyAnimationSystem', 'VoiceSystem', 'MuzzleSystem',
                    'RunSystem', 'HordeSystem', 'ComboSystem', 'KnockdownSystem',
                    'ExplosiveSystem', 'DebrisSystem', 'AlarmSystem', 'PropSystem',
                    'PickSystem', 'TownSystem', 'RemainsSystem', 'CorpseSystem', 'BleedingSystem', 'BleedOutSystem',
                    'BloodTrailSystem'],
        'services': ['DamageService', 'DeathService', 'GoreService', 'FeedbackService',
                     'HeldWeaponService', 'MusicService', 'ProgressService',
                     'PartyService', 'BlastService', 'TracerService', 'KnockbackService'],
        'sceneData': {
            'Settings': {name: ref('assets/data/%s.asset' % name)
                         for name in ('arena', 'arsenal', 'effects', 'gore', 'roster', 'town')},
            # Bodies lying limp aren't shoved about by the living walking
            # through them (they still land on the ground and on each other).
            'PhysicsLayers3D': {'ignores': [1 << CHARACTER_LAYER if layer == RAGDOLL_LAYER
                                            else 1 << RAGDOLL_LAYER if layer == CHARACTER_LAYER
                                            else 0 for layer in range(32)]},
            'DirectionalLighting': {'direction': [0.6, 0.3, 0.75], 'color': [0.55, 0.62, 0.9],
                                    'intensity': 0.12},
            'AmbientLighting': {'intensity': 0.07, 'skyColor': [0.22, 0.27, 0.42]},
            'Fog': {'density': 0.03},
        },
        'render': {'style': {'kind': '3d'},
                   'shadows': {'enabled': True, 'distance': 50.0, 'pointLights': 4,
                               'pointResolution': 512},
                   'fog': {'enabled': True, 'heightFalloff': 0.0, 'maxOpacity': 0.3}},
        'entities': entities,
    })


def main():
    metas()
    materials()
    data()
    prefabs()
    town()
    scene()
    print('Wrote the project in', ROOT)


if __name__ == '__main__':
    main()
