# Výkresová dokumentácia cez API – Tapir 1.7.5 (2026-12-06)

Skupina príkazov „Documentation Settings Commands“ (`Sources/DocumentationSettingsCommands.cpp`,
tabuľky polí `Sources/DocumentationSettingsFields.hpp`, mechanizmus `Sources/StructFields.hpp`).
Jedna tabuľka na štruktúru API → Get vráti všetky polia, Set/Modify zapíše ktorékoľvek z nich,
JSON schéma sa generuje z tej istej tabuľky. Každý zápis sa číta späť: pole, ktoré ArchiCAD
nezobral, je v odpovedi v `notApplied` (žiadne tiché „úspešne“).

## Overenie v DevKite AC29 (29.3000)

| Potreba z RD Grinava | ACAPI v AC29 | Stav |
|---|---|---|
| ID rezu/pohľadu, názov | `API_SectionSegment.cutPlIdStr`, `cutPlName` cez `ACAPI_Element_ChangeExt` | **len pri vytvorení**: `CreateSections referenceId/name` alebo `SetCutPlaneDefaults` pred vytvorením. Na existujúcom reze AC29 ID ani názov nezmení `ChangeExt` ani `ChangeNavigatorItem` (overené naživo) → `ModifyCutPlanes` vráti `notApplied` + `hint` |
| Obsah značky (ID vs. odkaz na výkres / list) | `API_MarkerLinkDataType` (`referringLevel`, `referToDrawing`, `referredDrawing` = `drawingGuid` výkresu) | `ModifyCutPlanes settings.linkData` |
| Typ značky (knižničný prvok) a jej parametre | marker objekty `begMarkerId/midMarkerId/endMarkerId`, `shSymbolId`; zmena len cez `ChangeExt` so sub-elementom `APISubElement_MainMarker` / `SHMarker` / `CommonMarker` | `ModifyCutPlanes marker {libraryPartName, parameters}` |
| Prečo `GetMarkerParametersOfElements` na reze padal | príkaz bol napísaný len pre okná a dvere (nie chyba API) | rezy majú vlastný `GetCutPlaneDetails` |
| Prečo `RenameNavigatorItem newId` nemal účinok | `newId` bol naprogramovaný len pre layouty | doplnené: pre pohľady zapíše `uiId` + `customUiId` položky navigátora a výsledok overí; pri rezoch AC29 nové ID odmietne → vráti chybu (nie tichý úspech) |
| Presnosť kót | `API_DimensionPrefs` (`lenDecimals`, `showSmall5` = extra presnosť, `hide0Dec`) cez `ACAPI_ProjectSetting_Get/SetPreferences (APIPrefs_DimensionsID)`, štandardy `ACAPI_Navigator_DimStand_*` | `Get/SetDimensionPreferences`: čítanie funguje; **zápis nie** – AC29 uloží len index štandardu, hodnoty formátu ostanú (overené naživo) → presnosť kót cez API **NEDÁ SA** |
| Zaokrúhlenie na ľubovoľný krok (napr. 5 mm) | žiadne pole v `API_DimensionPrefs` | **NEDÁ SA** (len desatinné miesta + malá 5) |
| Vynášacie čiary pevnej dĺžky | `API_DimensionType.defWitnessForm/defWitnessVal`, `API_DimElem.witnessForm/witnessVal`; DevKit: `APIWtn_Large` = dĺžka, `APIWtn_Fix` = medzera | `ModifyDimensions`, `SetDimensionDefaults`; `Large` + `witnessValue` overené naživo (zápis aj spätné čítanie); vzhľad voči dialógu NEOVERENÝ |
| MVO: výplň a pero rezaných prvkov | `API_ModelViewOptions` v AC29 tieto polia **nemá** (len otvory, značky rezov, nosníky, strechy, stĺpy, dosky, CW, schodiská, zábradlia, GDL voľby) | **NEDÁ SA cez MVO**; pre rezy/pohľady sú perá rezu v `segment.sectPen/sectFillPen/sectFillBackgroundPen/useElemPens` |
| Nerezané plochy | v rezoch/pohľadoch `segment.modelUseUncutSurfFill/modelUncutSurfFillType/modelUncutSurfBackgroundPen` (+ distant area) | `ModifyCutPlanes`, `SetCutPlaneDefaults`; v pôdoryse **NEDÁ SA** |
| Zmena pomenovanej kombinácie MVO | API má len `ModelViewOptions_Get/Search`; zápis ide cez `ACAPI_Navigator_ChangeViewOptions` aktuálneho okna (s prepnutím na index) | `SetViewOptions` (prepnutie kombinácie podľa názvu overené; `sectionMarker` AC29 nezapíše, ostane `AsInSettings`); či sa zmení aj uložená kombinácia: **NEOVERENÉ**. `ModelViewOptions_Get` berie poradie 1..N a v `head.index` vracia index atribútu |
| Mierka výkresu | `API_DrawingType.ratio` (zapisovateľné), `drawingScale` = mierka zdroja (len čítanie) | `ModifyDrawings settings.scale` (menovateľ) → `ratio = 1/(scale·viewScale)` |
| Voľba „bez mierky“ | v `API_DrawingType` žiadne pole | **NEDÁ SA / NEOVERENÉ** (pri 3D výkrese čítať `viewScale`; ak je 0, `scale` sa nevypíše) |
| Ďalšie Drawing Settings | názov, číslovanie, uhol, kotva, farby, tabuľka pier, rám, titulok, aktualizácia | `ModifyDrawings`, `Set/GetDrawingDefaults` |
| Veľkosť 3D okna (= výrez 3D výkresu) | `API_3DWindowInfo.hSize/vSize`, zoom | `Get/Set3DWindowSettings` |
| 3D štýl: obloha, pozadie, kontúry, monochróm | `API_3DStyle` + `ACAPI_View_Get/Change/Create3DStyle`, `SetCurrent3DStyle` | `Get3DStyles`, `Set3DStyle` (zmena aj vytvorenie overené). `ACAPI_View_SetCurrent3DStyle` cez JSON príkaz **zhodí AC29** (ODB assert, overené 2×) → `makeCurrent` sa odmietne |
| Vyhladenie hrán (anti-aliasing) | nie je v `API_3DStyle` ani v `API_ImagingAndCalcPrefs` | **NEDÁ SA** |
| Rozlíšenie 3D výkresu | žiadne samostatné pole; výrez určuje veľkosť 3D okna, `API_DrawingType.rasterizeDPI` je len pre PDF zdroje | **NEDÁ SA** (len hSize/vSize) |

## Príkazy (21)

| Príkaz | Čo robí |
|---|---|
| `GetCutPlaneDetails {elements}` | všetky polia rezu/pohľadu/vnútorného pohľadu (`settings`, vrátane `segment` ~85 polí a `linkData`), `markers` (begin/middle/end/storyLevel/common: libPart + GDL parametre), `coordinates`, pri vnútornom pohľade `segments` |
| `ModifyCutPlanes {cutPlanes:[{elementId, settings?, segmentIndex?, marker?, storyLevelMarker?, commonMarker?}]}` | zápis ľubovoľných polí; značka: `libraryPartName` (typ) a `parameters [{name\|index, value}]`; odpoveď `elementId` (môže byť nový GUID) + `notApplied` |
| `GetCutPlaneDefaults {type}` / `SetCutPlaneDefaults {type, settings?, marker?, storyLevelMarker?, commonMarker?}` | predvoľby nástroja Section / Elevation / InteriorElevation vrátane predvolených značiek |
| `GetDimensionPreferences` / `SetDimensionPreferences {standardIndex\|standardName?, linear?, angle?, radial?, level?, elevation?, doorWindow?, sillHeight?, area?}` | formát kót (jednotka, `decimals`, `extraAccuracy`, `hideZeroDecimals`, …) a štandardy kót |
| `GetDimensionDetails {elements}` / `ModifyDimensions {dimensions:[{elementId, settings?, allDimElems?, dimElems?:[{index, changes}]}]}` | všetky polia kóty + každého bodu (vynášacia čiara, text) |
| `GetDimensionDefaults` / `SetDimensionDefaults {settings}` | predvoľby nástroja Kóta |
| `GetViewOptions` / `SetViewOptions {modelViewOptionsIndex\|Name?, modelViewOptions?, onScreenViewOptions?, gdlOptions?}` | MVO a on-screen voľby aktuálneho okna, GDL voľby s parametrami |
| `GetModelViewOptionsDetails` | všetky kombinácie MVO so všetkými poľami |
| `GetDrawingSettings {elements}` / `ModifyDrawings {drawings:[{elementId, settings}]}` | výkresy na layoutoch (hľadá vo všetkých layoutoch a master layoutoch); `settings.scale` = menovateľ |
| `GetDrawingDefaults` / `SetDrawingDefaults {settings}` | predvoľby nástroja Výkres (platia pre ďalšie `CreateDrawings`) |
| `Get3DWindowSettings` / `Set3DWindowSettings {hSize, vSize, …}` | veľkosť a zoom 3D okna |
| `Get3DStyles {names?}` / `Set3DStyle {name?, create?, makeCurrent?, settings}` | 3D štýly |

Enum hodnoty sú textové (napr. `horizontalRange: "Limited"`, `defaultWitnessForm: "Large"`,
`colorMode: "BlackAndWhite"`, `model: "Shading"`); povolené hodnoty sú v schéme príkazu
(`GenerateDocumentation`). Indexy atribútov (perá, čiary, výplne, vrstvy) sú celé čísla.

## Test

`private-tests/test_documentation_settings.py --port <prázdna inštancia> --cleanup` – len prázdny
projekt (bez názvu alebo „test“/„kopia“). Živý test 2026-12-08 (prázdny projekt zo šablóny AC29):
**51 PASS, 0 FAIL, 5 LIMIT** (ID existujúceho rezu, ID rezu cez navigátor, hodnoty štandardu kót,
vlastné hodnoty kót, MVO `sectionMarker`). Sondy: `private-tests/probe_documentation_settings.py`,
`private-tests/probe_3d_and_ids.py`.

Dokumentácia príkazov: `tools/generate_addon_docs.py` tieto schémy nevie interpretovať (skladajú sa
z tabuliek za behu), berie ich z `tools/runtime_schemas.json`. Po zmene tabuliek ho treba pregenerovať
príkazom `GenerateDocumentation` v ArchiCADe.

Návod pre skripty RD Grinava: `OneDrive/Projekty/JK Grinava/03_model/scripts/doc/NAVOD_tapir_1.7.5.md`.
