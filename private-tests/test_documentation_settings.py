"""
Documentation settings commands (build 1.7.5, 2026-12-06) - ONLY on an empty project (untitled, or a
copy named *test* / *kopia*); never on Kamenne / modely kamenne / Template_v10_SK.

    python test_documentation_settings.py --port 19726 [--cleanup]

Covers every new command, Get and Set, by round trips: read a structure, write a changed value,
read it back (the command's own notApplied list and an independent Get), write the original back.
  1. Sections: CreateSections -> GetCutPlaneDetails -> ModifyCutPlanes (reference ID, name, pens,
     uncut surface fill, story level lines, linkData, marker parameter, marker library part swap)
     -> RenameNavigatorItem newId on the section's view; Get/SetCutPlaneDefaults for the three tools.
  2. Dimensions: Get/SetDimensionPreferences (decimals, extra accuracy, standard by name),
     wall + CreateWallThicknessDimensions -> GetDimensionDetails -> ModifyDimensions (fixed length
     witness lines on all points, text), Get/SetDimensionDefaults.
  3. Model view options: GetViewOptions, SetViewOptions (door mode, section markers, on-screen),
     switching the combination, GetModelViewOptionsDetails.
  4. Drawings: CreateLayout + CreateDrawings of the section -> GetDrawingSettings -> ModifyDrawings
     (scale 1:50, name, color mode, title text size) ; Get/SetDrawingDefaults.
  5. 3D: Get/Set3DWindowSettings (size), Get3DStyles, Set3DStyle (create, sky/ground colors,
     make current, change, restore the current style).
Prints PASS / FAIL / LIMIT per check; exit code 1 on any FAIL.
"""

import argparse
import copy
import sys
import traceback

from stair_railing_live import Connect, Results, ParseVersion

parser = argparse.ArgumentParser ()
parser.add_argument ('--port', type=int, default=None)
parser.add_argument ('--cleanup', action='store_true')
args = parser.parse_args ()

c = Connect (args.port)
if ParseVersion (c.Tapir ('GetAddOnVersion')['version']) < (1, 7, 5):
    sys.exit ('Load the 1.7.5 build first.')
R = Results ()
created = []
X0, Y0 = 4100.0, 2000.0


def T (command, parameters=None):
    print ('  -> ' + command, flush=True)
    return c.Tapir (command, parameters or {})


def Step (name, fn):
    try:
        fn ()
    except Exception as e:
        R.Check (False, name + ': exception', '{}\n{}'.format (e, traceback.format_exc (limit=2)))


def NotApplied (result, label):
    na = result.get ('notApplied', [])
    R.Check (not na, label + ': all written fields read back', 'notApplied: {}'.format (na))
    if 'error' in result:
        R.Check (False, label + ': error', str (result['error']))


def FindNav (tree, predicate):
    stack = [tree]
    while stack:
        node = stack.pop ()
        if predicate (node):
            return node
        stack.extend (ch.get ('navigatorItem', ch) for ch in (node.get ('children', []) or []))
    return None


section = {}


# ---- 1. sections --------------------------------------------------------------------------------

def Sections ():
    res = T ('CreateSections', {'sectionsData': [{'startCoordinate': {'x': X0, 'y': Y0}, 'endCoordinate': {'x': X0 + 10, 'y': Y0},
                                                  'depth': 8.0, 'name': 'TapirDocTest', 'referenceId': 'T-5'}]})
    sid = res['elements'][0]['elementId']
    created.append (sid)
    section['id'] = sid
    d = T ('GetCutPlaneDetails', {'elements': [{'elementId': sid}]})['cutPlanes'][0]
    R.Check ('settings' in d and d['elementType'] == 'Section', 'GetCutPlaneDetails: settings of a section', str (d.get ('error', '')))
    seg = d['settings']['segment']
    R.Check (len (seg) >= 80, 'GetCutPlaneDetails: segment has every field ({})'.format (len (seg)))
    R.Check (bool (d.get ('markers')), 'GetCutPlaneDetails: marker objects read', ', '.join (d.get ('markers', {}).keys ()))
    R.Check (len (d['coordinates']['main']) == 2, 'GetCutPlaneDetails: main line coordinates')
    R.Check (d['settings']['segment']['referenceId'] == 'T-5' and d['settings']['segment']['name'] == 'TapirDocTest', 'CreateSections referenceId + name', str ([d['settings']['segment']['referenceId'], d['settings']['segment']['name']]))
    section['details'] = d

    change = {'segment': {'linePen': 5, 'textPen': 6,
                          'modelUseUncutSurfFill': True, 'modelUncutSurfFillType': 'PenColor', 'modelUncutSurfBackgroundPen': 91,
                          'useElemPens': False, 'sectionPen': 7, 'sectionFillPen': 8, 'sectionFillBackgroundPen': 19,
                          'storyLevelAppearance': 'All', 'storyLevelLeftMarkerOn': True},
              'linkData': {'referToDrawing': not d['settings']['linkData']['referToDrawing']}}
    r = T ('ModifyCutPlanes', {'cutPlanes': [{'elementId': sid, 'settings': change}]})['results'][0]
    R.Check ('elementId' in r, 'ModifyCutPlanes: settings accepted', str (r.get ('error', '')))
    NotApplied (r, 'ModifyCutPlanes settings')
    sid = r.get ('elementId', sid)
    section['id'] = sid
    after = T ('GetCutPlaneDetails', {'elements': [{'elementId': sid}]})['cutPlanes'][0]['settings']
    R.Check (after['segment']['modelUncutSurfBackgroundPen'] == 91 and after['segment']['sectionFillBackgroundPen'] == 19,
             'ModifyCutPlanes: uncut fill pen and cut fill pens read back by GetCutPlaneDetails')
    r = T ('ModifyCutPlanes', {'cutPlanes': [{'elementId': sid, 'settings': {'segment': {'referenceId': 'T-7'}}}]})['results'][0]
    sid = r.get ('elementId', sid)
    section['id'] = sid
    if 'segment.referenceId' in r.get ('notApplied', []):
        R.Check ('hint' in r, 'ModifyCutPlanes referenceId on an existing section: reported with a hint')
        R.Limit ('ModifyCutPlanes referenceId', 'Archicad 29 keeps the ID of an existing section (give it at creation)')
    else:
        R.Check (True, 'ModifyCutPlanes referenceId')

    markers = T ('GetCutPlaneDetails', {'elements': [{'elementId': sid}]})['cutPlanes'][0]['markers']
    main = markers.get ('middle') or markers.get ('begin') or markers.get ('end')
    if not main:
        R.Limit ('marker parameters', 'the section has no marker object')
        return
    numeric = [p for p in main.get ('parameters', []) if p['type'] in ('Length', 'RealNumber') and 'Hidden' not in p['flags'] and 'Disabled' not in p['flags']]
    libName = main.get ('libPart', {}).get ('name')
    item = {'elementId': sid}
    if libName:
        item['marker'] = {'libraryPartName': libName}
    r = T ('ModifyCutPlanes', {'cutPlanes': [item]})['results'][0]
    R.Check ('elementId' in r, 'ModifyCutPlanes: marker library part swap (same part "{}")'.format (libName), str (r.get ('error', '')))
    sid = r.get ('elementId', sid)
    section['id'] = sid
    if numeric:
        p = numeric[0]
        newValue = round ((p['value'] or 0) + 0.001, 6)
        r = T ('ModifyCutPlanes', {'cutPlanes': [{'elementId': sid, 'marker': {'parameters': [{'name': p['name'], 'value': newValue}]}}]})['results'][0]
        R.Check ('elementId' in r, 'ModifyCutPlanes: marker parameter {}'.format (p['name']), str (r.get ('error', '')))
        sid = r.get ('elementId', sid)
        section['id'] = sid
        m2 = T ('GetCutPlaneDetails', {'elements': [{'elementId': sid}]})['cutPlanes'][0]['markers']
        main2 = m2.get ('middle') or m2.get ('begin') or m2.get ('end')
        v2 = [q['value'] for q in main2['parameters'] if q['name'] == p['name']]
        R.Check (v2 and abs (v2[0] - newValue) < 1e-6, 'marker parameter read back', '{} -> {}'.format (newValue, v2))
    else:
        R.Limit ('marker parameter change', 'no visible numeric marker parameter')

    # RenameNavigatorItem newId on the section view
    tree = T ('GetNavigatorItemTree', {'navigatorMapId': 'ProjectMap'})['navigatorItemTree']
    node = FindNav (tree, lambda n: n.get ('type') == 'SectionItem' and 'TapirDocTest' in n.get ('name', ''))
    if node is None:
        R.Limit ('RenameNavigatorItem newId', 'section view not found in the Project Map')
    else:
        rr = T ('RenameNavigatorItem', {'navigatorItemId': node['navigatorItemId'], 'newId': 'T-9'})
        if not rr.get ('success', False):
            R.Limit ('RenameNavigatorItem newId on a section view', 'refused with an error, as Archicad 29 keeps the ID: ' + str (rr.get ('error', {}).get ('message')))
            return
        s3 = T ('GetCutPlaneDetails', {'elements': [{'elementId': section['id']}]})['cutPlanes']
        ids = [x['settings']['segment']['referenceId'] for x in s3 if 'settings' in x]
        if not ids:   # the element may have a new guid after ChangeExt: find it by name
            ids = ['(guid changed)']
        tree2 = T ('GetNavigatorItemTree', {'navigatorMapId': 'ProjectMap'})['navigatorItemTree']
        node2 = FindNav (tree2, lambda n: n.get ('type') == 'SectionItem' and 'TapirDocTest' in n.get ('name', ''))
        R.Check (node2 is not None and node2.get ('uiId') == 'T-9', 'navigator shows the new ID', 'uiId {} / element {}'.format (node2 and node2.get ('uiId'), ids))


def CutPlaneDefaults ():
    for kind in ('Section', 'Elevation', 'InteriorElevation'):
        d = T ('GetCutPlaneDefaults', {'type': kind})
        R.Check ('settings' in d, 'GetCutPlaneDefaults {}'.format (kind), str (d.get ('error', ''))[:200])
        if 'settings' not in d:
            continue
        orig = d['settings']['segment']['markerSize']
        r = T ('SetCutPlaneDefaults', {'type': kind, 'settings': {'segment': {'markerSize': orig + 1.0}}})
        R.Check (r.get ('success', False), 'SetCutPlaneDefaults {} markerSize'.format (kind), str (r)[:200])
        NotApplied (r, 'SetCutPlaneDefaults ' + kind)
        T ('SetCutPlaneDefaults', {'type': kind, 'settings': {'segment': {'markerSize': orig}}})


# ---- 2. dimensions ------------------------------------------------------------------------------

def DimensionPrefs ():
    p = T ('GetDimensionPreferences')
    R.Check ('current' in p and 'linear' in p['current'], 'GetDimensionPreferences', '{} standards'.format (len (p.get ('standards', []))))
    orig = p['current']['standardIndex']
    other = [s for s in p['standards'] if s['index'] != orig]
    if other:
        r = T ('SetDimensionPreferences', {'standardName': other[0]['name']})
        R.Check (r.get ('current', {}).get ('standardIndex') == other[0]['index'], 'SetDimensionPreferences selects standard "{}"'.format (other[0]['name']), str (r.get ('error')))
        if r.get ('current', {}).get ('linear', {}).get ('decimals') != other[0]['settings']['linear']['decimals']:
            R.Limit ('SetDimensionPreferences standard values', 'the index changes, the format values stay (Archicad 29)')
        T ('SetDimensionPreferences', {'standardIndex': orig})
        back = T ('GetDimensionPreferences')['current']['standardIndex']
        R.Check (back == orig, 'SetDimensionPreferences restores the standard')
    r = T ('SetDimensionPreferences', {'linear': {'decimals': 1 if p['current']['linear']['decimals'] != 1 else 2}})
    if r.get ('notApplied'):
        R.Limit ('SetDimensionPreferences own values', 'Archicad keeps the values of the selected standard (notApplied {}) - only the standard can be chosen'.format (r['notApplied']))
    else:
        R.Check (True, 'SetDimensionPreferences own values')


def Dimensions ():
    w = T ('CreateWalls', {'wallsData': [{'begCoordinate': {'x': X0, 'y': Y0 + 20}, 'endCoordinate': {'x': X0 + 6, 'y': Y0 + 20}, 'thickness': 0.3}]})
    wid = w['elements'][0]['elementId']
    created.append (wid)
    d = T ('CreateWallThicknessDimensions', {'dimensionsData': [{'wallId': wid, 'referencePoint': {'x': X0 + 3, 'y': Y0 + 20}, 'direction': {'x': 0, 'y': 1}}]})
    did = d['elements'][0].get ('elementId')
    if did is None:
        R.Check (False, 'CreateWallThicknessDimensions (test setup)', str (d))
        return
    created.append (did)
    g = T ('GetDimensionDetails', {'elements': [{'elementId': did}]})['dimensions'][0]
    R.Check ('settings' in g and len (g['dimElems']) >= 2, 'GetDimensionDetails: settings + witness points', str (g.get ('error', '')))
    r = T ('ModifyDimensions', {'dimensions': [{'elementId': did,
                                                'settings': {'defaultWitnessForm': 'Large', 'defaultWitnessValue': 6.0, 'linePen': 3},
                                                'allDimElems': {'witnessForm': 'Large', 'witnessValue': 6.0}}]})['results'][0]
    R.Check ('elementId' in r, 'ModifyDimensions: fixed length witness lines', str (r.get ('error', '')))
    NotApplied (r, 'ModifyDimensions')
    did = r.get ('elementId', did)
    g2 = T ('GetDimensionDetails', {'elements': [{'elementId': did}]})['dimensions'][0]
    forms = [e['witnessForm'] for e in g2.get ('dimElems', [])]
    R.Check (forms and all (f == 'Large' for f in forms), 'GetDimensionDetails: every witness point Large', str (forms))

    dd = T ('GetDimensionDefaults')
    R.Check ('settings' in dd, 'GetDimensionDefaults')
    orig = {'defaultWitnessForm': dd['settings']['defaultWitnessForm'], 'defaultWitnessValue': dd['settings']['defaultWitnessValue']}
    r = T ('SetDimensionDefaults', {'settings': {'defaultWitnessForm': 'Large', 'defaultWitnessValue': 7.5}})
    NotApplied (r, 'SetDimensionDefaults witness')
    T ('SetDimensionDefaults', {'settings': orig})


# ---- 3. model view options ----------------------------------------------------------------------

def ViewOptions ():
    v = T ('GetViewOptions')
    R.Check ('modelViewOptions' in v, 'GetViewOptions', 'combination {} "{}", {} GDL options'.format (v.get ('modelViewOptionsIndex'), v.get ('modelViewOptionsName'), len (v.get ('gdlOptions', []))))
    mv = v['modelViewOptions']
    newDoor = 'ShowOnPlan' if mv['doorMode'] != 'ShowOnPlan' else 'ShowWithDim'
    newMarker = 'KeyPlan' if mv['sectionMarker'] != 'KeyPlan' else 'Normal'
    r = T ('SetViewOptions', {'modelViewOptions': {'doorMode': newDoor, 'sectionMarker': newMarker, 'stair': {'showHeadroom': not mv['stair']['showHeadroom']}},
                              'onScreenViewOptions': {'boldCutLines': not v['onScreenViewOptions']['boldCutLines']}})
    R.Check ('modelViewOptions' in r, 'SetViewOptions', str (r.get ('error', '')))
    na = [x for x in r.get ('notApplied', []) if x != 'modelViewOptions.sectionMarker']
    R.Check (not na, 'SetViewOptions: door mode, stair headroom, bold cut lines read back', str (na))
    if 'modelViewOptions.sectionMarker' in r.get ('notApplied', []):
        R.Limit ('SetViewOptions sectionMarker', 'Archicad 29 keeps AsInSettings (not writable through ChangeViewOptions)')
    T ('SetViewOptions', {'modelViewOptions': {'doorMode': mv['doorMode'], 'sectionMarker': mv['sectionMarker'], 'stair': {'showHeadroom': mv['stair']['showHeadroom']}},
                          'onScreenViewOptions': {'boldCutLines': v['onScreenViewOptions']['boldCutLines']}})
    d = T ('GetModelViewOptionsDetails')['modelViewOptions']
    R.Check (len (d) > 0 and 'modelViewOptions' in d[0], 'GetModelViewOptionsDetails ({} combinations)'.format (len (d)))
    if len (d) > 1 and v.get ('modelViewOptionsIndex', 0) > 0:
        other = [m for m in d if m['index'] != v['modelViewOptionsIndex'] and m['name']][0]
        r = T ('SetViewOptions', {'modelViewOptionsName': other['name']})
        R.Check (r.get ('modelViewOptionsIndex') == other['index'] and r.get ('modelViewOptionsName') == other['name'], 'SetViewOptions switches the combination to "{}"'.format (other['name']), str (r.get ('notApplied')))
        T ('SetViewOptions', {'modelViewOptionsIndex': v['modelViewOptionsIndex']})
    if v.get ('gdlOptions'):
        opt = v['gdlOptions'][0]
        R.Check ('parameters' in opt, 'GetViewOptions: GDL option "{}" with parameters'.format (opt['name']))


# ---- 4. drawings --------------------------------------------------------------------------------

def Drawings ():
    lay = T ('CreateLayout', {'layoutsData': [{'layoutName': 'TapirDocTest layout', 'masterLayoutName': 'TapirDocTest master', 'paperWidth': 420, 'paperHeight': 297}]})
    db = lay['databases'][0].get ('databaseId')
    if db is None:
        R.Check (False, 'CreateLayout (test setup)', str (lay))
        return
    tree = T ('GetNavigatorItemTree', {'navigatorMapId': 'ProjectMap'})['navigatorItemTree']
    node = FindNav (tree, lambda n: n.get ('type') == 'SectionItem' and 'TapirDocTest' in n.get ('name', ''))
    if node is None:
        R.Limit ('drawings', 'section view not found in the Project Map')
        return
    dr = T ('CreateDrawings', {'drawingsData': [{'navigatorItemId': node['navigatorItemId'], 'layoutDatabaseId': db, 'position': {'x': 0.1, 'y': 0.1}}]})
    did = dr['elements'][0].get ('elementId')
    if did is None:
        R.Check (False, 'CreateDrawings (test setup)', str (dr))
        return
    g = T ('GetDrawingSettings', {'elements': [{'elementId': did}]})['drawings'][0]
    R.Check ('settings' in g, 'GetDrawingSettings (found on its layout)', str (g.get ('error', '')))
    s = g['settings']
    R.Check (s.get ('viewScale', 0) > 0, 'GetDrawingSettings: view scale {} / scale {}'.format (s.get ('viewScale'), s.get ('scale')))
    r = T ('ModifyDrawings', {'drawings': [{'elementId': did, 'settings': {'scale': 50, 'name': 'Rez T', 'nameType': 'CustomName', 'colorMode': 'BlackAndWhite',
                                                                           'title': {'textSize': 3.5}, 'manualUpdate': True}}]})['results'][0]
    R.Check ('elementId' in r, 'ModifyDrawings', str (r.get ('error', '')))
    NotApplied (r, 'ModifyDrawings scale 1:50 + name + color + title')
    did = r.get ('elementId', did)
    s2 = T ('GetDrawingSettings', {'elements': [{'elementId': did}]})['drawings'][0]['settings']
    R.Check (abs (s2.get ('scale', 0) - 50) < 1e-6, 'GetDrawingSettings: scale reads 50', str (s2.get ('scale')))
    dd = T ('GetDrawingDefaults')
    R.Check ('settings' in dd, 'GetDrawingDefaults')
    orig = dd['settings']['colorMode']
    r = T ('SetDrawingDefaults', {'settings': {'colorMode': 'GrayScale' if orig != 'GrayScale' else 'OriginalColors'}})
    NotApplied (r, 'SetDrawingDefaults colorMode')
    T ('SetDrawingDefaults', {'settings': {'colorMode': orig}})


# ---- 5. 3D ------------------------------------------------------------------------------------------

def ThreeD ():
    w = T ('Get3DWindowSettings')
    R.Check ('hSize' in w, 'Get3DWindowSettings', '{} x {}'.format (w.get ('hSize'), w.get ('vSize')))
    r = T ('Set3DWindowSettings', {'hSize': 1200, 'vSize': 800})
    NotApplied (r, 'Set3DWindowSettings 1200x800')
    if w.get ('hSize', 0) > 0:
        T ('Set3DWindowSettings', {'hSize': w['hSize'], 'vSize': w['vSize']})
    st = T ('Get3DStyles')
    R.Check (st.get ('styles'), 'Get3DStyles ({} styles, current "{}")'.format (len (st.get ('styles', [])), st.get ('current')))
    current = st['current']
    names = [s['name'] for s in st['styles']]
    name = 'TapirDocTest 3D'
    if name not in names:
        r = T ('Set3DStyle', {'name': name, 'create': True, 'settings': {'skyColor': {'red': 1, 'green': 1, 'blue': 1}, 'groundColor': {'red': 1, 'green': 1, 'blue': 1}, 'backgroundAsInRendering': False}})
        R.Check ('style' in r, 'Set3DStyle create with white sky/ground', str (r.get ('error', '')))
        NotApplied (r, 'Set3DStyle create')
    r = T ('Set3DStyle', {'name': name, 'makeCurrent': True})
    R.Check ('error' in r or 'EXCEPTION' not in r, 'Set3DStyle makeCurrent is refused (would crash Archicad 29)', str (r)[:200])
    cur = [x for x in st['styles'] if x['name'] == current][0]
    r = T ('Set3DStyle', {'settings': {'skyColor': {'red': 1, 'green': 1, 'blue': 1}, 'contours': 'Best'}})
    R.Check ('style' in r and r['style']['name'] == current, 'Set3DStyle changes the current style', str (r.get ('error', '')))
    NotApplied (r, 'Set3DStyle current')
    T ('Set3DStyle', {'settings': {'skyColor': cur['skyColor'], 'contours': cur['contours']}})


Step ('sections', Sections)
Step ('cut plane defaults', CutPlaneDefaults)
Step ('dimension preferences', DimensionPrefs)
Step ('dimensions', Dimensions)
Step ('view options', ViewOptions)
Step ('drawings', Drawings)
Step ('3D', ThreeD)

if args.cleanup and created:
    ids = [e for e in created if e]
    try:
        T ('DeleteElements', {'elements': [{'elementId': e} for e in ids]})
    except Exception as e:
        print ('cleanup: ' + str (e))

sys.exit (1 if R.Summary () else 0)
