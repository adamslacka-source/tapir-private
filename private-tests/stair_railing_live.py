"""
Shared part of test_stairs_recreate.py and test_railings_sloped.py: the connection with its
guards, the result table (PASS / FAIL / LIMIT) and the geometry checks, which are pure Python
and are unit tested without Archicad by `python stair_railing_live.py` (selftest).

Guards (both tests): --port must be given (no scanning - the instances on 19723 / 19724 hold the
user's projects), the project must be untitled or have 'test' / 'kopia' / 'copy' in its name and
never 'kamenn' / 'eden', and the add-on must answer GetAddOnVersion 1.7.4 or newer.
Only the Python standard library is used.
"""

import json
import math
import sys
import urllib.request

REQUIRED_VERSION = (1, 7, 4)
FORBIDDEN_NAMES = ('kamenn', 'eden')
ALLOWED_NAMES = ('test', 'kopia', 'copy')


# ---- connection --------------------------------------------------------------------------------

class Connection:
    def __init__ (self, port):
        self.port = port

    def Post (self, command, parameters=None, timeout=600):
        request = urllib.request.Request ('http://127.0.0.1:{}'.format (self.port))
        request.add_header ('Content-Type', 'application/json')
        body = json.dumps ({'command': command, 'parameters': parameters or {}}).encode ('utf8')
        with urllib.request.urlopen (request, body, timeout=timeout) as response:
            return json.loads (response.read ())

    def Tapir (self, command, parameters=None):
        response = self.Post ('API.ExecuteAddOnCommand', {
            'addOnCommandId': {'commandNamespace': 'TapirCommand', 'commandName': command},
            'addOnCommandParameters': parameters or {}})
        if not response.get ('succeeded'):
            raise RuntimeError ('{} failed: {}'.format (command, json.dumps (response.get ('error'))))
        return response['result']['addOnCommandResponse']


def ParseVersion (text):
    parts = []
    for p in str (text).split ('.'):
        digits = ''.join (ch for ch in p if ch.isdigit ())
        parts.append (int (digits) if digits else 0)
    return tuple ((parts + [0, 0, 0])[:3])


def ProjectAllowed (info):
    """(allowed, name) for a GetProjectInfo answer."""
    if info.get ('isUntitled'):
        return True, 'Untitled'
    name = info.get ('projectName', '') or ''
    low = name.lower ()
    if any (f in low for f in FORBIDDEN_NAMES):
        return False, name
    return any (a in low for a in ALLOWED_NAMES), name


def Connect (port):
    if port is None:
        sys.exit ('Give --port explicitly (no scanning: 19723 / 19724 hold the user\'s projects).')
    c = Connection (port)
    try:
        if not c.Post ('API.IsAlive', timeout=5).get ('result', {}).get ('isAlive'):
            sys.exit ('Archicad on port {} does not answer.'.format (port))
    except Exception as e:
        sys.exit ('Archicad on port {} does not answer: {}'.format (port, e))
    allowed, name = ProjectAllowed (c.Tapir ('GetProjectInfo'))
    if not allowed:
        sys.exit ('Refusing project "{}": open an untitled project or a copy named *test* / *kopia*.'.format (name))
    version = c.Tapir ('GetAddOnVersion').get ('version', '0')
    if ParseVersion (version) < REQUIRED_VERSION:
        sys.exit ('The add-on answers {} - load the 1.7.4 build first (restart Archicad).'.format (version))
    print ('Port {}  project {}  add-on {}'.format (port, name, version))
    return c


# ---- result table ------------------------------------------------------------------------------

class Results:
    def __init__ (self):
        self.rows = []

    def Add (self, status, name, detail=''):
        self.rows.append ((status, name, detail))
        print ('{:5} {}{}'.format (status, name, ('  - ' + detail) if detail else ''))

    def Check (self, ok, name, detail=''):
        self.Add ('PASS' if ok else 'FAIL', name, detail)
        return ok

    def Limit (self, name, detail=''):
        self.Add ('LIMIT', name, detail)

    def Summary (self):
        counts = {}
        for status, _, _ in self.rows:
            counts[status] = counts.get (status, 0) + 1
        print ('\nSummary: ' + ', '.join ('{} {}'.format (k, v) for k, v in sorted (counts.items ())))
        return counts.get ('FAIL', 0)


# ---- geometry ----------------------------------------------------------------------------------

def Dist2 (a, b):
    return math.hypot (a[0] - b[0], a[1] - b[1])


def BodyStats (body):
    xs = [v['x'] for v in body['vertices']]
    ys = [v['y'] for v in body['vertices']]
    zs = [v['z'] for v in body['vertices']]
    return {'xMin': min (xs), 'xMax': max (xs), 'yMin': min (ys), 'yMax': max (ys), 'zMin': min (zs), 'zMax': max (zs),
            'cx': sum (xs) / len (xs), 'cy': sum (ys) / len (ys)}


def NosingsFromRisers (bodies, riserHeight, tolerance=0.3):
    """Nosing points (x, y, z) of a stair from its 3D bodies: a riser is a body whose height is the
    riser height (+-30 %) and whose plan is thin (< 8 cm in one direction); its top centre is the
    nosing (z = top of the riser). Sorted by height."""
    nosings = []
    for body in bodies:
        if not body.get ('vertices'):
            continue
        s = BodyStats (body)
        dz = s['zMax'] - s['zMin']
        thin = min (s['xMax'] - s['xMin'], s['yMax'] - s['yMin']) < 0.08
        if thin and abs (dz - riserHeight) <= tolerance * riserHeight:
            nosings.append ((s['cx'], s['cy'], s['zMax']))
    nosings.sort (key=lambda p: p[2])
    return nosings


def PolylineStations (line, step):
    """(x, y, s, segment index, ux, uy) every `step` along a 2D polyline."""
    stations = []
    s0 = 0.0
    for i in range (len (line) - 1):
        a, b = line[i], line[i + 1]
        length = Dist2 (a, b)
        if length <= 1e-9:
            continue
        ux, uy = (b[0] - a[0]) / length, (b[1] - a[1]) / length
        t = 0.0 if i == 0 else (step - (s0 % step)) % step
        while t <= length + 1e-9:
            stations.append ((a[0] + ux * t, a[1] + uy * t, s0 + t, i, ux, uy))
            t += step
        s0 += length
    return stations


def ProjectOnPolyline (p, line):
    """(x, y, s, segment index, ux, uy) of the point of the 2D polyline nearest to p."""
    best = None
    s0 = 0.0
    for i in range (len (line) - 1):
        a, b = line[i], line[i + 1]
        length = Dist2 (a, b)
        if length <= 1e-9:
            continue
        ux, uy = (b[0] - a[0]) / length, (b[1] - a[1]) / length
        t = max (0.0, min (length, (p[0] - a[0]) * ux + (p[1] - a[1]) * uy))
        q = (a[0] + ux * t, a[1] + uy * t)
        d = Dist2 (p, q)
        if best is None or d < best[0]:
            best = (d, (q[0], q[1], s0 + t, i, ux, uy))
        s0 += length
    return best[1]


def TopAt (station, points, along=0.03, across=0.35):
    """Highest z of the railing vertices within +-along of the station along the line and within
    `across` of it sideways (the top rail / handrail above that station); None when nothing."""
    x, y, _, _, ux, uy = station
    best = None
    for (px, py, pz) in points:
        dx, dy = px - x, py - y
        a = dx * ux + dy * uy
        c = -dx * uy + dy * ux
        if abs (a) <= along and abs (c) <= across:
            best = pz if best is None else max (best, pz)
    return best


def CheckEnvelope (nosings, railingLine, railingPoints, low=0.95, high=1.05, step=0.05, maxSlope=1.2, jumpTol=0.01):
    """The handrail check of the task: above every nosing the top of the railing is low..high above
    it, and along the railing the top has no jumps (no step larger than the slope over `step` +
    jumpTol). Returns (aboveNosings [(z nosing, top, difference)], jumps [(s, dz)], missing)."""
    above = []
    missing = 0
    for n in nosings:
        st = ProjectOnPolyline ((n[0], n[1]), railingLine)
        top = TopAt (st, railingPoints)
        if top is None:
            missing += 1
            continue
        above.append ((n[2], top, top - n[2]))
    jumps = []
    previous = None
    for st in PolylineStations (railingLine, step):
        top = TopAt (st, railingPoints, along=step / 2.0)
        if top is None:
            previous = None
            continue
        if previous is not None and abs (top - previous[1]) > maxSlope * (st[2] - previous[0]) + jumpTol:
            jumps.append ((round (st[2], 3), round (top - previous[1], 4)))
        previous = (st[2], top)
    return above, jumps, missing


def SideLineFromNosings (nosings, sideOffsetFn, landingGoing=None):
    """Node list (x, y, z) of a handrail line built from the nosings (path b of the railing test):
    every nosing moved to the side, horizontal on a landing (a gap between two nosings longer than
    1.5 goings) up to one going before the next flight. Straight runs are not merged (the add-on
    gets every node)."""
    if len (nosings) < 2:
        return []
    goings = sorted (Dist2 (nosings[i], nosings[i + 1]) for i in range (len (nosings) - 1))
    going = landingGoing or goings[len (goings) // 2]
    nodes = []
    for i, n in enumerate (nosings):
        p = sideOffsetFn (n)
        if i > 0:
            prev = nosings[i - 1]
            gap = Dist2 (prev, n)
            if gap > 1.5 * going:
                q = sideOffsetFn (prev)
                t = (gap - going) / gap
                nodes.append ((q[0] + (p[0] - q[0]) * t, q[1] + (p[1] - q[1]) * t, prev[2]))
        nodes.append ((p[0], p[1], n[2]))
    return nodes


def RailingVertices (geometry):
    points = []
    for body in geometry.get ('bodies', []):
        for v in body.get ('vertices', []):
            points.append ((v['x'], v['y'], v['z']))
    return points


# ---- selftest (no Archicad) --------------------------------------------------------------------

def _SelfTest ():
    r = Results ()
    r.Check (ProjectAllowed ({'isUntitled': True})[0], 'guard: untitled allowed')
    r.Check (not ProjectAllowed ({'isUntitled': False, 'projectName': 'Kamenne'})[0], 'guard: Kamenne refused')
    r.Check (not ProjectAllowed ({'isUntitled': False, 'projectName': 'modely kamenne test'})[0], 'guard: kamenne refused even with test')
    r.Check (ProjectAllowed ({'isUntitled': False, 'projectName': 'schody_test'})[0], 'guard: *test* allowed')
    r.Check (not ProjectAllowed ({'isUntitled': False, 'projectName': 'Dom'})[0], 'guard: other names refused')
    r.Check (ParseVersion ('1.7.4') >= REQUIRED_VERSION and ParseVersion ('1.7.3') < REQUIRED_VERSION, 'version compare')

    # A straight flight along +y: 18 risers 0.1722, going 0.29, width 1.2 centred on x = 0; a riser
    # body = thin box (2 cm) across the flight.
    rh, g = 3.1 / 18, 0.29
    bodies = []
    for k in range (18):
        y = k * g
        verts = [{'x': x, 'y': yy, 'z': z} for x in (-0.6, 0.6) for yy in (y - 0.02, y) for z in (k * rh, (k + 1) * rh)]
        bodies.append ({'vertices': verts})
    bodies.append ({'vertices': [{'x': x, 'y': y, 'z': z} for x in (-0.6, 0.6) for y in (0, 5) for z in (-0.2, 3.1)]})  # structure
    nosings = NosingsFromRisers (bodies, rh)
    r.Check (len (nosings) == 18 and abs (nosings[0][2] - rh) < 1e-9 and abs (nosings[-1][2] - 3.1) < 1e-9, 'nosings from riser bodies', str (len (nosings)))

    side = lambda n: (0.55, n[1])
    nodes = SideLineFromNosings (nosings, side)
    r.Check (len (nodes) == 18 and abs (nodes[0][0] - 0.55) < 1e-9, 'side line from nosings')

    # A sloped handrail 1.0 above the nosings: a thin bar along the nodes, sampled densely.
    line2d = [(p[0], p[1]) for p in nodes]
    def Bar (nodes, h):
        pts = []
        for i in range (len (nodes) - 1):
            a, b = nodes[i], nodes[i + 1]
            for t in [j / 10.0 for j in range (11)]:
                pts.append ((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t + h))
        return pts
    above, jumps, missing = CheckEnvelope (nosings, line2d, Bar (nodes, 1.0))
    r.Check (not missing and all (0.95 <= d <= 1.05 for _, _, d in above) and not jumps, 'envelope: sloped rail passes', '{} nosings'.format (len (above)))

    # A stepped ("po stupnoch") rail: horizontal pieces, one per tread -> jumps.
    stepped = []
    for k in range (17):
        for t in [j / 10.0 for j in range (11)]:
            stepped.append ((0.55, k * g + t * g, (k + 1) * rh + 1.0))
    _, jumps2, _ = CheckEnvelope (nosings, line2d, stepped)
    r.Check (len (jumps2) >= 10, 'envelope: stepped rail is caught as jumps', '{} jumps'.format (len (jumps2)))
    above3, _, _ = CheckEnvelope (nosings, line2d, Bar (nodes, 0.9))
    r.Check (any (d < 0.95 for _, _, d in above3), 'envelope: 0.90 m rail fails the 0.95..1.05 range')

    # Landing: nosings with a 1.2 m gap -> a horizontal node one going before the next flight.
    lnos = [(0, k * 0.3, (k + 1) * 0.17) for k in range (9)] + [(0, 2.4 + 1.2 + k * 0.3, (10 + k) * 0.17) for k in range (9)]
    lnodes = SideLineFromNosings (lnos, lambda n: (0.55, n[1]))
    extra = [p for p in lnodes if abs (p[1] - (3.6 - 0.3)) < 1e-9]
    r.Check (len (extra) == 1 and abs (extra[0][2] - 9 * 0.17) < 1e-9, 'landing: horizontal up to one going before flight 2')
    return r.Summary ()


if __name__ == '__main__':
    sys.exit (1 if _SelfTest () else 0)
