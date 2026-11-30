"""
Acceptance test of the frame and panel classes of CreateCurtainWalls / ModifyCurtainWalls and of
their read-back (GetDetailsOfElements, GetGDLParametersOfElements).

    python test_cw_classes.py --port 19724          # an Archicad with an EMPTY project

RUN IT ON AN EMPTY PROJECT ONLY. The port has no default on purpose, and the test stops before
its first write when the project has any element (--allow-nonempty overrides that; the test
elements are placed at x >= 5000 m and deleted at the end either way). Standard library only.
Needs the Tapir add-on built from this commit. NOT run yet: the code was written and compiled
while the only Archicad at hand held a project in work.

What it builds: one curtain wall 3.0 x 3.0 m, 3 columns x 2 rows, with classes of its own
(the tool defaults are not touched):
    panel classes   CWT solid        building material A, surface S1   (solid sheet)
                    CWT perforated   building material B, surface S2   (perforated sheet)
                    CWT glass        as the first panel class of the defaults (glass)
    frame classes   CWT mullion      0.06 x 0.15, surface S3
                    CWT transom      0.04 x 0.08
    cells           row 0: solid, perforated, solid; row 1: glass, glass, perforated;
                    left frame = mullion, bottom frame = transom   (by class NAME)

  C1 create     the response has 'curtainWall' with the 3 + 2 classes, 2 panels each, no notKept
  C2 materials  every panel of 'CWT solid' / 'CWT perforated' has the building material and the
                surface in its GDL parameters (panelBMat, bOverrideSurface, matPanel - what the
                panel object of the Archicad library is drawn with), read independently with
                GetGDLParametersOfElements; the glass panels kept the default
  C3 frames     the mullions have the size and the surface (bOverrideSurface, matFrame)
  C4 details    GetDetailsOfElements of the curtain wall lists the classes, the pattern and the
                cells; a panel / frame says its classIndex and settings
  M1 modify     ModifyCurtainWalls gives 'CWT solid' another surface -> read back on its panels
  M2 panel      one panel moved to 'CWT glass' by name; one panel customized (own thickness)
The whole response of every command is written to out/cw_classes.json - what Archicad kept and
how (subelementWrite: parameters / customized / failed) is the finding of the first live run.
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import urllib.request

sys.stdout.reconfigure (encoding='utf-8')

TIMEOUT_S = 300
X0 = 5000.0
Y0 = 0.0
COLUMNS = [1.0, 1.0, 1.0]
ROWS = [1.5, 1.5]

results: list[tuple[str, bool, str]] = []
created_elements: list[dict] = []
log: dict = {}
URL = ''


def check (name: str, ok: bool, detail: str = '') -> bool:
    results.append ((name, bool (ok), detail))
    print (f"[{'PASS' if ok else 'FAIL'}] {name}" + (f' - {detail}' if detail else ''), flush=True)
    return bool (ok)


def info (text: str) -> None:
    print (f'       {text}', flush=True)


def run (command: str, parameters: dict | None = None) -> dict:
    body = json.dumps ({'command': command, 'parameters': parameters or {}}).encode ('utf-8')
    request = urllib.request.Request (URL, data=body, headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen (request, timeout=TIMEOUT_S) as response:
        data = json.loads (response.read ().decode ('utf-8'))
    if not data.get ('succeeded'):
        return {'error': data.get ('error', data)}
    return data.get ('result', {})


def tapir (command: str, parameters: dict | None = None, key: str | None = None) -> dict:
    result = run ('API.ExecuteAddOnCommand', {
        'addOnCommandId': {'commandNamespace': 'TapirCommand', 'commandName': command},
        'addOnCommandParameters': parameters or {}})
    response = result if 'error' in result else result.get ('addOnCommandResponse', result)
    if key:
        log[key] = {'command': command, 'parameters': parameters, 'response': response}
    return response


def short (obj, limit: int = 400) -> str:
    text = json.dumps (obj, ensure_ascii=False)
    return text if len (text) <= limit else text[:limit] + '...'


def attributes (attribute_type: str) -> list[dict]:
    return [a for a in tapir ('GetAttributesByType', {'attributeType': attribute_type}).get ('attributes', []) if 'attributeId' in a]


def attr_ref (attribute: dict) -> dict:
    return {'attributeId': attribute['attributeId']}


def gdl_values (element_ids: list[dict]) -> list[dict]:
    """One {name: value} dictionary per element."""
    response = tapir ('GetGDLParametersOfElements', {'elements': element_ids})
    return [{p['name']: p.get ('value') for p in item.get ('parameters', [])} for item in response.get ('gdlParametersOfElements', [])]


def class_item (report: dict, kind: str, name: str) -> dict:
    for item in report.get (kind, []):
        if item.get ('name') == name:
            return item
    return {}


def report_gdl (item: dict) -> dict:
    return {p['name']: p.get ('value') for p in item.get ('gdlParameters', [])}


def same_index (value, index) -> bool:
    try:
        return int (round (float (value))) == int (index)
    except (TypeError, ValueError):
        return False


def is_on (value) -> bool:
    return value in (True, 1, 1.0, 'On', 'true')


def main () -> int:
    global URL
    parser = argparse.ArgumentParser (description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument ('--port', type=int, required=True, help='JSON API port of an Archicad with an EMPTY project')
    parser.add_argument ('--allow-nonempty', action='store_true', help='run although the project has elements')
    parser.add_argument ('--keep', action='store_true', help='do not delete the test curtain wall at the end')
    args = parser.parse_args ()
    URL = f'http://127.0.0.1:{args.port}'

    # ---- guard: an empty project ---------------------------------------------------------------
    existing = run ('API.GetAllElements').get ('elements')
    if existing is None:
        print ('Archicad does not answer on this port.')
        return 2
    if existing and not args.allow_nonempty:
        print (f'The project has {len (existing)} elements: this test is for an EMPTY project. Nothing was changed.')
        return 2

    surfaces = attributes ('Surface')
    materials = attributes ('BuildingMaterial')
    if len (surfaces) < 3 or len (materials) < 3:
        print ('The project needs at least 3 surfaces and 3 building materials.')
        return 2
    # The last ones of the lists: least likely to be the glass of the default panel class.
    s1, s2, s3 = surfaces[-1], surfaces[-2], surfaces[-3]
    bm_a, bm_b = materials[-1], materials[-2]
    info (f"surfaces: S1 {s1['name']} ({s1['index']}), S2 {s2['name']} ({s2['index']}), S3 {s3['name']} ({s3['index']})")
    info (f"building materials: A {bm_a['name']} ({bm_a['index']}), B {bm_b['name']} ({bm_b['index']})")

    try:
        # ---- C1 create ---------------------------------------------------------------------------
        panel_rows = [['CWT solid', 'CWT perforated', 'CWT solid'], ['CWT glass', 'CWT glass', 'CWT perforated']]
        cells = [{'columnIndex': c, 'rowIndex': r, 'panelClassName': panel_rows[r][c],
                  'leftFrameClassName': 'CWT mullion', 'bottomFrameClassName': 'CWT transom'}
                 for r in range (len (ROWS)) for c in range (len (COLUMNS))]
        create = tapir ('CreateCurtainWalls', {'curtainWallsData': [{
            'coordinates': [{'x': X0, 'y': Y0}, {'x': X0 + sum (COLUMNS), 'y': Y0}],
            'zCoordinate': 0.0, 'height': sum (ROWS),
            'primaryPattern': {'sizes': COLUMNS, 'logic': 'FixedSizes', 'origin': 'StartWithPattern'},
            'secondaryPattern': {'sizes': ROWS, 'logic': 'FixedSizes', 'origin': 'StartWithPattern'},
            'panelClasses': [
                {'name': 'CWT solid', 'thickness': 0.004, 'buildingMaterialId': attr_ref (bm_a), 'surfaceId': attr_ref (s1)},
                {'name': 'CWT perforated', 'thickness': 0.004, 'buildingMaterialId': attr_ref (bm_b), 'surfaceId': attr_ref (s2)},
                {'name': 'CWT glass', 'thickness': 0.024}],
            'frameClasses': [
                {'name': 'CWT mullion', 'width': 0.06, 'depth': 0.15, 'offset': 0.05, 'surfaceId': attr_ref (s3)},
                {'name': 'CWT transom', 'width': 0.04, 'depth': 0.08, 'offset': 0.03}],
            'cells': cells,
            'listSubelements': True}]}, key='C1_create')
        item = (create.get ('elements') or [{}])[0]
        if not check ('C1 the curtain wall is created', 'elementId' in item, short (create)):
            return 1
        cw = {'elementId': item['elementId']}
        created_elements.append (cw)
        report = item.get ('curtainWall', {})
        info (f"warnings: {item.get ('warnings')}")
        check ("C1 the response has the 'curtainWall' report", bool (report) and 'error' not in report, short (report, 200))
        for name in ('CWT solid', 'CWT perforated', 'CWT glass'):
            entry = class_item (report, 'panelClasses', name)
            info (f"{name}: classIndex {entry.get ('classIndex')}, panels {entry.get ('panelCount')}, notKept {entry.get ('notKept')}, write {entry.get ('subelementWrite')}, gdl {report_gdl (entry)}")
            check (f'C1 panel class {name}: 2 panels', entry.get ('panelCount') == 2, str (entry.get ('panelCount')))
            check (f'C1 panel class {name}: nothing in notKept', bool (entry) and not entry.get ('notKept'), str (entry.get ('notKept')))
        for name in ('CWT mullion', 'CWT transom'):
            entry = class_item (report, 'frameClasses', name)
            info (f"{name}: classIndex {entry.get ('classIndex')}, frames {entry.get ('frameCount')}, notKept {entry.get ('notKept')}, write {entry.get ('subelementWrite')}, gdl {report_gdl (entry)}")
            check (f'C1 frame class {name}: has frames', (entry.get ('frameCount') or 0) > 0, str (entry.get ('frameCount')))
            check (f'C1 frame class {name}: nothing in notKept', bool (entry) and not entry.get ('notKept'), str (entry.get ('notKept')))

        # ---- C2 materials of the panels, read independently ------------------------------------------
        solid = class_item (report, 'panelClasses', 'CWT solid')
        perforated = class_item (report, 'panelClasses', 'CWT perforated')
        glass = class_item (report, 'panelClasses', 'CWT glass')
        for label, entry, bm, surface in (('solid', solid, bm_a, s1), ('perforated', perforated, bm_b, s2)):
            values = gdl_values (entry.get ('elements', []))
            log[f'C2_gdl_{label}'] = values and {k: values[0].get (k) for k in ('panelBMat', 'bOverrideSurface', 'matPanel')}
            check (f'C2 {label}: GDL parameters of its panels are readable', len (values) == 2, str (len (values)))
            check (f"C2 {label}: panelBMat = {bm['name']} ({bm['index']}) on every panel",
                   bool (values) and all (same_index (v.get ('panelBMat'), bm['index']) for v in values), str ([v.get ('panelBMat') for v in values]))
            check (f"C2 {label}: bOverrideSurface on and matPanel = {surface['name']} ({surface['index']}) on every panel",
                   bool (values) and all (is_on (v.get ('bOverrideSurface')) and same_index (v.get ('matPanel'), surface['index']) for v in values),
                   str ([(v.get ('bOverrideSurface'), v.get ('matPanel')) for v in values]))
        glass_values = gdl_values (glass.get ('elements', []))
        check ('C2 glass: its panels did not get the sheet material',
               bool (glass_values) and all (not same_index (v.get ('panelBMat'), bm_a['index']) and not same_index (v.get ('panelBMat'), bm_b['index']) for v in glass_values),
               str ([v.get ('panelBMat') for v in glass_values]))

        # ---- C3 frames ---------------------------------------------------------------------------------
        mullion = class_item (report, 'frameClasses', 'CWT mullion')
        read_back = mullion.get ('readBack', {})
        check ('C3 mullion: 0.06 x 0.15, offset 0.05', abs (read_back.get ('width', 0) - 0.06) < 1e-6 and abs (read_back.get ('depth', 0) - 0.15) < 1e-6 and abs (read_back.get ('offset', 0) - 0.05) < 1e-6, short (read_back, 200))
        mullion_values = gdl_values (mullion.get ('elements', [])[:4])
        check (f"C3 mullion: bOverrideSurface on and matFrame = {s3['name']} ({s3['index']})",
               bool (mullion_values) and all (is_on (v.get ('bOverrideSurface')) and same_index (v.get ('matFrame'), s3['index']) for v in mullion_values),
               str ([(v.get ('bOverrideSurface'), v.get ('matFrame')) for v in mullion_values]))

        # ---- C4 GetDetailsOfElements --------------------------------------------------------------------
        details = tapir ('GetDetailsOfElements', {'elements': [cw]}, key='C4_details').get ('detailsOfElements', [{}])[0].get ('details', {})
        panel_names = [c.get ('name') for c in details.get ('panelClasses', [])]
        frame_names = [c.get ('name') for c in details.get ('frameClasses', [])]
        check ('C4 details list the panel classes', all (n in panel_names for n in ('CWT solid', 'CWT perforated', 'CWT glass')), str (panel_names))
        check ('C4 details list the frame classes', all (n in frame_names for n in ('CWT mullion', 'CWT transom')), str (frame_names))
        check ('C4 details give the pattern', details.get ('primaryPattern', {}).get ('sizes') == COLUMNS and details.get ('secondaryPattern', {}).get ('sizes') == ROWS,
               short ([details.get ('primaryPattern'), details.get ('secondaryPattern')], 200))
        index_of = {c.get ('name'): c.get ('classIndex') for c in details.get ('panelClasses', [])}
        expected_cells = {(c, r): index_of.get (panel_rows[r][c]) for r in range (len (ROWS)) for c in range (len (COLUMNS))}
        got_cells = {(c.get ('columnIndex'), c.get ('rowIndex')): c.get ('panelClassIndex') for c in details.get ('cells', [])}
        check ('C4 details give the panel class of every cell', got_cells == expected_cells, short ([sorted (got_cells.items ()), sorted (expected_cells.items ())], 300))
        first_solid = (solid.get ('elements') or [None])[0]
        if first_solid:
            panel_details = tapir ('GetDetailsOfElements', {'elements': [first_solid]}).get ('detailsOfElements', [{}])[0].get ('details', {})
            log['C4_panel_details'] = {k: panel_details.get (k) for k in ('className', 'classIndex', 'settings', 'thickness')}
            check ('C4 a panel says its class and settings', panel_details.get ('classIndex') in (index_of.get ('CWT solid'), -1) and 'settings' in panel_details,
                   short (log['C4_panel_details'], 300))

        # ---- M1 modify a class -------------------------------------------------------------------------
        modify = tapir ('ModifyCurtainWalls', {'curtainWallsData': [{
            'elementId': cw['elementId'],
            'panelClasses': [{'name': 'CWT solid', 'surfaceId': attr_ref (s3)}],
            'listSubelements': True}]}, key='M1_modify')
        result = (modify.get ('results') or [{}])[0]
        solid_after = class_item (result.get ('curtainWall', {}), 'panelClasses', 'CWT solid')
        info (f"M1: warnings {result.get ('warnings')}, notKept {solid_after.get ('notKept')}, write {solid_after.get ('subelementWrite')}")
        check ('M1 ModifyCurtainWalls answers for the curtain wall', 'elementId' in result, short (modify))
        check ('M1 CWT solid: nothing in notKept', bool (solid_after) and not solid_after.get ('notKept'), str (solid_after.get ('notKept')))
        # A customized panel is no longer listed under its class: look at the panels of C1.
        values = gdl_values (solid.get ('elements', []))
        check (f"M1 CWT solid: matPanel = {s3['name']} ({s3['index']}) on its panels",
               bool (values) and all (same_index (v.get ('matPanel'), s3['index']) for v in values), str ([v.get ('matPanel') for v in values]))

        # ---- M2 single panels --------------------------------------------------------------------------
        perforated_ids = perforated.get ('elements', [])
        if len (perforated_ids) == 2:
            single = tapir ('ModifyCurtainWalls', {'curtainWallsData': [{
                'elementId': cw['elementId'],
                'panels': [{'elementId': perforated_ids[0]['elementId'], 'className': 'CWT glass'},
                           {'elementId': perforated_ids[1]['elementId'], 'thickness': 0.05}]}]}, key='M2_panels')
            panels = (single.get ('results') or [{}])[0].get ('panels', [{}, {}])
            info (f'M2: {short (panels, 600)}')
            check ('M2 panel moved to CWT glass', len (panels) == 2 and panels[0].get ('className') == 'CWT glass' and not panels[0].get ('notKept'), short (panels[:1], 300))
            check ('M2 panel customized with thickness 0.05', len (panels) == 2 and panels[1].get ('customized') is True and
                   abs (panels[1].get ('readBack', {}).get ('thickness', 0) - 0.05) < 1e-6 and not panels[1].get ('notKept'), short (panels[1:], 300))
        else:
            check ('M2 two perforated panels to change', False, str (len (perforated_ids)))
    finally:
        if created_elements and not args.keep:
            deleted = tapir ('DeleteElements', {'elements': created_elements})
            info (f'cleanup: {short (deleted, 200)}')
        out_dir = os.path.join (os.path.dirname (os.path.abspath (__file__)), 'out')
        os.makedirs (out_dir, exist_ok=True)
        with open (os.path.join (out_dir, 'cw_classes.json'), 'w', encoding='utf-8') as f:
            json.dump ({'results': results, 'log': log}, f, ensure_ascii=False, indent=1)

    failed = [r for r in results if not r[1]]
    print (f'\n{len (results) - len (failed)}/{len (results)} PASS')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit (main ())
