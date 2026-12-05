"""
READ-ONLY: saves live data of a few stairs and railings of the user's project as test fixtures
(private-tests/fixtures/e50_*.json). Only read commands are sent (whitelist below) - nothing is
created, changed or deleted, no window is switched.

    python fetch_e50_fixtures.py --port 19724 [--stairs SCH-D4-H-5NP,SCH045] [--railings 4]
"""

import argparse
import json
import os
import urllib.request

READ_ONLY = {'API.IsAlive', 'API.GetElementsByType', 'TapirCommand.GetDetailsOfElements', 'TapirCommand.GetStairDetails',
             'TapirCommand.GetRailingDetails', 'TapirCommand.Get3DGeometryOfElements', 'TapirCommand.GetAddOnVersion',
             'TapirCommand.GetStairBaseLineData', 'TapirCommand.GetProjectInfo', 'API.Get3DBoundingBoxes'}

parser = argparse.ArgumentParser ()
parser.add_argument ('--port', type=int, required=True)
parser.add_argument ('--stairs', default='SCH-D4-H-5NP,SCH045,SCH013,PS-ST-M,SCH048')
parser.add_argument ('--railings', type=int, default=6)
args = parser.parse_args ()
HERE = os.path.dirname (os.path.abspath (__file__))


def Post (command, parameters, timeout=120):
    name = command if command.startswith ('API.') and command != 'API.ExecuteAddOnCommand' else 'TapirCommand.' + parameters['addOnCommandId']['commandName']
    assert name in READ_ONLY, 'not a read command: ' + name
    request = urllib.request.Request ('http://127.0.0.1:{}'.format (args.port), data=json.dumps ({'command': command, 'parameters': parameters}).encode (),
                                      headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen (request, timeout=timeout) as r:
        answer = json.loads (r.read ())
    if not answer.get ('succeeded'):
        raise RuntimeError (str (answer.get ('error')))
    return answer['result']


def Tapir (name, parameters=None):
    return Post ('API.ExecuteAddOnCommand', {'addOnCommandId': {'commandNamespace': 'TapirCommand', 'commandName': name},
                                            'addOnCommandParameters': parameters or {}})['addOnCommandResponse']


def E (g):
    return {'elementId': {'guid': g}}


def Ids (kind):
    guids = [e['elementId']['guid'] for e in Post ('API.GetElementsByType', {'elementType': kind})['elements']]
    out = {}
    for i in range (0, len (guids), 50):
        part = guids[i:i + 50]
        for g, d in zip (part, Tapir ('GetDetailsOfElements', {'elements': [E (x) for x in part], 'fields': ['id', 'floorIndex']})['detailsOfElements']):
            out[g] = d
    return out


print ('add-on', Tapir ('GetAddOnVersion'))
stairs = Ids ('Stair')
byId = {d.get ('id'): g for g, d in stairs.items ()}
for sid in args.stairs.split (','):
    g = byId.get (sid)
    if g is None:
        print ('missing', sid)
        continue
    data = {'id': sid, 'guid': g,
            'stairDetails': Tapir ('GetStairDetails', {'elements': [E (g)]})['stairs'][0],
            'baseLineData': Tapir ('GetStairBaseLineData', {'elements': [E (g)]})['stairs'][0],
            'geometry': Tapir ('Get3DGeometryOfElements', {'elements': [E (g)]})['geometries3D'][0]}
    json.dump (data, open (os.path.join (HERE, 'e50_stair_{}.json'.format (sid)), 'w', encoding='utf-8'), indent=0)
    print ('stair', sid, len (data['geometry'].get ('bodies', [])), 'bodies')

railings = list (Ids ('Railing').items ())[:args.railings]
out = []
for g, d in railings:
    out.append ({'guid': g, 'id': d.get ('id'), 'floorIndex': d.get ('floorIndex'),
                 'railingDetails': Tapir ('GetRailingDetails', {'elements': [E (g)]})['railings'][0],
                 'details': Tapir ('GetDetailsOfElements', {'elements': [E (g)]})['detailsOfElements'][0],
                 'bbox': Post ('API.Get3DBoundingBoxes', {'elements': [E (g)]})['boundingBoxes3D'][0]})
json.dump (out, open (os.path.join (HERE, 'e50_railings.json'), 'w', encoding='utf-8'), indent=0)
print ('railings', len (out))
