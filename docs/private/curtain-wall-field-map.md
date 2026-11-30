# Curtain Wall – triedy rámov a panelov (AC29)

| Pole | Hodnota |
|---|---|
| Stav | Skompilované 2026-11-30, **NEOVERENÉ ŽIVO** (ArchiCAD mal otvorený rozrobený projekt). Prvý živý beh: `private-tests/test_cw_classes.py` na prázdnom projekte |
| Zdroj API | `archicad-addon/Build/DevKits/AC29/Support/Inc/APIdefs_Elements.h`: `API_CWSegmentPatternCellData` (2459), `API_CWSegmentPatternData` (2509), `API_CWFrameType` (2703), `API_CWPanelObjectTypeID` (2955), `API_CWPanelType` (2968), `API_CurtainWallType` (3367), masky `APIMemoMask_CWallFrameClasses` / `CWallPanelClasses` (17786–17787), `API_SubElement` (18519) |
| Vzory z DevKitu | `Examples/Element_Test/Src/Element_Basics.cpp` `Do_CreateCurtainWall_UsingPattern` (4305), `Element_Modify_ModelElements.cpp` `Do_CurtainWall_Edit` (277) |
| Zdroj knižnice | `C:\Program Files\Graphisoft\Archicad 29\Archicad Library Packages\Curtain Wall.libpack` → `LP_XMLConverter extractpackage` → `extractcontainer` → `libpart2xml` (`Panel/CW Panel.gsm`, `Frame/Frame.gsm`, `Frame/Profiled Frame.gsm`) |
| Kód | `ElementCreationCommands.cpp`: `ApplyCWFrameSettings`, `ApplyCWPanelSettings`, `ApplyCWClassDefinitions`, `RunCWGdlPass`, `WriteCWSubelementGdl`, `WriteCWClassGdl`, `FinishCurtainWallClasses`, `ModifyCWSubelement`, `CreateCurtainWallsCommand`, `ModifyCurtainWallsCommand`, `AddCurtainWallSystemDetails`; `ElementCommands.cpp` (`GetDetailsOfElements`) |
| Test | `private-tests/test_cw_classes.py --port <port>` (len prázdny projekt, port bez predvolenej hodnoty) |

## Príčina nálezu „panely sú sklo, rámy sivé“ (etapa 2 / k10, 2026-11-30)

| # | Zistenie | Dôkaz |
|---|---|---|
| 1 | Rámy aj panely CW sú od AC22 knižničné prvky; kreslia sa z **vlastných GDL parametrov**, nie z polí povrchu v API štruktúre | `CW Panel.gsm` 3D skript: `building_material panelBMat`, `if bOverrideSurface then material matPanel`; parameter `panelBMat` má predvolenú hodnotu sklo |
| 2 | `API_CWPanelType::buildingMaterial`, `outerSurfaceMaterial`, `innerSurfaceMaterial`, `cutSurfaceMaterial` nemajú v objekte panelu žiadny `ac_` parameter → na vzhľad nemajú vplyv | zoznam parametrov `GS Curtain Wall Panel.gsm` a `CW Panel.gsm` (len `ac_thickness`, `ac_width`, `ac_height`, …) |
| 3 | Rám: `ac_CWFrameBuildMat` plní ArchiCAD zo stavebného materiálu (ten prešiel – „farba len z materiálu“), ale povrch je `bOverrideSurface` + `matFrame` (GDL), profil `ac_beamProfileID` (len `Profiled Frame`) | `Frame.gsm`, `Profiled Frame.gsm`; `API_CWFrameType` nemá pole profilu |
| 4 | `SetCurtainWallSystemDefaults` zapisoval len API štruktúry tried do predvolieb (`ACAPI_Element_ChangeDefaultsExt`, `ElementCreationCommands.cpp`); GDL parametre tried sa nikam nezapísali | `stav.json` → `cw_favority`: `notKept: ["surface"]`, `["generic", "outerSurface", …]`, `objectType: 1` (GDL) pri `readExt` aj `readBasic` |
| 5 | `CreateCurtainWalls` triedy len preberal z predvolieb / favoritu a priraďoval bunkám; vlastné triedy ani ich materiál nevedel | pôvodná schéma príkazu (len `cells`) |
| 6 | `generic: true` (`APICWPaObjectType_Generic`) ArchiCAD 29 neprijme – panel ostáva knižničný | `notKept: ["generic"]`, `objectType: 1` |

Dôsledok: plný plech, perforovaný plech a sklo sú **ten istý objekt panelu** s iným `panelBMat` / `matPanel`.

## Ako sa triedy zapisujú

| Krok | Čo | API |
|---|---|---|
| 1 | Štruktúry tried (rozmery, objekt, hrúbka, stavebný materiál, API povrchy) do mema prvku | `ACAPI_Element_Create` (Create), `ACAPI_Element_Change` s `APIMemoMask_CWallFrameClasses \| CWallPanelClasses` (Modify; pri Create ako opakovanie, ak sa trieda nezachovala – `classChange` v odpovedi) |
| 2 | GDL parametre triedy na každý umiestnený rám / panel triedy | `ACAPI_LibraryPart_OpenParameters` → `ChangeAParameter` → `GetActParameters` → `ACAPI_Element_Change` s `APIMemoMask_AddPars` |
| 3 | Ak ich podprvok ako člen triedy neudrží: to isté s `classID = Customized` (prispôsobený rám / panel) | ako `Do_CurtainWall_Edit` |
| 4 | Spätné čítanie z umiestnených podprvkov, `notKept` po poliach | `ACAPI_Element_GetMemo` (`CWallFrames`, `CWallPanels`) + GDL parametre |

Režim kroku 2/3: `subelementWrite` = `auto` (predvolené: 2, pri neúspechu 3), `parameters` (len 2), `customized` (rovno 3), `none` (len čítanie). Predvoľby nástroja CW sa pri definovaní tried v `CreateCurtainWalls` **nemenia**.

## Trieda panelu (`API_CWPanelType`)

Legenda: **C** = `CreateCurtainWalls.panelClasses[]`, **M** = `ModifyCurtainWalls.panelClasses[]` a `.panels[]`, **D** = `SetCurtainWallSystemDefaults.panelClasses[]`, **G** = `GetDetailsOfElements` (CW: `panelClasses[]`, panel: `settings`) a `curtainWall.panelClasses[].readBack`.

| API / GDL | JSON | C | M | D | G | Poznámka |
|---|---|---|---|---|---|---|
| `className` | `name`, `basedOn` | ✓ | ✓ | ✓ | ✓ | existujúca trieda sa mení, inak nová (kópia `basedOn` alebo prvej) |
| `thickness` | `thickness` | ✓ | ✓ | ✓ | ✓ | |
| `libInd`, `symbolID`, `hasSymbol`, `objectType` | `libraryPartName` | ✓ | ✓ | ✓ | ✓ | objekt panelu |
| `objectType = Generic` | `generic` | (✓) | (✓) | (✓) | ✓ | AC29 neprijme → `notKept` |
| `buildingMaterial` + GDL `panelBMat` | `buildingMaterialId` / `buildingMaterialName` | ✓ | ✓ | len API pole | ✓ | viditeľný je GDL parameter |
| `outerSurfaceMaterial` + GDL `bOverrideSurface`, `matPanel` | `surfaceId` / `surfaceName`, `outerSurfaceId` / `outerSurfaceName` | ✓ | ✓ | len API pole | ✓ | objekt má jeden povrch pre celé teleso panelu |
| `innerSurfaceMaterial`, `cutSurfaceMaterial` | `innerSurface…`, `edgeSurface…` | ✓ | ✓ | ✓ | ✓ | len API pole; zhodné s vonkajším sa hodnotia podľa `matPanel` |
| ľubovoľný GDL parameter objektu | `gdlParameters: [{name, value}]` | ✓ | ✓ | – (`notKept`) | `curtainWall…gdlParameters`, `GetGDLParametersOfElements` | napr. `bFrontCoating`, `coatingBMat`, `matCoating`; pri `CW Composite Panel` `panelSurf`, `bOverPanelSurface` |
| `cutLineType`, `cutLinePen`, `pen` | – | – | – | – | – | riadi `usePanelTypesAttributes` CW; nepokryté |
| `classID`, `segmentID`, `owner`, `hidden`, `edgesNum`, `gridPolyIDsNum`, `centroid`, `deleteFlag`, `defaultSubElem` | `classIndex` (G), `isHidden` (G) | – | `panels[].classIndex` / `className` | – | ✓ | výstupné / riadené rastrom |

## Trieda rámu (`API_CWFrameType`) – aj `boundaryFrame`, `cornerFrame`

| API / GDL | JSON | C | M | D | G | Poznámka |
|---|---|---|---|---|---|---|
| `className` | `name`, `basedOn` | ✓ | ✓ | ✓ | ✓ | |
| `a1 + a2` | `width` | ✓ | ✓ | ✓ | ✓ | delí sa na polovice |
| `b1 + b2`, `b2` | `depth`, `offset` | ✓ | ✓ | ✓ | ✓ | `offset` = časť hĺbky pred panelom |
| `d`, `w` | `panelConnectionHole.depth` / `.width` | ✓ | ✓ | ✓ | ✓ | |
| `libInd`, `symbolID`, `hasSymbol`, `objectType` | `libraryPartName`, `invisible` | ✓ | ✓ | ✓ | ✓ | |
| `buildingMaterial` (→ `ac_CWFrameBuildMat`) | `buildingMaterialId` / `Name` | ✓ | ✓ | ✓ | ✓ | overené 2026-11-30: prejde |
| `material`, `useOwnMaterial` + GDL `bOverrideSurface`, `matFrame` | `surfaceId` / `surfaceName` | ✓ | ✓ | len API pole | ✓ | viditeľný je GDL parameter |
| GDL `ac_beamProfileID` | `profileId` / `profileName` | ✓ | ✓ | – (`notKept`) | `gdlParameters` | len objekt s týmto parametrom (`Profiled Frame`, v CZ knižnici pod lokalizovaným názvom → `libraryPartName`); API pole profilu neexistuje |
| ľubovoľný GDL parameter | `gdlParameters` | ✓ | ✓ | – (`notKept`) | `gdlParameters` | napr. `capSurf`, `ac_capProfileID`, `iCutTypeTop` |
| `angle`, `connPriority`, `cutLineType`, `cutLinePen`, `pen` | – | – | – | – | – | nepokryté |
| `classID`, `segmentID`, `cellID`, `begRel`, `endRel`, `begC`, `endC`, `orientation`, `joined…`, `assocCWPanelsNum`, `auxPanelDirsNum`, `contourID` | `classIndex`, `type`, `begCoordinate`, … (G) | – | `frames[].classIndex` / `className` | – | ✓ | výstupné / riadené rastrom |

## Raster a bunky (`API_CWSegmentPatternData`, `API_CWSegmentPatternCellData`)

| API | JSON | C | M | D | G |
|---|---|---|---|---|---|
| `pattern`, `nPattern`, `logic`, `gridOriginType`, `flexibleIDs` | `primaryPattern`, `secondaryPattern` (`sizes`, `logic`, `origin`, `flexibleIndices`) | ✓ | ✓ | ✓ | ✓ |
| `leftPanelID`, `rightPanelID` | `cells[].panelClassIndex` / `panelClassName`, `rightPanelClassIndex` / `rightPanelClassName` | ✓ | ✓ | ✓ | ✓ (index) |
| `leftFrameID`, `bottomFrameID` | `leftFrameClassIndex` / `…Name`, `bottomFrameClassIndex` / `…Name` | ✓ | ✓ | ✓ | ✓ |
| `crossingFrameType`, `crossingFrameID` | `crossingFrameType`, `crossingFrameClassIndex` / `…Name` | ✓ | ✓ | ✓ | ✓ |
| zmazaný panel / zlúčený rám | index `0` alebo meno `Deleted` / `Merged` | ✓ | ✓ | ✓ | ✓ |
| `nDivisions`, `infillPanelID`, `endWithID` | – | odvodené | odvodené | odvodené | – |

Ďalšie polia CW: `height` (C, M, G), `boundaryFramePosition` (C, M, D, G), `zCoordinate` / `floorIndex` / `coordinates` (C). Geometria existujúcej CW (referenčná čiara, päta) sa cez `ModifyCurtainWalls` nemení.

## Odpoveď – `curtainWall`

`CreateCurtainWalls.elements[i].curtainWall` a `ModifyCurtainWalls.results[i].curtainWall` (schéma `#/CurtainWallClassReport`): pre každú triedu požiadavky (`readBack: true` → všetky triedy CW) `name`, `classIndex`, `readBack` (API nastavenia prvého umiestneného podprvku), `frameCount` / `panelCount`, `notKept`, `subelementWrite` (`alreadySet`, `parameters`, `customized`, `failed`, `firstError`), `gdlParameters` (prečítané po zápise), s `listSubelements` aj `elements`. Všetko, čo sa nezachovalo, je aj vo `warnings`.

## Príklad – plášť z plného plechu, perforovaného plechu a skla

```json
{"curtainWallsData": [{
  "coordinates": [{"x": 0, "y": 0}, {"x": 3.0, "y": 0}],
  "zCoordinate": 8.034, "floorIndex": 2, "height": 3.333,
  "primaryPattern": {"sizes": [1.0, 1.0, 1.0], "logic": "FixedSizes", "origin": "StartWithPattern"},
  "secondaryPattern": {"sizes": [1.45, 1.883], "logic": "FixedSizes", "origin": "StartWithPattern"},
  "panelClasses": [
    {"name": "ET2 plech S plny", "thickness": 0.004,
     "buildingMaterialName": "BM ET2 Al plech bronz", "surfaceName": "ET2 Al bronz polomat (Dachau)"},
    {"name": "ET2 plech P perforovany", "thickness": 0.004,
     "buildingMaterialName": "BM ET2 Al plech bronz perforovany", "surfaceName": "ET2 Al bronz perforovaný (Dachau)"},
    {"name": "ET2 sklo cire", "thickness": 0.024,
     "buildingMaterialName": "Sklo", "surfaceName": "Sklo - číre rýchle"}],
  "frameClasses": [
    {"name": "ET2 spoj modulu", "width": 0.012, "depth": 0.06, "offset": 0.03, "surfaceName": "Kov - bronz"},
    {"name": "ET2 zub A (90)", "width": 0.012, "depth": 0.10, "offset": 0.10,
     "buildingMaterialName": "BM ET2 Al plech bronz", "surfaceName": "ET2 Al bronz polomat (Dachau)"}],
  "boundaryFrame": {"width": 0.03, "depth": 0.10, "offset": 0.05, "surfaceName": "Kov - bronz"},
  "cells": [
    {"columnIndex": 0, "rowIndex": 0, "panelClassName": "ET2 plech S plny", "leftFrameClassName": "ET2 spoj modulu", "bottomFrameClassName": "ET2 spoj modulu"},
    {"columnIndex": 1, "rowIndex": 0, "panelClassName": "ET2 plech S plny", "leftFrameClassName": "ET2 zub A (90)", "bottomFrameClassName": "ET2 spoj modulu"},
    {"columnIndex": 2, "rowIndex": 0, "panelClassName": "ET2 plech S plny", "leftFrameClassName": "ET2 zub A (90)", "bottomFrameClassName": "ET2 spoj modulu"},
    {"columnIndex": 0, "rowIndex": 1, "panelClassName": "ET2 plech P perforovany", "leftFrameClassName": "ET2 spoj modulu", "bottomFrameClassName": "ET2 spoj modulu"},
    {"columnIndex": 1, "rowIndex": 1, "panelClassName": "ET2 sklo cire", "leftFrameClassName": "ET2 zub A (90)", "bottomFrameClassName": "ET2 spoj modulu"},
    {"columnIndex": 2, "rowIndex": 1, "panelClassName": "ET2 plech P perforovany", "leftFrameClassName": "ET2 zub A (90)", "bottomFrameClassName": "ET2 spoj modulu"}]
}]}
```

Vlastný profil rámu: `{"name": "ET2 zub profil", "libraryPartName": "<lokalizovaný názov objektu Profiled Frame>", "profileName": "ET2 zub A"}`.

## Neoverené (prvý živý beh to ukáže v `out/cw_classes.json`)

| # | Otázka | Kde sa ukáže |
|---|---|---|
| 1 | Udrží člen triedy GDL parametre zapísané na podprvok (`parameters`), alebo treba `customized`? | `subelementWrite` v odpovedi |
| 2 | Prežije zápis ďalšiu regeneráciu CW (zmena rastra, presun na vrstvu – nález ADR-001: `SetDetailsOfElements` prestavia raster)? | zopakovať `GetGDLParametersOfElements` po zmene |
| 3 | Prejde nová trieda a jej API polia cez memo `ACAPI_Element_Create` (inak druhý zápis `classChange`)? | `classChange`, `notKept` |
| 4 | `height` v `ModifyCurtainWalls` (maska `height`) – mení výšku bez prestavby rastra? | `height`, `warnings` |
| 5 | Výkon: 2 otvorenia parametrov + 1 zmena na podprvok (stovky panelov = desiatky sekúnd, ODHAD) | čas volania |
| 6 | Trieda GDL parametrov v predvoľbách / favorite (`API_SubElement` `APISubElement_CWPanelClass`, `ACAPI_Element_CreateExt`) – nepoužité, sémantika `subIndex` nie je zdokumentovaná | – |
