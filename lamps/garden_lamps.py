"""Tells the Garden RT add-on where lamps, fires and windows of the lot are and
how bright they burn. Reads the game only. Writes garden-lamps.log beside itself."""
import math
import os
import struct
import time
import traceback
import weakref
from functools import wraps

# build.py supplies only numeric light parameters from local LITE v8 chunks.
_CATALOG = {}
_WINDOWS = {}
# Same number as ts4lamps::ipc::Version. An add-on of another version gets no
# lamps from this script and keeps everything else.
_VERSION = 3
_MAGIC = 0x004d4c47 | (48+_VERSION) << 24
_LIMIT = 128
_REQUEST = struct.Struct('<4I')
_STATUS = struct.Struct('<5If10I')
_SOURCE = struct.Struct('<16f8I')
_CELL = .75
# WindowSunBrightness of the game. The add-on limits it by the measured light.
_SKY = .8
# Linear colour of a flame. The lamp parameters of the game describe the look of
# its light map, there a bonfire is nearly white.
_HEARTH = 1., .50, .16
_CANDLE = 1., .62, .27
_HEARTHS = 'fireplace', 'bonfire', 'campfire', 'firepit'
# The game gives these the tag of candles as well.
_ELECTRIC = 'nightlight', 'stage'
# The state of an object which tells whether its fire burns, by the names in the
# tuning of the game. Fireplaces, camp fires, bonfires and crafted candles have
# GenericOnOff, the full names belong to objects with a state of their own.
_SWITCH_ENDS = 'onoff', 'lit'
_SWITCH_NAMES = ('pumpkin_states_light', 'potteryburner_lightstate', 'holidaycandle_fullylit_states',
                 'hauntedhouse_states_sacredcandle_activation', 'bonfire_fireintensity')
_NO_SWITCH = 'autolight', 'upgrade'
# Windows wait for this many seconds after the first survey of a lot.
_CALM = 3.
_BRIDGE = None
_SEEN = set()


def _log(step, *facts):
    """One line in Mods/GardenLamps/garden-lamps.log when a step or an error
    comes up for the first time in this session. It is written before the step
    runs, so after a hang the last line tells where it was."""
    if step in _SEEN:
        return
    try:
        folder = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        with open(os.path.join(folder, 'garden-lamps.log'), 'a' if _SEEN else 'w') as stream:
            stream.write('%s %s %s\n' % (time.strftime('%H:%M:%S'), step, ' '.join(map(str, facts))))
    except Exception:
        pass
    _SEEN.add(step)


def _error(step):
    """Inside an except block: the exception with the lines it came from."""
    if 'error in '+step not in _SEEN:
        _log('error in '+step, traceback.format_exc(limit=-4).rstrip().replace('\n', '\n  '))


_log('start', 'version', _VERSION, 'models', len(_CATALOG), 'windows', len(_WINDOWS))
try:
    import build_buy
    import services
    import sims4.math
    import terrain
    from objects.components.types import LIGHTING_COMPONENT
    from zone import Zone
    import msvcrt
    import _winapi as pipe
except Exception:
    _error('import')
    pipe = None


def _night():
    """Feather dusk/dawn using this region's seasonal clock, also when paused."""
    clock = services.time_service()
    try:
        region = services.current_region()
        now = clock.sim_now.absolute_minutes() % 1440
        dawn = region.get_sunrise_time().absolute_minutes() % 1440
        dusk = region.get_sunset_time().absolute_minutes() % 1440
        day = (dusk-dawn) % 1440
        if not 0 < day < 1440:
            return 0.
        elapsed = (now-dawn) % 1440
        distance = min(elapsed, day-elapsed) if elapsed < day else -min(elapsed-day, 1440-elapsed)
        x = max(0., min(1., .5-distance/90.))
        return x*x*(3.-2.*x)
    except (AttributeError, TypeError, ValueError):
        return 0. if clock.is_day_time() else 1.


def _paused():
    try:
        return int(services.game_clock_service().clock_speed) == 0
    except Exception:
        return False


def _hearth(obj):
    name = type(obj).__name__.lower()
    return any(part in name for part in _HEARTHS)


def _switch(obj, component):
    """The state which tells whether the fire of this object burns, or None.
    One fireplace and one bonfire of the game lack the tag of a real flame."""
    if not _hearth(obj) and not build_buy.get_object_has_tag(
            obj.definition.id, component.NON_ELECTRIC_LIGHT_TAG):
        return None
    states = getattr(obj, 'state_component', None)
    if states is None:
        return None
    lights = component.light_states
    found = None
    for state, _ in states.items():
        name = state.__name__.lower()
        if not name.endswith(_SWITCH_ENDS) and name not in _SWITCH_NAMES:
            continue
        if any(part in name for part in _NO_SWITCH):
            continue
        # The flower press candles have GenericOnOff too, it is always off there.
        # The game switches their light by the state named in light_states.
        if lights is not None and lights.off_state_value.state is not state:
            continue
        if found is None or name == 'genericonoff':
            found = state
    return found


def _power(obj, component, night, lit=None):
    """Negative dimmer is auto mode. The client lights such a lamp in the dark,
    its light states may be those of an earlier mode. The add-on
    limits every shadow by the measured room light, a dark auto lamp casts none.
    lit is the answer of _Survey._lit, the dimmer of a fireplace which was put
    out stays at 1."""
    if lit is False or not component.is_lighting_enabled() or component.is_power_off():
        return 0.
    value = float(component.get_light_dimmer_value())
    if value == -1:
        states = component.light_states
        value = float(component.get_user_intensity_overrides())
        if lit is None:
            # Candles and fireplaces burn or not, there the state is the truth.
            if (states is not None and obj.state_value_active(states.off_state_value) and
                    build_buy.get_object_has_tag(obj.definition.id, component.NON_ELECTRIC_LIGHT_TAG)):
                return 0.
            value *= night
    # get_light_dimmer_value already includes the manual intensity override.
    if not 0. <= value <= 1.:
        return None
    return value


def _burning(obj, component, night, lit=None):
    """Strength of a flame, also by day. The states of a fire are the truth."""
    if lit is False or not component.is_lighting_enabled() or component.is_power_off():
        return 0.
    value = float(component.get_light_dimmer_value())
    if value == -1:
        states = component.light_states
        value = float(component.get_user_intensity_overrides())
        if lit:
            pass
        elif states is None:
            # Nothing tells whether it burns. The client lights it in the dark.
            value *= night
        elif obj.state_value_active(states.off_state_value):
            return 0.
    return value if 0. <= value <= 1. else 0.


def _tint(component):
    value = component.get_light_color()
    if value is None:
        return None
    color = int(value)
    return tuple(((color >> shift) & 255) / 255. for shift in (16, 8, 0))


def _position(obj, p, source):
    scale = float(obj.scale)
    if not .01 < scale <= 16.:
        return None
    offset = obj.orientation.transform_vector(sims4.math.Vector3(
        source[1]*scale, source[2]*scale, source[3]*scale))
    x, y, z = p.x+offset.x, p.y+offset.y, p.z+offset.z
    if not all(math.isfinite(v) and abs(v) < 32768 for v in (x, y, z)):
        return None
    return x, y, z


def _axis(obj, source):
    if source[0] not in (4, 9, 10):
        return 0., 0., 0., -2., 0.
    direction = obj.orientation.transform_vector(sims4.math.Vector3(*source[11:14]))
    x, y, z = direction.x, direction.y, direction.z
    length = math.sqrt(x*x+y*y+z*z)
    if not .9 < length < 1.1:
        return None
    # In the installed ceiling spots +Y points from a receiver toward the
    # light. Area sources are approximated at their actual center.
    angle = max(2., min(89., source[14])) if source[0] == 4 else 89.
    outer = math.cos(math.radians(angle))
    inner = math.cos(math.radians(angle*.78))
    return x/length, y/length, z/length, outer, inner


class _Survey:
    def __init__(self):
        self.ids = ()
        self.next_scan = 0.
        self.cells = {}
        self.masks = {}
        self.fires = {}
        self.switches = {}
        self.panes = {}
        self.window_ids = ()
        self.calm = None
        self.objects = []
        self.found = []
        self.next_windows = 0.
        self.floors = {}
        self.todo = 0

    def _room_mask(self, zone_id, pos, level, inside=None):
        x, y, z = pos
        room = build_buy.get_room_id(zone_id, sims4.math.Vector3(*(inside or pos)), level)
        if room is None:
            return ()
        cx, cz = math.floor(x/_CELL), math.floor(z/_CELL)
        key = level, room, cx, cz
        record = self.masks.get(key)
        if record is None:
            record = [0, [0]*8]
            self.masks[key] = record
        # The same tile is queried once per level, shared by overlapping
        # fixtures. Limit native calls on a busy lot. Resume next poll.
        index, flags = record
        while index < 256:
            ix, iz = cx-8+(index & 15), cz-8+(index >> 4)
            tile = level, ix, iz
            if tile not in self.cells:
                if self.todo <= 0:
                    record[0] = index
                    return None
                self.todo -= 1
                probe = sims4.math.Vector3((ix+.5)*_CELL, y, (iz+.5)*_CELL)
                self.cells[tile] = build_buy.get_room_id(zone_id, probe, level)
            if self.cells[tile] == room:
                flags[index >> 5] |= 1 << (index & 31)
            index += 1
        record[0] = 256
        return flags

    def _source(self, obj, p, level, floor, ceiling, zone_id, model, dimmer, tint, counters):
        pos = _position(obj, p, model)
        axis = _axis(obj, model)
        if pos is None or axis is None:
            counters[6] += 1
            return None
        x, y, z = pos
        # Avoid guessing a ceiling height for an unresolvable attachment.
        if y < floor-.08 or y > ceiling+.08:
            counters[6] += 1
            return None
        rgb = tint if tint is not None else model[4:7]
        power = min(4., model[7]/100.)*dimmer
        rgb = tuple(min(4., c*power) for c in rgb)
        if max(rgb) < .003:
            return None
        mask = self._room_mask(zone_id, pos, level)
        if mask is None:
            counters[4] += 1
            return None
        if not any(mask):
            counters[6] += 1
            return None
        # Outer end of the linear falloff. Very long sources stay inside the
        # part of the room which the mask can describe.
        reach = min(12., model[9])
        inner = min(model[8], reach*.85)
        stop = max(.08, min(.34, model[10]*.8+.06))
        return _SOURCE.pack(x, y, z, reach, *rgb, inner, *axis[:4],
                            floor-.10, ceiling+.10, stop, axis[4], *mask)

    def _pane(self, obj, model, zone_id, counters):
        """Everything of a window but the daylight. None = never, () = not yet."""
        pos = _position(obj, obj.position, (7,)+model)
        level = obj.level
        if pos is None or level is None:
            return None
        axis = obj.orientation.transform_vector(sims4.math.Vector3(*model[9:12]))
        length = math.sqrt(axis.x*axis.x+axis.z*axis.z)
        if not length > .9:
            return None
        dx, dz = axis.x/length, axis.z/length
        x, y, z = pos
        # Which side is the garden, and is there one at all. A window between two
        # rooms brings no sky.
        front, back = ((x+s*dx, y, z+s*dz) for s in (.4, -.4))
        _log('room on both sides of a window')
        rooms = [build_buy.get_room_id(zone_id, sims4.math.Vector3(*p), level) for p in (front, back)]
        out = [room == 0 for room in rooms]
        if None in rooms or out[0] == out[1]:
            return None
        inside = back if out[0] else front
        if not out[0]:
            dx, dz = -dx, -dz
        # Heights of this level come from a lamp on it, or from the window.
        floor, ceiling = self.floors.get(level, (obj.position.y, None))
        if not .2 < y-floor < 4.:
            floor, ceiling = y-1.6, None
        if ceiling is None or not 1.5 < ceiling-floor < 6.:
            ceiling = floor+4.8
        _log('room mask of a window')
        mask = self._room_mask(zone_id, pos, level, inside)
        if mask is None:
            counters[4] += 1
            return ()
        if not any(mask):
            return None
        scale = float(obj.scale)
        reach = min(12., model[8]*scale)
        inner = min(model[7]*scale, reach*.85)
        power = min(4., model[6]/100.)*_SKY
        return (x, y, z, reach), tuple(c*power for c in model[3:6]), (
            -2.-inner, dx, 0., dz, 1., floor-.10, ceiling+.10,
            max(.05, min(8., model[13]*scale/2.)), max(.05, min(8., model[12]*scale/2.)), *mask)

    def _daylight(self, manager, zone_id, day, counters):
        rows = []
        if day < .01:
            return rows
        steps = 3
        for obj_id in self.window_ids:
            panes = self.panes.get(obj_id)
            if panes is None or () in panes:
                if not steps:
                    continue
                steps -= 1
                obj = manager.get(obj_id)
                if obj is None:
                    continue
                try:
                    known = panes or [()]*len(_WINDOWS[obj.model.group, obj.model.instance])
                    panes = [pane if pane != () else self._pane(obj, model, zone_id, counters) for pane, model in
                             zip(known, _WINDOWS[obj.model.group, obj.model.instance])]
                except Exception:
                    _error('window')
                    panes = []
                self.panes[obj_id] = panes
            for pane in panes:
                if pane:
                    place, color, rest = pane
                    rows.append(_SOURCE.pack(*place, *(c*day for c in color), *rest))
        return rows

    def _find_windows(self, manager, now):
        """Windows have no light component, so all objects are asked for their
        model, 150 at a time. New ones come with build mode, which starts anew."""
        if not self.objects:
            if now < self.next_windows:
                return
            _log('list of objects')
            self.objects = [obj.id for obj in manager.values()]
            self.found = []
        _log('models of objects')
        part, self.objects = self.objects[:150], self.objects[150:]
        for obj_id in part:
            obj = manager.get(obj_id)
            key = obj.model if obj is not None else None
            if key is not None and (key.group, key.instance) in _WINDOWS and obj.is_on_active_lot():
                self.found.append(obj_id)
        if not self.objects:
            self.window_ids = tuple(sorted(self.found))
            self.next_windows = now+20.
            _log('windows found %d' % len(self.window_ids))

    def _lit(self, obj, component):
        """True or False for a fire with a state for it, None for all others.
        The states of an object are listed once per scan, then only one is read."""
        try:
            if obj.id not in self.switches:
                self.switches[obj.id] = _switch(obj, component)
            state = self.switches[obj.id]
            if state is None:
                return None
            name = obj.state_component.get_state(state).__name__.lower()
        except Exception:
            _error('switch')
            return None
        if name.endswith(('off', 'unlit')):
            return False
        return True if name.endswith(('on', 'lit', '_low', '_med', '_high')) else None

    def _flame(self, obj, component, night, paused, lit=None):
        """Rows of a burning candle or fireplace. See burns() in packet.h."""
        key = obj.definition.id
        kind = self.fires.get(key)
        if kind is None:
            kind = 0
            tagged = build_buy.get_object_has_tag(key, component.NON_ELECTRIC_LIGHT_TAG)
            if _hearth(obj):
                # Without the tag it takes a state to know that this is a fire.
                if tagged or self.switches.get(obj.id) is not None:
                    kind = 2
            elif tagged and not any(part in type(obj).__name__.lower() for part in _ELECTRIC):
                kind = 1
            self.fires[key] = kind
        if not kind:
            return ()
        value = _burning(obj, component, night, lit)
        if value < .01 or obj.model is None:
            return ()
        models = _CATALOG.get((obj.model.group, obj.model.instance), ())
        color = _HEARTH if kind == 2 else _CANDLE
        tint = _tint(component)
        if tint is not None and .05 < max(tint) and min(tint) < .9:
            color = tint
        rows = []
        for model in models:
            pos = _position(obj, obj.position, model)
            if pos is None:
                continue
            x, y, z = pos
            if kind == 2:
                # The light of the game lies in the logs, a flame stands on them.
                y = max(y, obj.position.y+.45*float(obj.scale))
                reach, power = 8., value/len(models)
            else:
                reach = max(3., min(7., model[9]))
                power = value*max(.04, min(.4, .07*model[7]/60.*reach/3.))
            rows.append(_SOURCE.pack(x, y, z, reach, *(c*power for c in color), -1.,
                                     float(kind == 2), 0., float(paused), 1., 0., 0., 0., 0., *(0,)*8))
        return rows

    def poll(self, zone_id, now):
        manager = services.object_manager()
        _log('survey')
        if self.calm is None:
            self.calm = now+_CALM
        if now >= self.calm:
            try:
                self._find_windows(manager, now)
            except Exception:
                self.objects, self.next_windows = [], now+20.
                _error('windows')
        if now >= self.next_scan:
            self.ids = tuple(sorted(obj.id for obj in manager.get_all_objects_with_component_gen(
                LIGHTING_COMPONENT) if obj.is_on_active_lot()))
            self.next_scan = now+2.
            self.fires.clear()
            self.switches.clear()
            # Bound memory even on lots with many relocated portable lamps.
            if len(self.masks) > 1024 or len(self.cells) > 65536:
                self.cells.clear()
                self.masks.clear()
        self.todo = 256
        counters = [0]*8  # surveyed, off, auto unknown, unmapped, pending, errors, outside, overflow
        output = []
        hearths, candles = [], []
        night = _night()
        paused = _paused()
        for obj_id in self.ids:
            try:
                obj = manager.get(obj_id)
                if obj is None or not obj.is_on_active_lot() or not obj.valid_for_distribution:
                    continue
                component = obj.lighting_component
                if component is None:
                    continue
                counters[0] += 1
                lit = self._lit(obj, component)
                try:
                    flames = self._flame(obj, component, night, paused, lit)
                    (hearths if self.fires.get(obj.definition.id) == 2 else candles).extend(flames)
                except Exception:
                    # The lamp of this object still counts.
                    _error('flame')
                dimmer = _power(obj, component, night, lit)
                if dimmer is None:
                    counters[2] += 1
                    continue
                if not dimmer:
                    counters[1] += 1
                    continue
                key = obj.model
                models = _CATALOG.get((key.group, key.instance)) if key is not None else None
                if not models:
                    counters[3] += 1
                    continue
                tint = _tint(component)
                p = obj.position
                level = obj.level
                if level is None:
                    counters[6] += 1
                    continue
                floor = terrain.get_terrain_height(p.x, p.z, obj.routing_surface)
                if not math.isfinite(floor):
                    counters[6] += 1
                    continue
                # Above the highest built story the terrain API may return
                # the lower floor again. Restrict its vertical influence.
                try:
                    ceiling = terrain.get_lot_level_height(p.x, p.z, level+1, zone_id,
                                                           obj.routing_surface.type)
                except (AttributeError, TypeError, ValueError, RuntimeError):
                    ceiling = None
                if ceiling is None or not 1.5 < ceiling-floor < 6.:
                    ceiling = floor+4.8
                self.floors.setdefault(level, (floor, ceiling))
                for model in models:
                    if len(output) >= _LIMIT:
                        counters[7] += 1
                        continue
                    item = self._source(obj, p, level, floor, ceiling, zone_id,
                                        model, dimmer, tint, counters)
                    if item:
                        output.append(item)
            except Exception:
                # Missing or temporarily invalid components contribute nothing.
                _error('component')
                counters[5] += 1
        # Lamps come first, their shadows are the same with and without fire.
        output.extend((hearths+candles)[:_LIMIT-len(output)])
        try:
            output.extend(self._daylight(manager, zone_id, 1.-night, counters)[:_LIMIT-len(output)])
        except Exception:
            _error('daylight')
        return output, counters


class _Bridge:
    def __init__(self):
        self.pid = os.getpid()
        self.name = r'\\.\pipe\TS4GardenLampsV2_%d' % self.pid
        self.handle = None
        self.fd = None
        self.sequence = 0
        self.generation = 0
        self.cookie = 0
        self.zone = self.survey = None
        self.next_poll = 0.

    def close(self):
        fd, self.fd, self.handle = self.fd, None, None
        if fd is not None:
            os.close(fd)
        self.zone = self.survey = None
        self.cookie = 0

    def request(self):
        if self.handle is None:
            # OPEN_EXISTING. The add-on owns the local pipe for this PID.
            # EA's embedded 3.7.0 cannot reliably pass the same tag/path as
            # native Win32 via mmap(tagname) or _winapi.CreateFile. Use the
            # standard CRT path conversion, verified with the installed DLL.
            self.fd = os.open(self.name, os.O_RDWR | os.O_BINARY)
            self.handle = msvcrt.get_osfhandle(self.fd)
            pipe.SetNamedPipeHandleState(self.handle, pipe.PIPE_READMODE_MESSAGE | 1, None, None)
            _log('pipe open')
        latest = None
        for _ in range(16):
            if not pipe.PeekNamedPipe(self.handle, 0)[0]:
                break
            message, error = pipe.ReadFile(self.handle, _REQUEST.size)
            if error or len(message) != _REQUEST.size:
                raise ValueError('Invalid request')
            magic, pid, cookie, pulse = _REQUEST.unpack(message)
            if not cookie or magic != _MAGIC or pid != self.pid:
                raise ValueError('Unknown request')
            latest = cookie, pulse
        return latest

    def write(self, cookie, pulse, phase, rows=(), night=0., counts=(0,)*8):
        self.sequence = (self.sequence+2) & 0xffffffff or 2
        message = _STATUS.pack(self.sequence, cookie, pulse, self.generation,
                               len(rows), night, *counts, phase, _VERSION)+b''.join(rows)
        sent, error = pipe.WriteFile(self.handle, message)
        if error or sent != len(message):
            raise OSError('Incomplete publication')

    def poll(self, zone):
        now = time.monotonic()
        if now < self.next_poll:
            return
        self.next_poll = now+.20
        _log('first update of a zone')
        try:
            request = self.request()
        except (OSError, ValueError) as exc:
            self.close()
            self.next_poll = now+.50
            _log('pipe closed', type(exc).__name__, getattr(exc, 'winerror', None) or exc)
            return
        if request is None:
            self.next_poll = now+.09
            return
        cookie, pulse = request
        _log('connected to the add-on')
        if cookie != self.cookie:
            self.zone = self.survey = None
            self.cookie = cookie
        try:
            if (not zone.is_zone_running or zone.is_in_build_buy or
                    services.current_zone() is not zone or services.active_lot() is None):
                self.zone = self.survey = None
                self.write(cookie, pulse, 2)
                return
            if self.zone is None or self.zone() is not zone:
                self.generation = (self.generation+1) & 0xffffffff or 1
                self.zone = weakref.ref(zone)
                self.survey = _Survey()
            rows, counts = self.survey.poll(services.current_zone_id(), now)
            _log('first message')
            self.write(cookie, pulse, 1, rows, _night(), counts)
            if counts[0]:
                _log('first lights', len(rows), 'sent, surveyed/off/unknown/unmapped/pending/errors/outside/overflow', *counts)
            if counts[4]:
                self.next_poll = now+.09
        except Exception:
            _error('survey')
            self.zone = self.survey = None
            self.write(cookie, pulse, 3)


def _install():
    global _BRIDGE
    if pipe is None or not _CATALOG or getattr(Zone.update, '_garden_lamps', False):
        _log('not installed', 'imports', pipe is not None, 'models', len(_CATALOG))
        return
    try:
        _BRIDGE = _Bridge()
    except Exception:
        _error('bridge')
        return
    update = Zone.update

    @wraps(update)
    def on_update(self, *args, **kwargs):
        result = update(self, *args, **kwargs)
        try:
            _BRIDGE.poll(self)
        except Exception:
            _error('update')
            try:
                _BRIDGE.close()
            except Exception:
                pass
            # No exception can escape into the game update loop. The
            # renderer automatically rejects any expired snapshot.
            _BRIDGE.next_poll = time.monotonic()+2.
        return result

    on_update._garden_lamps = True
    Zone.update = on_update
    _log('installed')


if _CATALOG:
    _install()
