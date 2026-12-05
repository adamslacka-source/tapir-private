"""
Offline test (no Archicad): the input schemas of the stair / railing commands, as the generated
command reference (docs/archicad-addon, regenerated from the C++ sources by
tools/generate_addon_docs.py) has them, accept the example requests of
docs/private/NAVOD_vymena_2026-12-05.md and the shapes GetStairDetails / GetRailingDetails give back,
and refuse a few wrong ones. Every $ref of these schemas must resolve.

    python private-tests/test_offline_schemas.py

Needs the jsonschema package (pip install jsonschema). Prints PASS / FAIL per case.
"""

import json
import os
import sys

try:
    import jsonschema
    from referencing import Registry, Resource
    from referencing.jsonschema import DRAFT7
except ImportError:
    sys.exit ('LIMIT: the jsonschema package is missing (pip install jsonschema).')

ROOT = os.path.dirname (os.path.dirname (os.path.abspath (__file__)))
DOCS = os.path.join (ROOT, 'docs', 'archicad-addon')


def LoadJsAssignment (path):
    text = open (path, encoding='utf-8').read ()
    start = min (i for i in (text.find ('['), text.find ('{')) if i >= 0)
    end = max (text.rfind (']'), text.rfind ('}'))
    return json.loads (text[start:end + 1])


commandGroups = LoadJsAssignment (os.path.join (DOCS, 'command_definitions.js'))
common = LoadJsAssignment (os.path.join (DOCS, 'common_schema_definitions.js'))
commands = {c['name']: c for g in commandGroups for c in g['commands']}

# The schemas refer to the common definitions as "#/Name": one document holding the definitions,
# the command schema added under a private key.
failures = 0


def Check (ok, name, detail=''):
    global failures
    print ('{}  {}{}'.format ('PASS' if ok else 'FAIL', name, ('  - ' + detail) if detail else ''))
    if not ok:
        failures += 1


def Validator (commandName):
    document = dict (common)
    document['__command__'] = commands[commandName]['inputScheme']
    resource = Resource (contents=document, specification=DRAFT7)
    registry = Registry ().with_resource ('urn:tapir', resource)
    return jsonschema.Draft7Validator ({'$ref': 'urn:tapir#/__command__'}, registry=registry)


def Expect (commandName, request, valid, name):
    errors = list (Validator (commandName).iter_errors (request))
    ok = (not errors) == valid
    detail = '' if ok else '; '.join (e.message[:160] for e in errors[:3]) or 'accepted, expected a refusal'
    Check (ok, '{} {}: {}'.format (commandName, 'accepts' if valid else 'refuses', name), detail)


G = {'guid': '6E0C2E1A-3F1D-4C3B-9F1E-0A1B2C3D4E5F'}
S = {'guid': '11111111-2222-3333-4444-555555555555'}

# ---- ModifyStairs -------------------------------------------------------------------------------
Expect ('ModifyStairs', {'stairs': [{'elementId': G, 'extendBaseLine': {'end': 0.05}}]}, True, 'end flight +50 mm')
Expect ('ModifyStairs', {'stairs': [{'elementId': G, 'moveBy': {'x': 0, 'y': 0, 'z': 0.025}}]}, True, 'move by dz')
Expect ('ModifyStairs', {'stairs': [{'elementId': G, 'zCoordinate': 3.125}]}, True, 'new absolute z')
Expect ('ModifyStairs', {'stairs': [{'elementId': G, 'stair': {'totalHeight': 3.125}}]}, True, 'height +25 mm')
Expect ('ModifyStairs', {'stairs': [{'elementId': G, 'baseLinePoints': [{'x': 0, 'y': 0}, {'x': 0, 'y': 3.05}],
                                     'stair': {'rules': {'stairPitchMinValue': 20.0, 'stairPitchMaxValue': 45.0},
                                               'structure': {'run': {'under': {'monolith': {'surfaceMaterial': {'index': 0}}}}},
                                               'tread': {'run': {'owner': G['guid'], 'subElemId': 3}}}}]}, True,
        'Get values: pitch in degrees, attribute index 0, read-only keys (checked by the add-on, not by the schema)')
Expect ('ModifyStairs', {'stairs': [{'elementId': G, 'extendBaseLine': {'middle': 0.05}}]}, False, 'unknown extendBaseLine key')
Expect ('ModifyStairs', {'stairs': [{'elementId': G, 'moveBy': {'x': 0, 'y': 0}}]}, False, 'moveBy without z')
Expect ('ModifyStairs', {'stairs': [{'extendBaseLine': {'end': 0.05}}]}, False, 'no elementId')

# ---- CreateStairs: the createRequest shape of GetStairDetails --------------------------------
createRequest = {
    'baseLinePoints': [{'x': 0, 'y': 0}, {'x': 0, 'y': 2.4}, {'x': 0, 'y': 3.6}, {'x': 0, 'y': 6.0}],
    'zCoordinate': 0.0, 'floorIndex': 0,
    'turns': [{'pointIndex': 1, 'type': 'Landing', 'winderStepsBackward': 0, 'winderStepsForward': 0, 'numOfWindersType': 'Min',
               'winderType': 'AuxiliaryWalkingLine', 'riserOffsetType': 'Min', 'dividedLandingWinderMode': 'Optimal',
               'landingStartOffset': 0.0, 'landingEndOffset': 0.0, 'symmetricalLandingOffset': False}],
    'segments': [{'edgeIndex': 1, 'type': 'Landing'}],
    'stair': {'totalHeight': 3.1, 'rules': {'stairPitchMinValue': 20.0}},
    'layerIndex': 3,
}
Expect ('CreateStairs', {'stairsData': [createRequest]}, True, 'createRequest of GetStairDetails + layerIndex')
Expect ('CreateStairs', {'stairsData': [dict (createRequest, renovationStatus='Existing', id='SCH-01')]}, True, 'renovationStatus and id')
Expect ('CreateStairs', {'stairsData': [dict (createRequest, renovationStatus='Old')]}, False, 'unknown renovationStatus')

# ---- CreateRailings -----------------------------------------------------------------------------
sloped = {'coordinates': [{'x': 0.05, 'y': 0.0}, {'x': 0.05, 'y': 2.4}, {'x': 0.05, 'y': 3.3}, {'x': 0.05, 'y': 6.0}],
          'nodeZCoordinates': [0.172, 1.55, 1.55, 3.1], 'height': 1.0, 'favoriteName': 'FS_Railing zabradlie'}
Expect ('CreateRailings', {'railingsData': [sloped]}, True, 'node heights (flight - landing - flight)')
Expect ('CreateRailings', {'railingsData': [{'followStair': {'stairId': S, 'side': 'Right', 'inset': 0.05}, 'height': 1.0}]}, True, 'followStair')
Expect ('CreateRailings', {'railingsData': [{'coordinates': [{'x': 0, 'y': 0}, {'x': 1, 'y': 0}], 'zCoordinate': 0.0, 'height': 1.1, 'layerIndex': 2, 'id': 'Z-1'}]}, True, 'flat railing, layer, id (as before)')
Expect ('CreateRailings', {'railingsData': [{'followStair': {'side': 'Right'}}]}, False, 'followStair without stairId')
Expect ('CreateRailings', {'railingsData': [{'followStair': {'stairId': S, 'side': 'Up'}}]}, False, 'followStair with a wrong side')
Expect ('CreateRailings', {'railingsData': [dict (sloped, nodeZCoordinates=['a', 'b', 'c', 'd'])]}, False, 'non-numeric heights')

# ---- ModifyRailings -----------------------------------------------------------------------------
Expect ('ModifyRailings', {'railings': [{'elementId': G, 'nodeZCoordinates': [0.172, 1.55, 1.55, 3.1]}]}, True, 'heights of the current line')
Expect ('ModifyRailings', {'railings': [{'elementId': G, 'followStair': {'stairId': S}, 'height': 1.0, 'handrail': {'visible': True}}]}, True, 'follow a changed stair + details')
Expect ('ModifyRailings', {'railings': [{'elementId': G, 'layerIndex': 4, 'id': 'Z-2', 'forceRecreate': True}]}, True, 'layer, id, recreate')
Expect ('ModifyRailings', {'railings': [{'elementId': G, 'heightPerNode': [1, 2]}]}, False, 'unknown key')

# ---- Get* ---------------------------------------------------------------------------------------
Expect ('GetRailingDetails', {'elements': [{'elementId': G}]}, True, 'one railing')
Expect ('GetStairDetails', {'elements': [{'elementId': G}]}, True, 'one stair')

# ---- Every $ref of the common definitions resolves -------------------------------------------
def Refs (node, out):
    if isinstance (node, dict):
        for k, v in node.items ():
            if k == '$ref' and isinstance (v, str):
                out.add (v)
            else:
                Refs (v, out)
    elif isinstance (node, list):
        for v in node:
            Refs (v, out)


refs = set ()
for name in ('CreateStairs', 'ModifyStairs', 'GetStairDetails', 'CreateRailings', 'ModifyRailings', 'GetRailingDetails'):
    Refs (commands[name].get ('inputScheme'), refs)
    Refs (commands[name].get ('outputScheme'), refs)
Refs (common.get ('RailingDetails'), refs)
missing = sorted (r for r in refs if r.startswith ('#/') and r[2:] not in common)
Check (not missing, 'all $ref of the stair / railing schemas resolve', ', '.join (missing))
Check ('#/RailingDetails' in [x.get ('$ref') for x in common['TypeSpecificDetails']['oneOf']], 'TypeSpecificDetails lists RailingDetails')
Check (commands['ModifyRailings']['version'] == '1.7.3' and commands['GetRailingDetails']['version'] == '1.7.3', 'new commands registered as 1.7.3')

print ('\n{} failure(s)'.format (failures))
sys.exit (1 if failures else 0)
