#include "ElementCreationCommands.hpp"
#include "ExtendedElementCommands.hpp"
#include "ObjectState.hpp"
#include "MigrationHelper.hpp"
#include "NotificationCommands.hpp"
#include "FavoritesCommands.hpp"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

CreateElementsCommandBase::CreateElementsCommandBase (const GS::String& commandNameIn, API_ElemTypeID elemTypeIDIn, const GS::String& arrayFieldNameIn)
    : CommandBase (CommonSchema::Used)
    , commandName (commandNameIn)
    , elemTypeID (elemTypeIDIn)
    , arrayFieldName (arrayFieldNameIn)
{
}

GS::String CreateElementsCommandBase::GetName () const
{
    return commandName;
}

GS::Optional<GS::UniString> CreateElementsCommandBase::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": [
            "elements"
        ]
    })";
}

GS::ObjectState	CreateElementsCommandBase::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> dataArray;
    parameters.Get (arrayFieldName, dataArray);

    GS::ObjectState response;
    const auto& elements = response.AddList<GS::ObjectState> ("elements");

    const GS::UniString elemTypeName = GetElementTypeNonLocalizedName (elemTypeID);
    const Stories stories = GetStories ();

    API_NotifyElementType notification = {};
    notification.notifID = APINotifyElement_BeginEvents;
    AddElementNotificationClientCommand::ElementEventHandlerProc (&notification);

    ACAPI_CallUndoableCommand ("Create " + elemTypeName, [&] () -> GSErrCode {
        API_Element element = {};
        API_ElementMemo memo = {};
        const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });

#ifdef ServerMainVers_2600
        element.header.type   = elemTypeID;
#else
        element.header.typeID = elemTypeID;
#endif
        GSErrCode err = ACAPI_Element_GetDefaults (&element, &memo);

        bool savedAutoTextFlag;
        ACAPI_AutoText_GetAutoTextFlag (&savedAutoTextFlag);
        bool setAutoTextFlag = false;
        ACAPI_AutoText_ChangeAutoTextFlag (&setAutoTextFlag);

        // Per-item "favoriteName" support. Favorites can only be applied through the
        // tool defaults, which are global and outlive the command, so the defaults are
        // snapshotted here and restored at the end - and also before any item that does
        // NOT name a favorite, otherwise it would silently inherit the favorite of the
        // item before it. Untouched (no allocation, no API traffic) when no item names
        // a favorite, which keeps the common path exactly as it was.
        const bool anyFavoriteName = [&] () {
            for (const GS::ObjectState& data : dataArray) {
                GS::UniString name;
                if (data.Get ("favoriteName", name) && !name.IsEmpty ()) {
                    return true;
                }
            }
            return false;
        } ();

        API_Element defaultsSnapshot = element;
        API_ElementMemo defaultsSnapshotMemo = {};
        // A Curtain Wall or Railing favorite also changes subelement defaults (ADR-001 R1), which
        // only the Ext functions read and write back. Opt-in per item (useExtDefaults, only in the
        // CreateCurtainWalls / CreateRailings schemas): NOT verified live, and
        // ACAPI_Element_GetDefaultsExt is not documented for the Railing.
        const bool extTool = HasExtToolDefaults (elemTypeID) && [&] () {
            for (const GS::ObjectState& data : dataArray) {
                bool useExt = false;
                if (data.Get ("useExtDefaults", useExt) && useExt) {
                    return true;
                }
            }
            return false;
        } ();
        GS::Array<API_SubElement> defaultsSnapshotSubElements;
        bool snapshotUsedExt = false;
        const GS::OnExit snapshotGuard ([&] () {
            if (anyFavoriteName) {
                ACAPI_DisposeElemMemoHdls (&defaultsSnapshotMemo);
                DisposeSubElements (defaultsSnapshotSubElements);
            }
        });
        if (anyFavoriteName) {
            if (extTool) {
                GetToolDefaultsWithSubElements (elemTypeID, defaultsSnapshot, defaultsSnapshotMemo, defaultsSnapshotSubElements, snapshotUsedExt, true, true);
            } else {
                ACAPI_Element_GetDefaults (&defaultsSnapshot, &defaultsSnapshotMemo);
            }
        }
        const auto restoreDefaultsSnapshot = [&] () {
            if (extTool) {
                GS::UniString path;
                ChangeToolDefaultsWithSubElements (defaultsSnapshot, defaultsSnapshotMemo, defaultsSnapshotSubElements, snapshotUsedExt, path);
                return;
            }
            API_Element restoreMask;
            ACAPI_ELEMENT_MASK_SETFULL (restoreMask);
            ACAPI_Element_ChangeDefaults (&defaultsSnapshot, &defaultsSnapshotMemo, &restoreMask);
        };
        bool favoriteApplied = false;

        for (const GS::ObjectState& data : dataArray) {
            bool itemUsesExt = false;
            data.Get ("useExtDefaults", itemUsesExt);
            itemUsesExt = itemUsesExt && extTool;
            if (anyFavoriteName) {
                GS::UniString favoriteName;
                const bool hasFavoriteName = data.Get ("favoriteName", favoriteName) && !favoriteName.IsEmpty ();
                if (hasFavoriteName) {
                    const GSErrCode favoriteErr = ApplyFavoriteToElementDefaults (favoriteName, elemTypeID, itemUsesExt);
                    if (favoriteErr != NoError) {
                        // Say which of the two usual causes it was: ApplyFavoriteToElementDefaults
                        // answers APIERR_REFUSEDPAR for a favorite of another element type, and
                        // passes on the ACAPI_Favorite_Get error when no favorite has this name
                        // (a typo, trailing space or different case in the name is the usual reason).
                        const GS::UniString reason = favoriteErr == APIERR_REFUSEDPAR
                            ? GS::UniString ("it is not a " + elemTypeName + " favorite")
                            : GS::UniString ("no favorite with this exact name was found");
                        elements (CreateErrorResponse (favoriteErr,
                            "Failed to apply favoriteName '" + favoriteName + "' to the " + elemTypeName + " defaults: " + reason + "."));
                        continue;
                    }
                    favoriteApplied = true;
                } else if (favoriteApplied) {
                    restoreDefaultsSnapshot ();
                    favoriteApplied = false;
                }
            }

            // Every item starts from the (favorite-applied or restored) tool defaults.
            // SetTypeSpecificParameters only writes the fields the item actually names,
            // so without this the previous item's values survive into this one: confirmed
            // live that CreateBeams with [{slantAngle: 0.3}, {}] slants BOTH beams, and
            // CreateWalls with [{arcAngle: 0.5}, {}] curves both walls.
            ACAPI_DisposeElemMemoHdls (&memo);
            memo = {};
            element = {};
#ifdef ServerMainVers_2600
            element.header.type   = elemTypeID;
#else
            element.header.typeID = elemTypeID;
#endif
            // With useExtDefaults the Curtain Wall defaults are read with the Ext call, which the
            // API documents for them (the plain one may leave out e.g. the surfaces of CW classes).
            // A Railing always keeps the plain read of Do_CreateRailing (API example).
            err = itemUsesExt && elemTypeID == API_CurtainWallID ? ACAPI_Element_GetDefaultsExt (&element, &memo, 0, nullptr) : APIERR_BADID;
            if (err != NoError) {
                ACAPI_DisposeElemMemoHdls (&memo);
                memo = {};
                element = {};
                SetElemHeadType (element.header, elemTypeID);
                err = ACAPI_Element_GetDefaults (&element, &memo);
            }
            if (err != NoError) {
                elements (CreateErrorResponse (err, "Failed to read the " + elemTypeName + " defaults."));
                continue;
            }

            auto os = SetTypeSpecificParameters (element, memo, stories, data);
            if (os.HasValue ()) {
                elements (*os);
                continue;
            }

            err = ACAPI_Element_Create (&element, &memo);
            if (err != NoError) {
                elements (CreateErrorResponse (err, "Failed to create new " + elemTypeName));
                continue;
            }

            os = ChangeAfterCreation (element, stories, data);
            if (os.HasValue ()) {
                elements (*os);
                continue;
            }

            notification = {};
            notification.notifID = APINotifyElement_New;
            notification.elemHead = element.header;
            AddElementNotificationClientCommand::ElementEventHandlerProc (&notification);

            GS::ObjectState createdElement = CreateElementIdObjectState (element.header.guid);
            AddWarningsToResult (createdElement, GetCreationWarnings (element, data));
            AddCreationDetails (createdElement, element, data);
            elements (createdElement);
        }

        // Leave the tool defaults as they were found: applying a favorite is a global
        // side effect that would otherwise change what the user's next manual placement
        // (or a later command) starts from.
        if (favoriteApplied) {
            restoreDefaultsSnapshot ();
        }

        ACAPI_AutoText_ChangeAutoTextFlag (&savedAutoTextFlag);

        return NoError;
    });

    notification = {};
    notification.notifID = APINotifyElement_EndEvents;
    AddElementNotificationClientCommand::ElementEventHandlerProc (&notification);

    return response;
}

CreateColumnsCommand::CreateColumnsCommand () :
    CreateElementsCommandBase ("CreateColumns", API_ColumnID, "columnsData")
{
}

GS::Optional<GS::UniString> CreateColumnsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "columnsData": {
                "type": "array",
                "description": "Array of data to create Columns.",
                "items": {
                    "type": "object",
                    "description": "The parameters of the new Column.",
                    "properties": {
                        "favoriteName": {
                            "type": "string",
                            "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                        },
                        "coordinates": {
                            "type": "object",
                            "description" : "3D coordinate.",
                            "properties" : {
                                "x": {
                                    "type": "number",
                                    "description" : "X value of the coordinate."
                                },
                                "y" : {
                                    "type": "number",
                                    "description" : "Y value of the coordinate."
                                },
                                "z" : {
                                    "type": "number",
                                    "description" : "Z value of the coordinate."
                                }
                            },
                            "additionalProperties": false,
                            "required" : [
                                "x",
                                "y",
                                "z"
                            ]
                        },
                        "height": {
                            "type": "number",
                            "description": "Optional column height.",
                            "exclusiveMinimum": 0.0
                        },
                        "axisRotationAngle": {
                            "type": "number",
                            "description": "Optional column rotation angle in radians."
                        },
                        "slantAngle": {
                            "type": "number",
                            "description": "Optional slant angle in radians. A non-zero value also makes the column slanted, unless isSlanted is given explicitly."
                        },
                        "isSlanted": {
                            "type": "boolean",
                            "description": "Optional explicit slanted state. By default it is derived from slantAngle."
                        },
                        "slantDirectionAngle": {
                            "type": "number",
                            "description": "Optional rotation angle of the slanted column on the horizontal plane in radians."
                        },
                        "width": {
                            "type": "number",
                            "description": "Cross section width of the column. Applied to all segments.",
                            "exclusiveMinimum": 0.0
                        },
                        "depth": {
                            "type": "number",
                            "description": "Cross section depth (height) of the column. Applied to all segments. Only effective for rectangular columns.",
                            "exclusiveMinimum": 0.0
                        },
                        "coreAnchor": {
                            "$ref": "#/ColumnCoreAnchor"
                        },
                        "circleBased": {
                            "type": "boolean",
                            "description": "True for a round column cross section, false for rectangular. Ignored if profileId is also given. Applied to all segments."
                        },
                        "isWidthAndHeightLinked": {
                            "type": "boolean",
                            "description": "When true (the default), Archicad keeps width and depth equal and setting one changes the other - set to false to give width/depth independent values. Applied to all segments."
                        },
                        "buildingMaterialId": {
                            "$ref": "#/AttributeId",
                            "description": "Cross section building material (round or rectangular, per circleBased). Applied to all segments."
                        },
                        "profileId": {
                            "$ref": "#/AttributeId",
                            "description": "Switches the cross section to this custom extruded profile (circleBased becomes false). Applied to all segments."
                        },
                        "floorIndex": {
                            "type": "integer",
                            "description": "Optional floor index. If omitted, derived from the coordinate's z value."
                        }
                    },
                    "additionalProperties": false,
                    "required" : [
                        "coordinates"
                    ]
                }
            }
        },
        "additionalProperties": false,
        "required": [
            "columnsData"
        ]
    })";
}

GS::Optional<GS::ObjectState> CreateColumnsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    GS::ObjectState coordinates;
    parameters.Get ("coordinates", coordinates);
    API_Coord3D apiCoordinate = Get3DCoordinateFromObjectState (coordinates);

    const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", apiCoordinate.z, stories);
    element.header.floorInd = floorIndexAndOffset.first;
    element.column.bottomOffset = floorIndexAndOffset.second;
    element.column.origoPos.x = apiCoordinate.x;
    element.column.origoPos.y = apiCoordinate.y;
    if (parameters.Get ("height", element.column.height)) {
        element.column.relativeTopStory = 0;
    }
    parameters.Get ("axisRotationAngle", element.column.axisRotationAngle);

    GS::UniString coreAnchor;
    if (parameters.Get ("coreAnchor", coreAnchor)) {
        element.column.coreAnchor = ParseAnchorPointString (coreAnchor);
    }

    // Same rule as CreateBeams and SetDetailsOfElements: without isSlanted the column is created
    // vertical and the angle is discarded.
    double slantAngle = 0.0;
    if (parameters.Get ("slantAngle", slantAngle)) {
        element.column.slantAngle = slantAngle;
        element.column.isSlanted = (slantAngle != 0.0);
    }
    bool isSlanted = false;
    if (parameters.Get ("isSlanted", isSlanted)) {
        element.column.isSlanted = isSlanted;
    }
    double slantDirectionAngle = 0.0;
    if (parameters.Get ("slantDirectionAngle", slantDirectionAngle)) {
        element.column.slantDirectionAngle = slantDirectionAngle;
    }

    double width = 0.0;
    double depth = 0.0;
    bool hasWidth = parameters.Get ("width", width);
    bool hasDepth = parameters.Get ("depth", depth);

    bool circleBased = false;
    const bool hasCircleBased = parameters.Get ("circleBased", circleBased);
    bool isWidthAndHeightLinked = false;
    const bool hasIsWidthAndHeightLinked = parameters.Get ("isWidthAndHeightLinked", isWidthAndHeightLinked);
    const GS::ObjectState* buildingMaterialIdOs = parameters.Get ("buildingMaterialId");
    const GS::ObjectState* profileIdOs = parameters.Get ("profileId");

    if ((hasWidth || hasDepth || hasCircleBased || hasIsWidthAndHeightLinked || buildingMaterialIdOs != nullptr || profileIdOs != nullptr) && memo.columnSegments != nullptr) {
        GSSize nSegments = BMGetPtrSize (reinterpret_cast<GSPtr>(memo.columnSegments)) / sizeof (API_ColumnSegmentType);
        for (GSSize i = 0; i < nSegments; ++i) {
            API_AssemblySegmentData& segment = memo.columnSegments[i].assemblySegmentData;
            if (hasIsWidthAndHeightLinked) {
                segment.isWidthAndHeightLinked = isWidthAndHeightLinked;
            }
            if (hasWidth) {
                segment.nominalWidth = width;
            }
            if (hasDepth) {
                segment.nominalHeight = depth;
            }
            if (hasCircleBased) {
                segment.circleBased = circleBased;
            }
            if (profileIdOs != nullptr) {
                segment.modelElemStructureType = API_ProfileStructure;
                segment.profileAttr = GetAttributeIndexFromGuid (API_ProfileID, GetGuidFromObjectState (*profileIdOs));
                segment.circleBased = false;
            } else if (buildingMaterialIdOs != nullptr) {
                segment.modelElemStructureType = API_BasicStructure;
                segment.buildingMaterial = GetAttributeIndexFromGuid (API_BuildingMaterialID, GetGuidFromObjectState (*buildingMaterialIdOs));
            }
        }
    }

    return {};
}

CreateSlabsCommand::CreateSlabsCommand () :
    CreateElementsCommandBase ("CreateSlabs", API_SlabID, "slabsData")
{
}

GS::Optional<GS::UniString> CreateSlabsCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "slabsData": {
            "type": "array",
            "description": "Array of data to create Slabs.",
            "items": {
                "type": "object",
                "description" : "The parameters of the new Slab.",
                "properties" : {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "level": {
                        "type": "number",
                        "description" : "The Z coordinate value of the reference line of the slab."	
                    },
                    "thickness": {
                        "type": "number",
                        "description": "Optional slab thickness. Only takes effect on a Basic (homogeneous) slab - a Composite slab takes its thickness from the composite attribute. Without structureType, buildingMaterialId or compositeId the new slab keeps the structure of the slab tool default (or the favorite), which may be a composite; send structureType 'Basic' for the thickness to apply.",
                        "exclusiveMinimum": 0.0
                    },
                    "structureType": {
                        "$ref": "#/SlabStructureType",
                        "description": "Optional structure of the slab. If omitted, derived from buildingMaterialId or compositeId when one is given, otherwise the slab tool default (or the favorite) is kept."
                    },
                    "buildingMaterialId": {
                        "$ref": "#/AttributeId",
                        "description": "Building material of a Basic slab. Cannot be combined with compositeId."
                    },
                    "compositeId": {
                        "$ref": "#/AttributeId",
                        "description": "Composite attribute of a Composite slab. Cannot be combined with buildingMaterialId."
                    },
                    "referencePlaneLocation": {
                        "$ref": "#/SlabReferencePlaneLocation",
                        "description": "For a basic (homogeneous) slab only 'Top' or 'Bottom' are valid."
                    },
                    "polygonCoordinates": { 
                        "type": "array",
                        "description": "The 2D coordinates of the edge of the slab.",
                        "items": {
                            "$ref": "#/Coordinate2D"
                        },
                        "minItems": 3
                    },
                    "polygonArcs": {
                        "type": "array",
                        "description": "Polygon outline arcs of the slab.",
                        "items": {
                            "$ref": "#/PolyArc"
                        }
                    },
                    "holes" : {
                        "$ref": "#/Holes2D"
                    },
                    "floorIndex": {
                        "type": "integer",
                        "description": "Optional floor index. If omitted, derived from level."
                    }
                },
                "additionalProperties": false,
                "required" : [
                    "level",
                    "polygonCoordinates"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "slabsData"
    ]
})";
}

GS::Array<API_PolyArc> GetPolyArcs (const GS::Array<GS::ObjectState>& arcs, Int32 iStart)
{
    GS::Array<API_PolyArc> polyArcs;
    for (const GS::ObjectState& arc : arcs) {
        API_PolyArc polyArc = {};
        if (arc.Get ("begIndex", polyArc.begIndex) &&
            arc.Get ("endIndex", polyArc.endIndex) &&
            arc.Get ("arcAngle", polyArc.arcAngle)) {
            polyArc.begIndex += iStart;
            polyArc.endIndex += iStart;
            polyArcs.Push (polyArc);
        }
    }
    return polyArcs;
}

void AddPolyToMemo (const GS::Array<GS::ObjectState>& coords,
                           const GS::Array<GS::ObjectState>& arcs,
                           Int32&                            iCoord,
                           Int32&                            iArc,
                           Int32&                            iPends,
                           API_ElementMemo&                  memo,
                           const API_EdgeTrimID*             edgeTrimSideType,
                           const API_OverriddenAttribute*    sideMat,
                           bool                              processVertexIDs)
{
    Int32 iStart = iCoord;
    for (const GS::ObjectState& coord : coords) {
        (*memo.coords)[iCoord] = Get2DCoordinateFromObjectState (coord);
        if (edgeTrimSideType != nullptr) {
            (*memo.edgeTrims)[iCoord].sideType = *edgeTrimSideType;
        }
        if (sideMat != nullptr) {
            memo.sideMaterials[iCoord] = *sideMat;
        }
        if (memo.meshPolyZ != nullptr) {
            coord.Get ("z", (*memo.meshPolyZ)[iCoord]);
        }
        if (processVertexIDs && memo.vertexIDs != nullptr) {
            (*memo.vertexIDs)[iCoord] = (UInt32)iCoord;
        }
        ++iCoord;
    }
    (*memo.coords)[iCoord] = (*memo.coords)[iStart];
    if (memo.meshPolyZ != nullptr) {
        (*memo.meshPolyZ)[iCoord] = (*memo.meshPolyZ)[iStart];
    }
    if (processVertexIDs && memo.vertexIDs != nullptr) {
        (*memo.vertexIDs)[iCoord] = (*memo.vertexIDs)[iStart];
    }
    (*memo.pends)[iPends++] = iCoord;
    if (edgeTrimSideType != nullptr) {
        (*memo.edgeTrims)[iCoord].sideType = (*memo.edgeTrims)[iStart].sideType;
        (*memo.edgeTrims)[iCoord].sideAngle = (*memo.edgeTrims)[iStart].sideAngle;
    }
    if (sideMat != nullptr) {
        memo.sideMaterials[iCoord] = memo.sideMaterials[iStart];
    }
    ++iCoord;

    const GS::Array<API_PolyArc> polyArcs = GetPolyArcs (arcs, iStart);
    for (const API_PolyArc& a : polyArcs) {
        (*memo.parcs)[iArc++] = a;
    }
}

GS::Optional<GS::ObjectState> CreateSlabsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    double inputLevel = 0.0;
    parameters.Get ("level", inputLevel);
    const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", inputLevel, stories);
    element.header.floorInd = floorIndexAndOffset.first;
    element.slab.level = floorIndexAndOffset.second;
    parameters.Get ("thickness", element.slab.thickness);

    bool structureChanged = false;
    auto structureError = ApplySlabStructure (element, nullptr, parameters, structureChanged);
    if (structureError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, structureError.Get ());
    }

    GS::UniString referencePlaneLocation;
    if (parameters.Get ("referencePlaneLocation", referencePlaneLocation)) {
        if (referencePlaneLocation == "Top") {
            element.slab.referencePlaneLocation = APISlabRefPlane_Top;
        } else if (referencePlaneLocation == "CoreTop") {
            element.slab.referencePlaneLocation = APISlabRefPlane_CoreTop;
        } else if (referencePlaneLocation == "CoreBottom") {
            element.slab.referencePlaneLocation = APISlabRefPlane_CoreBottom;
        } else if (referencePlaneLocation == "Bottom") {
            element.slab.referencePlaneLocation = APISlabRefPlane_Bottom;
        }
    }

    GS::Array<GS::ObjectState> polygonCoordinates;
    GS::Array<GS::ObjectState> polygonArcs;
    GS::Array<GS::ObjectState> holes;
    parameters.Get ("polygonCoordinates", polygonCoordinates);
    parameters.Get ("polygonArcs", polygonArcs);
    parameters.Get ("holes", holes);

    auto slabMemoError = BuildSlabMemoFromGeometry (element, memo, polygonCoordinates, polygonArcs, holes);
    if (slabMemoError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, "Invalid slab geometry: " + slabMemoError.Get ());
    }

    return {};
}

CreateZonesCommand::CreateZonesCommand () :
    CreateElementsCommandBase ("CreateZones", API_ZoneID, "zonesData")
{
}

// An automatic zone - one placed by geometry.referencePosition - is found around its
// reference point on the story that is ACTIVE in the floor plan, not on the story its
// floorIndex names: with any other story active ACAPI_Element_Create answers APIERR_GENERAL
// ("Failed to create new Zone"), and the very same call succeeds once that story is
// activated with ChangeWindow (#853). A manual zone is created on its floorIndex from
// any story.
//
// So the items whose automatic zone names a story other than the active one are created
// with that story made active (APIStory_GoTo, which is what ChangeWindow and SetStories
// use), and the previously active story is put back afterwards. The story is switched
// outside the undoable command, as those two commands do, so the items are created in
// groups of one story each - one undoable command per group - and the responses are put
// back in the order of the request. A call with no such item runs exactly as before.
GS::ObjectState CreateZonesCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& processControl) const
{
    GS::Array<GS::ObjectState> zonesData;
    parameters.Get (arrayFieldName, zonesData);

    API_StoryInfo storyInfo = {};
    const GSErrCode storyErr = ACAPI_ProjectSetting_GetStorySettings (&storyInfo);
    BMKillHandle (reinterpret_cast<GSHandle*> (&storyInfo.data));
    if (storyErr != NoError) {
        return CreateElementsCommandBase::Execute (parameters, processControl);
    }
    const short originalActStory = storyInfo.actStory;

    // The story each item needs active: its floorIndex for an automatic zone, the active
    // story for everything else (a manual zone, or an automatic one without floorIndex,
    // which stays on the story of the Zone tool defaults).
    std::vector<short> itemStories;
    std::vector<short> storiesInOrder;
    itemStories.reserve (zonesData.GetSize ());
    for (const GS::ObjectState& data : zonesData) {
        short story = originalActStory;
        const GS::ObjectState* geometry = data.Get ("geometry");
        if (geometry != nullptr && geometry->Get ("referencePosition") != nullptr) {
            data.Get ("floorIndex", story);
        }
        itemStories.push_back (story);
        if (std::find (storiesInOrder.begin (), storiesInOrder.end (), story) == storiesInOrder.end ()) {
            storiesInOrder.push_back (story);
        }
    }

    const bool needsStorySwitch = std::any_of (itemStories.begin (), itemStories.end (),
        [&] (short story) { return story != originalActStory; });
    if (!needsStorySwitch) {
        return CreateElementsCommandBase::Execute (parameters, processControl);
    }

    short activeStory = originalActStory;
    const GS::OnExit restoreActiveStory ([&] () {
        if (activeStory != originalActStory) {
            API_StoryCmdType storyCmd = {};
            storyCmd.action = APIStory_GoTo;
            storyCmd.index  = originalActStory;
            ACAPI_ProjectSetting_ChangeStorySettings (&storyCmd);
        }
    });

    std::vector<GS::ObjectState> results (zonesData.GetSize ());
    for (const short story : storiesInOrder) {
        GS::ObjectState groupParameters;
        const auto& groupItems = groupParameters.AddList<GS::ObjectState> ("zonesData");
        std::vector<size_t> groupIndices;
        for (size_t i = 0; i < itemStories.size (); ++i) {
            if (itemStories[i] == story) {
                groupItems (zonesData[static_cast<GS::UIndex> (i)]);
                groupIndices.push_back (i);
            }
        }

        if (story != activeStory) {
            API_StoryCmdType storyCmd = {};
            storyCmd.action = APIStory_GoTo;
            storyCmd.index  = story;
            const GSErrCode err = ACAPI_ProjectSetting_ChangeStorySettings (&storyCmd);
            if (err != NoError) {
                // Archicad would answer the create with the bare "Failed to create new Zone"
                // of the issue; say what it actually needs instead.
                const GS::UniString message = GS::UniString::Printf (
                    "Failed to activate story %d in the floor plan, where an automatic zone is found around its referencePosition; "
                    "see GetStories for the valid story indices, or activate the story with ChangeWindow first.",
                    static_cast<int> (story));
                for (const size_t i : groupIndices) {
                    results[i] = CreateErrorResponse (err, message);
                }
                continue;
            }
            activeStory = story;
        }

        const GS::ObjectState groupResponse = CreateElementsCommandBase::Execute (groupParameters, processControl);
        GS::Array<GS::ObjectState> groupElements;
        groupResponse.Get ("elements", groupElements);
        for (size_t k = 0; k < groupIndices.size (); ++k) {
            results[groupIndices[k]] = k < groupElements.GetSize ()
                ? groupElements[static_cast<GS::UIndex> (k)]
                : CreateErrorResponse (APIERR_GENERAL, "Failed to create new Zone");
        }
    }

    GS::ObjectState response;
    const auto& elements = response.AddList<GS::ObjectState> ("elements");
    for (const GS::ObjectState& result : results) {
        elements (result);
    }
    return response;
}

GS::Optional<GS::UniString> CreateZonesCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "zonesData": {
            "type": "array",
            "description": "Array of data to create Zones.",
            "items": {
                "type": "object",
                "description" : "The parameters of the new Zone.",
                "properties" : {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorIndex": {
                        "type": "number",
                        "description" : "Optional story index of the new zone. An automatic zone (geometry.referencePosition) is found around its reference point on this story, which is made active in the floor plan while the zone is created; the previously active story is restored afterwards."
                    },
                    "name": {
                        "type": "string",
                        "description" : "Name of the zone."
                    },
                    "numberStr": {
                        "type": "string",
                        "description" : "Zone number."	
                    },
                    "categoryAttributeId": {
                        "$ref": "#/AttributeId",
                        "description" : "The identifier of the zone category attribute."	
                    },
                    "stampPosition": {
                        "$ref": "#/Coordinate2D",
                        "description" : "Position of the origin of the zone stamp."
                    },
                    "stampAngle": {
                        "type": "number",
                        "description" : "Optional zone stamp rotation angle in radians."
                    },
                    "fixedStampAngle": {
                        "type": "boolean",
                        "description" : "If true, the zone stamp angle remains fixed when the element is rotated."
                    },
                    "geometry": {
                        "$ref": "#/ZoneCreationGeometry"
                    }
                },
                "additionalProperties": false,
                "required": [
                    "name",
                    "numberStr",
                    "geometry"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "zonesData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateZonesCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorIndex", element.header.floorInd);

    const API_Guid categoryAttrGuid = GetGuidFromArrayItem ("categoryAttributeId", parameters);
    if (categoryAttrGuid != APINULLGuid) {
        element.zone.catInd = GetAttributeIndexFromGuid (API_ZoneCatID, categoryAttrGuid);
    }

    if (!SetUCharProperty (&parameters, "name", element.zone.roomName)) {
        return CreateErrorResponse (APIERR_BADPARS, "Invalid or missing name parameter.");
    }

    if (!SetUCharProperty (&parameters, "numberStr", element.zone.roomNoStr)) {
        return CreateErrorResponse (APIERR_BADPARS, "Invalid or missing numberStr parameter.");
    }

    GS::ObjectState geometry;
    if (!parameters.Get ("geometry", geometry)) {
        return CreateErrorResponse (APIERR_BADPARS, "geometry parameter is missing.");
    }

    GS::ObjectState stampPosition;
    parameters.Get ("stampPosition", stampPosition);
    parameters.Get ("stampAngle", element.zone.stampAngle);

    bool fixedAngle = false;
    parameters.Get ("fixedStampAngle", fixedAngle);
    element.zone.fixedAngle = fixedAngle;

    GS::ObjectState referencePosition;
    if (geometry.Get ("referencePosition", referencePosition)) {
        element.zone.manual = false;

        element.zone.refPos = Get2DCoordinateFromObjectState (referencePosition);

        element.zone.pos = stampPosition.IsEmpty() ? element.zone.refPos : Get2DCoordinateFromObjectState (stampPosition);
    } else {
        element.zone.manual = true;

        GS::Array<GS::ObjectState> polygonCoordinates;
        GS::Array<GS::ObjectState> polygonArcs;
        GS::Array<GS::ObjectState> holes;
        if (!geometry.Get ("polygonCoordinates", polygonCoordinates)) {
            return CreateErrorResponse (APIERR_BADPARS, "polygonCoordinates parameter is missing in geometry.");
        }

        geometry.Get ("polygonArcs", polygonArcs);
        geometry.Get ("holes", holes);
        if (polygonCoordinates.GetSize () < 3) {
            return CreateErrorResponse (APIERR_BADPARS, "'polygonCoordinates' must contain at least 3 coordinates.");
        }
        if (IsSame2DCoordinate (polygonCoordinates.GetFirst (), polygonCoordinates.GetLast ())) {
            polygonCoordinates.Pop ();
        }
        auto holesError = ValidateHoles (holes);
        if (holesError.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, holesError.Get ());
        }
        element.zone.poly.nCoords	= polygonCoordinates.GetSize() + 1;
        element.zone.poly.nSubPolys	= 1;
        element.zone.poly.nArcs		= polygonArcs.GetSize ();

        for (const GS::ObjectState& hole : holes) {
            GS::Array<GS::ObjectState> holePolygonOutline;
            GS::Array<GS::ObjectState> holePolygonArcs;
            if (GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs)) {
                element.zone.poly.nCoords += holePolygonOutline.GetSize () + 1;
                ++element.zone.poly.nSubPolys;
                element.zone.poly.nArcs += holePolygonArcs.GetSize ();
            }
        }

        memo.coords = reinterpret_cast<API_Coord**> (BMAllocateHandle ((element.zone.poly.nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
        memo.pends = reinterpret_cast<Int32**> (BMAllocateHandle ((element.zone.poly.nSubPolys + 1) * sizeof (Int32), ALLOCATE_CLEAR, 0));
        memo.parcs = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (element.zone.poly.nArcs * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0));

        Int32 iCoord = 1;
        Int32 iArc = 0;
        Int32 iPends = 1;
        AddPolyToMemo(polygonCoordinates,
                      polygonArcs,
                      iCoord,
                      iArc,
                      iPends,
                      memo);

        for (const GS::ObjectState& hole : holes) {
            GS::Array<GS::ObjectState> holePolygonOutline;
            GS::Array<GS::ObjectState> holePolygonArcs;
            if (GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs)) {
                AddPolyToMemo (holePolygonOutline,
                              holePolygonArcs,
                              iCoord,
                              iArc,
                              iPends,
                              memo);
            }
        }

        element.zone.pos = stampPosition.IsEmpty() ? (*memo.coords)[1] : Get2DCoordinateFromObjectState (stampPosition);
    }

    return {};
}

// Shared "line-family settings" properties for Line/PolyLine/Arc/Circle/Spline creation
// (API_LineType/API_PolyLineType/API_ArcType/API_SplineType all share this exact shape).
// NOTE: no penWeight field here - confirmed live that a raw penWeight override does not
// reliably take visible effect in Archicad; assign a linePenIndex whose pen already has the
// desired weight in the project's pen table instead.
static const char* LineFamilySettingsSchemaProperties = R"(
                    "roomSeparator": {
                        "type": "boolean",
                        "description": "Is this a zone boundary line? Optional, defaults to false."
                    },
                    "linePenIndex": {
                        "type": "integer",
                        "description": "Optional pen index. By default the current pen is used."
                    },
                    "lineTypeId": {
                        "$ref": "#/AttributeId",
                        "description": "Optional line type attribute. By default the current line type is used."
                    })";

static void SetLineFamilySettingsParameters (const GS::ObjectState& parameters, API_ExtendedPenType& linePen, API_AttributeIndex& ltypeInd, bool& roomSeparator)
{
    short penIndex = 0;
    if (parameters.Get ("linePenIndex", penIndex)) {
        linePen.penIndex = penIndex;
        linePen.colorOverridePenIndex = 0;
    }
    const GS::ObjectState* lineTypeId = parameters.Get ("lineTypeId");
    if (lineTypeId != nullptr) {
        ltypeInd = GetAttributeIndexFromGuid (API_LinetypeID, GetGuidFromObjectState (*lineTypeId));
    }
    parameters.Get ("roomSeparator", roomSeparator);
}

CreatePolylinesCommand::CreatePolylinesCommand () :
    CreateElementsCommandBase ("CreatePolylines", API_PolyLineID, "polylinesData")
{
}

GS::Optional<GS::UniString> CreatePolylinesCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "polylinesData": {
            "type": "array",
            "description": "Array of data to create Polylines.",
            "items": {
                "type": "object",
                "description" : "The parameters of the new Polyline.",
                "properties" : {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorInd": {
                        "type": "number",
                        "description" : "The identifier of the floor. Optional parameter, by default the current floor is used."	
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description" : "Layer attribute index to place the polyline on. Optional parameter, by default the current layer is used."
                    },
                    "linePenIndex": {
                        "type": "integer",
                        "description" : "Pen index of the polyline contour. Optional parameter, by default the current pen is used."
                    },
                    "lineTypeIndex": {
                        "type": "integer",
                        "description" : "Line type attribute index of the polyline contour. Optional parameter, by default the current line type is used."
                    },
                    "penWeightMm": {
                        "type": "number",
                        "description" : "Optional pen weight override in mm."
                    },
                    "roomSeparator": {
                        "type": "boolean",
                        "description": "Is this a zone boundary line? Optional, defaults to false."
                    },
                    "coordinates": {
                        "type": "array",
                        "description": "The 2D coordinates of the polyline.",
                        "items": {
                            "$ref": "#/Coordinate2D"
                        },
                        "minItems": 2
                    },
                    "arcs": { 
                        "type": "array",
                        "description": "The arcs of the polyline.",
                        "items": {
                            "$ref": "#/PolyArc"
                        }
                    }
                },
                "additionalProperties": false,
                "required" : [
                    "coordinates"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "polylinesData"
    ]
})";
}

static void AddPolyToMemo (const GS::Array<GS::ObjectState>& coordinates,
                           const GS::Array<GS::ObjectState>& arcs,
                           API_Polygon&                      poly,
                           API_ElementMemo& 				 memo)
{
    const GS::Array<API_PolyArc> polyArcs = GetPolyArcs (arcs, 1);
    poly.nCoords	= coordinates.GetSize();
    poly.nSubPolys	= 1;
    poly.nArcs		= polyArcs.GetSize ();

    memo.coords = reinterpret_cast<API_Coord**> (BMAllocateHandle ((poly.nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    memo.pends = reinterpret_cast<Int32**> (BMAllocateHandle ((poly.nSubPolys + 1) * sizeof (Int32), ALLOCATE_CLEAR, 0));
    memo.parcs = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (poly.nArcs * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0));

    Int32 iCoord = 0;
    for (const GS::ObjectState& c : coordinates) {
        (*memo.coords)[++iCoord] = Get2DCoordinateFromObjectState (c);
    }
    (*memo.pends)[1] = iCoord;

    Int32 iArc = 0;
    for (const API_PolyArc& a : polyArcs) {
        (*memo.parcs)[iArc++] = a;
    }
}

GS::Optional<GS::ObjectState> CreatePolylinesCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories&, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorInd", element.header.floorInd);

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    short linePenIndex = 0;
    if (parameters.Get ("linePenIndex", linePenIndex) && linePenIndex > 0) {
        element.polyLine.linePen.penIndex = linePenIndex;
        element.polyLine.linePen.colorOverridePenIndex = 0;
    }

    Int32 lineTypeIndex = 0;
    if (parameters.Get ("lineTypeIndex", lineTypeIndex) && lineTypeIndex > 0) {
        element.polyLine.ltypeInd = ACAPI_CreateAttributeIndex (lineTypeIndex);
    }

    double penWeightMm = API_DefPenWeigth;
    if (parameters.Get ("penWeightMm", penWeightMm)) {
        element.polyLine.penWeight = penWeightMm;
    }

    parameters.Get ("roomSeparator", element.polyLine.roomSeparator);

    GS::Array<GS::ObjectState> coordinates;
    GS::Array<GS::ObjectState> arcs;
    parameters.Get ("coordinates", coordinates);
    parameters.Get ("arcs", arcs);

    AddPolyToMemo(coordinates,
                  arcs,
                  element.polyLine.poly,
                  memo);

    return {};
}

CreateLineElementsCommand::CreateLineElementsCommand () :
    CreateElementsCommandBase ("CreateLineElements", API_LineID, "linesData")
{
}

GS::Optional<GS::UniString> CreateLineElementsCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
    "type": "object",
    "properties": {
        "linesData": {
            "type": "array",
            "description": "Array of data to create Lines.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Line.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorInd": {
                        "type": "number",
                        "description": "The identifier of the floor. Optional parameter, by default the current floor is used."
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Layer attribute index to place the line on. Optional parameter, by default the current layer is used."
                    },
                    "begCoordinate": {
                        "$ref": "#/Coordinate2D"
                    },
                    "endCoordinate": {
                        "$ref": "#/Coordinate2D"
                    },)") + LineFamilySettingsSchemaProperties + R"(
                },
                "additionalProperties": false,
                "required": [
                    "begCoordinate",
                    "endCoordinate"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "linesData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateLineElementsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& /*memo*/, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorInd", element.header.floorInd);

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    GS::ObjectState begCoordinate;
    parameters.Get ("begCoordinate", begCoordinate);
    element.line.begC = Get2DCoordinateFromObjectState (begCoordinate);

    GS::ObjectState endCoordinate;
    parameters.Get ("endCoordinate", endCoordinate);
    element.line.endC = Get2DCoordinateFromObjectState (endCoordinate);

    SetLineFamilySettingsParameters (parameters, element.line.linePen, element.line.ltypeInd, element.line.roomSeparator);

    return {};
}

CreateArcsCommand::CreateArcsCommand () :
    CreateElementsCommandBase ("CreateArcs", API_ArcID, "arcsData")
{
}

GS::Optional<GS::UniString> CreateArcsCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
    "type": "object",
    "properties": {
        "arcsData": {
            "type": "array",
            "description": "Array of data to create Arcs.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Arc.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorInd": {
                        "type": "number",
                        "description": "The identifier of the floor. Optional parameter, by default the current floor is used."
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Layer attribute index to place the arc on. Optional parameter, by default the current layer is used."
                    },
                    "origin": {
                        "$ref": "#/Coordinate2D"
                    },
                    "radius": {
                        "type": "number"
                    },
                    "begAngle": {
                        "type": "number",
                        "description": "Beginning angle of the arc in radians."
                    },
                    "endAngle": {
                        "type": "number",
                        "description": "End angle of the arc in radians."
                    },)") + LineFamilySettingsSchemaProperties + R"(
                },
                "additionalProperties": false,
                "required": [
                    "origin",
                    "radius",
                    "begAngle",
                    "endAngle"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "arcsData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateArcsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& /*memo*/, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorInd", element.header.floorInd);

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    GS::ObjectState origin;
    parameters.Get ("origin", origin);
    element.arc.origC = Get2DCoordinateFromObjectState (origin);

    parameters.Get ("radius", element.arc.r);
    element.arc.angle = 0.0;
    element.arc.ratio = 1.0;
    parameters.Get ("begAngle", element.arc.begAng);
    parameters.Get ("endAngle", element.arc.endAng);

    SetLineFamilySettingsParameters (parameters, element.arc.linePen, element.arc.ltypeInd, element.arc.roomSeparator);

    return {};
}

CreateCirclesCommand::CreateCirclesCommand () :
    CreateElementsCommandBase ("CreateCircles", API_CircleID, "circlesData")
{
}

GS::Optional<GS::UniString> CreateCirclesCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
    "type": "object",
    "properties": {
        "circlesData": {
            "type": "array",
            "description": "Array of data to create Circles.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Circle.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorInd": {
                        "type": "number",
                        "description": "The identifier of the floor. Optional parameter, by default the current floor is used."
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Layer attribute index to place the circle on. Optional parameter, by default the current layer is used."
                    },
                    "origin": {
                        "$ref": "#/Coordinate2D"
                    },
                    "radius": {
                        "type": "number"
                    },)") + LineFamilySettingsSchemaProperties + R"(
                },
                "additionalProperties": false,
                "required": [
                    "origin",
                    "radius"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "circlesData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateCirclesCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& /*memo*/, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorInd", element.header.floorInd);

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    GS::ObjectState origin;
    parameters.Get ("origin", origin);
    element.circle.origC = Get2DCoordinateFromObjectState (origin);

    parameters.Get ("radius", element.circle.r);
    element.circle.angle = 0.0;
    element.circle.ratio = 1.0;

    SetLineFamilySettingsParameters (parameters, element.circle.linePen, element.circle.ltypeInd, element.circle.roomSeparator);

    return {};
}

CreateHotspotsCommand::CreateHotspotsCommand () :
    CreateElementsCommandBase ("CreateHotspots", API_HotspotID, "hotspotsData")
{
}

GS::Optional<GS::UniString> CreateHotspotsCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "hotspotsData": {
            "type": "array",
            "description": "Array of data to create Hotspots.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Hotspot.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorInd": {
                        "type": "number",
                        "description": "The identifier of the floor. Optional parameter, by default the current floor is used."
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Layer attribute index to place the hotspot on. Optional parameter, by default the current layer is used."
                    },
                    "position": {
                        "$ref": "#/Coordinate2D"
                    },
                    "height": {
                        "type": "number"
                    },
                    "penIndex": {
                        "type": "integer",
                        "description": "Optional pen index. By default the current pen is used."
                    }
                },
                "additionalProperties": false,
                "required": [
                    "position"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "hotspotsData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateHotspotsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& /*memo*/, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorInd", element.header.floorInd);

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    GS::ObjectState position;
    parameters.Get ("position", position);
    element.hotspot.pos = Get2DCoordinateFromObjectState (position);

    parameters.Get ("height", element.hotspot.height);

    short penIndex = 0;
    if (parameters.Get ("penIndex", penIndex)) {
        element.hotspot.pen = penIndex;
    }

    return {};
}

CreateHatchesCommand::CreateHatchesCommand () :
    CreateElementsCommandBase ("CreateHatches", API_HatchID, "hatchesData")
{
}

GS::Optional<GS::UniString> CreateHatchesCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "hatchesData": {
            "type": "array",
            "description": "Array of data to create Hatches.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Hatch.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorInd": {
                        "type": "number",
                        "description": "The identifier of the floor. Optional parameter, by default the current floor is used."
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Layer attribute index to place the hatch on. Optional parameter, by default the current layer is used."
                    },
                    "coordinates": {
                        "type": "array",
                        "description": "The 2D coordinates of the hatch outline (single contour, no holes). Do not repeat the first point at the end.",
                        "items": {
                            "$ref": "#/Coordinate2D"
                        },
                        "minItems": 3
                    },
                    "arcs": {
                        "type": "array",
                        "description": "The arcs of the hatch outline.",
                        "items": {
                            "$ref": "#/PolyArc"
                        }
                    },
                    "contourPenIndex": {
                        "type": "integer",
                        "description": "Optional pen index for the contour. By default the current pen is used."
                    },
                    "fillPenIndex": {
                        "type": "integer",
                        "description": "Optional pen index for the fill. By default the current pen is used."
                    },
                    "fillBackgroundPenIndex": {
                        "type": "integer"
                    },
                    "foregroundColor": {
                        "$ref": "#/ColorRGB",
                        "description": "Optional RGB color (components between 0.0 and 1.0) of the fill foreground, used instead of fillPenIndex. Takes precedence over fillPenIndex when both are given. The same format as the colors returned by GetZoneCategories and GetPenTables."
                    },
                    "backgroundColor": {
                        "$ref": "#/ColorRGB",
                        "description": "Optional RGB color (components between 0.0 and 1.0) of the fill background, used instead of fillBackgroundPenIndex. Takes precedence over fillBackgroundPenIndex when both are given."
                    },
                    "fillId": {
                        "$ref": "#/AttributeId",
                        "description": "Optional fill attribute. By default the current fill is used."
                    },
                    "buildingMaterialId": {
                        "$ref": "#/AttributeId"
                    },
                    "roomSpecial": {
                        "type": "integer",
                        "description": "Special area percent in a room (negative means OFF)."
                    },
                    "showArea": {
                        "type": "boolean"
                    }
                },
                "additionalProperties": false,
                "required": [
                    "coordinates"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "hatchesData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateHatchesCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorInd", element.header.floorInd);

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    GS::Array<GS::ObjectState> coordinates;
    GS::Array<GS::ObjectState> arcs;
    parameters.Get ("coordinates", coordinates);
    parameters.Get ("arcs", arcs);
    const GS::Array<API_PolyArc> polyArcs = GetPolyArcs (arcs, 1);

    const Int32 nUnique = (Int32) coordinates.GetSize ();
    const Int32 nCoords = nUnique + 1; // + closing duplicate vertex (Hatch is a closed polygon)

    memo.coords    = reinterpret_cast<API_Coord**>   (BMAllocateHandle ((nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    memo.pends     = reinterpret_cast<Int32**>       (BMAllocateHandle (2 * sizeof (Int32), ALLOCATE_CLEAR, 0));
    memo.parcs     = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (polyArcs.GetSize () * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0));
    memo.vertexIDs = reinterpret_cast<UInt32**>      (BMAllocateHandle ((nCoords + 1) * sizeof (UInt32), ALLOCATE_CLEAR, 0));
    if (memo.coords != nullptr && memo.pends != nullptr && memo.vertexIDs != nullptr) {
        (*memo.coords)[0] = { 0.0, 0.0 };
        (*memo.vertexIDs)[0] = (UInt32) nUnique;
        for (Int32 i = 0; i < nUnique; ++i) {
            (*memo.coords)[i + 1] = Get2DCoordinateFromObjectState (coordinates[i]);
            (*memo.vertexIDs)[i + 1] = (UInt32) (i + 1);
        }
        (*memo.coords)[nCoords] = (*memo.coords)[1];
        (*memo.vertexIDs)[nCoords] = (*memo.vertexIDs)[1];
        (*memo.pends)[0] = 0;
        (*memo.pends)[1] = nCoords;
        Int32 iArc = 0;
        for (const API_PolyArc& a : polyArcs)
            (*memo.parcs)[iArc++] = a;

        element.hatch.poly.nCoords   = nCoords;
        element.hatch.poly.nSubPolys = 1;
        element.hatch.poly.nArcs     = (Int32) polyArcs.GetSize ();
    }

    short contourPenIndex = 0;
    if (parameters.Get ("contourPenIndex", contourPenIndex)) {
        element.hatch.contPen.penIndex = contourPenIndex;
        element.hatch.contPen.colorOverridePenIndex = 0;
    }
    // A given pen index clears the matching RGB override, which the tool defaults may carry,
    // so the pen actually shows. A given color sets the override and wins over the pen.
    short fillPenIndex = 0;
    if (parameters.Get ("fillPenIndex", fillPenIndex)) {
        element.hatch.fillPen.penIndex = fillPenIndex;
        element.hatch.fillPen.colorOverridePenIndex = 0;
        element.hatch.hatchFlags &= ~APIHatch_HasFgRGBColor;
    }
    if (parameters.Get ("fillBackgroundPenIndex", element.hatch.fillBGPen)) {
        element.hatch.hatchFlags &= ~APIHatch_HasBkgRGBColor;
    }
    if (GetColor (parameters, "foregroundColor", element.hatch.foregroundRGB)) {
        element.hatch.hatchFlags |= APIHatch_HasFgRGBColor;
    }
    if (GetColor (parameters, "backgroundColor", element.hatch.backgroundRGB)) {
        element.hatch.hatchFlags |= APIHatch_HasBkgRGBColor;
    }
    const GS::ObjectState* fillId = parameters.Get ("fillId");
    if (fillId != nullptr) {
        element.hatch.fillInd = GetAttributeIndexFromGuid (API_FilltypeID, GetGuidFromObjectState (*fillId));
    }
    const GS::ObjectState* buildingMaterialId = parameters.Get ("buildingMaterialId");
    if (buildingMaterialId != nullptr) {
        element.hatch.buildingMaterial = GetAttributeIndexFromGuid (API_BuildingMaterialID, GetGuidFromObjectState (*buildingMaterialId));
    }
    Int32 roomSpecial = 0;
    if (parameters.Get ("roomSpecial", roomSpecial)) {
        element.hatch.roomSpecial = (char) roomSpecial;
    }
    parameters.Get ("showArea", element.hatch.showArea);

    return {};
}

CreateSplinesCommand::CreateSplinesCommand () :
    CreateElementsCommandBase ("CreateSplines", API_SplineID, "splinesData")
{
}

GS::Optional<GS::UniString> CreateSplinesCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
    "type": "object",
    "properties": {
        "splinesData": {
            "type": "array",
            "description": "Array of data to create Splines. Only auto-smoothed curves are supported (bezier handle positions are calculated automatically by Archicad from the point positions).",
            "items": {
                "type": "object",
                "description": "The parameters of the new Spline.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorInd": {
                        "type": "number",
                        "description": "The identifier of the floor. Optional parameter, by default the current floor is used."
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Layer attribute index to place the spline on. Optional parameter, by default the current layer is used."
                    },
                    "coordinates": {
                        "type": "array",
                        "description": "The 2D coordinates of the spline points. Do not repeat the first point at the end even for a closed spline.",
                        "items": {
                            "$ref": "#/Coordinate2D"
                        },
                        "minItems": 3
                    },
                    "closed": {
                        "type": "boolean",
                        "description": "Is this a closed curve? Optional, defaults to false."
                    },)") + LineFamilySettingsSchemaProperties + R"(
                },
                "additionalProperties": false,
                "required": [
                    "coordinates"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "splinesData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateSplinesCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorInd", element.header.floorInd);

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    GS::Array<GS::ObjectState> coordinates;
    parameters.Get ("coordinates", coordinates);
    parameters.Get ("closed", element.spline.closed);
    element.spline.autoSmooth = true; // bezierDirs handle-editing not supported by this command

    const Int32 nPoints = (Int32) coordinates.GetSize ();
    memo.coords = reinterpret_cast<API_Coord**> (BMAllocateHandle (nPoints * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    if (memo.coords != nullptr) {
        for (Int32 i = 0; i < nPoints; ++i) {
            (*memo.coords)[i] = Get2DCoordinateFromObjectState (coordinates[i]);
        }
    }

    SetLineFamilySettingsParameters (parameters, element.spline.linePen, element.spline.ltypeInd, element.spline.roomSeparator);

    return {};
}

// Shared schema builder for CreateObjects and CreateLamps.
//
// API_LampType is a typedef alias of API_ObjectType in APIdefs_Elements.h
// (verified across AC25..29), so the two commands differ only in name,
// elemTypeID, JSON array field name, and the singular noun / description
// used in the schema.
// The properties shared by CreateObjects/CreateLamps (on top of libraryPartName/coordinates) and
// ModifyObjects/ModifyLamps (all of these, nothing else) - kept as one string so the two schemas
// can't drift apart. lightColor/lightIsOn are only meaningful for Lamps, gated by `isLamp`.
static GS::UniString BuildObjectLampDetailFields (bool isLamp)
{
    GS::UniString fields = R"(
        "angle": { "type": "number" },
        "pen": { "type": "integer" },
        "lineTypeId": { "$ref": "#/AttributeId" },
        "surfaceId": { "$ref": "#/AttributeId", "description": "Material/Surface override (API_ObjectType.mat)." },
        "sectionFillId": { "$ref": "#/AttributeId" },
        "sectionFillPen": { "type": "integer" },
        "sectionFillBackgroundPen": { "type": "integer" },
        "sectionContourPen": { "type": "integer" },
        "useObjectPens": { "type": "boolean" },
        "useObjectLineTypes": { "type": "boolean" },
        "useObjectMaterials": { "type": "boolean" },
        "useObjectSectionAttributes": { "type": "boolean" },
        "reflected": { "type": "boolean" },
        "useFixSize": { "type": "boolean" },
        "fixPoint": { "type": "integer", "description": "0-based index of the hotspot to keep fixed (raw API_ObjectType.fixPoint value, not 1-based)." },
        "offset": { "$ref": "#/Coordinate2D", "description": "Offset of the symbol's origin from the insertion point. Reported accurately on Get, but confirmed live that Archicad silently discards this value through both Create and Modify (Get always reports the library part's own default hotspot offset regardless of what is sent) - same class of read-only-in-practice field as Morph's bodyType/edgeType/level." },
        "useFixedAngle": { "type": "boolean", "description": "Use a fixed rotation angle. Reported accurately on Get, but confirmed live that Archicad silently discards this value through both Create and Modify." },
        "isAutoOnStoryVisibility": { "type": "boolean" },
        "visibility": {
            "$ref": "#/StoryVisibility"
        },
        "linkToSettings": {
            "$ref": "#/LinkToSettings"
        })";
    if (isLamp) {
        fields += R"(,
        "lightColor": { "$ref": "#/ColorRGB", "description": "Reported accurately on Get, but confirmed live that Archicad silently discards this value through both Create and Modify (Get always reports the library part's own default light color). lightIsOn (the on/off state, as opposed to the color) does not have this problem." },
        "lightIsOn": { "type": "boolean" })";
    }
    return fields;
}

// API_LampType is a typedef alias of API_ObjectType in APIdefs_Elements.h (verified across
// AC25..29), so Object and Lamp share one schema shape beyond the element-type-specific
// description strings.
//
// Built via plain GS::UniString concatenation rather than a single GS::UniString::Printf call -
// confirmed live (crash dumps in APICommandBridge.dll, ACCESS_VIOLATION) that feeding the large
// BuildObjectLampDetailFields blob through Printf's %s reliably crashed Archicad at add-on
// registration time (RegisterCommand<T> calls GetInputParametersSchema() at startup); isolated by
// bisection to the SIZE of that single %s argument, not its content (a 1-line stand-in placeholder
// through the same Printf call never crashed). Root cause not confirmed further (suspected fixed-size
// internal buffer in GS::UniString::Printf/PrintfFwd's va_arg handling) - concatenating instead
// avoids the vararg path entirely for the large piece.
static GS::UniString BuildLibraryPartBasedSchema (const char* arrayFieldName,
                                                  const char* elementSingularName,
                                                  const char* libraryPartNameDescription,
                                                  bool isLamp)
{
    GS::UniString schema = GS::UniString::Printf (R"({
        "type": "object",
        "properties": {
            "%s": {
                "type": "array",
                "description": "Array of data to create %ss.",
                "items": {
                    "type": "object",
                    "description": "The parameters of the new %s.",
                    "properties": {
                        "libraryPartName": {
                            "type": "string",
                            "description" : "%s"
                        },
                        "coordinates": {
                            "$ref": "#/Coordinate3D"
                        },
                        "dimensions": {
                            "$ref": "#/Dimensions3D"
                        },
                        )",
        arrayFieldName, elementSingularName, elementSingularName, libraryPartNameDescription);

    schema += BuildObjectLampDetailFields (isLamp);

    schema += GS::UniString::Printf (R"(,
                        "floorIndex": {
                            "type": "integer",
                            "description": "Optional floor index. If omitted, derived from the coordinate's z value."
                        },
                        "favoriteName": {
                            "type": "string",
                            "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                        }
                    },
                    "additionalProperties": false,
                    "required" : [
                        "libraryPartName",
                        "coordinates"
                    ]
                }
            }
        },
        "additionalProperties": false,
        "required": [
            "%s"
        ]
    })", arrayFieldName);

    return schema;
}

CreateObjectsCommand::CreateObjectsCommand () :
    CreateElementsCommandBase ("CreateObjects", API_ObjectID, "objectsData")
{
}

GS::Optional<GS::UniString> CreateObjectsCommand::GetInputParametersSchema () const
{
    return BuildLibraryPartBasedSchema ("objectsData", "Object",
                                        "The name of the library part to use.", false);
}

constexpr const char* ParameterValueFieldName = "value";

static void SetParamValueInteger (API_AddParType&        addPar,
					              const GS::ObjectState& parameterDetails)
{
	Int32 value;
	parameterDetails.Get (ParameterValueFieldName, value);
	addPar.value.real = value;
}

static void SetParamValueDouble (API_AddParType&        addPar,
					             const GS::ObjectState&	parameterDetails)
{
	double value;
	parameterDetails.Get (ParameterValueFieldName, value);
	addPar.value.real = value;
}

static void SetParamValueOnOff (API_AddParType&         addPar,
				                const GS::ObjectState&	parameterDetails)
{
	GS::String value;
	parameterDetails.Get (ParameterValueFieldName, value);
	addPar.value.real = (value == "Off" ? 0 : 1);
}

static void SetParamValueBool (API_AddParType&        addPar,
				               const GS::ObjectState& parameterDetails)
{
	bool value;
	parameterDetails.Get (ParameterValueFieldName, value);
	addPar.value.real = (value ? 1 : 0);
}

static void SetParamValueString (API_AddParType&        addPar,
					             const GS::ObjectState&	parameterDetails)
{
	GS::UniString value;
	parameterDetails.Get (ParameterValueFieldName, value);

	GS::ucscpy (addPar.value.uStr, value.ToUStr (0, GS::Min(value.GetLength (), (USize)API_UAddParStrLen)).Get ());
}

static void ChangeParams (API_AddParType**& params, const GS::HashTable<GS::String, GS::ObjectState>& changeParamsDictionary)
{
	const GSSize nParams = BMGetHandleSize ((GSHandle) params) / sizeof (API_AddParType);
	for (GSIndex ii = 0; ii < nParams; ++ii) {
		API_AddParType& actParam = (*params)[ii];

		const GS::String name(actParam.name);
		const auto* value = changeParamsDictionary.GetPtr (name);
		if (value == nullptr)
			continue;

		switch (actParam.typeID) {
			case APIParT_Integer:
			case APIParT_PenCol:			SetParamValueInteger (actParam, *value); break;
			case APIParT_ColRGB:
			case APIParT_Intens:
			case APIParT_Length:
			case APIParT_RealNum:
			case APIParT_Angle:				SetParamValueDouble (actParam, *value);	 break;
			case APIParT_LightSw:			SetParamValueOnOff (actParam, *value); 	 break;
			case APIParT_Boolean: 			SetParamValueBool (actParam, *value);	 break;
			case APIParT_LineTyp:
			case APIParT_Mater:
			case APIParT_FillPat:
			case APIParT_BuildingMaterial:
			case APIParT_Profile: 			SetParamValueInteger (actParam, *value); break;
			case APIParT_CString:
			case APIParT_Title: 			SetParamValueString (actParam, *value);	 break;
			default:
			case APIParT_Dictionary:
				// Not supported by the Archicad API yet
				break;
		}
	}
}

// Resolves 'libraryPartName' to element.object.libInd - Create only. Modify doesn't support
// swapping an existing instance's library part, only patching its placement/attribute fields.
static GS::Optional<GS::ObjectState> ResolveLibraryPartName (API_Element& element, const GS::ObjectState& parameters)
{
    GS::UniString uName;
    parameters.Get ("libraryPartName", uName);

    API_LibPart libPart = {};
    GS::ucscpy (libPart.docu_UName, uName.ToUStr ());

    GSErrCode err = ACAPI_LibraryPart_Search (&libPart, false, true);
    delete libPart.location;

    if (err != NoError) {
        return CreateErrorResponse (err, GS::UniString::Printf ("Not found library part with name '%T'", uName.ToPrintf ()));
    }

    element.object.libInd = libPart.index;
    return {};
}

static bool ResolveAttributeIndex (const GS::ObjectState& attributeId, API_AttrTypeID attributeType, API_AttributeIndex& attributeIndex)
{
    API_Attribute attribute = {};
    attribute.header.typeID = attributeType;
    attribute.header.guid = GetGuidFromObjectState (attributeId);
    if (attribute.header.guid == APINULLGuid) {
        return false;
    }

    if (ACAPI_Attribute_Get (&attribute) != NoError) {
        return false;
    }

    attributeIndex = attribute.header.index;
    return true;
}

// The library part's own A and B; a and b are left as they are when it has none to divide by.
static GSErrCode GetLibraryPartSize (Int32 libInd, double& a, double& b)
{
    double libraryPartA = 0.0;
    double libraryPartB = 0.0;
    Int32 addParNum = 0;
    API_AddParType** addPars = nullptr;
    const GSErrCode err = ACAPI_LibraryPart_GetParams (libInd, &libraryPartA, &libraryPartB, &addParNum, &addPars);
    if (addPars != nullptr) {
        ACAPI_DisposeAddParHdl (&addPars);
    }
    if (err != NoError) {
        return err;
    }
    if (libraryPartA > 1e-6) {
        a = libraryPartA;
    }
    if (libraryPartB > 1e-6) {
        b = libraryPartB;
    }
    return NoError;
}

// Applies every optional API_ObjectType field beyond the library part itself - coordinates,
// dimensions, angle, pen/line type/surface/section attributes, fixed-size/angle behavior,
// per-story visibility, link-to-story, and (Lamp only) light color/on-off - shared by
// CreateObjects/CreateLamps (mask == nullptr, a freshly-defaulted element needs no mask) and
// ModifyObjects/ModifyLamps (mask != nullptr, every touched field also needs its
// ACAPI_ELEMENT_MASK_SET bit). element.object/.lamp alias the same union storage (API_LampType is
// a typedef of API_ObjectType across the AC25..29 SDKs we target), so writing through
// element.object.* is correct for both API_ObjectID and API_LampID.
static GS::Optional<GS::ObjectState> ApplyObjectLampDetails (
    API_Element& element, API_ElementMemo& memo, API_Element* mask,
    const Stories& stories, const GS::ObjectState& parameters)
{
    GS::ObjectState coordinates;
    if (parameters.Get ("coordinates", coordinates)) {
        const API_Coord3D apiCoordinate = Get3DCoordinateFromObjectState (coordinates);

        element.object.pos.x = apiCoordinate.x;
        element.object.pos.y = apiCoordinate.y;

        const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", apiCoordinate.z, stories);
        element.header.floorInd = floorIndexAndOffset.first;
        element.object.level = floorIndexAndOffset.second;
        if (mask != nullptr) {
            ACAPI_ELEMENT_MASK_SET (*mask, API_Elem_Head, floorInd);
            ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, pos);
            ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, level);
        }
    }

    GS::ObjectState dimensions;
    if (parameters.Get ("dimensions", dimensions)) {
        const API_Coord3D dims = Get3DCoordinateFromObjectState (dimensions);

        // xRatio/yRatio hold the size itself only with useXYFixSize on; otherwise they hold the size
        // divided by the library part's own A/B (as documented), so convert for the flag the element
        // ends up with.
        bool useFixSize = element.object.useXYFixSize;
        parameters.Get ("useFixSize", useFixSize);
        double libraryPartA = 1.0;
        double libraryPartB = 1.0;
        if (!useFixSize) {
            const GSErrCode err = GetLibraryPartSize (element.object.libInd, libraryPartA, libraryPartB);
            if (err != NoError) {
                return CreateErrorResponse (err, "Failed to read the library part's own A and B, which 'dimensions' are converted with.");
            }
        }
        element.object.xRatio = dims.x / libraryPartA;
        element.object.yRatio = dims.y / libraryPartB;
        // A and B in the parameter memo have to agree with xRatio/yRatio: Archicad reconciles the two
        // on a change, and after CreateObjects the memo would keep the Object tool default's A and B,
        // which a later ModifyObjects (even one changing only the angle) then applied.
        ChangeParams (memo.params, {
            {"A", GS::ObjectState (ParameterValueFieldName, dims.x)},
            {"B", GS::ObjectState (ParameterValueFieldName, dims.y)},
            {"ZZYZX", GS::ObjectState (ParameterValueFieldName, dims.z)}
        });
        if (mask != nullptr) {
            ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, xRatio);
            ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, yRatio);
        }
    }

    double angle = 0.0;
    if (parameters.Get ("angle", angle)) {
        element.object.angle = angle;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, angle);
    }

    Int32 penValue = 0;
    if (parameters.Get ("pen", penValue)) {
        element.object.pen = (short) penValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, pen);
    }

    const GS::ObjectState* lineTypeIdOS = parameters.Get ("lineTypeId");
    if (lineTypeIdOS != nullptr) {
        API_AttributeIndex idx = APIInvalidAttributeIndex;
        if (!ResolveAttributeIndex (*lineTypeIdOS, API_LinetypeID, idx)) {
            return CreateErrorResponse (APIERR_BADPARS, "Invalid 'lineTypeId' line type reference.");
        }
        element.object.ltypeInd = idx;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, ltypeInd);
    }

    const GS::ObjectState* surfaceIdOS = parameters.Get ("surfaceId");
    if (surfaceIdOS != nullptr) {
        API_AttributeIndex idx = APIInvalidAttributeIndex;
        if (!ResolveAttributeIndex (*surfaceIdOS, API_MaterialID, idx)) {
            return CreateErrorResponse (APIERR_BADPARS, "Invalid 'surfaceId' surface reference.");
        }
        element.object.mat = idx;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, mat);
    }

    const GS::ObjectState* sectionFillIdOS = parameters.Get ("sectionFillId");
    if (sectionFillIdOS != nullptr) {
        API_AttributeIndex idx = APIInvalidAttributeIndex;
        if (!ResolveAttributeIndex (*sectionFillIdOS, API_FilltypeID, idx)) {
            return CreateErrorResponse (APIERR_BADPARS, "Invalid 'sectionFillId' fill reference.");
        }
        element.object.sectFill = idx;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, sectFill);
    }

    Int32 shortValue = 0;
    if (parameters.Get ("sectionFillPen", shortValue)) {
        element.object.sectFillPen = (short) shortValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, sectFillPen);
    }
    if (parameters.Get ("sectionFillBackgroundPen", shortValue)) {
        element.object.sectBGPen = (short) shortValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, sectBGPen);
    }
    if (parameters.Get ("sectionContourPen", shortValue)) {
        element.object.sectContPen = (short) shortValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, sectContPen);
    }

    bool boolValue = false;
    if (parameters.Get ("useObjectPens", boolValue)) {
        element.object.useObjPens = boolValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, useObjPens);
    }
    if (parameters.Get ("useObjectLineTypes", boolValue)) {
        element.object.useObjLtypes = boolValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, useObjLtypes);
    }
    if (parameters.Get ("useObjectMaterials", boolValue)) {
        element.object.useObjMaterials = boolValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, useObjMaterials);
    }
    if (parameters.Get ("useObjectSectionAttributes", boolValue)) {
        element.object.useObjSectAttrs = boolValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, useObjSectAttrs);
    }
    if (parameters.Get ("reflected", boolValue)) {
        element.object.reflected = boolValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, reflected);
    }
    if (parameters.Get ("useFixSize", boolValue)) {
        element.object.useXYFixSize = boolValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, useXYFixSize);
    }

    Int32 fixPointValue = 0;
    if (parameters.Get ("fixPoint", fixPointValue)) {
        element.object.fixPoint = (short) fixPointValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, fixPoint);
    }

    const GS::ObjectState* offsetOS = parameters.Get ("offset");
    if (offsetOS != nullptr) {
        element.object.offset = Get2DCoordinateFromObjectState (*offsetOS);
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, offset);
    }

    if (parameters.Get ("useFixedAngle", boolValue)) {
        element.object.fixedAngle = boolValue ? 1 : 0;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, fixedAngle);
    }
    if (parameters.Get ("isAutoOnStoryVisibility", boolValue)) {
        element.object.isAutoOnStoryVisibility = boolValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, isAutoOnStoryVisibility);
    }

    GS::ObjectState colorOS;
    if (parameters.Get ("lightColor", colorOS)) {
        element.object.lightColor = GetColorFromObjectState (colorOS);
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, lightColor);
    }
    if (parameters.Get ("lightIsOn", boolValue)) {
        element.object.lightIsOn = boolValue;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, lightIsOn);
    }

    const GS::ObjectState* visibilityOS = parameters.Get ("visibility");
    if (visibilityOS != nullptr) {
        API_StoryVisibility vis = element.object.visibility;
        visibilityOS->Get ("showOnHome", vis.showOnHome);
        visibilityOS->Get ("showAllAbove", vis.showAllAbove);
        visibilityOS->Get ("showAllBelow", vis.showAllBelow);
        Int32 relAbove = vis.showRelAbove;
        Int32 relBelow = vis.showRelBelow;
        if (visibilityOS->Get ("showRelAbove", relAbove)) {
            vis.showRelAbove = (short) relAbove;
        }
        if (visibilityOS->Get ("showRelBelow", relBelow)) {
            vis.showRelBelow = (short) relBelow;
        }
        element.object.visibility = vis;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, visibility);
    }

    const GS::ObjectState* linkOS = parameters.Get ("linkToSettings");
    if (linkOS != nullptr) {
        API_LinkToSettings link = element.object.linkToSettings;
        Int32 homeDiff = link.homeStoryDifference;
        if (linkOS->Get ("homeStoryDifference", homeDiff)) {
            link.homeStoryDifference = (short) homeDiff;
        }
        linkOS->Get ("newCreationMode", link.newCreationMode);
        element.object.linkToSettings = link;
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_ObjectType, linkToSettings);
    }

    return {};
}

GS::Optional<GS::ObjectState> CreateObjectsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    auto err = ResolveLibraryPartName (element, parameters);
    if (err.HasValue ()) {
        return err;
    }
    return ApplyObjectLampDetails (element, memo, nullptr, stories, parameters);
}

// CreateLamps — parallel to CreateObjects but for AC subtype Lamp.
// Without this command, lamp libparts cannot be placed via Tapir —
// CreateObjects rejects them with APIERR_NOTSUPPORTED. The schema and
// placement logic are shared via BuildLibraryPartBasedSchema and
// ApplyObjectLampDetails above.
CreateLampsCommand::CreateLampsCommand () :
    CreateElementsCommandBase ("CreateLamps", API_LampID, "lampsData")
{
}

GS::Optional<GS::UniString> CreateLampsCommand::GetInputParametersSchema () const
{
    return BuildLibraryPartBasedSchema ("lampsData", "Lamp",
                                        "The name of the lamp library part to use.", true);
}

GS::Optional<GS::ObjectState> CreateLampsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    auto err = ResolveLibraryPartName (element, parameters);
    if (err.HasValue ()) {
        return err;
    }
    return ApplyObjectLampDetails (element, memo, nullptr, stories, parameters);
}

// Shared Modify schema builder for ModifyObjects/ModifyLamps, mirroring
// BuildLibraryPartBasedSchema's Create-side counterpart - same field list via
// BuildObjectLampDetailFields, minus libraryPartName/coordinates being required (Modify only
// patches the fields actually given).
// Built via concatenation, not a single Printf %s - see BuildLibraryPartBasedSchema's comment for
// why (confirmed live crash feeding the large BuildObjectLampDetailFields blob through Printf).
static GS::UniString BuildLibraryPartBasedModifySchema (const char* arrayFieldName, bool isLamp)
{
    GS::UniString schema = GS::UniString::Printf (R"({
        "type": "object",
        "properties": {
            "%s": {
                "type": "array",
                "description": "Array of elements to modify, with the fields to change. Only provided fields are changed; omitted fields are left as-is.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": {
                            "$ref": "#/ElementId"
                        },
                        "coordinates": {
                            "$ref": "#/Coordinate3D"
                        },
                        "dimensions": {
                            "$ref": "#/Dimensions3D"
                        },
                        )",
        arrayFieldName);

    schema += BuildObjectLampDetailFields (isLamp);

    schema += GS::UniString::Printf (R"(
                    },
                    "additionalProperties": false,
                    "required" : [
                        "elementId"
                    ]
                }
            }
        },
        "additionalProperties": false,
        "required": [
            "%s"
        ]
    })", arrayFieldName);

    return schema;
}

static GS::ObjectState ExecuteModifyObjectOrLamp (const GS::ObjectState& parameters, const char* arrayFieldName, API_ElemTypeID elemTypeID, const char* undoableCommandName)
{
    GS::Array<GS::ObjectState> itemsWithDetails;
    parameters.Get (arrayFieldName, itemsWithDetails);

    GS::ObjectState response;
    const auto& executionResults = response.AddList<GS::ObjectState> ("executionResults");

    ACAPI_CallUndoableCommand (undoableCommandName, [&] () -> GSErrCode {
        for (const GS::ObjectState& item : itemsWithDetails) {
            const GS::ObjectState* elementId = item.Get ("elementId");
            if (elementId == nullptr) {
                executionResults (CreateFailedExecutionResult (APIERR_BADPARS, "elementId is missing"));
                continue;
            }

            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*elementId);
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                executionResults (CreateFailedExecutionResult (err, "Failed to find the element"));
                continue;
            }

            if (GetElemTypeId (element.header) != elemTypeID) {
                executionResults (CreateFailedExecutionResult (APIERR_BADID, "Element is not of the expected type."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);

            API_ElementMemo memo = {};
            const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
            ACAPI_Element_GetMemo (element.header.guid, &memo, APIMemoMask_AddPars);

            auto applyErr = ApplyObjectLampDetails (element, memo, &mask, GetStories (), item);
            if (applyErr.HasValue ()) {
                executionResults (CreateFailedExecutionResult (*applyErr));
                continue;
            }

            err = ACAPI_Element_Change (&element, &mask, &memo, APIMemoMask_AddPars, true);
            executionResults (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify element."));
        }

        return NoError;
    });

    return response;
}

ModifyObjectsCommand::ModifyObjectsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyObjectsCommand::GetName () const
{
    return "ModifyObjects";
}

GS::Optional<GS::UniString> ModifyObjectsCommand::GetInputParametersSchema () const
{
    return BuildLibraryPartBasedModifySchema ("objectsWithDetails", false);
}

GS::Optional<GS::UniString> ModifyObjectsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "executionResults": {
                "$ref": "#/ExecutionResults"
            }
        },
        "additionalProperties": false,
        "required": [
            "executionResults"
        ]
    })";
}

GS::ObjectState ModifyObjectsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    return ExecuteModifyObjectOrLamp (parameters, "objectsWithDetails", API_ObjectID, "ModifyObjects");
}

ModifyLampsCommand::ModifyLampsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyLampsCommand::GetName () const
{
    return "ModifyLamps";
}

GS::Optional<GS::UniString> ModifyLampsCommand::GetInputParametersSchema () const
{
    return BuildLibraryPartBasedModifySchema ("lampsWithDetails", true);
}

GS::Optional<GS::UniString> ModifyLampsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "executionResults": {
                "$ref": "#/ExecutionResults"
            }
        },
        "additionalProperties": false,
        "required": [
            "executionResults"
        ]
    })";
}

GS::ObjectState ModifyLampsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    return ExecuteModifyObjectOrLamp (parameters, "lampsWithDetails", API_LampID, "ModifyLamps");
}

ModifyTextsCommand::ModifyTextsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyTextsCommand::GetName () const
{
    return "ModifyTexts";
}

GS::Optional<GS::UniString> ModifyTextsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "textsWithDetails": {
                "type": "array",
                "description": "Array of Text elements to modify, with the fields to change. Only provided fields are changed; omitted fields are left as-is. A change of the text, the runs, or a run-level style field (pen, font, faces, height, effects) rebuilds the content as one paragraph, which makes the element auto-width (word wrap off), as SetDetailsOfElements does, and on a multi-run text applies that style to every run; the other style fields leave the content as it is.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "coordinate": {
                            "$ref": "#/Coordinate3D",
                            "description": "The new placement position. As in CreateTexts, the z value selects the floor when floorIndex is omitted."
                        },
                        "floorIndex": {
                            "type": "integer",
                            "description": "Optional. Moves the text to this floor; when omitted and a coordinate is given, the floor is derived from its z value."
                        },
                        "text": { "type": "string", "description": "The new text content. Newlines create multiple lines; Windows-style CRLF (and bare CR) line endings are normalized to LF." },
                        "runs": {
                            "type": "array",
                            "items": { "$ref": "#/TextRunDetails" },
                            "minItems": 1
                        },
                        "style": { "$ref": "#/TextStyleSettableDetails" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["textsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyTextsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "executionResults": { "$ref": "#/ExecutionResults" }
        },
        "additionalProperties": false,
        "required": ["executionResults"]
    })";
}

GS::ObjectState ModifyTextsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> itemsWithDetails;
    parameters.Get ("textsWithDetails", itemsWithDetails);

    GS::ObjectState response;
    const auto& executionResults = response.AddList<GS::ObjectState> ("executionResults");
    const Stories stories = GetStories ();

    ACAPI_CallUndoableCommand ("ModifyTexts", [&] () -> GSErrCode {
        for (const GS::ObjectState& item : itemsWithDetails) {
            const GS::ObjectState* elementId = item.Get ("elementId");
            if (elementId == nullptr) {
                executionResults (CreateFailedExecutionResult (APIERR_BADPARS, "elementId is missing"));
                continue;
            }

            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*elementId);
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                executionResults (CreateFailedExecutionResult (err, "Failed to find the element"));
                continue;
            }
            if (GetElemTypeId (element.header) != API_TextID) {
                executionResults (CreateFailedExecutionResult (APIERR_BADID, "Element is not a Text."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);

            const GS::ObjectState* coordinateOS = item.Get ("coordinate");
            if (coordinateOS != nullptr) {
                const API_Coord3D apiCoordinate = Get3DCoordinateFromObjectState (*coordinateOS);
                element.text.loc.x = apiCoordinate.x;
                element.text.loc.y = apiCoordinate.y;
                ACAPI_ELEMENT_MASK_SET (mask, API_TextType, loc);
                // Same floor resolution as CreateTexts: an explicit floorIndex wins, otherwise z picks the floor.
                element.header.floorInd = ResolveFloorIndexAndOffset (item, "floorIndex", apiCoordinate.z, stories).first;
                ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, floorInd);
            } else if (item.Get ("floorIndex", element.header.floorInd)) {
                ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, floorInd);
            }

            const GS::ObjectState* styleOS = item.Get ("style");
            if (styleOS != nullptr) {
                // Apply BEFORE touching content: for a multistyle element (paragraphs/runs -
                // which every Tapir-created/modified Text has), Archicad honours the per-run
                // pen/faceBits/font/size stored in the memo over these top-level fields, so a
                // change of those is written into the runs by the content rebuild below. The
                // element-level fields apply through their own masks without a rebuild, which
                // keeps the content, and any autotext reference in it, as it is.
                auto styleErr = TextLabelDetails::ApplyTextStyleSettableDetails (*styleOS, element.text, &mask, false);
                if (styleErr.HasValue ()) {
                    executionResults (CreateFailedExecutionResult (*styleErr));
                    continue;
                }
            }
            const bool styleChanged = (styleOS != nullptr) && TextLabelDetails::StyleNeedsContentRebuild (*styleOS);

            API_ElementMemo memo = {};
            const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
            bool contentChanged = false;
            // item.Get ("text") != nullptr (the pointer-returning overload) never detects a plain
            // scalar/string field - only nested objects - so it always evaluated to nullptr here and
            // silently skipped every content edit. Use the value-returning overloads instead, exactly
            // like the check they gate against below.
            GS::UniString explicitContentTextCheck;
            GS::Array<GS::ObjectState> explicitContentRunsCheck;
            const bool explicitContent = item.Get ("text", explicitContentTextCheck) || item.Get ("runs", explicitContentRunsCheck);
            if (explicitContent || styleChanged) {
                // Start from a BLANK memo, not one fetched via ACAPI_Element_GetMemo first: confirmed
                // live on Archicad 28 (by cross-checking against Archicad's own official fix, commit
                // a2a111b/54cbd36 upstream) that ACAPI_Element_Change only persists memo-based text
                // content when fed a from-scratch API_ElementMemo{} - fetching the existing memo first
                // silently failed to persist despite ApplyTextContent replacing textContent/paragraphs
                // correctly. The memo mask is version dependent, see TextContentMemoMask.
                GS::ObjectState contentParams = item;
                if (!explicitContent) {
                    // Style-only change on an existing multistyle element: re-fetch the current
                    // content (every run of it, so multi-run content is not collapsed) with the
                    // given style merged into the runs, and rebuild from that so the new style
                    // actually applies. A failed read must not turn into an empty rebuild.
                    auto readErr = TextLabelDetails::ReadContentForStyleOnlyModify (element.header.guid, *styleOS, contentParams);
                    if (readErr.HasValue ()) {
                        executionResults (CreateFailedExecutionResult (*readErr));
                        continue;
                    }
                }
                auto applyErr = TextLabelDetails::ApplyTextContent (memo, element.text, contentParams);
                if (applyErr.HasValue ()) {
                    executionResults (CreateFailedExecutionResult (*applyErr));
                    continue;
                }
                contentChanged = true;
                ACAPI_ELEMENT_MASK_SET (mask, API_TextType, nLine);
                ACAPI_ELEMENT_MASK_SET (mask, API_TextType, width);
                ACAPI_ELEMENT_MASK_SET (mask, API_TextType, height);
                ACAPI_ELEMENT_MASK_SET (mask, API_TextType, nonBreaking);
                ACAPI_ELEMENT_MASK_SET (mask, API_TextType, useEolPos);
#ifndef ServerMainVers_2800
                ACAPI_ELEMENT_MASK_SET (mask, API_TextType, charCode); // the content is UTF-16 (see ApplyTextContent)
#endif
            }

            // withdel=false was tried and made things WORSE (even the style fields stopped
            // applying) - confirmed live. withdel=true is required here.
            err = ACAPI_Element_Change (&element, &mask, contentChanged ? &memo : nullptr, contentChanged ? TextContentMemoMask : 0, true);
            executionResults (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify the Text."));
        }
        return NoError;
    });

    return response;
}

ModifyLabelsCommand::ModifyLabelsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyLabelsCommand::GetName () const
{
    return "ModifyLabels";
}

GS::Optional<GS::UniString> ModifyLabelsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "labelsWithDetails": {
                "type": "array",
                "description": "Array of Label elements to modify, with the fields to change. Only provided fields are changed; omitted fields are left as-is. The label's class (Text/Symbol) cannot be changed after creation. A change of the text, the runs, or a run-level style field (pen, font, faces, height, effects) rebuilds the content as one paragraph, which makes the label's text auto-width (word wrap off), as SetDetailsOfElements does, and on a multi-run label applies that style to every run; the other style fields leave the content as it is.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "text": { "type": "string", "description": "The new text content. Newlines create multiple lines; Windows-style CRLF (and bare CR) line endings are normalized to LF." },
                        "runs": {
                            "type": "array",
                            "items": { "$ref": "#/TextRunDetails" },
                            "minItems": 1
                        },
                        "style": { "$ref": "#/TextStyleSettableDetails" },
                        "symbolStyle": { "$ref": "#/LabelSymbolStyleSettableDetails" },
                        "leaderLine": { "$ref": "#/LabelLeaderLineSettableDetails" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["labelsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyLabelsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "executionResults": { "$ref": "#/ExecutionResults" }
        },
        "additionalProperties": false,
        "required": ["executionResults"]
    })";
}

GS::ObjectState ModifyLabelsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> itemsWithDetails;
    parameters.Get ("labelsWithDetails", itemsWithDetails);

    GS::ObjectState response;
    const auto& executionResults = response.AddList<GS::ObjectState> ("executionResults");

    ACAPI_CallUndoableCommand ("ModifyLabels", [&] () -> GSErrCode {
        for (const GS::ObjectState& item : itemsWithDetails) {
            const GS::ObjectState* elementId = item.Get ("elementId");
            if (elementId == nullptr) {
                executionResults (CreateFailedExecutionResult (APIERR_BADPARS, "elementId is missing"));
                continue;
            }

            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*elementId);
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                executionResults (CreateFailedExecutionResult (err, "Failed to find the element"));
                continue;
            }
            if (GetElemTypeId (element.header) != API_LabelID) {
                executionResults (CreateFailedExecutionResult (APIERR_BADID, "Element is not a Label."));
                continue;
            }

            // The fields of the other label class are refused, not silently ignored.
            {
                GS::UniString classCheckText;
                GS::Array<GS::ObjectState> classCheckRuns;
                const bool hasTextFields = item.Get ("text", classCheckText) || item.Get ("runs", classCheckRuns) || item.Get ("style") != nullptr;
                const bool hasSymbolFields = item.Get ("symbolStyle") != nullptr;
                if (element.label.labelClass == APILblClass_Text && hasSymbolFields) {
                    executionResults (CreateFailedExecutionResult (APIERR_BADPARS, "symbolStyle applies to a Symbol label only; this is a Text label."));
                    continue;
                }
                if (element.label.labelClass != APILblClass_Text && hasTextFields) {
                    executionResults (CreateFailedExecutionResult (APIERR_BADPARS, "text, runs and style apply to a Text label only; this is a Symbol label."));
                    continue;
                }
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);

            const GS::ObjectState* leaderLineOS = item.Get ("leaderLine");
            if (leaderLineOS != nullptr) {
                auto leaderLineErr = TextLabelDetails::ApplyLabelLeaderLineSettableDetails (*leaderLineOS, element.label, &mask);
                if (leaderLineErr.HasValue ()) {
                    executionResults (CreateFailedExecutionResult (*leaderLineErr));
                    continue;
                }
            }

            API_ElementMemo memo = {};
            const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
            bool contentChanged = false;

            if (element.label.labelClass == APILblClass_Text) {
                const GS::ObjectState* styleOS = item.Get ("style");
                if (styleOS != nullptr) {
                    // Same as ModifyTexts: applied before the content rebuild, which only the
                    // run-level fields need.
                    auto styleErr = TextLabelDetails::ApplyTextStyleSettableDetails (*styleOS, element.label.u.text, &mask, true);
                    if (styleErr.HasValue ()) {
                        executionResults (CreateFailedExecutionResult (*styleErr));
                        continue;
                    }
                }
                const bool styleChanged = (styleOS != nullptr) && TextLabelDetails::StyleNeedsContentRebuild (*styleOS);
                // See ModifyTexts for why the value-returning overloads are required here (the
                // pointer-returning Get never detects a plain scalar/array field).
                GS::UniString explicitContentTextCheck;
                GS::Array<GS::ObjectState> explicitContentRunsCheck;
                const bool explicitContent = item.Get ("text", explicitContentTextCheck) || item.Get ("runs", explicitContentRunsCheck);
                if (explicitContent || styleChanged) {
                    // See ModifyTexts for why: blank memo + non-Uni memomask, not a memo fetched
                    // via GetMemo first with the *Uni masks.
                    GS::ObjectState contentParams = item;
                    if (!explicitContent) {
                        // See ModifyTexts: the content read back with the style merged into its runs.
                        auto readErr = TextLabelDetails::ReadContentForStyleOnlyModify (element.header.guid, *styleOS, contentParams);
                        if (readErr.HasValue ()) {
                            executionResults (CreateFailedExecutionResult (*readErr));
                            continue;
                        }
                    }
                    auto applyErr = TextLabelDetails::ApplyTextContent (memo, element.label.u.text, contentParams);
                    if (applyErr.HasValue ()) {
                        executionResults (CreateFailedExecutionResult (*applyErr));
                        continue;
                    }
                    contentChanged = true;
                    ACAPI_ELEMENT_MASK_SET (mask, API_LabelType, u.text.nLine);
                    ACAPI_ELEMENT_MASK_SET (mask, API_LabelType, u.text.width);
                    ACAPI_ELEMENT_MASK_SET (mask, API_LabelType, u.text.height);
                    ACAPI_ELEMENT_MASK_SET (mask, API_LabelType, u.text.nonBreaking);
                    ACAPI_ELEMENT_MASK_SET (mask, API_LabelType, u.text.useEolPos);
#ifndef ServerMainVers_2800
                    ACAPI_ELEMENT_MASK_SET (mask, API_LabelType, u.text.charCode); // the content is UTF-16 (see ApplyTextContent)
#endif
                }
            } else {
                const GS::ObjectState* symbolStyleOS = item.Get ("symbolStyle");
                if (symbolStyleOS != nullptr) {
                    auto symbolStyleErr = TextLabelDetails::ApplyLabelSymbolStyleSettableDetails (*symbolStyleOS, element.label, &mask);
                    if (symbolStyleErr.HasValue ()) {
                        executionResults (CreateFailedExecutionResult (*symbolStyleErr));
                        continue;
                    }
                }
            }

            // withdel=true required - see ModifyTexts.
            err = ACAPI_Element_Change (&element, &mask, contentChanged ? &memo : nullptr, contentChanged ? TextContentMemoMask : 0, true);
            executionResults (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify the Label."));
        }
        return NoError;
    });

    return response;
}

CreateMeshesCommand::CreateMeshesCommand () :
    CreateElementsCommandBase ("CreateMeshes", API_MeshID, "meshesData")
{}

GS::Optional<GS::UniString> CreateMeshesCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
    "type": "object",
    "properties": {
        "meshesData": {
            "type": "array",
            "description": "Array of data to create Meshes.",
            "items": {
                "type": "object",
                "description" : "The parameters of the new Mesh.",
                "properties" : {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "floorIndex": {
                        "type": "integer"
                    },
                    "level": {
                        "type": "number",
                        "description": "The Z reference level of coordinates."
                    },
                    "skirtType": {
                        "$ref": "#/MeshSkirtType"
                    },
                    "skirtLevel": {
                        "type": "number",
                        "description": "The height of the skirt."
                    },
                    "buildingMaterialId": {
                        "$ref": "#/AttributeId",
                        "description": "Optional building material of the mesh. Its top, side and bottom surface overrides are cleared, also one from the Mesh tool defaults, so the mesh shows the building material's own surface."
                    },
                    "ridges": {
                        "$ref": "#/MeshRidges"
                    },
                    "showLines": {
                        "type": "boolean",
                        "description": "Whether to show secondary mesh lines (level lines other than the user-defined ones) on plan."
                    },
                    "contourPen": {
                        "type": "integer",
                        "description": "Optional pen attribute index for the mesh's contour line."
                    },
                    "levelPen": {
                        "type": "integer",
                        "description": "Optional pen attribute index for the mesh's level lines."
                    },
                    "lineTypeIndex": {
                        "type": "integer",
                        "description": "Optional line type attribute index for the mesh's contour."
                    },
                    "polygonCoordinates": {
                        "type": "array",
                        "description": "The 3D coordinates of the outline polygon of the mesh.",
                        "items": {
                            "$ref": "#/Coordinate3D"
                        },
                        "minItems": 3
                    },
                    "polygonArcs": {
                        "type": "array",
                        "description": "Polygon outline arcs of the mesh.",
                        "items": {
                            "$ref": "#/PolyArc"
                        }
                    },
                    "holes" : {
                        "$ref": "#/Holes3D"
                    },
                    "sublines": {
                        "type": "array",
                        "description": "The leveling sublines inside the polygon of the mesh.",
                        "items": {
                            "$ref": "#/MeshSubline"
                        },
                        "minItems": 1
                    },)") + GS::UniString (MeshSettingsSchemaProperties) + R"(
                },
                "additionalProperties": false,
                "required": [
                    "polygonCoordinates"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "meshesData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateMeshesCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorIndex", element.header.floorInd);
    parameters.Get ("level", element.mesh.level);
    parameters.Get ("skirtLevel", element.mesh.skirtLevel);
    GS::UniString skirtType;
    parameters.Get ("skirtType", skirtType);
    GS::UniString ridges;
    if (parameters.Get ("ridges", ridges)) {
        if (ridges == "AllSharp") {
            element.mesh.smoothRidges = APIRidge_AllSharp;
        } else if (ridges == "AllSmooth") {
            element.mesh.smoothRidges = APIRidge_AllSmooth;
        } else if (ridges == "UserDefined") {
            element.mesh.smoothRidges = APIRidge_UserSharp;
        }
    }

    bool showLines = false;
    if (parameters.Get ("showLines", showLines)) {
        element.mesh.showLines = showLines ? 1 : 0;
    }

    short contourPen = 0;
    if (parameters.Get ("contourPen", contourPen) && contourPen > 0) {
        element.mesh.contPen = contourPen;
    }

    short levelPen = 0;
    if (parameters.Get ("levelPen", levelPen) && levelPen > 0) {
        element.mesh.levelPen = levelPen;
    }

    Int32 lineTypeIndex = 0;
    if (parameters.Get ("lineTypeIndex", lineTypeIndex) && lineTypeIndex > 0) {
        element.mesh.ltypeInd = ACAPI_CreateAttributeIndex (lineTypeIndex);
    }

    if (skirtType == "SurfaceOnlyWithoutSkirt") {
        element.mesh.skirt = 3;
    } else if (skirtType == "WithSkirt") {
        element.mesh.skirt = 2;
    } else if (skirtType == "SolidBodyWithSkirt") {
        element.mesh.skirt = 1;
    }

    GS::Array<GS::ObjectState> polygonCoordinates;
    GS::Array<GS::ObjectState> polygonArcs;
    GS::Array<GS::ObjectState> holes;
    parameters.Get ("polygonCoordinates", polygonCoordinates);
    parameters.Get ("polygonArcs", polygonArcs);
    parameters.Get ("holes", holes);

    auto geoErr = BuildMeshPolyMemoFromGeometry (element, memo, polygonCoordinates, polygonArcs, holes);
    if (geoErr.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, geoErr.Get ());
    }

    GS::Array<GS::ObjectState> sublines;
    parameters.Get ("sublines", sublines);
    BuildMeshSublinesMemoFromGeometry (element, memo, sublines);

    // Building material of the mesh. Its top, side and bottom surface overrides are cleared, so the
    // mesh shows the building material's own surface and follows later changes of it; an override
    // left in the Mesh tool defaults would otherwise keep showing the old color.
    const GS::ObjectState* buildingMaterialIdOS = parameters.Get ("buildingMaterialId");
    if (buildingMaterialIdOS != nullptr) {
        API_AttributeIndex buildingMaterialIndex = APIInvalidAttributeIndex;
        if (!ResolveAttributeIndex (*buildingMaterialIdOS, API_BuildingMaterialID, buildingMaterialIndex)) {
            return CreateErrorResponse (APIERR_BADPARS, "Invalid mesh building material.");
        }
        element.mesh.buildingMaterial = buildingMaterialIndex;
        element.mesh.topMat = API_OverriddenAttribute ();
        element.mesh.sideMat = API_OverriddenAttribute ();
        element.mesh.botMat = API_OverriddenAttribute ();
    }

    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    bool changed = false;
    const GS::Optional<GS::UniString> settingsError = ApplyMeshSettings (element, mask, parameters, changed);
    if (settingsError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, settingsError.Get ());
    }

    return {};
}

// Same as CreateBeamsCommand::ChangeAfterCreation: what ACAPI_Element_Create did not keep from the
// settings is written again with a masked change. No extra call for a request without settings.
GS::Optional<GS::ObjectState> CreateMeshesCommand::ChangeAfterCreation (API_Element& element, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    bool hasSettings = false;
    {
        API_Element dryRun = element;
        ApplyMeshSettings (dryRun, mask, parameters, hasSettings);
        ACAPI_ELEMENT_MASK_CLEAR (mask);
    }
    if (!hasSettings) {
        return {};
    }

    API_Element fresh = {};
    fresh.header.guid = element.header.guid;
    GSErrCode err = ACAPI_Element_Get (&fresh);
    if (err != NoError) {
        return CreateErrorResponse (err, "The mesh was created, but it could not be read back to check its settings.");
    }

    // Archicad refuses every change of an element on a hidden layer.
    if (IsHiddenLayer (fresh.header.layer)) {
        return {};
    }

    const API_Element before = fresh;
    bool changed = false;
    const GS::Optional<GS::UniString> settingsError = ApplyMeshSettings (fresh, mask, parameters, changed);
    if (settingsError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, GS::UniString ("The mesh was created, but: ") + settingsError.Get ());
    }
    // A creation instruction, not a setting: writing it again could move the mesh to another story.
    fresh.mesh.linkToSettings = before.mesh.linkToSettings;

    if (std::memcmp (static_cast<const void*> (&before), static_cast<const void*> (&fresh), sizeof (API_Element)) == 0) {
        return {};
    }
    err = ACAPI_Element_Change (&fresh, &mask, nullptr, 0, true);
    if (err != NoError) {
        return CreateErrorResponse (err, "The mesh was created, but Archicad refused to apply its settings.");
    }
    element.header = fresh.header;
    return {};
}

GS::Array<GS::UniString> CreateMeshesCommand::GetCreationWarnings (const API_Element& element, const GS::ObjectState& parameters) const
{
    return GetMeshSettingsWarnings (element.header.guid, parameters);
}

// The settings of a frame or a panel class, shared by the schemas of CreateCurtainWalls,
// ModifyCurtainWalls and SetCurtainWallSystemDefaults.
static const char* CWFrameSettingsProperties = R"(
                "width": {
                    "type": "number",
                    "description": "Visible (face) width of the frame profile, a1 + a2 in the API (split evenly).",
                    "exclusiveMinimum": 0.0
                },
                "depth": {
                    "type": "number",
                    "description": "Depth of the frame profile perpendicular to the curtain wall, b1 + b2 in the API.",
                    "exclusiveMinimum": 0.0
                },
                "offset": {
                    "type": "number",
                    "description": "The part of the depth on the outer side of the panels (b2); the rest (depth - offset) is on the inner side (b1). Without it the current outer part is kept (at most the depth).",
                    "minimum": 0.0
                },
                "panelConnectionHole": {
                    "type": "object",
                    "description": "The slot the panels sit in.",
                    "properties": {
                        "depth": { "type": "number", "minimum": 0.0, "description": "Depth of the slot (d)." },
                        "width": { "type": "number", "minimum": 0.0, "description": "Width of the slot (w)." }
                    },
                    "additionalProperties": false
                },
                "libraryPartName": {
                    "type": "string",
                    "description": "The frame object (library part) of the frame, e.g. one of the curtain wall frame objects of the loaded library. Makes the frame library part based."
                },
                "invisible": {
                    "type": "boolean",
                    "description": "true makes the frame Invisible (no geometry). false turns an invisible frame back to its library part."
                },
                "buildingMaterialId": {
                    "$ref": "#/AttributeIdArrayItem",
                    "description": "Building material of the frame."
                },
                "buildingMaterialName": {
                    "type": "string",
                    "description": "Building material of the frame, by name (when buildingMaterialId is not given)."
                },
                "surfaceId": {
                    "$ref": "#/AttributeIdArrayItem",
                    "description": "Surface of the frame. Written to the API structure and, on the placed frames, to the surface override of the frame object (bOverrideSurface + matFrame) that Archicad draws the frame with."
                },
                "surfaceName": {
                    "type": "string",
                    "description": "Surface of the frame, by name (when surfaceId is not given)."
                },
                "profileId": {
                    "$ref": "#/AttributeIdArrayItem",
                    "description": "Custom profile of a profile based frame object: written into its Profile parameter 'ac_beamProfileID' (the 'Profiled Frame' object of the Archicad library has it; name that object in libraryPartName). The API frame structure has no profile field, so a frame object without this parameter reports 'profile' in notKept."
                },
                "profileName": {
                    "type": "string",
                    "description": "Custom profile of the frame, by name (when profileId is not given)."
                },
                "gdlParameters": {
                    "type": "array",
                    "description": "GDL parameters of the library part of the class, by name - what the Custom Settings of the Frame / Panel Settings dialog show (e.g. 'panelBMat', 'matPanel', 'bOverrideSurface' of the generic panel object, 'matFrame', 'ac_beamProfileID' of a frame object). A number, a boolean or a string; for a surface, building material, profile, fill or line type parameter a string is the name of the attribute. Read the names with GetGDLParametersOfElements on a frame or panel of a curtain wall.",
                    "items": {
                        "type": "object",
                        "properties": {
                            "name": { "type": "string", "description": "Name of the GDL parameter (the variable name, not the localized description)." },
                            "value": { "description": "The value: number, boolean or string (the name of the attribute for attribute parameters)." }
                        },
                        "additionalProperties": false,
                        "required": ["name", "value"]
                    }
                })";

static const char* CWPanelSettingsProperties = R"(
                "thickness": {
                    "type": "number",
                    "description": "Thickness of the panel.",
                    "exclusiveMinimum": 0.0
                },
                "libraryPartName": {
                    "type": "string",
                    "description": "The panel object (library part) of the panel class. Makes the panel library part based."
                },
                "generic": {
                    "type": "boolean",
                    "description": "true asks for the API object type Generic instead of a library part based panel. Archicad 29 keeps every panel library part based (reported in notKept); a plain opaque or glass panel is the panel object of the library with another building material."
                },
                "buildingMaterialId": {
                    "$ref": "#/AttributeIdArrayItem",
                    "description": "Building material of the panel. Glass or opaque is a matter of the building material and surfaces: the API has no glazing flag for a panel class. Written to the API structure and, on the placed panels, to the Building Material parameter of the panel object (panelBMat) that Archicad draws the panel with."
                },
                "buildingMaterialName": {
                    "type": "string",
                    "description": "Building material of the panel, by name (when buildingMaterialId is not given)."
                },
                "surfaceId": {
                    "$ref": "#/AttributeIdArrayItem",
                    "description": "Surface of all faces of the panel (outer, inner and edge), overriding the building material's surface. Written to the API structure and, on the placed panels, to the surface override of the panel object (bOverrideSurface + matPanel; the object has one surface for the whole panel, the outer one is used)."
                },
                "surfaceName": {
                    "type": "string",
                    "description": "Surface of all faces of the panel, by name."
                },
                "outerSurfaceId": { "$ref": "#/AttributeIdArrayItem", "description": "Surface of the outer face of the panel." },
                "outerSurfaceName": { "type": "string", "description": "Surface of the outer face of the panel, by name." },
                "innerSurfaceId": { "$ref": "#/AttributeIdArrayItem", "description": "Surface of the inner face of the panel." },
                "innerSurfaceName": { "type": "string", "description": "Surface of the inner face of the panel, by name." },
                "edgeSurfaceId": { "$ref": "#/AttributeIdArrayItem", "description": "Surface of the edges of the panel." },
                "edgeSurfaceName": { "type": "string", "description": "Surface of the edges of the panel, by name." },
                "gdlParameters": {
                    "type": "array",
                    "description": "GDL parameters of the library part of the class, by name - what the Custom Settings of the Frame / Panel Settings dialog show (e.g. 'panelBMat', 'matPanel', 'bOverrideSurface' of the generic panel object, 'matFrame', 'ac_beamProfileID' of a frame object). A number, a boolean or a string; for a surface, building material, profile, fill or line type parameter a string is the name of the attribute. Read the names with GetGDLParametersOfElements on a frame or panel of a curtain wall.",
                    "items": {
                        "type": "object",
                        "properties": {
                            "name": { "type": "string", "description": "Name of the GDL parameter (the variable name, not the localized description)." },
                            "value": { "description": "The value: number, boolean or string (the name of the attribute for attribute parameters)." }
                        },
                        "additionalProperties": false,
                        "required": ["name", "value"]
                    }
                })";

CreateCurtainWallsCommand::CreateCurtainWallsCommand () :
    CreateElementsCommandBase ("CreateCurtainWalls", API_CurtainWallID, "curtainWallsData")
{
}

// Defined with the class helpers below.
static GS::Optional<GS::UniString> ApplyCWClassDefinitionsOfItem (const GS::ObjectState& parameters, API_Element& element, API_ElementMemo& memo);

// The schema properties that define the frame and panel classes of one curtain wall and say how
// they are written and reported; shared by CreateCurtainWalls and ModifyCurtainWalls.
static GS::UniString GetCWClassDefinitionSchemaProperties ()
{
    GS::UniString schema = R"(
                    "frameClasses": {
                        "type": "array",
                        "description": "Frame classes of this curtain wall to create or change, by name. A class with the given name (from the favorite, the tool defaults or the curtain wall itself) is changed; otherwise a new class is added after the existing ones, copied from basedOn (or from the first frame class). Only the given fields are written. The cells refer to the classes by name (leftFrameClassName, ...) or by index (4 = the first frame class).",
                        "items": {
                            "type": "object",
                            "properties": {
                                "name": { "type": "string", "description": "Name of the frame class." },
                                "basedOn": { "type": "string", "description": "Optional name of an existing frame class a new class is copied from, with its frame object. Ignored when the class exists." },)";
    schema += CWFrameSettingsProperties;
    schema += R"(
                            },
                            "additionalProperties": false,
                            "required": ["name"]
                        }
                    },
                    "panelClasses": {
                        "type": "array",
                        "description": "Panel classes of this curtain wall to create or change, by name, as frameClasses. E.g. a solid sheet, a perforated sheet and a glass class in one grid: the same panel object with another building material or surface each. The cells refer to the classes by name (panelClassName) or by index (1 = the first panel class).",
                        "items": {
                            "type": "object",
                            "properties": {
                                "name": { "type": "string", "description": "Name of the panel class." },
                                "basedOn": { "type": "string", "description": "Optional name of an existing panel class a new class is copied from, with its panel object. Ignored when the class exists." },)";
    schema += CWPanelSettingsProperties;
    schema += R"(
                            },
                            "additionalProperties": false,
                            "required": ["name"]
                        }
                    },
                    "boundaryFrame": {
                        "type": "object",
                        "description": "Settings of the boundary frames (the frames around the curtain wall).",
                        "properties": {)";
    schema += CWFrameSettingsProperties;
    schema += R"(
                        },
                        "additionalProperties": false
                    },
                    "cornerFrame": {
                        "type": "object",
                        "description": "Settings of the corner frames (between two segments).",
                        "properties": {)";
    schema += CWFrameSettingsProperties;
    schema += R"(
                        },
                        "additionalProperties": false
                    },
                    "boundaryFramePosition": {
                        "type": "string",
                        "enum": ["Outside", "Center", "Inside"],
                        "description": "Position of the boundary frames relative to the reference line."
                    },
                    "subelementWrite": {
                        "type": "string",
                        "enum": ["auto", "parameters", "customized", "none"],
                        "description": "How the GDL parameters of a class (the surface, the panel building material, the frame profile, gdlParameters) get onto the placed frames and panels, which is where Archicad draws them from. 'parameters': written on every frame/panel of the class, which stays in its class. 'customized': the same, and the frame/panel is made a customized one (Archicad then keeps its own settings, but it no longer follows its class). 'auto' (the default): 'parameters' first, 'customized' for a subelement that did not keep them. 'none': nothing is written on the subelements, the result is only read back and reported."
                    },
                    "listSubelements": {
                        "type": "boolean",
                        "description": "Also return the element ids of the frames and panels of every reported class (e.g. for SetGDLParametersOfElements). The default is false: only their count."
                    },
                    "readBack": {
                        "type": "boolean",
                        "description": "Return the 'curtainWall' report (all frame and panel classes of the curtain wall as read back from it and from its frames and panels) even when the item defines no class. The default is false."
                    })";
    return schema;
}

GS::Optional<GS::UniString> CreateCurtainWallsCommand::GetInputParametersSchema () const
{
    GS::UniString schema = R"({
    "type": "object",
    "properties": {
        "curtainWallsData": {
            "type": "array",
            "description": "Array of data to create Curtain Walls.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Curtain Wall. Everything not given here - the frame and panel classes, the surfaces, the boundary and corner frames, the pattern - comes from the favorite or from the Curtain Wall tool defaults of the open project. With frameClasses / panelClasses / boundaryFrame / cornerFrame the classes are defined for this curtain wall alone (the tool defaults are not touched), written to its frames and panels and read back: see 'curtainWall' in the response.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "useExtDefaults": {
                        "type": "boolean",
                        "description": "Experimental (not verified live): apply the favorite with ACAPI_Element_ChangeDefaultsExt including its subelement defaults and read the Curtain Wall defaults with ACAPI_Element_GetDefaultsExt (e.g. for the class surfaces). The default is false (the verified plain calls)."
                    },
                    "coordinates": {
                        "type": "array",
                        "description": "The 2D coordinates of the reference line of the curtain wall on the floor plan. Each pair of consecutive coordinates becomes one straight segment, so two coordinates give a single-segment curtain wall.",
                        "items": {
                            "$ref": "#/Coordinate2D"
                        },
                        "minItems": 2
                    },
                    "zCoordinate": {
                        "type": "number",
                        "description": "Optional Z coordinate (absolute elevation) of the bottom of the curtain wall. When omitted, the base level of the favorite (or of the Curtain Wall tool defaults) relative to the floor is kept."
                    },
                    "floorIndex": {
                        "type": "integer",
                        "description": "Optional floor index. When omitted, derived from zCoordinate if that is given, otherwise the current story."
                    },
                    "height": {
                        "type": "number",
                        "description": "Optional height of the curtain wall. When omitted, the height of the favorite (or of the Curtain Wall tool defaults) is kept.",
                        "exclusiveMinimum": 0.0
                    },
                    "primaryPattern": {
                        "$ref": "#/CurtainWallPattern",
                        "description": "Optional column pattern: the sizes of the columns along the segment (the primary grid). When omitted, the pattern of the favorite (or of the tool defaults) is kept."
                    },
                    "secondaryPattern": {
                        "$ref": "#/CurtainWallPattern",
                        "description": "Optional row pattern: the sizes of the rows from the bottom up (the secondary grid). When omitted, the pattern of the favorite (or of the tool defaults) is kept."
                    },
                    "cells": {
                        "type": "array",
                        "description": "Optional assignment of panel and frame classes to the cells of the pattern unit. The unit repeats along and up the segment, so an assignment applies to every repetition of that cell. A cell not listed here keeps the assignment of the favorite (or of the tool defaults) when the pattern is unchanged, otherwise the assignment of the first default cell.",
                        "items": {
                            "$ref": "#/CurtainWallPatternCell"
                        }
                    },)";
    schema += GetCWClassDefinitionSchemaProperties ();
    schema += R"(
                },
                "additionalProperties": false,
                "required": [
                    "coordinates"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "curtainWallsData"
    ]
})";
    return schema;
}

// A list of numbers read with ObjectState::Get<GS::Array<double>> does not convert integer items
// (their bit pattern is taken as a double), so the items are collected one by one.
class DoubleListCollector : public GS::ObjectState::Processor
{
public:
    virtual void IntFound (const GS::String&, Int64 value) override
    {
        values.Push (static_cast<double> (value));
    }

    virtual void UIntFound (const GS::String&, UInt64 value) override
    {
        values.Push (static_cast<double> (value));
    }

    virtual void RealFound (const GS::String&, double value) override
    {
        values.Push (value);
    }

    virtual void BoolFound (const GS::String&, bool) override
    {
        failed = true;
    }

    virtual void StringFound (const GS::String&, const GS::UniString&) override
    {
        failed = true;
    }

    virtual bool ObjectFound (const GS::String&, const GS::ObjectState&) override
    {
        failed = true;
        return false;
    }

    virtual bool ListFound (const GS::String&) override
    {
        return !failed;
    }

    virtual void ListEntered (const GS::String&) override
    {
        if (++depth > 1) {
            failed = true;
        }
    }

    virtual void ListExited (const GS::String&) override
    {
        --depth;
    }

    bool Get (GS::Array<double>& outValues) const
    {
        if (failed) {
            return false;
        }
        outValues = values;
        return true;
    }

private:
    GS::Array<double> values;
    Int32 depth = 0;
    bool failed = false;
};

static bool GetDoubleList (const GS::ObjectState& parameters, const char* fieldName, GS::Array<double>& outValues)
{
    if (!parameters.IsList (fieldName)) {
        return false;
    }
    DoubleListCollector collector;
    parameters.Enumerate (fieldName, collector);
    return collector.Get (outValues);
}

template <typename T>
static void ReplaceCWPatternArray (T*& array, const GS::Array<T>& values)
{
    if (array != nullptr) {
        BMpKill (reinterpret_cast<GSPtr*> (&array));
    }
    array = reinterpret_cast<T*> (BMpAllClear (values.GetSize () * sizeof (T)));
    for (UIndex i = 0; i < values.GetSize (); ++i) {
        array[i] = values[i];
    }
}

// Rewrites the column (primary) or row (secondary) pattern of the segment from the "sizes",
// "logic", "origin" and "flexibleIndices" fields. Returns the reason when the fields are invalid.
static GS::Optional<GS::UniString> ApplyCurtainWallPattern (const GS::ObjectState& patternOS, const char* fieldName, API_CWSegmentPatternData& pattern)
{
    GS::Array<double> sizes;
    if (!GetDoubleList (patternOS, "sizes", sizes) || sizes.IsEmpty ()) {
        return GS::UniString (fieldName) + ".sizes must be a non-empty list of numbers.";
    }
    for (double size : sizes) {
        if (size <= 0.0) {
            return GS::UniString (fieldName) + ".sizes must only contain positive numbers.";
        }
    }

    GS::UniString logic;
    if (patternOS.Get ("logic", logic)) {
        if (logic == "FixedSizes") {
            pattern.logic = APICWSePL_FixedSizes;
        } else if (logic == "BestDivision") {
            pattern.logic = APICWSePL_BestDivision;
        } else {
            return GS::UniString (fieldName) + ".logic must be 'FixedSizes' or 'BestDivision'.";
        }
    } else if (pattern.logic == APICWSePL_NumberOfDivisions) {
        // The number-of-divisions logic of the favorite or the tool defaults has no meaning
        // for an explicitly given list of sizes.
        pattern.logic = APICWSePL_FixedSizes;
    }

    GS::UniString origin;
    if (patternOS.Get ("origin", origin)) {
        if (origin == "StartWithPattern") {
            pattern.gridOriginType = APICWSeGridOrigin_StartWithPattern;
        } else if (origin == "StartFromCenter") {
            pattern.gridOriginType = APICWSeGridOrigin_StartFromCenter;
        } else if (origin == "AlignToCenter") {
            pattern.gridOriginType = APICWSeGridOrigin_AlignToCenter;
        } else if (origin == "EndWithPattern") {
            pattern.gridOriginType = APICWSeGridOrigin_EndWithPattern;
        } else {
            return GS::UniString (fieldName) + ".origin must be 'StartWithPattern', 'StartFromCenter', 'AlignToCenter' or 'EndWithPattern'.";
        }
    }

    const UInt32 nPattern = sizes.GetSize ();

    // Which columns/rows may be stretched by the best-division logic: the given ones, or all of
    // them. Always rewritten, because the flexible indices of the defaults belong to the default
    // pattern and may be out of range for the new one.
    GS::Array<UInt32> flexibleIDs;
    if (patternOS.Contains ("flexibleIndices")) {
        GS::Array<double> flexibleIndices;
        if (!GetDoubleList (patternOS, "flexibleIndices", flexibleIndices)) {
            return GS::UniString (fieldName) + ".flexibleIndices must be a list of integers.";
        }
        for (double flexibleIndex : flexibleIndices) {
            if (flexibleIndex < 0.0 || flexibleIndex >= static_cast<double> (nPattern) || flexibleIndex != static_cast<double> (static_cast<Int64> (flexibleIndex))) {
                return GS::UniString (fieldName) + GS::UniString::Printf (".flexibleIndices must only contain indices from 0 to %u.", nPattern - 1);
            }
            const UInt32 id = static_cast<UInt32> (flexibleIndex);
            if (!flexibleIDs.Contains (id)) {
                flexibleIDs.Push (id);
            }
        }
    } else {
        for (UInt32 i = 0; i < nPattern; ++i) {
            flexibleIDs.Push (i);
        }
    }

    ReplaceCWPatternArray (pattern.pattern, sizes);
    pattern.nPattern = nPattern;
    pattern.endWithID = nPattern - 1;
    ReplaceCWPatternArray (pattern.flexibleIDs, flexibleIDs);
    pattern.nFlexibleIDs = flexibleIDs.GetSize ();
    pattern.nDivisions = 1;

    return {};
}

static GS::Optional<GS::UniString> ApplyCurtainWallPatternCells (const GS::Array<GS::ObjectState>& cells, const API_Element& element, API_ElementMemo& memo, bool patternChanged)
{
    const UInt32 nColumns = memo.cWSegPrimaryPattern.nPattern;
    const UInt32 nRows = memo.cWSegSecondaryPattern.nPattern;
    const UInt32 nCells = nColumns * nRows;
    if (nCells == 0) {
        return GS::UniString ("The curtain wall has no pattern cells.");
    }
    if (cells.IsEmpty () && !patternChanged) {
        return {};
    }

    const UInt32 nDefaultCells = memo.cWSegPatternCells != nullptr
        ? static_cast<UInt32> (BMpGetSize (reinterpret_cast<GSPtr> (memo.cWSegPatternCells)) / sizeof (API_CWSegmentPatternCellData))
        : 0;
    const UInt32 nPanelClasses = memo.cWallPanelDefaults != nullptr
        ? static_cast<UInt32> (BMpGetSize (reinterpret_cast<GSPtr> (memo.cWallPanelDefaults)) / sizeof (API_CWPanelType))
        : element.curtainWall.nPanelDefaults;
    const UInt32 nFrameClasses = memo.cWallFrameDefaults != nullptr
        ? static_cast<UInt32> (BMpGetSize (reinterpret_cast<GSPtr> (memo.cWallFrameDefaults)) / sizeof (API_CWFrameType))
        : element.curtainWall.nFrameDefaults;

    // Every cell starts from the matching default cell when the pattern is the default one,
    // otherwise from the first default cell (or a plain cell when there is none).
    API_CWSegmentPatternCellData templateCell = {};
    templateCell.crossingFrameType = APICWCFT_NoCrossingFrame;
    templateCell.leftPanelID = APICWPanelClass_FirstCustomClass;
    templateCell.rightPanelID = APICWPanelClass_FirstCustomClass;
    templateCell.leftFrameID = APICWFrameClass_Division;
    templateCell.bottomFrameID = APICWFrameClass_Division;
    templateCell.crossingFrameID = APICWFrameClass_Division;
    if (nDefaultCells > 0) {
        templateCell = memo.cWSegPatternCells[0];
    }

    auto newCells = reinterpret_cast<API_CWSegmentPatternCellData*> (BMpAllClear (nCells * sizeof (API_CWSegmentPatternCellData)));
    for (UInt32 i = 0; i < nCells; ++i) {
        newCells[i] = (nDefaultCells == nCells) ? memo.cWSegPatternCells[i] : templateCell;
    }
    const GS::OnExit newCellsGuard ([&newCells] () {
        if (newCells != nullptr) {
            BMpKill (reinterpret_cast<GSPtr*> (&newCells));
        }
    });

    const auto isValidPanelClass = [&] (Int32 index) {
        return index == APICWPanelClass_Deleted ||
               (index >= APICWPanelClass_FirstCustomClass && static_cast<UInt32> (index - APICWPanelClass_FirstCustomClass) < nPanelClasses);
    };
    const auto isValidFrameClass = [&] (Int32 index) {
        return index == APICWFrameClass_Merged || index == APICWFrameClass_Division || index == APICWFrameClass_Corner || index == APICWFrameClass_Boundary ||
               (index >= APICWFrameClass_FirstCustomClass && static_cast<UInt32> (index - APICWFrameClass_FirstCustomClass) < nFrameClasses);
    };

    // A class of a cell is given by its index (as Archicad numbers the classes) or by its name:
    // the name of a panel or frame class of the curtain wall, or "Deleted" (no panel), "Merged"
    // (no frame), "Division", "Corner", "Boundary" for the built-in ones.
    const auto readClass = [&] (const GS::ObjectState& cellOS, UIndex i, const char* indexField, const char* nameField, bool isFrame,
                                GS::Optional<UInt32>& classId) -> GS::Optional<GS::UniString> {
        classId.Clear ();
        Int32 classIndex = 0;
        if (cellOS.Get (indexField, classIndex)) {
            if (isFrame ? !isValidFrameClass (classIndex) : !isValidPanelClass (classIndex)) {
                return isFrame
                    ? GS::UniString::Printf ("cells[%u].%s %d is not a frame class of the curtain wall (0 to 3, or 4 to %u).", i, indexField, classIndex, APICWFrameClass_FirstCustomClass + nFrameClasses - 1)
                    : GS::UniString::Printf ("cells[%u].%s %d is not a panel class of the curtain wall (0 or 1 to %u).", i, indexField, classIndex, nPanelClasses);
            }
            classId = static_cast<UInt32> (classIndex);
            return {};
        }
        GS::UniString className;
        if (!cellOS.Get (nameField, className)) {
            return {};
        }
        if (isFrame) {
            for (UInt32 k = 0; k < nFrameClasses && memo.cWallFrameDefaults != nullptr; ++k) {
                if (GS::UniString (memo.cWallFrameDefaults[k].className) == className) {
                    classId = APICWFrameClass_FirstCustomClass + k;
                    return {};
                }
            }
            if (className == "Merged") {
                classId = static_cast<UInt32> (APICWFrameClass_Merged);
            } else if (className == "Division") {
                classId = static_cast<UInt32> (APICWFrameClass_Division);
            } else if (className == "Corner") {
                classId = static_cast<UInt32> (APICWFrameClass_Corner);
            } else if (className == "Boundary") {
                classId = static_cast<UInt32> (APICWFrameClass_Boundary);
            } else {
                return GS::UniString::Printf ("cells[%u].%s: the curtain wall has no frame class named '%T'.", i, nameField, className.ToPrintf ());
            }
            return {};
        }
        for (UInt32 k = 0; k < nPanelClasses && memo.cWallPanelDefaults != nullptr; ++k) {
            if (GS::UniString (memo.cWallPanelDefaults[k].className) == className) {
                classId = APICWPanelClass_FirstCustomClass + k;
                return {};
            }
        }
        if (className == "Deleted") {
            classId = static_cast<UInt32> (APICWPanelClass_Deleted);
            return {};
        }
        return GS::UniString::Printf ("cells[%u].%s: the curtain wall has no panel class named '%T'.", i, nameField, className.ToPrintf ());
    };

    for (UIndex i = 0; i < cells.GetSize (); ++i) {
        const GS::ObjectState& cellOS = cells[i];
        Int32 columnIndex = -1;
        Int32 rowIndex = -1;
        cellOS.Get ("columnIndex", columnIndex);
        cellOS.Get ("rowIndex", rowIndex);
        if (columnIndex < 0 || static_cast<UInt32> (columnIndex) >= nColumns) {
            return GS::UniString::Printf ("cells[%u].columnIndex must be between 0 and %u (the pattern has %u columns).", i, nColumns - 1, nColumns);
        }
        if (rowIndex < 0 || static_cast<UInt32> (rowIndex) >= nRows) {
            return GS::UniString::Printf ("cells[%u].rowIndex must be between 0 and %u (the pattern has %u rows).", i, nRows - 1, nRows);
        }
        // Cells are stored row by row from the bottom row, each row from the start of the segment.
        API_CWSegmentPatternCellData& cell = newCells[static_cast<UInt32> (rowIndex) * nColumns + static_cast<UInt32> (columnIndex)];

        GS::Optional<UInt32> classId;
        auto classError = readClass (cellOS, i, "panelClassIndex", "panelClassName", false, classId);
        if (classError.HasValue ()) {
            return classError;
        }
        if (classId.HasValue ()) {
            cell.leftPanelID = classId.Get ();
            cell.rightPanelID = classId.Get ();
        }
        classError = readClass (cellOS, i, "rightPanelClassIndex", "rightPanelClassName", false, classId);
        if (classError.HasValue ()) {
            return classError;
        }
        if (classId.HasValue ()) {
            cell.rightPanelID = classId.Get ();
        }
        classError = readClass (cellOS, i, "leftFrameClassIndex", "leftFrameClassName", true, classId);
        if (classError.HasValue ()) {
            return classError;
        }
        if (classId.HasValue ()) {
            cell.leftFrameID = classId.Get ();
        }
        classError = readClass (cellOS, i, "bottomFrameClassIndex", "bottomFrameClassName", true, classId);
        if (classError.HasValue ()) {
            return classError;
        }
        if (classId.HasValue ()) {
            cell.bottomFrameID = classId.Get ();
        }
        classError = readClass (cellOS, i, "crossingFrameClassIndex", "crossingFrameClassName", true, classId);
        if (classError.HasValue ()) {
            return classError;
        }
        if (classId.HasValue ()) {
            cell.crossingFrameID = classId.Get ();
        }
        GS::UniString crossingFrameType;
        if (cellOS.Get ("crossingFrameType", crossingFrameType)) {
            if (crossingFrameType == "None") {
                cell.crossingFrameType = APICWCFT_NoCrossingFrame;
            } else if (crossingFrameType == "FromBottomLeftToTopRight") {
                cell.crossingFrameType = APICWCFT_FromBottomLeftToTopRight;
            } else if (crossingFrameType == "FromTopLeftToBottomRight") {
                cell.crossingFrameType = APICWCFT_FromTopLeftToBottomRight;
            } else {
                return GS::UniString::Printf ("cells[%u].crossingFrameType must be 'None', 'FromBottomLeftToTopRight' or 'FromTopLeftToBottomRight'.", i);
            }
        }
    }

    if (memo.cWSegPatternCells != nullptr) {
        BMpKill (reinterpret_cast<GSPtr*> (&memo.cWSegPatternCells));
    }
    memo.cWSegPatternCells = newCells;
    newCells = nullptr;

    return {};
}

GS::Optional<GS::ObjectState> CreateCurtainWallsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    GS::Array<GS::ObjectState> coordinates;
    parameters.Get ("coordinates", coordinates);
    if (coordinates.GetSize () < 2) {
        return CreateErrorResponse (APIERR_BADPARS, "coordinates must have at least 2 points.");
    }
    for (UIndex i = 1; i < coordinates.GetSize (); ++i) {
        if (IsSame2DCoordinate (coordinates[i - 1], coordinates[i])) {
            return CreateErrorResponse (APIERR_BADPARS, GS::UniString::Printf ("Zero-length segment: coordinates[%u] and coordinates[%u] are identical.", i - 1, i));
        }
    }

    // The bottom of the curtain wall. planeOffset is what ACAPI_Element_Create places the base
    // surface by (storyRelLevel is read back, but not applied on creation - confirmed live).
    // Without zCoordinate the base level of the favorite (or of the tool defaults) is kept,
    // on the given floorIndex or on the current story.
    double zCoordinate = 0.0;
    short floorIndex = 0;
    if (parameters.Get ("zCoordinate", zCoordinate)) {
        const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", zCoordinate, stories);
        element.header.floorInd = floorIndexAndOffset.first;
        element.curtainWall.planeOffset = floorIndexAndOffset.second;
        element.curtainWall.storyRelLevel = floorIndexAndOffset.second;
    } else if (parameters.Get ("floorIndex", floorIndex)) {
        element.header.floorInd = floorIndex;
    }

    // The element arrives filled from the Curtain Wall tool defaults, with the item's favorite
    // (favoriteName) already applied to them by CreateElementsCommandBase: the frame and panel
    // classes, surfaces, boundary and corner frames and the pattern all come from there. Only
    // the fields the item names are written here.
    double height = 0.0;
    if (parameters.Get ("height", height)) {
        element.curtainWall.height = height;
    }

    // The reference polyline: memo.coords holds the vertices from index 1 (index 0 is unused,
    // as in every polygon memo), and every pair of consecutive vertices is one segment.
    const UInt32 nCoords = coordinates.GetSize ();
    if (memo.coords != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.coords));
    }
    if (memo.parcs != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.parcs));
    }
    memo.coords = reinterpret_cast<API_Coord**> (BMAllocateHandle ((nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    for (UIndex i = 0; i < nCoords; ++i) {
        (*memo.coords)[i + 1] = Get2DCoordinateFromObjectState (coordinates[i]);
    }
    element.curtainWall.nSegments = nCoords - 1;

    // The frame and panel classes of this curtain wall (and its boundary and corner frames), in
    // the memo the element is created from - as Do_CreateCurtainWall_UsingPattern of the API
    // DevKit does - before the cells, which may refer to the new classes.
    const auto classError = ApplyCWClassDefinitionsOfItem (parameters, element, memo);
    if (classError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, classError.Get ());
    }

    bool patternChanged = false;
    const GS::ObjectState* primaryPattern = parameters.Get ("primaryPattern");
    if (primaryPattern != nullptr) {
        const auto error = ApplyCurtainWallPattern (*primaryPattern, "primaryPattern", memo.cWSegPrimaryPattern);
        if (error.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, error.Get ());
        }
        patternChanged = true;
    }
    const GS::ObjectState* secondaryPattern = parameters.Get ("secondaryPattern");
    if (secondaryPattern != nullptr) {
        const auto error = ApplyCurtainWallPattern (*secondaryPattern, "secondaryPattern", memo.cWSegSecondaryPattern);
        if (error.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, error.Get ());
        }
        patternChanged = true;
    }

    GS::Array<GS::ObjectState> cells;
    parameters.Get ("cells", cells);
    const auto cellsError = ApplyCurtainWallPatternCells (cells, element, memo, patternChanged);
    if (cellsError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, cellsError.Get ());
    }

    return {};
}

// ============================================================================
// SetCurtainWallSystemDefaults - defines the frame and panel classes, the boundary and corner
// frames and optionally the pattern of the Curtain Wall tool defaults, so that CreateCurtainWalls
// and CreateFavoritesFromDefaults (or the favorite saved by this command) use them.
// ============================================================================

static constexpr double CurtainWallDefaultsEps = 1e-6;

static GS::UniString GetCWClassName (const GS::uchar_t* className)
{
    return GS::UniString (className);
}

static void SetCWClassName (GS::uchar_t* className, const GS::UniString& name)
{
    const GS::UniString truncated = name.GetSubstring (0, GS::Min (name.GetLength (), static_cast<USize> (255)));
    GS::ucscpy (className, truncated.ToUStr ().Get ());
}

// Resolves an attribute given by "<idField>" (an AttributeIdArrayItem) or by "<nameField>" (its
// name), as CreateProfilesFromPolygons does. `found` tells whether either field was given.
static GS::Optional<GS::UniString> ResolveCWAttribute (const GS::ObjectState& os, const char* idField, const char* nameField, API_AttrTypeID typeId,
                                                       API_AttributeIndex& index, bool& found)
{
    found = false;
    GS::ObjectState attributeId;
    if (os.Get (idField, attributeId)) {
        API_Attribute attribute = {};
        attribute.header.typeID = typeId;
        attribute.header.guid = GetGuidFromAttributesArrayItem (attributeId);
        if (ACAPI_Attribute_Get (&attribute) != NoError) {
            return GS::UniString::Printf ("The attribute given in '%s' does not exist.", idField);
        }
        index = attribute.header.index;
        found = true;
        return {};
    }
    GS::UniString name;
    if (os.Get (nameField, name)) {
        API_Attribute attribute = {};
        attribute.header.typeID = typeId;
        attribute.header.uniStringNamePtr = &name;
        if (ACAPI_Attribute_Get (&attribute) != NoError) {
            return GS::UniString::Printf ("No attribute named '%T' (%s).", name.ToPrintf (), nameField);
        }
        index = attribute.header.index;
        found = true;
    }
    return {};
}

// The library part of a frame or panel class: its index and the guid in its own unique id
// ("{main guid}-{revision guid}"), which the subelement keeps in symbolID.
static GS::Optional<GS::UniString> ResolveCWLibraryPart (const GS::UniString& name, Int32& libInd, API_Guid& symbolGuid)
{
    API_LibPart libPart = {};
    GS::ucscpy (libPart.docu_UName, name.ToUStr ());
    const GSErrCode err = ACAPI_LibraryPart_Search (&libPart, false, true);
    delete libPart.location;
    if (err != NoError) {
        return GS::UniString::Printf ("No library part named '%T' is loaded.", name.ToPrintf ());
    }
    libInd = libPart.index;
    symbolGuid = APINULLGuid;
    const std::string ownUnID (libPart.ownUnID);
    if (ownUnID.size () >= 38 && ownUnID[0] == '{') {
        symbolGuid = APIGuidFromString (ownUnID.substr (1, 36).c_str ());
    }
    return {};
}

static void SetCWOverriddenSurface (API_OverriddenAttribute& attr, API_AttributeIndex index)
{
#ifdef ServerMainVers_2700
    attr.hasValue = true;
    attr.value = index;
#else
    attr.overridden = true;
    attr.attributeIndex = index;
#endif
}

static bool GetCWOverriddenSurface (const API_OverriddenAttribute& attr, API_AttributeIndex& index)
{
#ifdef ServerMainVers_2700
    index = attr.value;
    return attr.hasValue;
#else
    index = attr.attributeIndex;
    return attr.overridden;
#endif
}

// A GDL parameter of the library part of a frame or panel class. The frame and panel objects of
// the Archicad library draw themselves from their own parameters ('panelBMat', 'bOverrideSurface',
// 'matPanel' of "CW Panel"; 'bOverrideSurface', 'matFrame', 'ac_beamProfileID' of the frame
// objects), not from the surface fields of API_CWPanelType / API_CWFrameType - so a surface or a
// panel building material only shows when it is written there. `field` is the input field the
// value stands for in notKept; an optional value is skipped when the object has no such parameter.
struct CWGdlValue {
    enum Kind { Number, Bool, String };
    GS::String name;
    Kind kind = Number;
    double number = 0.0;
    GS::UniString string;
    GS::UniString field;
    bool optional = false;
};

static CWGdlValue CreateCWGdlNumber (const char* name, double number, const char* field, bool optional)
{
    CWGdlValue value;
    value.name = name;
    value.kind = CWGdlValue::Number;
    value.number = number;
    value.field = field;
    value.optional = optional;
    return value;
}

static CWGdlValue CreateCWGdlBool (const char* name, bool on, const char* field, bool optional)
{
    CWGdlValue value;
    value.name = name;
    value.kind = CWGdlValue::Bool;
    value.number = on ? 1.0 : 0.0;
    value.field = field;
    value.optional = optional;
    return value;
}

// Reads the "gdlParameters" list of a frame or panel item.
static GS::Optional<GS::UniString> ReadCWGdlParameters (const GS::ObjectState& os, const GS::UniString& path, GS::Array<CWGdlValue>& gdl)
{
    GS::Array<GS::ObjectState> items;
    if (!os.Get ("gdlParameters", items)) {
        return {};
    }
    for (UIndex i = 0; i < items.GetSize (); ++i) {
        const GS::ObjectState& item = items[i];
        GS::UniString name;
        if (!item.Get ("name", name) || name.IsEmpty ()) {
            return path + GS::UniString::Printf (".gdlParameters[%u]: missing name.", i);
        }
        if (!item.Contains ("value")) {
            return path + GS::UniString::Printf (".gdlParameters[%u]: missing value.", i);
        }
        CWGdlValue value;
        value.name = GS::String (name.ToCStr ().Get ());
        value.field = "gdlParameters." + name;
        bool ok = false;
        switch (item.GetType ("value")) {
            case GS::ObjectState::Bool: {
                bool on = false;
                ok = item.Get ("value", on);
                value.kind = CWGdlValue::Bool;
                value.number = on ? 1.0 : 0.0;
            } break;
            case GS::ObjectState::Int: {
                Int32 number = 0;
                ok = item.Get ("value", number);
                value.number = static_cast<double> (number);
            } break;
            case GS::ObjectState::UInt: {
                UInt32 number = 0;
                ok = item.Get ("value", number);
                value.number = static_cast<double> (number);
            } break;
            case GS::ObjectState::Real: {
                ok = item.Get ("value", value.number);
            } break;
            case GS::ObjectState::String: {
                ok = item.Get ("value", value.string);
                value.kind = CWGdlValue::String;
            } break;
            default:
                break;
        }
        if (!ok) {
            return path + GS::UniString::Printf (".gdlParameters[%u].value must be a number, a boolean or a string.", i);
        }
        gdl.Push (value);
    }
    return {};
}

// What a frame item asks for, kept to check after the change that Archicad kept it.
struct CWFrameRequest {
    GS::Optional<double> width;
    GS::Optional<double> depth;
    GS::Optional<double> offset;
    GS::Optional<double> holeDepth;
    GS::Optional<double> holeWidth;
    GS::Optional<Int32> libInd;
    GS::Optional<bool> invisible;
    GS::Optional<API_AttributeIndex> buildingMaterial;
    GS::Optional<API_AttributeIndex> surface;
    GS::Optional<API_AttributeIndex> profile;
    GS::Array<CWGdlValue> gdl;
};

struct CWPanelRequest {
    GS::Optional<double> thickness;
    GS::Optional<Int32> libInd;
    GS::Optional<bool> generic;
    GS::Optional<API_AttributeIndex> buildingMaterial;
    GS::Optional<API_AttributeIndex> outerSurface;
    GS::Optional<API_AttributeIndex> innerSurface;
    GS::Optional<API_AttributeIndex> edgeSurface;
    GS::Array<CWGdlValue> gdl;
};

// Writes the fields of a frame item into `frame`. The width of the profile is a1 + a2 (split
// evenly, as the Frame Settings dialog does), the depth b1 + b2, and the offset b2 - the part of
// the depth on the outer side of the panels; b1 is the rest.
static GS::Optional<GS::UniString> ApplyCWFrameSettings (const GS::ObjectState& os, const GS::UniString& path, API_CWFrameType& frame, CWFrameRequest& request)
{
    double value = 0.0;
    if (os.Get ("width", value)) {
        if (value <= 0.0) {
            return path + ".width must be positive.";
        }
        frame.a1 = value / 2.0;
        frame.a2 = value / 2.0;
        request.width = value;
    }

    const bool hasDepth = os.Get ("depth", value);
    const double depth = hasDepth ? value : frame.b1 + frame.b2;
    if (hasDepth && depth <= 0.0) {
        return path + ".depth must be positive.";
    }
    double offset = frame.b2;
    const bool hasOffset = os.Get ("offset", offset);
    if (hasOffset && (offset < 0.0 || offset > depth + CurtainWallDefaultsEps)) {
        return path + GS::UniString::Printf (".offset must be between 0 and the depth of the frame (%.4f).", depth);
    }
    if (!hasOffset && offset > depth) {
        offset = depth;
    }
    if (hasDepth || hasOffset) {
        frame.b2 = offset;
        frame.b1 = depth - offset;
        request.depth = depth;
        request.offset = offset;
    }

    GS::ObjectState hole;
    if (os.Get ("panelConnectionHole", hole)) {
        if (hole.Get ("depth", value)) {
            if (value < 0.0) {
                return path + ".panelConnectionHole.depth must not be negative.";
            }
            frame.d = value;
            request.holeDepth = value;
        }
        if (hole.Get ("width", value)) {
            if (value < 0.0) {
                return path + ".panelConnectionHole.width must not be negative.";
            }
            frame.w = value;
            request.holeWidth = value;
        }
    }

    bool invisible = false;
    const bool hasInvisible = os.Get ("invisible", invisible);
    GS::UniString libraryPartName;
    if (os.Get ("libraryPartName", libraryPartName)) {
        if (hasInvisible && invisible) {
            return path + ": libraryPartName and invisible: true exclude each other.";
        }
        Int32 libInd = 0;
        API_Guid symbolGuid = APINULLGuid;
        const auto error = ResolveCWLibraryPart (libraryPartName, libInd, symbolGuid);
        if (error.HasValue ()) {
            return path + ".libraryPartName: " + error.Get ();
        }
        frame.objectType = APICWFrObjectType_GDL;
        frame.hasSymbol = true;
        frame.libInd = libInd;
        if (symbolGuid != APINULLGuid) {
            frame.symbolID = symbolGuid;
        }
        request.libInd = libInd;
        request.invisible = false;
    } else if (hasInvisible) {
        if (invisible) {
            frame.objectType = APICWFrObjectType_Invisible;
        } else if (frame.objectType != APICWFrObjectType_GDL) {
            if (frame.libInd <= 0) {
                return path + ": invisible: false needs libraryPartName, because the frame class has no library part to show.";
            }
            frame.objectType = APICWFrObjectType_GDL;
        }
        request.invisible = invisible;
    }

    API_AttributeIndex index = {};
    bool found = false;
    auto error = ResolveCWAttribute (os, "buildingMaterialId", "buildingMaterialName", API_BuildingMaterialID, index, found);
    if (error.HasValue ()) {
        return path + ": " + error.Get ();
    }
    if (found) {
        frame.buildingMaterial = index;
        request.buildingMaterial = index;
    }
    error = ResolveCWAttribute (os, "surfaceId", "surfaceName", API_MaterialID, index, found);
    if (error.HasValue ()) {
        return path + ": " + error.Get ();
    }
    if (found) {
        frame.material = index;
        frame.useOwnMaterial = true;
        request.surface = index;
        // The frame objects of the library take their surface from these two parameters.
        request.gdl.Push (CreateCWGdlBool ("bOverrideSurface", true, "surface", true));
        request.gdl.Push (CreateCWGdlNumber ("matFrame", GetAttributeIndex (index), "surface", true));
    }
    // The API frame has no profile field: the profile of a profile based frame object is its
    // Profile parameter (ac_beamProfileID of "Profiled Frame").
    error = ResolveCWAttribute (os, "profileId", "profileName", API_ProfileID, index, found);
    if (error.HasValue ()) {
        return path + ": " + error.Get ();
    }
    if (found) {
        request.profile = index;
        request.gdl.Push (CreateCWGdlNumber ("ac_beamProfileID", GetAttributeIndex (index), "profile", false));
    }
    error = ReadCWGdlParameters (os, path, request.gdl);
    if (error.HasValue ()) {
        return error;
    }
    return {};
}

static GS::Optional<GS::UniString> ApplyCWPanelSettings (const GS::ObjectState& os, const GS::UniString& path, API_CWPanelType& panel, CWPanelRequest& request)
{
    double value = 0.0;
    if (os.Get ("thickness", value)) {
        if (value <= 0.0) {
            return path + ".thickness must be positive.";
        }
        panel.thickness = value;
        request.thickness = value;
    }

    bool generic = false;
    const bool hasGeneric = os.Get ("generic", generic);
    GS::UniString libraryPartName;
    if (os.Get ("libraryPartName", libraryPartName)) {
        if (hasGeneric && generic) {
            return path + ": libraryPartName and generic: true exclude each other.";
        }
        Int32 libInd = 0;
        API_Guid symbolGuid = APINULLGuid;
        const auto error = ResolveCWLibraryPart (libraryPartName, libInd, symbolGuid);
        if (error.HasValue ()) {
            return path + ".libraryPartName: " + error.Get ();
        }
        panel.objectType = APICWPaObjectType_GDL;
        panel.hasSymbol = true;
        panel.libInd = libInd;
        if (symbolGuid != APINULLGuid) {
            panel.symbolID = symbolGuid;
        }
        request.libInd = libInd;
        request.generic = false;
    } else if (hasGeneric) {
        if (generic) {
            panel.objectType = APICWPaObjectType_Generic;
            panel.hasSymbol = false;
        } else if (panel.objectType != APICWPaObjectType_GDL) {
            return path + ": generic: false needs libraryPartName.";
        }
        request.generic = generic;
    }

    API_AttributeIndex index = {};
    bool found = false;
    auto error = ResolveCWAttribute (os, "buildingMaterialId", "buildingMaterialName", API_BuildingMaterialID, index, found);
    if (error.HasValue ()) {
        return path + ": " + error.Get ();
    }
    if (found) {
        panel.buildingMaterial = index;
        request.buildingMaterial = index;
        // The panel object of the library ("CW Panel") is drawn with its own Building Material
        // parameter, whose default is glass - not with API_CWPanelType::buildingMaterial.
        request.gdl.Push (CreateCWGdlNumber ("panelBMat", GetAttributeIndex (index), "buildingMaterial", true));
    }

    error = ResolveCWAttribute (os, "surfaceId", "surfaceName", API_MaterialID, index, found);
    if (error.HasValue ()) {
        return path + ": " + error.Get ();
    }
    if (found) {
        SetCWOverriddenSurface (panel.outerSurfaceMaterial, index);
        SetCWOverriddenSurface (panel.innerSurfaceMaterial, index);
        SetCWOverriddenSurface (panel.cutSurfaceMaterial, index);
        request.outerSurface = index;
        request.innerSurface = index;
        request.edgeSurface = index;
    }
    error = ResolveCWAttribute (os, "outerSurfaceId", "outerSurfaceName", API_MaterialID, index, found);
    if (error.HasValue ()) {
        return path + ": " + error.Get ();
    }
    if (found) {
        SetCWOverriddenSurface (panel.outerSurfaceMaterial, index);
        request.outerSurface = index;
    }
    error = ResolveCWAttribute (os, "innerSurfaceId", "innerSurfaceName", API_MaterialID, index, found);
    if (error.HasValue ()) {
        return path + ": " + error.Get ();
    }
    if (found) {
        SetCWOverriddenSurface (panel.innerSurfaceMaterial, index);
        request.innerSurface = index;
    }
    error = ResolveCWAttribute (os, "edgeSurfaceId", "edgeSurfaceName", API_MaterialID, index, found);
    if (error.HasValue ()) {
        return path + ": " + error.Get ();
    }
    if (found) {
        SetCWOverriddenSurface (panel.cutSurfaceMaterial, index);
        request.edgeSurface = index;
    }
    // "CW Panel" has one surface for the whole panel body (matPanel, used when bOverrideSurface
    // is on): the outer surface stands for it; another inner or edge surface stays an API field.
    if (request.outerSurface.HasValue ()) {
        request.gdl.Push (CreateCWGdlBool ("bOverrideSurface", true, "outerSurface", true));
        request.gdl.Push (CreateCWGdlNumber ("matPanel", GetAttributeIndex (request.outerSurface.Get ()), "outerSurface", true));
        if (request.innerSurface.HasValue () && request.innerSurface.Get () == request.outerSurface.Get ()) {
            request.gdl.Push (CreateCWGdlNumber ("matPanel", GetAttributeIndex (request.outerSurface.Get ()), "innerSurface", true));
        }
        if (request.edgeSurface.HasValue () && request.edgeSurface.Get () == request.outerSurface.Get ()) {
            request.gdl.Push (CreateCWGdlNumber ("matPanel", GetAttributeIndex (request.outerSurface.Get ()), "edgeSurface", true));
        }
    }
    error = ReadCWGdlParameters (os, path, request.gdl);
    if (error.HasValue ()) {
        return error;
    }
    return {};
}

static bool IsSameCWValue (double a, double b)
{
    return std::abs (a - b) <= CurtainWallDefaultsEps;
}

// The fields of `request` that the frame read back from the defaults does not have.
static GS::Array<GS::UniString> GetNotKeptCWFrameFields (const API_CWFrameType& frame, const CWFrameRequest& request)
{
    GS::Array<GS::UniString> notKept;
    if (request.width.HasValue () && !IsSameCWValue (frame.a1 + frame.a2, request.width.Get ())) {
        notKept.Push ("width");
    }
    if (request.depth.HasValue () && !IsSameCWValue (frame.b1 + frame.b2, request.depth.Get ())) {
        notKept.Push ("depth");
    }
    if (request.offset.HasValue () && !IsSameCWValue (frame.b2, request.offset.Get ())) {
        notKept.Push ("offset");
    }
    if (request.holeDepth.HasValue () && !IsSameCWValue (frame.d, request.holeDepth.Get ())) {
        notKept.Push ("panelConnectionHole.depth");
    }
    if (request.holeWidth.HasValue () && !IsSameCWValue (frame.w, request.holeWidth.Get ())) {
        notKept.Push ("panelConnectionHole.width");
    }
    if (request.libInd.HasValue () && (frame.libInd != request.libInd.Get () || frame.objectType != APICWFrObjectType_GDL)) {
        notKept.Push ("libraryPartName");
    }
    if (request.invisible.HasValue () && (frame.objectType == APICWFrObjectType_Invisible) != request.invisible.Get ()) {
        notKept.Push ("invisible");
    }
    if (request.buildingMaterial.HasValue () && !(frame.buildingMaterial == request.buildingMaterial.Get ())) {
        notKept.Push ("buildingMaterial");
    }
    if (request.surface.HasValue () && (!frame.useOwnMaterial || !(frame.material == request.surface.Get ()))) {
        notKept.Push ("surface");
    }
    return notKept;
}

static GS::Array<GS::UniString> GetNotKeptCWPanelFields (const API_CWPanelType& panel, const CWPanelRequest& request)
{
    GS::Array<GS::UniString> notKept;
    if (request.thickness.HasValue () && !IsSameCWValue (panel.thickness, request.thickness.Get ())) {
        notKept.Push ("thickness");
    }
    if (request.libInd.HasValue () && (panel.libInd != request.libInd.Get () || panel.objectType != APICWPaObjectType_GDL)) {
        notKept.Push ("libraryPartName");
    }
    if (request.generic.HasValue () && (panel.objectType == APICWPaObjectType_Generic) != request.generic.Get ()) {
        notKept.Push ("generic");
    }
    if (request.buildingMaterial.HasValue () && !(panel.buildingMaterial == request.buildingMaterial.Get ())) {
        notKept.Push ("buildingMaterial");
    }
    const auto checkSurface = [&] (const API_OverriddenAttribute& attr, const GS::Optional<API_AttributeIndex>& requested, const char* field) {
        if (!requested.HasValue ()) {
            return;
        }
        API_AttributeIndex index = {};
        if (!GetCWOverriddenSurface (attr, index) || !(index == requested.Get ())) {
            notKept.Push (field);
        }
    };
    checkSurface (panel.outerSurfaceMaterial, request.outerSurface, "outerSurface");
    checkSurface (panel.innerSurfaceMaterial, request.innerSurface, "innerSurface");
    checkSurface (panel.cutSurfaceMaterial, request.edgeSurface, "edgeSurface");
    return notKept;
}

// SetCurtainWallSystemDefaults writes the class structures of the tool defaults only: the GDL
// parameters of a class (profile, gdlParameters) are not part of them, so they are reported as
// not kept there. CreateCurtainWalls and ModifyCurtainWalls write them on the placed subelements.
static GS::Array<GS::UniString> WithUnwrittenCWGdlFields (GS::Array<GS::UniString> notKept, const GS::Array<CWGdlValue>& gdl)
{
    for (const CWGdlValue& value : gdl) {
        if (!value.optional && !notKept.Contains (value.field)) {
            notKept.Push (value.field);
        }
    }
    return notKept;
}

template <typename T>
static GS::Array<T> GetCWClassArray (const T* classes)
{
    GS::Array<T> result;
    if (classes == nullptr) {
        return result;
    }
    const UInt32 n = static_cast<UInt32> (BMpGetSize (reinterpret_cast<GSPtr> (const_cast<T*> (classes))) / sizeof (T));
    for (UInt32 i = 0; i < n; ++i) {
        result.Push (classes[i]);
    }
    return result;
}

template <typename T>
static void SetCWClassArray (T*& classes, const GS::Array<T>& values)
{
    if (classes != nullptr) {
        BMpKill (reinterpret_cast<GSPtr*> (&classes));
    }
    classes = reinterpret_cast<T*> (BMpAll (values.GetSize () * sizeof (T)));
    for (UIndex i = 0; i < values.GetSize (); ++i) {
        classes[i] = values[i];
    }
}

template <typename T>
static GS::Optional<UIndex> FindCWClassByName (const GS::Array<T>& classes, const GS::UniString& name)
{
    for (UIndex i = 0; i < classes.GetSize (); ++i) {
        if (GetCWClassName (classes[i].className) == name) {
            return i;
        }
    }
    return {};
}

static GS::ObjectState CreateCWClassResult (const GS::UniString& name, Int32 classIndex, const char* result, const GS::Array<GS::UniString>& notKept)
{
    GS::ObjectState os;
    os.Add ("name", name);
    os.Add ("classIndex", classIndex);
    os.Add ("result", result);
    if (!notKept.IsEmpty ()) {
        const auto& notKeptList = os.AddList<GS::UniString> ("notKept");
        for (const GS::UniString& field : notKept) {
            notKeptList (field);
        }
    }
    return os;
}

static GS::ObjectState CreateCWFrameResult (const GS::Array<GS::UniString>& notKept)
{
    GS::ObjectState os;
    os.Add ("result", "modified");
    if (!notKept.IsEmpty ()) {
        const auto& notKeptList = os.AddList<GS::UniString> ("notKept");
        for (const GS::UniString& field : notKept) {
            notKeptList (field);
        }
    }
    return os;
}

static GS::ObjectState CreateCWOverriddenSurfaceOS (const API_OverriddenAttribute& attr)
{
    API_AttributeIndex index = {};
    const bool overridden = GetCWOverriddenSurface (attr, index);
    GS::ObjectState os;
    os.Add ("overridden", overridden);
    if (overridden) {
        os.Add ("index", GetAttributeIndex (index));
    }
    return os;
}

// The surface fields of a frame class as read back (diagnostics of ADR-001 nález I5).
static GS::ObjectState CreateCWFrameSurfaceOS (const API_CWFrameType& frame)
{
    GS::ObjectState os;
    os.Add ("useOwnMaterial", frame.useOwnMaterial);
    os.Add ("material", GetAttributeIndex (frame.material));
    os.Add ("buildingMaterial", GetAttributeIndex (frame.buildingMaterial));
    os.Add ("objectType", static_cast<Int32> (frame.objectType));
    os.Add ("classID", static_cast<Int32> (frame.classID));
    return os;
}

static GS::ObjectState CreateCWPanelSurfaceOS (const API_CWPanelType& panel)
{
    GS::ObjectState os;
    os.Add ("outerSurface", CreateCWOverriddenSurfaceOS (panel.outerSurfaceMaterial));
    os.Add ("innerSurface", CreateCWOverriddenSurfaceOS (panel.innerSurfaceMaterial));
    os.Add ("edgeSurface", CreateCWOverriddenSurfaceOS (panel.cutSurfaceMaterial));
    os.Add ("buildingMaterial", GetAttributeIndex (panel.buildingMaterial));
    os.Add ("objectType", static_cast<Int32> (panel.objectType));
    os.Add ("classID", static_cast<Int32> (panel.classID));
    return os;
}

// Writes a frame or panel class once more through its subelement default (APISubElement_
// CWFrameClass / CWPanelClass with subIndex = the index of the class in the class list; how the
// API addresses a class there is not documented), with the class in the memo as well. The
// subelement is only changed when Archicad gives back the class of that name. Returns the
// diagnostics: the error codes and the class as the subelement read gave it.
static GS::ObjectState ChangeCWClassBySubElement (bool isFrame, UIndex classIndex, const API_CWFrameType* frame, const API_CWPanelType* panel)
{
    GS::ObjectState diag;
    API_Element cw = {};
    API_ElementMemo cwMemo = {};
    SetElemHeadType (cw.header, API_CurtainWallID);
    API_SubElement sub = {};
    sub.subType = isFrame ? APISubElement_CWFrameClass : APISubElement_CWPanelClass;
    sub.subIndex = static_cast<Int32> (classIndex);
    SetElemHeadType (sub.subElem.header, isFrame ? API_CurtainWallFrameID : API_CurtainWallPanelID);
    GSErrCode err = ACAPI_Element_GetDefaultsExt (&cw, &cwMemo, 1, &sub);
    diag.Add ("getError", static_cast<Int32> (err));
    if (err == NoError) {
        bool sameClass = false;
        if (isFrame) {
            diag.Add ("subElementBefore", CreateCWFrameSurfaceOS (sub.subElem.cwFrame));
            diag.Add ("subElementClassName", GS::UniString (sub.subElem.cwFrame.className));
            GS::Array<API_CWFrameType> classes = GetCWClassArray (cwMemo.cWallFrameDefaults);
            if (classIndex < classes.GetSize ()) {
                classes[classIndex] = *frame;
                SetCWClassArray (cwMemo.cWallFrameDefaults, classes);
            }
            sameClass = GS::UniString (sub.subElem.cwFrame.className) == GS::UniString (frame->className);
            if (sameClass) {
                sub.subElem.cwFrame.material = frame->material;
                sub.subElem.cwFrame.useOwnMaterial = frame->useOwnMaterial;
            }
        } else {
            diag.Add ("subElementBefore", CreateCWPanelSurfaceOS (sub.subElem.cwPanel));
            diag.Add ("subElementClassName", GS::UniString (sub.subElem.cwPanel.className));
            GS::Array<API_CWPanelType> classes = GetCWClassArray (cwMemo.cWallPanelDefaults);
            if (classIndex < classes.GetSize ()) {
                classes[classIndex] = *panel;
                SetCWClassArray (cwMemo.cWallPanelDefaults, classes);
            }
            sameClass = GS::UniString (sub.subElem.cwPanel.className) == GS::UniString (panel->className);
            if (sameClass) {
                sub.subElem.cwPanel.outerSurfaceMaterial = panel->outerSurfaceMaterial;
                sub.subElem.cwPanel.innerSurfaceMaterial = panel->innerSurfaceMaterial;
                sub.subElem.cwPanel.cutSurfaceMaterial = panel->cutSurfaceMaterial;
            }
        }
        diag.Add ("subElementIsTheClass", sameClass);
        API_Element mask;
        ACAPI_ELEMENT_MASK_SETFULL (mask);
        ACAPI_ELEMENT_MASK_SETFULL (sub.mask);
        err = sameClass ? ACAPI_Element_ChangeDefaultsExt (&cw, &cwMemo, &mask, 1, &sub)
                        : ACAPI_Element_ChangeDefaultsExt (&cw, &cwMemo, &mask, 0, nullptr);
        diag.Add ("changeError", static_cast<Int32> (err));
    }
    ACAPI_DisposeElemMemoHdls (&sub.memo);
    ACAPI_DisposeElemMemoHdls (&cwMemo);
    return diag;
}

SetCurtainWallSystemDefaultsCommand::SetCurtainWallSystemDefaultsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String SetCurtainWallSystemDefaultsCommand::GetName () const
{
    return "SetCurtainWallSystemDefaults";
}

GS::Optional<GS::UniString> SetCurtainWallSystemDefaultsCommand::GetInputParametersSchema () const
{
    GS::UniString schema = R"({
        "type": "object",
        "properties": {
            "frameClasses": {
                "type": "array",
                "description": "Frame classes of the Curtain Wall tool defaults to create or change, by name. A class with the given name is changed; otherwise a new class is added after the existing ones, copied from basedOn (or from the first frame class). Only the given fields are written. The tool defaults carry the class structures only: the surface a frame object is drawn with, profileId / profileName and gdlParameters are GDL parameters of the placed frames, which CreateCurtainWalls and ModifyCurtainWalls write (frameClasses there) - here profile and gdlParameters are reported in notKept.",
                "items": {
                    "type": "object",
                    "properties": {
                        "name": { "type": "string", "description": "Name of the frame class." },
                        "basedOn": { "type": "string", "description": "Optional name of an existing frame class a new class is copied from, with its frame object, profile and surfaces. Ignored when the class exists." },)";
    schema += CWFrameSettingsProperties;
    schema += R"(
                    },
                    "additionalProperties": false,
                    "required": ["name"]
                }
            },
            "panelClasses": {
                "type": "array",
                "description": "Panel classes of the Curtain Wall tool defaults to create or change, by name. A class with the given name is changed; otherwise a new class is added after the existing ones, copied from basedOn (or from the first panel class). Only the given fields are written. The building material and surface a panel object is drawn with are GDL parameters of the placed panels (panelBMat, bOverrideSurface, matPanel), which the tool defaults do not carry: define the classes in CreateCurtainWalls or ModifyCurtainWalls (panelClasses there) to get them onto the panels - here gdlParameters are reported in notKept.",
                "items": {
                    "type": "object",
                    "properties": {
                        "name": { "type": "string", "description": "Name of the panel class." },
                        "basedOn": { "type": "string", "description": "Optional name of an existing panel class a new class is copied from. Ignored when the class exists." },)";
    schema += CWPanelSettingsProperties;
    schema += R"(
                    },
                    "additionalProperties": false,
                    "required": ["name"]
                }
            },
            "boundaryFrame": {
                "type": "object",
                "description": "Settings of the boundary frames (the frames around the curtain wall).",
                "properties": {)";
    schema += CWFrameSettingsProperties;
    schema += R"(
                },
                "additionalProperties": false
            },
            "cornerFrame": {
                "type": "object",
                "description": "Settings of the corner frames (between two segments).",
                "properties": {)";
    schema += CWFrameSettingsProperties;
    schema += R"(
                },
                "additionalProperties": false
            },
            "boundaryFramePosition": {
                "type": "string",
                "enum": ["Outside", "Center", "Inside"],
                "description": "Position of the boundary frames relative to the reference line."
            },
            "primaryPattern": {
                "$ref": "#/CurtainWallPattern",
                "description": "Optional column pattern of the defaults, as in CreateCurtainWalls."
            },
            "secondaryPattern": {
                "$ref": "#/CurtainWallPattern",
                "description": "Optional row pattern of the defaults, as in CreateCurtainWalls."
            },
            "cells": {
                "type": "array",
                "description": "Optional assignment of panel and frame classes to the cells of the pattern unit of the defaults, as in CreateCurtainWalls. The class indices count the classes after this command's changes (the classIndex values of the response).",
                "items": { "$ref": "#/CurtainWallPatternCell" }
            },
            "favorite": {
                "type": "object",
                "description": "Optional Favorite saved from the Curtain Wall defaults after the change, as CreateFavoritesFromDefaults does.",
                "properties": {
                    "name": { "type": "string", "description": "Name of the Favorite." },
                    "folder": { "type": "array", "items": { "type": "string" }, "description": "Optional folder hierarchy in the Favorites palette." },
                    "overwriteExisting": { "type": "boolean", "description": "Overwrite a Favorite of the same name. The default is false." },
                    "useExtDefaults": { "type": "boolean", "description": "Experimental (not verified live): read the defaults for the Favorite with ACAPI_Element_GetDefaultsExt. The default is false." }
                },
                "additionalProperties": false,
                "required": ["name"]
            },
            "restoreDefaults": {
                "type": "boolean",
                "description": "Put the Curtain Wall tool defaults back as they were at the end, e.g. when only the favorite is wanted. The default is false (the defaults keep the change)."
            },
            "readBackExt": {
                "type": "boolean",
                "description": "Experimental (not verified live): read the defaults back for notKept with ACAPI_Element_GetDefaultsExt instead of ACAPI_Element_GetDefaults. The default is false."
            },
            "surfaceRetryBySubElement": {
                "type": "boolean",
                "description": "Experimental (not verified live): when a class surface was not kept, write the class once more through its subelement default (APISubElement_CWFrameClass / CWPanelClass). The default is false; surfaceDiagnostics are reported either way."
            }
        },
        "additionalProperties": false
    })";
    return schema;
}

GS::Optional<GS::UniString> SetCurtainWallSystemDefaultsCommand::GetRawResponseSchema () const
{
    return R"({
        "oneOf": [
            {
                "type": "object",
                "properties": {
                    "frameClasses": {
                        "type": "array",
                        "description": "One item per input frame class, in the same order.",
                        "items": { "oneOf": [ {
                                "type": "object",
                                "description": "The class as it is in the Curtain Wall defaults after the change.",
                                "properties": {
                                    "name": { "type": "string" },
                                    "classIndex": { "type": "integer", "description": "The index CreateCurtainWalls cells (and the cells of this command) refer to the class by: frame classes from 4, panel classes from 1." },
                                    "result": { "type": "string", "enum": ["created", "modified"] },
                                    "notKept": { "type": "array", "items": { "type": "string" }, "description": "Input fields whose value Archicad did not keep (read back from the defaults). Absent when everything was kept." }
                                },
                                "additionalProperties": false,
                                "required": ["name", "classIndex", "result"]
                            }, { "$ref": "#/ErrorItem" } ] }
                    },
                    "panelClasses": {
                        "type": "array",
                        "description": "One item per input panel class, in the same order.",
                        "items": { "oneOf": [ {
                                "type": "object",
                                "description": "The class as it is in the Curtain Wall defaults after the change.",
                                "properties": {
                                    "name": { "type": "string" },
                                    "classIndex": { "type": "integer", "description": "The index CreateCurtainWalls cells (and the cells of this command) refer to the class by: frame classes from 4, panel classes from 1." },
                                    "result": { "type": "string", "enum": ["created", "modified"] },
                                    "notKept": { "type": "array", "items": { "type": "string" }, "description": "Input fields whose value Archicad did not keep (read back from the defaults). Absent when everything was kept." }
                                },
                                "additionalProperties": false,
                                "required": ["name", "classIndex", "result"]
                            }, { "$ref": "#/ErrorItem" } ] }
                    },
                    "boundaryFrame": { "oneOf": [ {
                                "type": "object",
                                "properties": {
                                    "result": { "type": "string", "enum": ["modified"] },
                                    "notKept": { "type": "array", "items": { "type": "string" }, "description": "Input fields whose value Archicad did not keep. Absent when everything was kept." }
                                },
                                "additionalProperties": false,
                                "required": ["result"]
                            }, { "$ref": "#/ErrorItem" } ] },
                    "cornerFrame": { "oneOf": [ {
                                "type": "object",
                                "properties": {
                                    "result": { "type": "string", "enum": ["modified"] },
                                    "notKept": { "type": "array", "items": { "type": "string" }, "description": "Input fields whose value Archicad did not keep. Absent when everything was kept." }
                                },
                                "additionalProperties": false,
                                "required": ["result"]
                            }, { "$ref": "#/ErrorItem" } ] },
                    "favorite": {
                        "oneOf": [
                            {
                                "type": "object",
                                "properties": {
                                    "name": { "type": "string" },
                                    "result": { "type": "string", "enum": ["created", "overwritten"] }
                                },
                                "additionalProperties": false,
                                "required": ["name", "result"]
                            },
                            { "$ref": "#/ErrorItem" }
                        ]
                    },
                    "defaultsRestored": {
                        "type": "boolean",
                        "description": "Present when restoreDefaults was asked: whether the defaults were put back."
                    },
                    "surfaceDiagnostics": {
                        "type": "array",
                        "description": "One item per frame or panel class with a surface in the input: the surface fields as ACAPI_Element_GetDefaultsExt (readExt) and ACAPI_Element_GetDefaults (readBasic) gave them after the change, and - when the surface was not kept - the error codes and result of writing the class once more through its subelement default (subElement). notKept is from the final read.",
                        "items": { "type": "object" }
                    }
                },
                "additionalProperties": false,
                "required": ["frameClasses", "panelClasses"]
            },
            { "$ref": "#/ErrorItem" }
        ]
    })";
}

GS::ObjectState SetCurtainWallSystemDefaultsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> frameItems;
    GS::Array<GS::ObjectState> panelItems;
    parameters.Get ("frameClasses", frameItems);
    parameters.Get ("panelClasses", panelItems);
    bool restoreDefaults = false;
    parameters.Get ("restoreDefaults", restoreDefaults);
    // Opt-in (ADR-001 nález I5, NOT verified live); the defaults keep the verified path.
    bool readBackExt = false;
    parameters.Get ("readBackExt", readBackExt);
    bool surfaceRetry = false;
    parameters.Get ("surfaceRetryBySubElement", surfaceRetry);

    GS::ObjectState response;

    ACAPI_CallUndoableCommand ("SetCurtainWallSystemDefaults", [&] () -> GSErrCode {
        API_Element element = {};
        API_ElementMemo memo = {};
        const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
#ifdef ServerMainVers_2600
        element.header.type = API_CurtainWallID;
#else
        element.header.typeID = API_CurtainWallID;
#endif
        GSErrCode err = ACAPI_Element_GetDefaultsExt (&element, &memo, 0, nullptr);
        if (err != NoError) {
            response = CreateErrorResponse (err, "Failed to read the Curtain Wall tool defaults.");
            return NoError;
        }

        // The defaults as they were, for restoreDefaults. Read and written back with the Ext
        // functions, which the API documents for the Curtain Wall and its subelement defaults.
        API_Element snapshot = element;
        API_ElementMemo snapshotMemo = {};
        const GS::OnExit snapshotGuard ([&] () { ACAPI_DisposeElemMemoHdls (&snapshotMemo); });
        if (restoreDefaults) {
            ACAPI_Element_GetDefaultsExt (&snapshot, &snapshotMemo, 0, nullptr);
        }

        GS::Array<API_CWFrameType> frameClasses = GetCWClassArray (memo.cWallFrameDefaults);
        GS::Array<API_CWPanelType> panelClasses = GetCWClassArray (memo.cWallPanelDefaults);

        // Per input item: its index in the new class list and what it asked for, or its error.
        struct FrameItemState { GS::UniString name; UIndex index = 0; bool created = false; CWFrameRequest request; GS::Optional<GS::ObjectState> error; };
        struct PanelItemState { GS::UniString name; UIndex index = 0; bool created = false; CWPanelRequest request; GS::Optional<GS::ObjectState> error; };
        GS::Array<FrameItemState> frameStates;
        GS::Array<PanelItemState> panelStates;

        for (UIndex i = 0; i < frameItems.GetSize (); ++i) {
            const GS::ObjectState& item = frameItems[i];
            FrameItemState state;
            const GS::UniString path = GS::UniString::Printf ("frameClasses[%u]", i);
            if (!item.Get ("name", state.name) || state.name.IsEmpty ()) {
                state.error = CreateErrorResponse (APIERR_BADNAME, path + ": missing or empty name.");
                frameStates.Push (state);
                continue;
            }
            const GS::Optional<UIndex> existing = FindCWClassByName (frameClasses, state.name);
            API_CWFrameType frame = {};
            if (existing.HasValue ()) {
                frame = frameClasses[existing.Get ()];
            } else {
                GS::UniString basedOn;
                if (item.Get ("basedOn", basedOn)) {
                    const GS::Optional<UIndex> source = FindCWClassByName (frameClasses, basedOn);
                    if (!source.HasValue ()) {
                        state.error = CreateErrorResponse (APIERR_BADNAME, path + GS::UniString::Printf (": no frame class named '%T' to copy (basedOn).", basedOn.ToPrintf ()));
                        frameStates.Push (state);
                        continue;
                    }
                    frame = frameClasses[source.Get ()];
                } else if (!frameClasses.IsEmpty ()) {
                    frame = frameClasses[0];
                } else {
                    frame = element.curtainWall.boundaryFrameData;
                }
                frame.defaultSubElem = false;
                SetCWClassName (frame.className, state.name);
            }
            const auto error = ApplyCWFrameSettings (item, path, frame, state.request);
            if (error.HasValue ()) {
                state.error = CreateErrorResponse (APIERR_BADPARS, error.Get ());
                frameStates.Push (state);
                continue;
            }
            if (existing.HasValue ()) {
                state.index = existing.Get ();
                frameClasses[state.index] = frame;
            } else {
                state.index = frameClasses.GetSize ();
                state.created = true;
                frameClasses.Push (frame);
            }
            frameStates.Push (state);
        }

        for (UIndex i = 0; i < panelItems.GetSize (); ++i) {
            const GS::ObjectState& item = panelItems[i];
            PanelItemState state;
            const GS::UniString path = GS::UniString::Printf ("panelClasses[%u]", i);
            if (!item.Get ("name", state.name) || state.name.IsEmpty ()) {
                state.error = CreateErrorResponse (APIERR_BADNAME, path + ": missing or empty name.");
                panelStates.Push (state);
                continue;
            }
            const GS::Optional<UIndex> existing = FindCWClassByName (panelClasses, state.name);
            API_CWPanelType panel = {};
            if (existing.HasValue ()) {
                panel = panelClasses[existing.Get ()];
            } else {
                GS::UniString basedOn;
                GS::Optional<UIndex> source;
                if (item.Get ("basedOn", basedOn)) {
                    source = FindCWClassByName (panelClasses, basedOn);
                    if (!source.HasValue ()) {
                        state.error = CreateErrorResponse (APIERR_BADNAME, path + GS::UniString::Printf (": no panel class named '%T' to copy (basedOn).", basedOn.ToPrintf ()));
                        panelStates.Push (state);
                        continue;
                    }
                } else if (!panelClasses.IsEmpty ()) {
                    source = 0;
                } else {
                    state.error = CreateErrorResponse (APIERR_GENERAL, path + ": the Curtain Wall defaults have no panel class to copy a new one from.");
                    panelStates.Push (state);
                    continue;
                }
                panel = panelClasses[source.Get ()];
                panel.defaultSubElem = false;
                SetCWClassName (panel.className, state.name);
            }
            const auto error = ApplyCWPanelSettings (item, path, panel, state.request);
            if (error.HasValue ()) {
                state.error = CreateErrorResponse (APIERR_BADPARS, error.Get ());
                panelStates.Push (state);
                continue;
            }
            if (existing.HasValue ()) {
                state.index = existing.Get ();
                panelClasses[state.index] = panel;
            } else {
                state.index = panelClasses.GetSize ();
                state.created = true;
                panelClasses.Push (panel);
            }
            panelStates.Push (state);
        }

        // The element comes from the defaults themselves, so a full mask writes back only what is
        // changed here. A partial mask would not do: ACAPI_ELEMENT_MASK_SET marks a single field
        // (its first byte), not every field of the boundary and corner frame structures.
        API_Element mask;
        ACAPI_ELEMENT_MASK_SETFULL (mask);

        // The boundary and the corner frames are part of the element, not of the class lists.
        GS::Optional<GS::ObjectState> boundaryError;
        GS::Optional<GS::ObjectState> cornerError;
        CWFrameRequest boundaryRequest;
        CWFrameRequest cornerRequest;
        const GS::ObjectState* boundaryOS = parameters.Get ("boundaryFrame");
        if (boundaryOS != nullptr) {
            API_CWFrameType frame = element.curtainWall.boundaryFrameData;
            const auto error = ApplyCWFrameSettings (*boundaryOS, "boundaryFrame", frame, boundaryRequest);
            if (error.HasValue ()) {
                boundaryError = CreateErrorResponse (APIERR_BADPARS, error.Get ());
            } else {
                element.curtainWall.boundaryFrameData = frame;
            }
        }
        const GS::ObjectState* cornerOS = parameters.Get ("cornerFrame");
        if (cornerOS != nullptr) {
            API_CWFrameType frame = element.curtainWall.cornerFrameData;
            const auto error = ApplyCWFrameSettings (*cornerOS, "cornerFrame", frame, cornerRequest);
            if (error.HasValue ()) {
                cornerError = CreateErrorResponse (APIERR_BADPARS, error.Get ());
            } else {
                element.curtainWall.cornerFrameData = frame;
            }
        }

        GS::UniString boundaryFramePosition;
        if (parameters.Get ("boundaryFramePosition", boundaryFramePosition)) {
            if (boundaryFramePosition == "Outside") {
                element.curtainWall.boundaryFramePosition = APICW_Boundary_OutSide;
            } else if (boundaryFramePosition == "Center") {
                element.curtainWall.boundaryFramePosition = APICW_Boundary_Center;
            } else if (boundaryFramePosition == "Inside") {
                element.curtainWall.boundaryFramePosition = APICW_Boundary_Inside;
            } else {
                response = CreateErrorResponse (APIERR_BADPARS, "boundaryFramePosition must be 'Outside', 'Center' or 'Inside'.");
                return NoError;
            }
        }

        SetCWClassArray (memo.cWallFrameDefaults, frameClasses);
        SetCWClassArray (memo.cWallPanelDefaults, panelClasses);
        element.curtainWall.nFrameDefaults = frameClasses.GetSize ();
        element.curtainWall.nPanelDefaults = panelClasses.GetSize ();

        // The pattern of the defaults: an invalid pattern refuses the whole command, because the
        // cells refer to it and to the classes as a whole.
        bool patternChanged = false;
        const GS::ObjectState* primaryPattern = parameters.Get ("primaryPattern");
        if (primaryPattern != nullptr) {
            const auto error = ApplyCurtainWallPattern (*primaryPattern, "primaryPattern", memo.cWSegPrimaryPattern);
            if (error.HasValue ()) {
                response = CreateErrorResponse (APIERR_BADPARS, error.Get ());
                return NoError;
            }
            patternChanged = true;
        }
        const GS::ObjectState* secondaryPattern = parameters.Get ("secondaryPattern");
        if (secondaryPattern != nullptr) {
            const auto error = ApplyCurtainWallPattern (*secondaryPattern, "secondaryPattern", memo.cWSegSecondaryPattern);
            if (error.HasValue ()) {
                response = CreateErrorResponse (APIERR_BADPARS, error.Get ());
                return NoError;
            }
            patternChanged = true;
        }
        GS::Array<GS::ObjectState> cells;
        parameters.Get ("cells", cells);
        const auto cellsError = ApplyCurtainWallPatternCells (cells, element, memo, patternChanged);
        if (cellsError.HasValue ()) {
            response = CreateErrorResponse (APIERR_BADPARS, cellsError.Get ());
            return NoError;
        }

        err = ACAPI_Element_ChangeDefaultsExt (&element, &memo, &mask, 0, nullptr);
        if (err != NoError) {
            response = CreateErrorResponse (err, "Archicad refused to change the Curtain Wall tool defaults (ACAPI_Element_ChangeDefaultsExt).");
            return NoError;
        }

        // Read the defaults back (plain call by default, the Ext call with readBackExt) and report
        // every asked field that did not arrive there.
        API_Element check = {};
        API_ElementMemo checkMemo = {};
        const GS::OnExit checkGuard ([&checkMemo] () { ACAPI_DisposeElemMemoHdls (&checkMemo); });
        const auto restore = [&] () -> GSErrCode {
            API_Element restoreMask;
            ACAPI_ELEMENT_MASK_SETFULL (restoreMask);
            return ACAPI_Element_ChangeDefaultsExt (&snapshot, &snapshotMemo, &restoreMask, 0, nullptr);
        };
        const auto readBack = [&] () -> GSErrCode {
            ACAPI_DisposeElemMemoHdls (&checkMemo);
            checkMemo = {};
            check = {};
            SetElemHeadType (check.header, API_CurtainWallID);
            return readBackExt ? ACAPI_Element_GetDefaultsExt (&check, &checkMemo, 0, nullptr) : ACAPI_Element_GetDefaults (&check, &checkMemo);
        };
        err = readBack ();
        if (err != NoError) {
            if (restoreDefaults) {
                restore ();
            }
            response = CreateErrorResponse (err, "The Curtain Wall tool defaults were changed, but reading them back failed.");
            return NoError;
        }

        // Surfaces (ADR-001 nález I5): the diagnostics give the class surfaces as both documented
        // CW reads see them; with surfaceRetryBySubElement a lost surface is written once more
        // through the subelement default of the class and the defaults are read back again.
        const auto isSurfaceField = [] (const GS::UniString& field) {
            return field == "surface" || field == "outerSurface" || field == "innerSurface" || field == "edgeSurface";
        };
        GS::Array<GS::ObjectState> surfaceDiagnostics;
        bool surfaceRetried = false;
        {
            const GS::Array<API_CWFrameType> firstFrames = GetCWClassArray (checkMemo.cWallFrameDefaults);
            const GS::Array<API_CWPanelType> firstPanels = GetCWClassArray (checkMemo.cWallPanelDefaults);
            API_Element basic = {};
            API_ElementMemo basicMemo = {};
            const GS::OnExit basicGuard ([&basicMemo] () { ACAPI_DisposeElemMemoHdls (&basicMemo); });
            SetElemHeadType (basic.header, API_CurtainWallID);
            const GSErrCode basicErr = ACAPI_Element_GetDefaults (&basic, &basicMemo);
            const GS::Array<API_CWFrameType> basicFrames = basicErr == NoError ? GetCWClassArray (basicMemo.cWallFrameDefaults) : GS::Array<API_CWFrameType> ();
            const GS::Array<API_CWPanelType> basicPanels = basicErr == NoError ? GetCWClassArray (basicMemo.cWallPanelDefaults) : GS::Array<API_CWPanelType> ();

            for (const FrameItemState& state : frameStates) {
                if (state.error.HasValue () || !state.request.surface.HasValue ()) {
                    continue;
                }
                const GS::Optional<UIndex> kept = FindCWClassByName (firstFrames, state.name);
                if (!kept.HasValue ()) {
                    continue;
                }
                GS::ObjectState diag;
                diag.Add ("class", state.name);
                diag.Add ("asked", GetAttributeIndex (state.request.surface.Get ()));
                diag.Add ("readExt", CreateCWFrameSurfaceOS (firstFrames[kept.Get ()]));
                const GS::Optional<UIndex> basicIndex = FindCWClassByName (basicFrames, state.name);
                if (basicIndex.HasValue ()) {
                    diag.Add ("readBasic", CreateCWFrameSurfaceOS (basicFrames[basicIndex.Get ()]));
                }
                bool surfaceLost = false;
                for (const GS::UniString& field : GetNotKeptCWFrameFields (firstFrames[kept.Get ()], state.request)) {
                    surfaceLost = surfaceLost || isSurfaceField (field);
                }
                if (surfaceLost && surfaceRetry) {
                    API_CWFrameType wanted = firstFrames[kept.Get ()];
                    wanted.material = state.request.surface.Get ();
                    wanted.useOwnMaterial = true;
                    diag.Add ("subElement", ChangeCWClassBySubElement (true, kept.Get (), &wanted, nullptr));
                    surfaceRetried = true;
                }
                surfaceDiagnostics.Push (diag);
            }
            for (const PanelItemState& state : panelStates) {
                if (state.error.HasValue () || !(state.request.outerSurface.HasValue () || state.request.innerSurface.HasValue () || state.request.edgeSurface.HasValue ())) {
                    continue;
                }
                const GS::Optional<UIndex> kept = FindCWClassByName (firstPanels, state.name);
                if (!kept.HasValue ()) {
                    continue;
                }
                GS::ObjectState diag;
                diag.Add ("class", state.name);
                diag.Add ("readExt", CreateCWPanelSurfaceOS (firstPanels[kept.Get ()]));
                const GS::Optional<UIndex> basicIndex = FindCWClassByName (basicPanels, state.name);
                if (basicIndex.HasValue ()) {
                    diag.Add ("readBasic", CreateCWPanelSurfaceOS (basicPanels[basicIndex.Get ()]));
                }
                bool surfaceLost = false;
                for (const GS::UniString& field : GetNotKeptCWPanelFields (firstPanels[kept.Get ()], state.request)) {
                    surfaceLost = surfaceLost || isSurfaceField (field);
                }
                if (surfaceLost && surfaceRetry) {
                    API_CWPanelType wanted = firstPanels[kept.Get ()];
                    if (state.request.outerSurface.HasValue ()) {
                        SetCWOverriddenSurface (wanted.outerSurfaceMaterial, state.request.outerSurface.Get ());
                    }
                    if (state.request.innerSurface.HasValue ()) {
                        SetCWOverriddenSurface (wanted.innerSurfaceMaterial, state.request.innerSurface.Get ());
                    }
                    if (state.request.edgeSurface.HasValue ()) {
                        SetCWOverriddenSurface (wanted.cutSurfaceMaterial, state.request.edgeSurface.Get ());
                    }
                    diag.Add ("subElement", ChangeCWClassBySubElement (false, kept.Get (), nullptr, &wanted));
                    surfaceRetried = true;
                }
                surfaceDiagnostics.Push (diag);
            }
        }
        if (surfaceRetried) {
            err = readBack ();
            if (err != NoError) {
                if (restoreDefaults) {
                    restore ();
                }
                response = CreateErrorResponse (err, "The Curtain Wall tool defaults were changed, but reading them back after the surface retry failed.");
                return NoError;
            }
        }
        if (!surfaceDiagnostics.IsEmpty ()) {
            const auto& diagnosticsList = response.AddList<GS::ObjectState> ("surfaceDiagnostics");
            for (const GS::ObjectState& diag : surfaceDiagnostics) {
                diagnosticsList (diag);
            }
        }

        const GS::Array<API_CWFrameType> keptFrames = GetCWClassArray (checkMemo.cWallFrameDefaults);
        const GS::Array<API_CWPanelType> keptPanels = GetCWClassArray (checkMemo.cWallPanelDefaults);

        const auto& frameResults = response.AddList<GS::ObjectState> ("frameClasses");
        for (const FrameItemState& state : frameStates) {
            if (state.error.HasValue ()) {
                frameResults (state.error.Get ());
                continue;
            }
            const GS::Optional<UIndex> kept = FindCWClassByName (keptFrames, state.name);
            if (!kept.HasValue ()) {
                frameResults (CreateErrorResponse (APIERR_GENERAL, GS::UniString::Printf ("Archicad did not keep the frame class '%T' in the Curtain Wall defaults.", state.name.ToPrintf ())));
                continue;
            }
            frameResults (CreateCWClassResult (state.name, APICWFrameClass_FirstCustomClass + static_cast<Int32> (kept.Get ()),
                state.created ? "created" : "modified", WithUnwrittenCWGdlFields (GetNotKeptCWFrameFields (keptFrames[kept.Get ()], state.request), state.request.gdl)));
        }

        const auto& panelResults = response.AddList<GS::ObjectState> ("panelClasses");
        for (const PanelItemState& state : panelStates) {
            if (state.error.HasValue ()) {
                panelResults (state.error.Get ());
                continue;
            }
            const GS::Optional<UIndex> kept = FindCWClassByName (keptPanels, state.name);
            if (!kept.HasValue ()) {
                panelResults (CreateErrorResponse (APIERR_GENERAL, GS::UniString::Printf ("Archicad did not keep the panel class '%T' in the Curtain Wall defaults.", state.name.ToPrintf ())));
                continue;
            }
            panelResults (CreateCWClassResult (state.name, APICWPanelClass_FirstCustomClass + static_cast<Int32> (kept.Get ()),
                state.created ? "created" : "modified", WithUnwrittenCWGdlFields (GetNotKeptCWPanelFields (keptPanels[kept.Get ()], state.request), state.request.gdl)));
        }

        if (boundaryOS != nullptr) {
            response.Add ("boundaryFrame", boundaryError.HasValue () ? boundaryError.Get ()
                : CreateCWFrameResult (WithUnwrittenCWGdlFields (GetNotKeptCWFrameFields (check.curtainWall.boundaryFrameData, boundaryRequest), boundaryRequest.gdl)));
        }
        if (cornerOS != nullptr) {
            response.Add ("cornerFrame", cornerError.HasValue () ? cornerError.Get ()
                : CreateCWFrameResult (WithUnwrittenCWGdlFields (GetNotKeptCWFrameFields (check.curtainWall.cornerFrameData, cornerRequest), cornerRequest.gdl)));
        }

        const GS::ObjectState* favoriteOS = parameters.Get ("favorite");
        if (favoriteOS != nullptr) {
            GS::UniString favoriteName;
            favoriteOS->Get ("name", favoriteName);
            GS::Array<GS::UniString> folderParts;
            favoriteOS->Get ("folder", folderParts);
            bool overwriteExisting = false;
            favoriteOS->Get ("overwriteExisting", overwriteExisting);
            bool useExtDefaults = false;
            favoriteOS->Get ("useExtDefaults", useExtDefaults);
            response.Add ("favorite", SaveToolDefaultsAsFavorite (favoriteName, API_CurtainWallID, folderParts, overwriteExisting, useExtDefaults));
        }

        if (restoreDefaults) {
            response.Add ("defaultsRestored", restore () == NoError);
        }

        return NoError;
    });

    return response;
}

// ============================================================================
// Frame and panel classes of ONE Curtain Wall - CreateCurtainWalls and ModifyCurtainWalls.
//
// Why the classes of SetCurtainWallSystemDefaults did not show (live, 2026-11-30: every panel
// glass, the frames grey, 'surface' / 'generic' in notKept): the frames and panels of Archicad 22+
// are library parts, and the objects of the Archicad library draw themselves from their own GDL
// parameters - "CW Panel": building_material panelBMat (default: glass), and matPanel when
// bOverrideSurface is on; the frame objects: ac_CWFrameBuildMat (this one Archicad fills from
// API_CWFrameType::buildingMaterial), matFrame when bOverrideSurface is on, ac_beamProfileID for
// the profile of "Profiled Frame". API_CWPanelType::buildingMaterial / outer-, inner-,
// cutSurfaceMaterial and API_CWFrameType::material / useOwnMaterial are not connected to these
// parameters, and API_CWPanelObjectTypeID has no effect either (the panel stays GDL based).
//
// So here the classes go three ways, and the result is read back from the placed subelements:
//   1. the class structures in the memo of ACAPI_Element_Create (Do_CreateCurtainWall_UsingPattern
//      of the API DevKit) or of ACAPI_Element_Change with APIMemoMask_CWallFrameClasses /
//      CWallPanelClasses (Do_CurtainWall_Edit) - sizes, objects, thickness, building material;
//   2. the GDL parameters of the class (surface, panel building material, profile, gdlParameters)
//      on every frame / panel of the class (ACAPI_LibraryPart_ChangeAParameter +
//      ACAPI_Element_Change with APIMemoMask_AddPars on the subelement);
//   3. when a subelement does not keep them as a member of its class: the same with its classID
//      set to Customized, as Do_CurtainWall_Edit customizes a panel.
// NOT verified live (written while Archicad was in use); the response says what was kept.
// ============================================================================

struct CWClassChanges {
    struct FrameItem { GS::UniString name; bool created = false; CWFrameRequest request; };
    struct PanelItem { GS::UniString name; bool created = false; CWPanelRequest request; };
    GS::Array<FrameItem> frames;
    GS::Array<PanelItem> panels;
    bool hasBoundary = false;
    bool hasCorner = false;
    bool hasBoundaryPosition = false;
    CWFrameRequest boundary;
    CWFrameRequest corner;

    bool IsEmpty () const
    {
        return frames.IsEmpty () && panels.IsEmpty () && !hasBoundary && !hasCorner && !hasBoundaryPosition;
    }
};

// The class list of an element memo: the count of the element, at most what the pointer holds.
template <typename T>
static GS::Array<T> GetCWClassArray (const T* classes, UInt32 count)
{
    GS::Array<T> all = GetCWClassArray (classes);
    while (all.GetSize () > count) {
        all.DeleteLast ();
    }
    return all;
}

// Writes the frameClasses / panelClasses / boundaryFrame / cornerFrame / boundaryFramePosition of
// an item into the element and its memo (the class lists of the tool defaults, of the favorite or
// of an existing curtain wall), and collects what was asked. Returns the reason when a field is
// invalid; nothing is half-written into the model, the element is only a structure here.
static GS::Optional<GS::UniString> ApplyCWClassDefinitions (const GS::ObjectState& parameters, API_Element& element, API_ElementMemo& memo, CWClassChanges& changes)
{
    GS::Array<GS::ObjectState> frameItems;
    GS::Array<GS::ObjectState> panelItems;
    parameters.Get ("frameClasses", frameItems);
    parameters.Get ("panelClasses", panelItems);
    const GS::ObjectState* boundaryOS = parameters.Get ("boundaryFrame");
    const GS::ObjectState* cornerOS = parameters.Get ("cornerFrame");
    GS::UniString boundaryFramePosition;
    changes.hasBoundaryPosition = parameters.Get ("boundaryFramePosition", boundaryFramePosition);
    if (frameItems.IsEmpty () && panelItems.IsEmpty () && boundaryOS == nullptr && cornerOS == nullptr && !changes.hasBoundaryPosition) {
        return {};
    }

    GS::Array<API_CWFrameType> frameClasses = GetCWClassArray (memo.cWallFrameDefaults);
    GS::Array<API_CWPanelType> panelClasses = GetCWClassArray (memo.cWallPanelDefaults);

    for (UIndex i = 0; i < frameItems.GetSize (); ++i) {
        const GS::ObjectState& item = frameItems[i];
        const GS::UniString path = GS::UniString::Printf ("frameClasses[%u]", i);
        CWClassChanges::FrameItem state;
        if (!item.Get ("name", state.name) || state.name.IsEmpty ()) {
            return path + ": missing or empty name.";
        }
        const GS::Optional<UIndex> existing = FindCWClassByName (frameClasses, state.name);
        API_CWFrameType frame = {};
        if (existing.HasValue ()) {
            frame = frameClasses[existing.Get ()];
        } else {
            GS::UniString basedOn;
            if (item.Get ("basedOn", basedOn)) {
                const GS::Optional<UIndex> source = FindCWClassByName (frameClasses, basedOn);
                if (!source.HasValue ()) {
                    return path + GS::UniString::Printf (": no frame class named '%T' to copy (basedOn).", basedOn.ToPrintf ());
                }
                frame = frameClasses[source.Get ()];
            } else if (!frameClasses.IsEmpty ()) {
                frame = frameClasses[0];
            } else {
                frame = element.curtainWall.boundaryFrameData;
            }
            frame.defaultSubElem = false;
            SetCWClassName (frame.className, state.name);
            state.created = true;
        }
        const GS::Optional<GS::UniString> error = ApplyCWFrameSettings (item, path, frame, state.request);
        if (error.HasValue ()) {
            return error;
        }
        if (existing.HasValue ()) {
            frameClasses[existing.Get ()] = frame;
        } else {
            frameClasses.Push (frame);
        }
        changes.frames.Push (state);
    }

    for (UIndex i = 0; i < panelItems.GetSize (); ++i) {
        const GS::ObjectState& item = panelItems[i];
        const GS::UniString path = GS::UniString::Printf ("panelClasses[%u]", i);
        CWClassChanges::PanelItem state;
        if (!item.Get ("name", state.name) || state.name.IsEmpty ()) {
            return path + ": missing or empty name.";
        }
        const GS::Optional<UIndex> existing = FindCWClassByName (panelClasses, state.name);
        API_CWPanelType panel = {};
        if (existing.HasValue ()) {
            panel = panelClasses[existing.Get ()];
        } else {
            GS::UniString basedOn;
            if (item.Get ("basedOn", basedOn)) {
                const GS::Optional<UIndex> source = FindCWClassByName (panelClasses, basedOn);
                if (!source.HasValue ()) {
                    return path + GS::UniString::Printf (": no panel class named '%T' to copy (basedOn).", basedOn.ToPrintf ());
                }
                panel = panelClasses[source.Get ()];
            } else if (!panelClasses.IsEmpty ()) {
                panel = panelClasses[0];
            } else {
                return path + ": the curtain wall has no panel class to copy a new one from.";
            }
            panel.defaultSubElem = false;
            SetCWClassName (panel.className, state.name);
            state.created = true;
        }
        const GS::Optional<GS::UniString> error = ApplyCWPanelSettings (item, path, panel, state.request);
        if (error.HasValue ()) {
            return error;
        }
        if (existing.HasValue ()) {
            panelClasses[existing.Get ()] = panel;
        } else {
            panelClasses.Push (panel);
        }
        changes.panels.Push (state);
    }

    if (boundaryOS != nullptr) {
        API_CWFrameType frame = element.curtainWall.boundaryFrameData;
        const GS::Optional<GS::UniString> error = ApplyCWFrameSettings (*boundaryOS, "boundaryFrame", frame, changes.boundary);
        if (error.HasValue ()) {
            return error;
        }
        element.curtainWall.boundaryFrameData = frame;
        changes.hasBoundary = true;
    }
    if (cornerOS != nullptr) {
        API_CWFrameType frame = element.curtainWall.cornerFrameData;
        const GS::Optional<GS::UniString> error = ApplyCWFrameSettings (*cornerOS, "cornerFrame", frame, changes.corner);
        if (error.HasValue ()) {
            return error;
        }
        element.curtainWall.cornerFrameData = frame;
        changes.hasCorner = true;
    }
    if (changes.hasBoundaryPosition) {
        if (boundaryFramePosition == "Outside") {
            element.curtainWall.boundaryFramePosition = APICW_Boundary_OutSide;
        } else if (boundaryFramePosition == "Center") {
            element.curtainWall.boundaryFramePosition = APICW_Boundary_Center;
        } else if (boundaryFramePosition == "Inside") {
            element.curtainWall.boundaryFramePosition = APICW_Boundary_Inside;
        } else {
            return GS::UniString ("boundaryFramePosition must be 'Outside', 'Center' or 'Inside'.");
        }
    }

    if (!frameItems.IsEmpty ()) {
        SetCWClassArray (memo.cWallFrameDefaults, frameClasses);
        element.curtainWall.nFrameDefaults = frameClasses.GetSize ();
    }
    if (!panelItems.IsEmpty ()) {
        SetCWClassArray (memo.cWallPanelDefaults, panelClasses);
        element.curtainWall.nPanelDefaults = panelClasses.GetSize ();
    }
    return {};
}

static GS::Optional<GS::UniString> ApplyCWClassDefinitionsOfItem (const GS::ObjectState& parameters, API_Element& element, API_ElementMemo& memo)
{
    CWClassChanges changes;
    return ApplyCWClassDefinitions (parameters, element, memo, changes);
}

// ---- GDL parameters of a placed frame or panel -----------------------------------------------

static void DisposeCWAddPars (API_AddParType**& params)
{
    if (params != nullptr) {
        ACAPI_DisposeAddParHdl (&params);
        params = nullptr;
    }
}

static const API_AddParType* FindCWAddPar (API_AddParType** params, const GS::String& name)
{
    if (params == nullptr) {
        return nullptr;
    }
    const GSSize nParams = BMGetHandleSize (reinterpret_cast<GSHandle> (params)) / sizeof (API_AddParType);
    const GS::UniString wanted (name.ToCStr ());
    for (GSIndex i = 0; i < nParams; ++i) {
        const API_AddParType& par = (*params)[i];
        // GDL variable names are not case sensitive.
        if (par.typeID != APIParT_Separator && GS::UniString (par.name).Compare (wanted, CaseInsensitive) == GS::UniString::Equal) {
            return &par;
        }
    }
    return nullptr;
}

static bool IsCWStringAddPar (const API_AddParType& par)
{
    return par.typeID == APIParT_CString || par.typeID == APIParT_Title;
}

// The value of `value` in the terms of the parameter: a number (an attribute named by a string
// becomes its index), or a string for a string parameter. False when it does not fit.
static bool ResolveCWGdlValue (const API_AddParType& par, const CWGdlValue& value, double& number, GS::UniString& string)
{
    if (IsCWStringAddPar (par)) {
        if (value.kind != CWGdlValue::String) {
            return false;
        }
        string = value.string;
        return true;
    }
    if (value.kind != CWGdlValue::String) {
        number = value.number;
        return true;
    }
    API_AttrTypeID attrType = API_ZombieAttrID;
    switch (par.typeID) {
        case APIParT_Mater:             attrType = API_MaterialID; break;
        case APIParT_BuildingMaterial:  attrType = API_BuildingMaterialID; break;
        case APIParT_Profile:           attrType = API_ProfileID; break;
        case APIParT_FillPat:           attrType = API_FilltypeID; break;
        case APIParT_LineTyp:           attrType = API_LinetypeID; break;
        default:                        return false;
    }
    API_Attribute attribute = {};
    attribute.header.typeID = attrType;
    GS::UniString name = value.string;
    attribute.header.uniStringNamePtr = &name;
    if (ACAPI_Attribute_Get (&attribute) != NoError) {
        return false;
    }
    number = GetAttributeIndex (attribute.header.index);
    return true;
}

static GS::ObjectState CreateCWGdlValueOS (const API_AddParType& par)
{
    GS::ObjectState os;
    os.Add ("name", GS::UniString (par.name));
    if (par.typeMod != API_ParSimple) {
        os.Add ("value", GS::UniString ("(array)"));
    } else if (IsCWStringAddPar (par)) {
        os.Add ("value", GS::UniString (par.value.uStr));
    } else if (par.typeID == APIParT_Boolean) {
        os.Add ("value", par.value.real != 0.0);
    } else if (par.typeID == APIParT_Integer || par.typeID == APIParT_Mater || par.typeID == APIParT_BuildingMaterial || par.typeID == APIParT_Profile ||
               par.typeID == APIParT_FillPat || par.typeID == APIParT_LineTyp || par.typeID == APIParT_PenCol) {
        os.Add ("value", static_cast<Int32> (std::lround (par.value.real)));
    } else {
        os.Add ("value", par.value.real);
    }
    return os;
}

// One look at (and optionally one write into) the GDL parameters of a placed frame or panel.
struct CWGdlPass {
    GSErrCode error = NoError;
    GS::Array<UIndex> missing;      // the values the object has no (simple) parameter for
    GS::Array<UIndex> different;    // the values the object did not have when it was opened
    API_AddParType** params = nullptr;  // with write: the parameter list after the changes, to commit; the caller disposes it
    GS::Array<GS::ObjectState> read;    // the parameters of `values` as they were found
};

static CWGdlPass RunCWGdlPass (const API_Element& subelement, const GS::Array<CWGdlValue>& values, bool write)
{
    CWGdlPass pass;
    API_ParamOwnerType paramOwner = {};
    paramOwner.libInd = -1;
#ifdef ServerMainVers_2600
    paramOwner.type = subelement.header.type;
#else
    paramOwner.typeID = subelement.header.typeID;
#endif
    paramOwner.guid = subelement.header.guid;
    pass.error = ACAPI_LibraryPart_OpenParameters (&paramOwner);
    if (pass.error != NoError) {
        return pass;
    }
    API_GetParamsType getParams = {};
    pass.error = ACAPI_LibraryPart_GetActParameters (&getParams);
    if (pass.error == NoError) {
        bool changed = false;
        for (UIndex i = 0; i < values.GetSize (); ++i) {
            const CWGdlValue& value = values[i];
            const API_AddParType* par = FindCWAddPar (getParams.params, value.name);
            if (par == nullptr || par->typeMod != API_ParSimple) {
                pass.missing.Push (i);
                continue;
            }
            pass.read.Push (CreateCWGdlValueOS (*par));
            double number = 0.0;
            GS::UniString string;
            if (!ResolveCWGdlValue (*par, value, number, string)) {
                pass.different.Push (i);
                continue;
            }
            const bool same = IsCWStringAddPar (*par) ? GS::UniString (par->value.uStr) == string
                            : par->typeID == APIParT_Boolean ? (par->value.real != 0.0) == (number != 0.0)
                            : std::abs (par->value.real - number) <= CurtainWallDefaultsEps;
            if (same) {
                continue;
            }
            pass.different.Push (i);
            if (!write) {
                continue;
            }
            API_ChangeParamType change = {};
            CHTruncate (par->name, change.name, API_NameLen);
            GS::uchar_t stringBuffer[API_UAddParStrLen] = {};
            if (IsCWStringAddPar (*par)) {
                GS::ucscpy (stringBuffer, string.ToUStr (0, GS::Min (string.GetLength (), static_cast<USize> (API_UAddParStrLen - 1))).Get ());
                change.uStrValue = stringBuffer;
            } else {
                change.realValue = number;
            }
            if (ACAPI_LibraryPart_ChangeAParameter (&change) == NoError) {
                changed = true;
            }
        }
        if (changed) {
            // The list after the parameter script ran, as SetGDLParametersOfElements commits it.
            DisposeCWAddPars (getParams.params);
            pass.error = ACAPI_LibraryPart_GetActParameters (&getParams);
            if (pass.error == NoError) {
                pass.params = getParams.params;
                getParams.params = nullptr;
            }
        }
    }
    ACAPI_LibraryPart_CloseParameters ();
    DisposeCWAddPars (getParams.params);
    return pass;
}

enum class CWSubelementWrite { Auto, Parameters, Customized, None };

static bool ParseCWSubelementWrite (const GS::ObjectState& parameters, CWSubelementWrite& mode)
{
    mode = CWSubelementWrite::Auto;
    GS::UniString text;
    if (!parameters.Get ("subelementWrite", text) || text == "auto") {
        return true;
    }
    if (text == "parameters") {
        mode = CWSubelementWrite::Parameters;
    } else if (text == "customized") {
        mode = CWSubelementWrite::Customized;
    } else if (text == "none") {
        mode = CWSubelementWrite::None;
    } else {
        return false;
    }
    return true;
}

// What became of one class (or of the boundary / corner frames) on the placed subelements.
struct CWClassOutcome {
    GS::Array<API_Guid> subelements;
    UInt32 alreadySet = 0;     // subelements that had the GDL parameters without a write
    UInt32 written = 0;        // ... that kept them written as members of their class
    UInt32 customized = 0;     // ... that kept them as customized subelements
    UInt32 failed = 0;         // ... that did not keep them (or could not be opened)
    GSErrCode firstError = NoError;
    GS::Array<GS::UniString> gdlDecided;    // input fields a GDL parameter of the object stands for
    GS::Array<GS::UniString> notKept;
    GS::Array<GS::ObjectState> gdlRead;     // the GDL parameters of the first subelement, after the write

    static void AddUnique (GS::Array<GS::UniString>& list, const GS::UniString& field)
    {
        if (!list.Contains (field)) {
            list.Push (field);
        }
    }
};

static GSErrCode CommitCWSubelementGdl (const API_Element& subelement, API_AddParType** params, bool customize)
{
    API_Element changed = subelement;
    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    if (customize) {
        if (GetElemTypeId (subelement.header) == API_CurtainWallPanelID) {
            changed.cwPanel.classID = APICWPanelClass_Customized;
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, classID);
        } else {
            changed.cwFrame.classID = APICWFrameClass_Customized;
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, classID);
        }
    }
    API_ElementMemo memo = {};
    memo.params = params;
    return ACAPI_Element_Change (&changed, &mask, &memo, APIMemoMask_AddPars, true);
}

// Writes the GDL values of a class on one of its placed subelements and checks them by reading
// the parameters again. `preferCustomized` remembers, within one curtain wall, that the plain
// write did not hold, so the rest goes the customized way at once.
static void WriteCWSubelementGdl (const API_Guid& guid, const GS::Array<CWGdlValue>& values, CWSubelementWrite mode, bool& preferCustomized,
                                  CWClassOutcome& outcome, bool keepRead)
{
    API_Element subelement = {};
    subelement.header.guid = guid;
    GSErrCode err = ACAPI_Element_Get (&subelement);
    if (err != NoError) {
        ++outcome.failed;
        if (outcome.firstError == NoError) {
            outcome.firstError = err;
        }
        return;
    }

    const bool write = mode != CWSubelementWrite::None;
    CWGdlPass pass = RunCWGdlPass (subelement, values, write);
    if (pass.error != NoError) {
        DisposeCWAddPars (pass.params);
        ++outcome.failed;
        if (outcome.firstError == NoError) {
            outcome.firstError = pass.error;
        }
        for (const CWGdlValue& value : values) {
            if (!value.optional) {
                CWClassOutcome::AddUnique (outcome.notKept, value.field);
            }
        }
        return;
    }
    for (UIndex i = 0; i < values.GetSize (); ++i) {
        if (pass.missing.Contains (i)) {
            // An asked parameter the object does not have; a mapped one (optional) leaves the
            // verdict to the API field.
            if (!values[i].optional) {
                CWClassOutcome::AddUnique (outcome.notKept, values[i].field);
            }
        } else {
            CWClassOutcome::AddUnique (outcome.gdlDecided, values[i].field);
        }
    }

    bool customized = false;
    bool wrote = false;
    if (!pass.different.IsEmpty () && write) {
        if (pass.params != nullptr) {
            customized = mode == CWSubelementWrite::Customized || (mode == CWSubelementWrite::Auto && preferCustomized);
            err = CommitCWSubelementGdl (subelement, pass.params, customized);
            wrote = true;
        }
        DisposeCWAddPars (pass.params);
        pass = RunCWGdlPass (subelement, values, false);
        if ((err != NoError || !pass.different.IsEmpty ()) && mode == CWSubelementWrite::Auto && !customized) {
            CWGdlPass second = RunCWGdlPass (subelement, values, true);
            if (second.error == NoError && second.params != nullptr) {
                err = CommitCWSubelementGdl (subelement, second.params, true);
                customized = true;
                wrote = true;
            }
            DisposeCWAddPars (second.params);
            pass = RunCWGdlPass (subelement, values, false);
            if (customized && err == NoError && pass.error == NoError && pass.different.IsEmpty ()) {
                preferCustomized = true;
            }
        }
        if (err != NoError && outcome.firstError == NoError) {
            outcome.firstError = err;
        }
    }
    DisposeCWAddPars (pass.params);

    if (pass.error != NoError || !pass.different.IsEmpty ()) {
        ++outcome.failed;
        for (UIndex i : pass.different) {
            CWClassOutcome::AddUnique (outcome.notKept, values[i].field);
        }
    } else if (!wrote) {
        ++outcome.alreadySet;
    } else if (customized) {
        ++outcome.customized;
    } else {
        ++outcome.written;
    }
    if (keepRead) {
        outcome.gdlRead = pass.read;
    }
}

// ---- reading a class back ----------------------------------------------------------------------

static GS::UniString GetCWLibraryPartName (Int32 libInd)
{
    if (libInd <= 0) {
        return GS::UniString ();
    }
    API_LibPart libPart = {};
    libPart.index = libInd;
    GS::UniString name;
    if (ACAPI_LibraryPart_Get (&libPart) == NoError) {
        name = GS::UniString (libPart.docu_UName);
    }
    delete libPart.location;
    return name;
}

static GS::ObjectState CreateCWAttributeOS (API_AttrTypeID typeId, const API_AttributeIndex& index)
{
    GS::ObjectState os;
    os.Add ("index", GetAttributeIndex (index));
    API_Attribute attribute = {};
    attribute.header.typeID = typeId;
    attribute.header.index = index;
    GS::UniString name;
    attribute.header.uniStringNamePtr = &name;
    if (ACAPI_Attribute_Get (&attribute) == NoError) {
        os.Add ("name", name);
    }
    return os;
}

GS::ObjectState CreateCWFrameSettingsObjectState (const API_CWFrameType& frame)
{
    GS::ObjectState os;
    os.Add ("width", frame.a1 + frame.a2);
    os.Add ("depth", frame.b1 + frame.b2);
    os.Add ("offset", frame.b2);
    os.Add ("panelConnectionHole", GS::ObjectState ("depth", frame.d, "width", frame.w));
    os.Add ("invisible", frame.objectType == APICWFrObjectType_Invisible);
    const GS::UniString libraryPartName = GetCWLibraryPartName (frame.libInd);
    if (!libraryPartName.IsEmpty ()) {
        os.Add ("libraryPartName", libraryPartName);
    }
    os.Add ("buildingMaterial", CreateCWAttributeOS (API_BuildingMaterialID, frame.buildingMaterial));
    os.Add ("useOwnSurface", frame.useOwnMaterial);
    os.Add ("surface", CreateCWAttributeOS (API_MaterialID, frame.material));
    return os;
}

GS::ObjectState CreateCWPanelSettingsObjectState (const API_CWPanelType& panel)
{
    GS::ObjectState os;
    os.Add ("thickness", panel.thickness);
    os.Add ("generic", panel.objectType == APICWPaObjectType_Generic);
    const GS::UniString libraryPartName = GetCWLibraryPartName (panel.libInd);
    if (!libraryPartName.IsEmpty ()) {
        os.Add ("libraryPartName", libraryPartName);
    }
    os.Add ("buildingMaterial", CreateCWAttributeOS (API_BuildingMaterialID, panel.buildingMaterial));
    const auto addSurface = [&os] (const char* field, const API_OverriddenAttribute& attr) {
        API_AttributeIndex index = {};
        if (GetCWOverriddenSurface (attr, index)) {
            os.Add (field, CreateCWAttributeOS (API_MaterialID, index));
        }
    };
    addSurface ("outerSurface", panel.outerSurfaceMaterial);
    addSurface ("innerSurface", panel.innerSurfaceMaterial);
    addSurface ("edgeSurface", panel.cutSurfaceMaterial);
    return os;
}

static const char* GetCWPatternLogicName (API_CWSegmentPatternLogicID logic)
{
    return logic == APICWSePL_FixedSizes ? "FixedSizes" : logic == APICWSePL_BestDivision ? "BestDivision" : "NumberOfDivisions";
}

static const char* GetCWPatternOriginName (API_CWSegmentGridOrigPosTypeID origin)
{
    return origin == APICWSeGridOrigin_StartWithPattern ? "StartWithPattern"
         : origin == APICWSeGridOrigin_StartFromCenter ? "StartFromCenter"
         : origin == APICWSeGridOrigin_AlignToCenter ? "AlignToCenter" : "EndWithPattern";
}

static GS::ObjectState CreateCWPatternObjectState (const API_CWSegmentPatternData& pattern)
{
    GS::ObjectState os;
    const auto& sizes = os.AddList<double> ("sizes");
    for (UInt32 i = 0; i < pattern.nPattern && pattern.pattern != nullptr; ++i) {
        sizes (pattern.pattern[i]);
    }
    os.Add ("logic", GS::UniString (GetCWPatternLogicName (pattern.logic)));
    os.Add ("origin", GS::UniString (GetCWPatternOriginName (pattern.gridOriginType)));
    const auto& flexible = os.AddList<Int32> ("flexibleIndices");
    for (UInt32 i = 0; i < pattern.nFlexibleIDs && pattern.flexibleIDs != nullptr; ++i) {
        flexible (static_cast<Int32> (pattern.flexibleIDs[i]));
    }
    return os;
}

// The system of a placed curtain wall for GetDetailsOfElements: its frame and panel classes, the
// boundary and corner frames and the pattern with the classes of its cells (the default scheme of
// the curtain wall, as ACAPI_Element_GetMemo gives it).
void AddCurtainWallSystemDetails (GS::ObjectState& details, const API_Element& curtainWall)
{
    API_ElementMemo memo = {};
    const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    const UInt64 memoMask = APIMemoMask_CWSegPrimaryPattern | APIMemoMask_CWSegSecPattern | APIMemoMask_CWSegPanelPattern |
                            APIMemoMask_CWallFrameClasses | APIMemoMask_CWallPanelClasses;
    if (ACAPI_Element_GetMemo (curtainWall.header.guid, &memo, memoMask) != NoError) {
        return;
    }
    const GS::Array<API_CWFrameType> frameClasses = GetCWClassArray (memo.cWallFrameDefaults, curtainWall.curtainWall.nFrameDefaults);
    const GS::Array<API_CWPanelType> panelClasses = GetCWClassArray (memo.cWallPanelDefaults, curtainWall.curtainWall.nPanelDefaults);

    const auto& frameList = details.AddList<GS::ObjectState> ("frameClasses");
    for (UIndex i = 0; i < frameClasses.GetSize (); ++i) {
        GS::ObjectState os = CreateCWFrameSettingsObjectState (frameClasses[i]);
        os.Add ("name", GetCWClassName (frameClasses[i].className));
        os.Add ("classIndex", APICWFrameClass_FirstCustomClass + static_cast<Int32> (i));
        frameList (os);
    }
    const auto& panelList = details.AddList<GS::ObjectState> ("panelClasses");
    for (UIndex i = 0; i < panelClasses.GetSize (); ++i) {
        GS::ObjectState os = CreateCWPanelSettingsObjectState (panelClasses[i]);
        os.Add ("name", GetCWClassName (panelClasses[i].className));
        os.Add ("classIndex", APICWPanelClass_FirstCustomClass + static_cast<Int32> (i));
        panelList (os);
    }
    details.Add ("boundaryFrame", CreateCWFrameSettingsObjectState (curtainWall.curtainWall.boundaryFrameData));
    details.Add ("cornerFrame", CreateCWFrameSettingsObjectState (curtainWall.curtainWall.cornerFrameData));
    details.Add ("boundaryFramePosition", GS::UniString (
        curtainWall.curtainWall.boundaryFramePosition == APICW_Boundary_OutSide ? "Outside" :
        curtainWall.curtainWall.boundaryFramePosition == APICW_Boundary_Inside ? "Inside" : "Center"));
    details.Add ("primaryPattern", CreateCWPatternObjectState (memo.cWSegPrimaryPattern));
    details.Add ("secondaryPattern", CreateCWPatternObjectState (memo.cWSegSecondaryPattern));

    const UInt32 nColumns = memo.cWSegPrimaryPattern.nPattern;
    const UInt32 nRows = memo.cWSegSecondaryPattern.nPattern;
    const UInt32 nStoredCells = memo.cWSegPatternCells != nullptr
        ? static_cast<UInt32> (BMpGetSize (reinterpret_cast<GSPtr> (memo.cWSegPatternCells)) / sizeof (API_CWSegmentPatternCellData))
        : 0;
    const auto& cellList = details.AddList<GS::ObjectState> ("cells");
    for (UInt32 row = 0; row < nRows; ++row) {
        for (UInt32 column = 0; column < nColumns; ++column) {
            const UInt32 index = row * nColumns + column;
            if (index >= nStoredCells) {
                continue;
            }
            const API_CWSegmentPatternCellData& cell = memo.cWSegPatternCells[index];
            GS::ObjectState os;
            os.Add ("columnIndex", static_cast<Int32> (column));
            os.Add ("rowIndex", static_cast<Int32> (row));
            os.Add ("panelClassIndex", static_cast<Int32> (cell.leftPanelID));
            os.Add ("rightPanelClassIndex", static_cast<Int32> (cell.rightPanelID));
            os.Add ("leftFrameClassIndex", static_cast<Int32> (cell.leftFrameID));
            os.Add ("bottomFrameClassIndex", static_cast<Int32> (cell.bottomFrameID));
            os.Add ("crossingFrameType", GS::UniString (
                cell.crossingFrameType == APICWCFT_FromBottomLeftToTopRight ? "FromBottomLeftToTopRight" :
                cell.crossingFrameType == APICWCFT_FromTopLeftToBottomRight ? "FromTopLeftToBottomRight" : "None"));
            os.Add ("crossingFrameClassIndex", static_cast<Int32> (cell.crossingFrameID));
            cellList (os);
        }
    }
}

// ---- the report of one curtain wall --------------------------------------------------------------

static GS::UniString JoinCWFields (const GS::Array<GS::UniString>& fields)
{
    GS::UniString joined;
    for (const GS::UniString& field : fields) {
        if (!joined.IsEmpty ()) {
            joined += ", ";
        }
        joined += field;
    }
    return joined;
}

// Adds the counts, notKept, the write statistics, the GDL parameters read and (optionally) the
// element ids of one class to its report item. Returns the fields that were not kept.
static GS::Array<GS::UniString> AddCWOutcomeToReport (GS::ObjectState& os, const CWClassOutcome& outcome, const GS::Array<GS::UniString>& structNotKept, bool hasGdl,
                                                      bool listSubelements, const char* countField)
{
    os.Add (countField, static_cast<Int32> (outcome.subelements.GetSize ()));

    // A field with a GDL parameter of the object behind it is judged by that parameter on the
    // placed subelements (it is what Archicad draws); the rest by the API structure.
    GS::Array<GS::UniString> notKept;
    for (const GS::UniString& field : structNotKept) {
        if (!outcome.gdlDecided.Contains (field)) {
            CWClassOutcome::AddUnique (notKept, field);
        }
    }
    for (const GS::UniString& field : outcome.notKept) {
        CWClassOutcome::AddUnique (notKept, field);
    }
    if (!notKept.IsEmpty ()) {
        const auto& list = os.AddList<GS::UniString> ("notKept");
        for (const GS::UniString& field : notKept) {
            list (field);
        }
    }
    if (hasGdl) {
        GS::ObjectState written;
        written.Add ("alreadySet", static_cast<Int32> (outcome.alreadySet));
        written.Add ("parameters", static_cast<Int32> (outcome.written));
        written.Add ("customized", static_cast<Int32> (outcome.customized));
        written.Add ("failed", static_cast<Int32> (outcome.failed));
        if (outcome.firstError != NoError) {
            written.Add ("firstError", static_cast<Int32> (outcome.firstError));
        }
        os.Add ("subelementWrite", written);
        if (outcome.subelements.IsEmpty ()) {
            os.Add ("warning", GS::UniString ("No frame or panel of the curtain wall is of this class: its GDL parameters (surface, panel building material, profile, gdlParameters) were neither written nor checked."));
        }
    }
    if (!outcome.gdlRead.IsEmpty ()) {
        const auto& list = os.AddList<GS::ObjectState> ("gdlParameters");
        for (const GS::ObjectState& parameter : outcome.gdlRead) {
            list (parameter);
        }
    }
    if (listSubelements) {
        const auto& list = os.AddList<GS::ObjectState> ("elements");
        for (const API_Guid& guid : outcome.subelements) {
            list (CreateElementIdObjectState (guid));
        }
    }
    return notKept;
}

// The GDL parameters reported for a class nobody asked a parameter of: the ones the objects of
// the Archicad library draw their material and profile from.
static GS::Array<CWGdlValue> GetCWWellKnownGdl (bool isFrame)
{
    GS::Array<CWGdlValue> values;
    if (isFrame) {
        values.Push (CreateCWGdlNumber ("ac_CWFrameBuildMat", 0.0, "", true));
        values.Push (CreateCWGdlBool ("bOverrideSurface", false, "", true));
        values.Push (CreateCWGdlNumber ("matFrame", 0.0, "", true));
        values.Push (CreateCWGdlNumber ("ac_beamProfileID", 0.0, "", true));
    } else {
        values.Push (CreateCWGdlNumber ("panelBMat", 0.0, "", true));
        values.Push (CreateCWGdlBool ("bOverrideSurface", false, "", true));
        values.Push (CreateCWGdlNumber ("matPanel", 0.0, "", true));
    }
    return values;
}

static void ReadCWWellKnownGdl (const API_Guid& guid, bool isFrame, CWClassOutcome& outcome)
{
    API_Element subelement = {};
    subelement.header.guid = guid;
    if (ACAPI_Element_Get (&subelement) != NoError) {
        return;
    }
    CWGdlPass pass = RunCWGdlPass (subelement, GetCWWellKnownGdl (isFrame), false);
    DisposeCWAddPars (pass.params);
    if (pass.error == NoError) {
        outcome.gdlRead = pass.read;
    }
}

// Writes the GDL values of a class on all of its subelements. In the 'auto' mode the first
// subelement is looked at once more after the last one was written: when Archicad took its
// parameters back while the others were changed (a member of a class follows its class), the
// whole class is written again as customized subelements.
static void WriteCWClassGdl (const GS::Array<CWGdlValue>& values, CWSubelementWrite mode, bool& preferCustomized, CWClassOutcome& outcome)
{
    const auto writeAll = [&] (CWSubelementWrite writeMode) {
        for (UIndex i = 0; i < outcome.subelements.GetSize (); ++i) {
            WriteCWSubelementGdl (outcome.subelements[i], values, writeMode, preferCustomized, outcome, i == 0);
        }
    };
    writeAll (mode);
    if (mode != CWSubelementWrite::Auto || outcome.written == 0 || outcome.subelements.GetSize () < 2) {
        return;
    }
    API_Element first = {};
    first.header.guid = outcome.subelements[0];
    if (ACAPI_Element_Get (&first) != NoError) {
        return;
    }
    CWGdlPass check = RunCWGdlPass (first, values, false);
    DisposeCWAddPars (check.params);
    if (check.error == NoError && check.different.IsEmpty ()) {
        return;
    }
    outcome.alreadySet = 0;
    outcome.written = 0;
    outcome.customized = 0;
    outcome.failed = 0;
    outcome.notKept.Clear ();
    outcome.gdlDecided.Clear ();
    preferCustomized = true;
    writeAll (CWSubelementWrite::Customized);
}

static void SetFullCWMask (API_CWFrameType& maskField)
{
    memset (&maskField, 0xFF, sizeof (API_CWFrameType));
}

// Writes the GDL parameters of the classes of `parameters` on the frames and panels of the placed
// curtain wall, reads everything back and returns the 'curtainWall' report with the warnings.
// With retryClassChange the class structures are first written once more with
// ACAPI_Element_Change when the curtain wall does not have them as asked (after a Create).
static GS::ObjectState FinishCurtainWallClasses (const API_Guid& cwGuid, const GS::ObjectState& parameters, bool retryClassChange, GS::Array<GS::UniString>& warnings)
{
    GS::ObjectState report;
    bool listSubelements = false;
    parameters.Get ("listSubelements", listSubelements);
    bool readBackAll = false;
    parameters.Get ("readBack", readBackAll);
    CWSubelementWrite mode = CWSubelementWrite::Auto;
    ParseCWSubelementWrite (parameters, mode);

    const UInt64 classMask = APIMemoMask_CWallFrameClasses | APIMemoMask_CWallPanelClasses;
    API_Element element = {};
    API_ElementMemo memo = {};
    const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    const auto read = [&] () -> GSErrCode {
        ACAPI_DisposeElemMemoHdls (&memo);
        memo = {};
        element = {};
        element.header.guid = cwGuid;
        GSErrCode readErr = ACAPI_Element_Get (&element);
        if (readErr == NoError) {
            readErr = ACAPI_Element_GetMemo (cwGuid, &memo, classMask | APIMemoMask_CWallFrames | APIMemoMask_CWallPanels);
        }
        return readErr;
    };
    GSErrCode err = read ();
    if (err != NoError) {
        report.Add ("error", CreateErrorResponse (err, "The curtain wall could not be read back."));
        warnings.Push ("The curtain wall could not be read back, its classes are not verified.");
        return report;
    }

    // What the item asks, applied to a copy of the classes of the curtain wall as they are now.
    CWClassChanges changes;
    {
        API_Element wanted = element;
        API_ElementMemo wantedMemo = {};
        const GS::OnExit wantedGuard ([&wantedMemo] () { ACAPI_DisposeElemMemoHdls (&wantedMemo); });
        err = ACAPI_Element_GetMemo (cwGuid, &wantedMemo, classMask);
        GS::Optional<GS::UniString> applyError;
        if (err == NoError) {
            applyError = ApplyCWClassDefinitions (parameters, wanted, wantedMemo, changes);
        }
        if (err != NoError || applyError.HasValue ()) {
            report.Add ("error", CreateErrorResponse (err != NoError ? err : APIERR_BADPARS,
                applyError.HasValue () ? applyError.Get () : GS::UniString ("The classes of the curtain wall could not be read back.")));
            warnings.Push ("The classes of the curtain wall could not be compared with the request.");
            return report;
        }

        if (retryClassChange && !changes.IsEmpty ()) {
            const GS::Array<API_CWFrameType> frames = GetCWClassArray (memo.cWallFrameDefaults, element.curtainWall.nFrameDefaults);
            const GS::Array<API_CWPanelType> panels = GetCWClassArray (memo.cWallPanelDefaults, element.curtainWall.nPanelDefaults);
            bool lost = false;
            for (const CWClassChanges::FrameItem& item : changes.frames) {
                const GS::Optional<UIndex> index = FindCWClassByName (frames, item.name);
                lost = lost || !index.HasValue () || !GetNotKeptCWFrameFields (frames[index.Get ()], item.request).IsEmpty ();
            }
            for (const CWClassChanges::PanelItem& item : changes.panels) {
                const GS::Optional<UIndex> index = FindCWClassByName (panels, item.name);
                lost = lost || !index.HasValue () || !GetNotKeptCWPanelFields (panels[index.Get ()], item.request).IsEmpty ();
            }
            lost = lost || (changes.hasBoundary && !GetNotKeptCWFrameFields (element.curtainWall.boundaryFrameData, changes.boundary).IsEmpty ());
            lost = lost || (changes.hasCorner && !GetNotKeptCWFrameFields (element.curtainWall.cornerFrameData, changes.corner).IsEmpty ());
            if (lost) {
                API_Element mask = {};
                ACAPI_ELEMENT_MASK_CLEAR (mask);
                ACAPI_ELEMENT_MASK_SET (mask, API_CurtainWallType, nFrameDefaults);
                ACAPI_ELEMENT_MASK_SET (mask, API_CurtainWallType, nPanelDefaults);
                if (changes.hasBoundary) {
                    SetFullCWMask (mask.curtainWall.boundaryFrameData);
                }
                if (changes.hasCorner) {
                    SetFullCWMask (mask.curtainWall.cornerFrameData);
                }
                const GSErrCode changeErr = ACAPI_Element_Change (&wanted, &mask, &wantedMemo, classMask, true);
                report.Add ("classChange", GS::ObjectState ("error", static_cast<Int32> (changeErr)));
                err = read ();
                if (err != NoError) {
                    report.Add ("error", CreateErrorResponse (err, "The curtain wall could not be read back after its classes were changed."));
                    warnings.Push ("The curtain wall could not be read back, its classes are not verified.");
                    return report;
                }
            }
        }
    }

    const GS::Array<API_CWFrameType> frameClasses = GetCWClassArray (memo.cWallFrameDefaults, element.curtainWall.nFrameDefaults);
    const GS::Array<API_CWPanelType> panelClasses = GetCWClassArray (memo.cWallPanelDefaults, element.curtainWall.nPanelDefaults);
    const UInt32 nFrames = memo.cWallFrames != nullptr ? static_cast<UInt32> (element.curtainWall.nFrames) : 0;
    const UInt32 nPanels = memo.cWallPanels != nullptr ? static_cast<UInt32> (element.curtainWall.nPanels) : 0;

    bool preferCustomized = false;
    const auto warnNotKept = [&] (const GS::UniString& what, const GS::Array<GS::UniString>& notKept) {
        if (!notKept.IsEmpty ()) {
            warnings.Push (what + ": not kept: " + JoinCWFields (notKept));
        }
    };

    // One frame group: a class (classID) or the boundary / corner frames.
    const auto frameReport = [&] (UInt32 classID, const API_CWFrameType* classData, const CWFrameRequest* request, GS::ObjectState& os) -> GS::Array<GS::UniString> {
        CWClassOutcome outcome;
        GS::Array<GS::UniString> structNotKept;
        const API_CWFrameType* first = nullptr;
        for (UInt32 i = 0; i < nFrames; ++i) {
            const API_CWFrameType& frame = memo.cWallFrames[i];
            if (frame.classID != classID) {
                continue;
            }
            outcome.subelements.Push (frame.head.guid);
            if (first == nullptr) {
                first = &frame;
            }
            if (request != nullptr) {
                for (const GS::UniString& field : GetNotKeptCWFrameFields (frame, *request)) {
                    CWClassOutcome::AddUnique (structNotKept, field);
                }
            }
        }
        if (first == nullptr && classData != nullptr && request != nullptr) {
            structNotKept = GetNotKeptCWFrameFields (*classData, *request);
        }
        const bool hasGdl = request != nullptr && !request->gdl.IsEmpty ();
        if (hasGdl) {
            WriteCWClassGdl (request->gdl, mode, preferCustomized, outcome);
        } else if (!outcome.subelements.IsEmpty ()) {
            ReadCWWellKnownGdl (outcome.subelements[0], true, outcome);
        }
        const API_CWFrameType* shown = first != nullptr ? first : classData;
        if (shown != nullptr) {
            os.Add ("readBack", CreateCWFrameSettingsObjectState (*shown));
        }
        return AddCWOutcomeToReport (os, outcome, structNotKept, hasGdl, listSubelements, "frameCount");
    };

    const auto panelReport = [&] (UInt32 classID, const API_CWPanelType* classData, const CWPanelRequest* request, GS::ObjectState& os) -> GS::Array<GS::UniString> {
        CWClassOutcome outcome;
        GS::Array<GS::UniString> structNotKept;
        const API_CWPanelType* first = nullptr;
        for (UInt32 i = 0; i < nPanels; ++i) {
            const API_CWPanelType& panel = memo.cWallPanels[i];
            if (panel.classID != classID) {
                continue;
            }
            outcome.subelements.Push (panel.head.guid);
            if (first == nullptr) {
                first = &panel;
            }
            if (request != nullptr) {
                for (const GS::UniString& field : GetNotKeptCWPanelFields (panel, *request)) {
                    CWClassOutcome::AddUnique (structNotKept, field);
                }
            }
        }
        if (first == nullptr && classData != nullptr && request != nullptr) {
            structNotKept = GetNotKeptCWPanelFields (*classData, *request);
        }
        const bool hasGdl = request != nullptr && !request->gdl.IsEmpty ();
        if (hasGdl) {
            WriteCWClassGdl (request->gdl, mode, preferCustomized, outcome);
        } else if (!outcome.subelements.IsEmpty ()) {
            ReadCWWellKnownGdl (outcome.subelements[0], false, outcome);
        }
        const API_CWPanelType* shown = first != nullptr ? first : classData;
        if (shown != nullptr) {
            os.Add ("readBack", CreateCWPanelSettingsObjectState (*shown));
        }
        return AddCWOutcomeToReport (os, outcome, structNotKept, hasGdl, listSubelements, "panelCount");
    };

    const auto& frameList = report.AddList<GS::ObjectState> ("frameClasses");
    GS::Array<UIndex> reportedFrames;
    for (const CWClassChanges::FrameItem& item : changes.frames) {
        const GS::Optional<UIndex> index = FindCWClassByName (frameClasses, item.name);
        if (!index.HasValue ()) {
            frameList (CreateErrorResponse (APIERR_GENERAL, GS::UniString::Printf ("Archicad did not keep the frame class '%T' in the curtain wall.", item.name.ToPrintf ())));
            warnings.Push (GS::UniString::Printf ("frame class '%T' was not kept", item.name.ToPrintf ()));
            continue;
        }
        if (reportedFrames.Contains (index.Get ())) {
            continue;
        }
        reportedFrames.Push (index.Get ());
        GS::ObjectState os;
        os.Add ("name", item.name);
        os.Add ("classIndex", APICWFrameClass_FirstCustomClass + static_cast<Int32> (index.Get ()));
        warnNotKept (GS::UniString::Printf ("frame class '%T'", item.name.ToPrintf ()),
            frameReport (APICWFrameClass_FirstCustomClass + static_cast<UInt32> (index.Get ()), &frameClasses[index.Get ()], &item.request, os));
        frameList (os);
    }
    if (readBackAll) {
        for (UIndex i = 0; i < frameClasses.GetSize (); ++i) {
            if (reportedFrames.Contains (i)) {
                continue;
            }
            GS::ObjectState os;
            os.Add ("name", GetCWClassName (frameClasses[i].className));
            os.Add ("classIndex", APICWFrameClass_FirstCustomClass + static_cast<Int32> (i));
            frameReport (APICWFrameClass_FirstCustomClass + static_cast<UInt32> (i), &frameClasses[i], nullptr, os);
            frameList (os);
        }
    }

    const auto& panelList = report.AddList<GS::ObjectState> ("panelClasses");
    GS::Array<UIndex> reportedPanels;
    for (const CWClassChanges::PanelItem& item : changes.panels) {
        const GS::Optional<UIndex> index = FindCWClassByName (panelClasses, item.name);
        if (!index.HasValue ()) {
            panelList (CreateErrorResponse (APIERR_GENERAL, GS::UniString::Printf ("Archicad did not keep the panel class '%T' in the curtain wall.", item.name.ToPrintf ())));
            warnings.Push (GS::UniString::Printf ("panel class '%T' was not kept", item.name.ToPrintf ()));
            continue;
        }
        if (reportedPanels.Contains (index.Get ())) {
            continue;
        }
        reportedPanels.Push (index.Get ());
        GS::ObjectState os;
        os.Add ("name", item.name);
        os.Add ("classIndex", APICWPanelClass_FirstCustomClass + static_cast<Int32> (index.Get ()));
        warnNotKept (GS::UniString::Printf ("panel class '%T'", item.name.ToPrintf ()),
            panelReport (APICWPanelClass_FirstCustomClass + static_cast<UInt32> (index.Get ()), &panelClasses[index.Get ()], &item.request, os));
        panelList (os);
    }
    if (readBackAll) {
        for (UIndex i = 0; i < panelClasses.GetSize (); ++i) {
            if (reportedPanels.Contains (i)) {
                continue;
            }
            GS::ObjectState os;
            os.Add ("name", GetCWClassName (panelClasses[i].className));
            os.Add ("classIndex", APICWPanelClass_FirstCustomClass + static_cast<Int32> (i));
            panelReport (APICWPanelClass_FirstCustomClass + static_cast<UInt32> (i), &panelClasses[i], nullptr, os);
            panelList (os);
        }
    }

    if (changes.hasBoundary || readBackAll) {
        GS::ObjectState os;
        warnNotKept ("boundaryFrame", frameReport (APICWFrameClass_Boundary, &element.curtainWall.boundaryFrameData, changes.hasBoundary ? &changes.boundary : nullptr, os));
        report.Add ("boundaryFrame", os);
    }
    if (changes.hasCorner || readBackAll) {
        GS::ObjectState os;
        warnNotKept ("cornerFrame", frameReport (APICWFrameClass_Corner, &element.curtainWall.cornerFrameData, changes.hasCorner ? &changes.corner : nullptr, os));
        report.Add ("cornerFrame", os);
    }
    return report;
}

static bool HasCWClassReportRequest (const GS::ObjectState& parameters)
{
    bool readBack = false;
    parameters.Get ("readBack", readBack);
    return readBack || parameters.Contains ("frameClasses") || parameters.Contains ("panelClasses") ||
           parameters.Contains ("boundaryFrame") || parameters.Contains ("cornerFrame");
}

void CreateCurtainWallsCommand::AddCreationDetails (GS::ObjectState& createdElement, const API_Element& element, const GS::ObjectState& parameters) const
{
    if (!HasCWClassReportRequest (parameters)) {
        return;
    }
    GS::Array<GS::UniString> warnings;
    createdElement.Add ("curtainWall", FinishCurtainWallClasses (element.header.guid, parameters, true, warnings));
    AddWarningsToResult (createdElement, warnings);
}

// ============================================================================
// ModifyCurtainWalls - the classes, the boundary and corner frames, the pattern, the cells and
// the height of existing Curtain Walls (ACAPI_Element_Change with the class and pattern memo
// masks, as Do_CurtainWall_Edit of the API DevKit), and single frames / panels: another class,
// or own settings as a customized subelement. NOT verified live.
// ============================================================================

ModifyCurtainWallsCommand::ModifyCurtainWallsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyCurtainWallsCommand::GetName () const
{
    return "ModifyCurtainWalls";
}

GS::Optional<GS::UniString> ModifyCurtainWallsCommand::GetInputParametersSchema () const
{
    GS::UniString schema = R"({
    "type": "object",
    "properties": {
        "curtainWallsData": {
            "type": "array",
            "description": "The Curtain Walls to change.",
            "items": {
                "type": "object",
                "description": "One existing Curtain Wall and what to change of it. Only the given fields are written.",
                "properties": {
                    "elementId": {
                        "$ref": "#/ElementId"
                    },
                    "height": {
                        "type": "number",
                        "description": "New height of the curtain wall.",
                        "exclusiveMinimum": 0.0
                    },
                    "primaryPattern": {
                        "$ref": "#/CurtainWallPattern",
                        "description": "New column pattern (the default scheme of the curtain wall)."
                    },
                    "secondaryPattern": {
                        "$ref": "#/CurtainWallPattern",
                        "description": "New row pattern."
                    },
                    "cells": {
                        "type": "array",
                        "description": "Assignment of panel and frame classes to the cells of the pattern unit, as in CreateCurtainWalls. A cell not listed keeps its assignment when the pattern is unchanged.",
                        "items": {
                            "$ref": "#/CurtainWallPatternCell"
                        }
                    },
                    "panels": {
                        "type": "array",
                        "description": "Single panels of this curtain wall to change. With className / classIndex the panel is moved to that class (0 or 'Deleted' removes it); with any setting it becomes a customized panel with these settings.",
                        "items": {
                            "type": "object",
                            "properties": {
                                "elementId": { "$ref": "#/ElementId" },
                                "classIndex": { "type": "integer", "minimum": 0, "description": "The panel class to move the panel to (1 = the first panel class, 0 = deleted)." },
                                "className": { "type": "string", "description": "The panel class to move the panel to, by name." },)";
    schema += CWPanelSettingsProperties;
    schema += R"(
                            },
                            "additionalProperties": false,
                            "required": ["elementId"]
                        }
                    },
                    "frames": {
                        "type": "array",
                        "description": "Single frames of this curtain wall to change. With className / classIndex the frame is moved to that class; with any setting it becomes a customized frame with these settings.",
                        "items": {
                            "type": "object",
                            "properties": {
                                "elementId": { "$ref": "#/ElementId" },
                                "classIndex": { "type": "integer", "minimum": 0, "description": "The frame class to move the frame to (0 merged, 1 Division, 2 Corner, 3 Boundary, 4 = the first frame class)." },
                                "className": { "type": "string", "description": "The frame class to move the frame to, by name." },)";
    schema += CWFrameSettingsProperties;
    schema += R"(
                            },
                            "additionalProperties": false,
                            "required": ["elementId"]
                        }
                    },)";
    schema += GetCWClassDefinitionSchemaProperties ();
    schema += R"(
                },
                "additionalProperties": false,
                "required": [
                    "elementId"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "curtainWallsData"
    ]
})";
    return schema;
}

GS::Optional<GS::UniString> ModifyCurtainWallsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "results": {
                "type": "array",
                "description": "One item per input curtain wall, in the same order.",
                "items": {
                    "oneOf": [
                        {
                            "type": "object",
                            "properties": {
                                "elementId": { "$ref": "#/ElementId" },
                                "height": { "type": "number", "description": "The height of the curtain wall as read back (when height was given)." },
                                "curtainWall": { "$ref": "#/CurtainWallClassReport" },
                                "panels": {
                                    "type": "array",
                                    "description": "One item per input panel: its elementId, classIndex (-1 when customized), customized, className and readBack as read back, notKept and gdlParameters; or an error.",
                                    "items": { "type": "object" }
                                },
                                "frames": {
                                    "type": "array",
                                    "description": "One item per input frame, as panels.",
                                    "items": { "type": "object" }
                                },
                                "warnings": {
                                    "type": "array",
                                    "description": "What Archicad did not keep of the request. Only present when there is something.",
                                    "items": { "type": "string" }
                                }
                            },
                            "additionalProperties": false,
                            "required": ["elementId"]
                        },
                        { "$ref": "#/ErrorItem" }
                    ]
                }
            }
        },
        "additionalProperties": false,
        "required": ["results"]
    })";
}

// Changes one frame or panel of a curtain wall: its class, or its own settings as a customized
// subelement, and its GDL parameters. Returns the subelement as read back, or an error.
static GS::ObjectState ModifyCWSubelement (const GS::ObjectState& item, const GS::UniString& path, const API_Guid& cwGuid, bool isFrame,
                                           const GS::Array<API_CWFrameType>& frameClasses, const GS::Array<API_CWPanelType>& panelClasses,
                                           GS::Array<GS::UniString>& warnings)
{
    const GS::ObjectState* elementId = item.Get ("elementId");
    if (elementId == nullptr) {
        return CreateErrorResponse (APIERR_BADPARS, path + ": elementId is missing.");
    }
    API_Element subelement = {};
    subelement.header.guid = GetGuidFromObjectState (*elementId);
    GSErrCode err = ACAPI_Element_Get (&subelement);
    const API_ElemTypeID wantedType = isFrame ? API_CurtainWallFrameID : API_CurtainWallPanelID;
    if (err != NoError || GetElemTypeId (subelement.header) != wantedType) {
        return CreateErrorResponse (err != NoError ? err : APIERR_BADPARS, path + (isFrame ? ": not a curtain wall frame." : ": not a curtain wall panel."));
    }
    if ((isFrame ? subelement.cwFrame.owner : subelement.cwPanel.owner) != cwGuid) {
        return CreateErrorResponse (APIERR_BADPARS, path + ": the subelement does not belong to this curtain wall.");
    }

    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    bool change = false;

    // The class to move to.
    GS::Optional<UInt32> classId;
    Int32 classIndex = 0;
    GS::UniString className;
    if (item.Get ("classIndex", classIndex)) {
        const bool valid = isFrame
            ? (classIndex >= 0 && classIndex < static_cast<Int32> (APICWFrameClass_FirstCustomClass + frameClasses.GetSize ()))
            : (classIndex >= 0 && classIndex <= static_cast<Int32> (panelClasses.GetSize ()));
        if (!valid) {
            return CreateErrorResponse (APIERR_BADPARS, path + GS::UniString::Printf (".classIndex %d is not a class of the curtain wall.", classIndex));
        }
        classId = static_cast<UInt32> (classIndex);
    } else if (item.Get ("className", className)) {
        if (isFrame) {
            const GS::Optional<UIndex> index = FindCWClassByName (frameClasses, className);
            if (index.HasValue ()) {
                classId = APICWFrameClass_FirstCustomClass + static_cast<UInt32> (index.Get ());
            } else if (className == "Merged") {
                classId = static_cast<UInt32> (APICWFrameClass_Merged);
            } else if (className == "Division") {
                classId = static_cast<UInt32> (APICWFrameClass_Division);
            } else if (className == "Corner") {
                classId = static_cast<UInt32> (APICWFrameClass_Corner);
            } else if (className == "Boundary") {
                classId = static_cast<UInt32> (APICWFrameClass_Boundary);
            }
        } else {
            const GS::Optional<UIndex> index = FindCWClassByName (panelClasses, className);
            if (index.HasValue ()) {
                classId = APICWPanelClass_FirstCustomClass + static_cast<UInt32> (index.Get ());
            } else if (className == "Deleted") {
                classId = static_cast<UInt32> (APICWPanelClass_Deleted);
            }
        }
        if (!classId.HasValue ()) {
            return CreateErrorResponse (APIERR_BADNAME, path + GS::UniString::Printf (".className: the curtain wall has no class named '%T'.", className.ToPrintf ()));
        }
    }
    if (classId.HasValue ()) {
        if (isFrame) {
            subelement.cwFrame.classID = classId.Get ();
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, classID);
        } else {
            subelement.cwPanel.classID = classId.Get ();
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, classID);
        }
        change = true;
    }

    // Own settings: a customized subelement (Do_CurtainWall_Edit of the API DevKit).
    CWFrameRequest frameRequest;
    CWPanelRequest panelRequest;
    bool ownSettings = false;
    if (isFrame) {
        API_CWFrameType frame = subelement.cwFrame;
        const GS::Optional<GS::UniString> error = ApplyCWFrameSettings (item, path, frame, frameRequest);
        if (error.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, error.Get ());
        }
        const CWFrameRequest& r = frameRequest;
        ownSettings = r.width.HasValue () || r.depth.HasValue () || r.offset.HasValue () || r.holeDepth.HasValue () || r.holeWidth.HasValue () ||
                      r.libInd.HasValue () || r.invisible.HasValue () || r.buildingMaterial.HasValue () || r.surface.HasValue ();
        if (ownSettings) {
            frame.classID = APICWFrameClass_Customized;
            subelement.cwFrame = frame;
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, classID);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, a1);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, a2);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, b1);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, b2);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, d);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, w);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, objectType);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, hasSymbol);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, libInd);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, symbolID);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, buildingMaterial);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, material);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWFrameType, useOwnMaterial);
            change = true;
        }
    } else {
        API_CWPanelType panel = subelement.cwPanel;
        const GS::Optional<GS::UniString> error = ApplyCWPanelSettings (item, path, panel, panelRequest);
        if (error.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, error.Get ());
        }
        const CWPanelRequest& r = panelRequest;
        ownSettings = r.thickness.HasValue () || r.libInd.HasValue () || r.generic.HasValue () || r.buildingMaterial.HasValue () ||
                      r.outerSurface.HasValue () || r.innerSurface.HasValue () || r.edgeSurface.HasValue ();
        if (ownSettings) {
            panel.classID = APICWPanelClass_Customized;
            subelement.cwPanel = panel;
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, classID);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, thickness);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, objectType);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, hasSymbol);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, libInd);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, symbolID);
            ACAPI_ELEMENT_MASK_SET (mask, API_CWPanelType, buildingMaterial);
            memset (&mask.cwPanel.outerSurfaceMaterial, 0xFF, sizeof (API_OverriddenAttribute));
            memset (&mask.cwPanel.innerSurfaceMaterial, 0xFF, sizeof (API_OverriddenAttribute));
            memset (&mask.cwPanel.cutSurfaceMaterial, 0xFF, sizeof (API_OverriddenAttribute));
            change = true;
        }
    }
    if (classId.HasValue () && ownSettings) {
        return CreateErrorResponse (APIERR_BADPARS, path + ": give either a class (className / classIndex) or own settings - a frame or panel with own settings is a customized one, not a member of a class. GDL parameters (gdlParameters, profile) may go with a class.");
    }

    if (change) {
        err = ACAPI_Element_Change (&subelement, &mask, nullptr, 0, true);
        if (err != NoError) {
            return CreateErrorResponse (err, path + ": Archicad refused to change the subelement (ACAPI_Element_Change).");
        }
    }

    // Its GDL parameters. A customized subelement keeps them as it is; a member of a class
    // follows subelementWrite of the item.
    CWClassOutcome outcome;
    const GS::Array<CWGdlValue>& gdl = isFrame ? frameRequest.gdl : panelRequest.gdl;
    if (!gdl.IsEmpty ()) {
        bool preferCustomized = false;
        CWSubelementWrite mode = CWSubelementWrite::Auto;
        ParseCWSubelementWrite (item, mode);
        WriteCWSubelementGdl (subelement.header.guid, gdl, ownSettings ? CWSubelementWrite::Parameters : mode, preferCustomized, outcome, true);
    }

    API_Element check = {};
    check.header.guid = subelement.header.guid;
    err = ACAPI_Element_Get (&check);
    if (err != NoError) {
        return CreateErrorResponse (err, path + ": the subelement could not be read back.");
    }
    GS::ObjectState os = CreateElementIdObjectState (check.header.guid);
    GS::Array<GS::UniString> structNotKept;
    if (isFrame) {
        const bool customized = check.cwFrame.classID == APICWFrameClass_Customized;
        os.Add ("classIndex", customized ? -1 : static_cast<Int32> (check.cwFrame.classID));
        os.Add ("customized", customized);
        os.Add ("className", GetCWClassName (check.cwFrame.className));
        os.Add ("readBack", CreateCWFrameSettingsObjectState (check.cwFrame));
        structNotKept = GetNotKeptCWFrameFields (check.cwFrame, frameRequest);
        if (classId.HasValue () && check.cwFrame.classID != classId.Get () && !customized) {
            structNotKept.Push ("class");
        }
    } else {
        const bool customized = check.cwPanel.classID == APICWPanelClass_Customized;
        os.Add ("classIndex", customized ? -1 : static_cast<Int32> (check.cwPanel.classID));
        os.Add ("customized", customized);
        os.Add ("className", GetCWClassName (check.cwPanel.className));
        os.Add ("readBack", CreateCWPanelSettingsObjectState (check.cwPanel));
        structNotKept = GetNotKeptCWPanelFields (check.cwPanel, panelRequest);
        if (classId.HasValue () && check.cwPanel.classID != classId.Get () && !customized) {
            structNotKept.Push ("class");
        }
    }
    GS::Array<GS::UniString> notKept;
    for (const GS::UniString& field : structNotKept) {
        if (!outcome.gdlDecided.Contains (field)) {
            CWClassOutcome::AddUnique (notKept, field);
        }
    }
    for (const GS::UniString& field : outcome.notKept) {
        CWClassOutcome::AddUnique (notKept, field);
    }
    if (!notKept.IsEmpty ()) {
        const auto& list = os.AddList<GS::UniString> ("notKept");
        for (const GS::UniString& field : notKept) {
            list (field);
        }
        warnings.Push (path + ": not kept: " + JoinCWFields (notKept));
    }
    if (!outcome.gdlRead.IsEmpty ()) {
        const auto& list = os.AddList<GS::ObjectState> ("gdlParameters");
        for (const GS::ObjectState& parameter : outcome.gdlRead) {
            list (parameter);
        }
    }
    return os;
}

GS::ObjectState ModifyCurtainWallsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> dataArray;
    parameters.Get ("curtainWallsData", dataArray);

    GS::ObjectState response;
    const auto& results = response.AddList<GS::ObjectState> ("results");

    ACAPI_CallUndoableCommand ("ModifyCurtainWalls", [&] () -> GSErrCode {
        for (const GS::ObjectState& data : dataArray) {
            const GS::ObjectState* elementId = data.Get ("elementId");
            if (elementId == nullptr) {
                results (CreateErrorResponse (APIERR_BADPARS, "elementId is missing."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*elementId);
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError || GetElemTypeId (element.header) != API_CurtainWallID) {
                results (CreateErrorResponse (err != NoError ? err : APIERR_BADPARS, "The element is not an existing Curtain Wall."));
                continue;
            }
            CWSubelementWrite mode = CWSubelementWrite::Auto;
            if (!ParseCWSubelementWrite (data, mode)) {
                results (CreateErrorResponse (APIERR_BADPARS, "subelementWrite must be 'auto', 'parameters', 'customized' or 'none'."));
                continue;
            }

            const UInt64 classMask = APIMemoMask_CWallFrameClasses | APIMemoMask_CWallPanelClasses;
            const UInt64 patternMask = APIMemoMask_CWSegPrimaryPattern | APIMemoMask_CWSegSecPattern | APIMemoMask_CWSegPanelPattern;
            API_ElementMemo memo = {};
            const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
            err = ACAPI_Element_GetMemo (element.header.guid, &memo, classMask | patternMask);
            if (err != NoError) {
                results (CreateErrorResponse (err, "Failed to read the classes and the pattern of the Curtain Wall."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            UInt64 memoMask = 0;
            bool change = false;

            CWClassChanges changes;
            const GS::Optional<GS::UniString> classError = ApplyCWClassDefinitions (data, element, memo, changes);
            if (classError.HasValue ()) {
                results (CreateErrorResponse (APIERR_BADPARS, classError.Get ()));
                continue;
            }
            if (!changes.IsEmpty ()) {
                ACAPI_ELEMENT_MASK_SET (mask, API_CurtainWallType, nFrameDefaults);
                ACAPI_ELEMENT_MASK_SET (mask, API_CurtainWallType, nPanelDefaults);
                if (changes.hasBoundary) {
                    SetFullCWMask (mask.curtainWall.boundaryFrameData);
                }
                if (changes.hasCorner) {
                    SetFullCWMask (mask.curtainWall.cornerFrameData);
                }
                if (changes.hasBoundaryPosition) {
                    ACAPI_ELEMENT_MASK_SET (mask, API_CurtainWallType, boundaryFramePosition);
                }
                memoMask |= classMask;
                change = true;
            }

            bool patternChanged = false;
            GS::Optional<GS::UniString> patternError;
            const GS::ObjectState* primaryPattern = data.Get ("primaryPattern");
            if (primaryPattern != nullptr) {
                patternError = ApplyCurtainWallPattern (*primaryPattern, "primaryPattern", memo.cWSegPrimaryPattern);
                patternChanged = true;
            }
            const GS::ObjectState* secondaryPattern = data.Get ("secondaryPattern");
            if (secondaryPattern != nullptr && !patternError.HasValue ()) {
                patternError = ApplyCurtainWallPattern (*secondaryPattern, "secondaryPattern", memo.cWSegSecondaryPattern);
                patternChanged = true;
            }
            GS::Array<GS::ObjectState> cells;
            data.Get ("cells", cells);
            if (!patternError.HasValue () && (patternChanged || !cells.IsEmpty ())) {
                patternError = ApplyCurtainWallPatternCells (cells, element, memo, patternChanged);
                memoMask |= patternMask;
                change = true;
            }
            if (patternError.HasValue ()) {
                results (CreateErrorResponse (APIERR_BADPARS, patternError.Get ()));
                continue;
            }

            double height = 0.0;
            const bool hasHeight = data.Get ("height", height);
            if (hasHeight) {
                element.curtainWall.height = height;
                ACAPI_ELEMENT_MASK_SET (mask, API_CurtainWallType, height);
                change = true;
            }

            if (change) {
                err = ACAPI_Element_Change (&element, &mask, &memo, memoMask, true);
                if (err != NoError) {
                    results (CreateErrorResponse (err, "Archicad refused to change the Curtain Wall (ACAPI_Element_Change)."));
                    continue;
                }
            }

            GS::ObjectState result = CreateElementIdObjectState (element.header.guid);
            GS::Array<GS::UniString> warnings;
            if (HasCWClassReportRequest (data)) {
                result.Add ("curtainWall", FinishCurtainWallClasses (element.header.guid, data, false, warnings));
            }

            // Single panels and frames, against the classes the curtain wall has now.
            GS::Array<GS::ObjectState> panelItems;
            GS::Array<GS::ObjectState> frameItems;
            data.Get ("panels", panelItems);
            data.Get ("frames", frameItems);
            API_Element check = {};
            check.header.guid = element.header.guid;
            ACAPI_Element_Get (&check);
            if (!panelItems.IsEmpty () || !frameItems.IsEmpty ()) {
                API_ElementMemo checkMemo = {};
                const GS::OnExit checkGuard ([&checkMemo] () { ACAPI_DisposeElemMemoHdls (&checkMemo); });
                ACAPI_Element_GetMemo (element.header.guid, &checkMemo, classMask);
                const GS::Array<API_CWFrameType> frameClasses = GetCWClassArray (checkMemo.cWallFrameDefaults, check.curtainWall.nFrameDefaults);
                const GS::Array<API_CWPanelType> panelClasses = GetCWClassArray (checkMemo.cWallPanelDefaults, check.curtainWall.nPanelDefaults);
                if (!panelItems.IsEmpty ()) {
                    const auto& list = result.AddList<GS::ObjectState> ("panels");
                    for (UIndex i = 0; i < panelItems.GetSize (); ++i) {
                        list (ModifyCWSubelement (panelItems[i], GS::UniString::Printf ("panels[%u]", i), element.header.guid, false, frameClasses, panelClasses, warnings));
                    }
                }
                if (!frameItems.IsEmpty ()) {
                    const auto& list = result.AddList<GS::ObjectState> ("frames");
                    for (UIndex i = 0; i < frameItems.GetSize (); ++i) {
                        list (ModifyCWSubelement (frameItems[i], GS::UniString::Printf ("frames[%u]", i), element.header.guid, true, frameClasses, panelClasses, warnings));
                    }
                }
            }

            if (hasHeight) {
                result.Add ("height", check.curtainWall.height);
                if (std::abs (check.curtainWall.height - height) > CurtainWallDefaultsEps) {
                    warnings.Push ("height was not kept");
                }
            }
            AddWarningsToResult (result, warnings);
            results (result);
        }
        return NoError;
    });

    return response;
}

// ============================================================================
// ModifyRailingDetails - changes the segment height, the post spacing (the length of the railing
// pattern), the top rail, handrails, rails, panels and baluster spacing of existing Railings.
//
// Every change is written twice, as the Element_Test example of the API DevKit does it: on the
// Railing itself (its defSegment, which Archicad regenerates the segments from - Do_Railing_Edit)
// and on each existing subelement of that kind (ACAPI_Element_Change on the subelement -
// Do_Railing_Elevate_Node). The result is then read back from the subelements, so the response
// says per field whether Archicad kept it, with the error codes of the calls when it did not.
// ============================================================================

template <typename T>
static UInt32 GetRailingSubelementCount (const T* subelements)
{
    return subelements == nullptr ? 0 : static_cast<UInt32> (BMGetPtrSize (reinterpret_cast<GSPtr> (const_cast<T*> (subelements))) / sizeof (T));
}

template <typename T>
static GS::Array<API_Guid> GetRailingSubelementGuids (const T* subelements)
{
    GS::Array<API_Guid> guids;
    const UInt32 n = GetRailingSubelementCount (subelements);
    for (UInt32 i = 0; i < n; ++i) {
        guids.Push (subelements[i].head.guid);
    }
    return guids;
}

// The requested changes of one railing.
struct RailingDetailsRequest {
    GS::Optional<double> height;
    GS::Optional<double> postSpacing;
    GS::Optional<API_DistribTypeID> postDistribution;
    GS::Optional<bool> toprailVisible;
    GS::Optional<bool> handrailVisible;
    GS::Optional<double> handrailHeight;
    GS::Optional<double> handrailOffset;
    GS::Optional<bool> handrailDouble;
    GS::Optional<bool> railVisible;
    GS::Optional<double> railHeight;
    GS::Optional<double> railOffset;
    GS::Optional<bool> panelVisible;
    GS::Optional<double> balusterSpacing;

    bool ChangesSegment () const { return height.HasValue (); }
    bool ChangesPattern () const { return postSpacing.HasValue () || postDistribution.HasValue (); }
    bool ChangesHandrail () const { return handrailVisible.HasValue () || handrailHeight.HasValue () || handrailOffset.HasValue () || handrailDouble.HasValue (); }
    bool ChangesRail () const { return railVisible.HasValue () || railHeight.HasValue () || railOffset.HasValue (); }
};

static GS::Optional<GS::UniString> ParseRailingDetailsRequest (const GS::ObjectState& item, RailingDetailsRequest& request)
{
    double value = 0.0;
    bool flag = false;
    if (item.Get ("height", value)) {
        if (value <= 0.0) {
            return GS::UniString ("height must be positive.");
        }
        request.height = value;
    }
    if (item.Get ("postSpacing", value)) {
        if (value <= 0.0) {
            return GS::UniString ("postSpacing must be positive.");
        }
        request.postSpacing = value;
    }
    GS::UniString distribution;
    if (item.Get ("postDistribution", distribution)) {
        if (distribution == "FixedLength") {
            request.postDistribution = APIDT_PatternLength;
        } else if (distribution == "BestDivision") {
            request.postDistribution = APIDT_BestDivisionByLength;
        } else {
            return GS::UniString ("postDistribution must be 'FixedLength' or 'BestDivision'.");
        }
    }
    const GS::ObjectState* toprail = item.Get ("toprail");
    if (toprail != nullptr && toprail->Get ("visible", flag)) {
        request.toprailVisible = flag;
    }
    const GS::ObjectState* handrail = item.Get ("handrail");
    if (handrail != nullptr) {
        if (handrail->Get ("visible", flag)) {
            request.handrailVisible = flag;
        }
        if (handrail->Get ("height", value)) {
            if (value <= 0.0) {
                return GS::UniString ("handrail.height must be positive.");
            }
            request.handrailHeight = value;
        }
        if (handrail->Get ("horizontalOffset", value)) {
            request.handrailOffset = value;
        }
        if (handrail->Get ("bothSides", flag)) {
            request.handrailDouble = flag;
        }
    }
    const GS::ObjectState* rail = item.Get ("rail");
    if (rail != nullptr) {
        if (rail->Get ("visible", flag)) {
            request.railVisible = flag;
        }
        if (rail->Get ("height", value)) {
            if (value <= 0.0) {
                return GS::UniString ("rail.height must be positive.");
            }
            request.railHeight = value;
        }
        if (rail->Get ("horizontalOffset", value)) {
            request.railOffset = value;
        }
    }
    const GS::ObjectState* panel = item.Get ("panel");
    if (panel != nullptr && panel->Get ("visible", flag)) {
        request.panelVisible = flag;
    }
    if (item.Get ("balusterSpacing", value)) {
        if (value <= 0.0) {
            return GS::UniString ("balusterSpacing must be positive.");
        }
        request.balusterSpacing = value;
    }
    return {};
}

// The distribution type a post spacing is written with: the asked one, or the current one when it
// uses a length, or the best division by length when the pattern is divided into a fixed number.
static API_DistribTypeID GetRailingPostDistribution (const RailingDetailsRequest& request, API_DistribTypeID current)
{
    if (request.postDistribution.HasValue ()) {
        return request.postDistribution.Get ();
    }
    return current == APIDT_Divisions ? APIDT_BestDivisionByLength : current;
}

static void ApplyRailingSegmentRequest (API_RailingSegmentType& segment, const RailingDetailsRequest& request, API_Element& mask, bool onRailing)
{
    if (request.height.HasValue ()) {
        segment.height = request.height.Get ();
        if (onRailing) {
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.height);
        } else {
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingSegmentType, height);
        }
    }
}

static void ApplyRailingPatternRequest (API_RailingPatternType& pattern, const RailingDetailsRequest& request, API_Element& mask, bool onRailing)
{
    if (request.ChangesPattern ()) {
        pattern.distribution.type = GetRailingPostDistribution (request, pattern.distribution.type);
        if (request.postSpacing.HasValue ()) {
            pattern.distribution.length = request.postSpacing.Get ();
        }
        if (onRailing) {
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defPattern.distribution.type);
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defPattern.distribution.length);
        } else {
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingPatternType, distribution.type);
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingPatternType, distribution.length);
        }
    }
    if (request.panelVisible.HasValue ()) {
        pattern.defPanel.visible = request.panelVisible.Get ();
        if (onRailing) {
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defPattern.defPanel.visible);
        } else {
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingPatternType, defPanel.visible);
        }
    }
    if (request.balusterSpacing.HasValue ()) {
        pattern.defBalusterSet.distribution.length = request.balusterSpacing.Get ();
        if (pattern.defBalusterSet.distribution.type == APIDT_Divisions) {
            pattern.defBalusterSet.distribution.type = APIDT_BestDivisionByLength;
        }
        if (onRailing) {
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defPattern.defBalusterSet.distribution.type);
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defPattern.defBalusterSet.distribution.length);
        } else {
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingPatternType, defBalusterSet.distribution.type);
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingPatternType, defBalusterSet.distribution.length);
        }
    }
}

static void ApplyRailingHandrailRequest (API_RailingHandrailType& handrail, const RailingDetailsRequest& request)
{
    if (request.handrailVisible.HasValue ()) {
        handrail.visible = request.handrailVisible.Get ();
    }
    if (request.handrailHeight.HasValue ()) {
        handrail.height = request.handrailHeight.Get ();
    }
    if (request.handrailOffset.HasValue ()) {
        handrail.horizontalOffset = request.handrailOffset.Get ();
    }
    if (request.handrailDouble.HasValue ()) {
        handrail.doubleHandrail = request.handrailDouble.Get ();
    }
}

static void ApplyRailingRailRequest (API_RailingRailType& rail, const RailingDetailsRequest& request)
{
    if (request.railVisible.HasValue ()) {
        rail.visible = request.railVisible.Get ();
    }
    if (request.railHeight.HasValue ()) {
        rail.height = request.railHeight.Get ();
    }
    if (request.railOffset.HasValue ()) {
        rail.horizontalOffset = request.railOffset.Get ();
    }
}

// Changes every subelement in `guids` with `apply`, which edits the element and its mask. A
// subelement that cannot be read any more (Archicad may give the subelements new guids when it
// regenerates the railing after a change) is looked up again by its index in a fresh memo.
// Returns the first error, or NoError.
static GSErrCode ChangeRailingSubelements (const API_Guid& railingGuid, UInt64 memoMask,
                                           const std::function<GS::Array<API_Guid> (const API_ElementMemo&)>& getGuids,
                                           const std::function<void (API_Element&, API_Element&)>& apply)
{
    API_ElementMemo memo = {};
    GSErrCode err = ACAPI_Element_GetMemo (railingGuid, &memo, memoMask);
    GS::Array<API_Guid> guids = err == NoError ? getGuids (memo) : GS::Array<API_Guid> ();
    ACAPI_DisposeElemMemoHdls (&memo);
    if (err != NoError) {
        return err;
    }

    GSErrCode firstError = NoError;
    for (UIndex i = 0; i < guids.GetSize (); ++i) {
        API_Element subelement = {};
        subelement.header.guid = guids[i];
        err = ACAPI_Element_Get (&subelement);
        if (err != NoError) {
            API_ElementMemo freshMemo = {};
            if (ACAPI_Element_GetMemo (railingGuid, &freshMemo, memoMask) == NoError) {
                const GS::Array<API_Guid> freshGuids = getGuids (freshMemo);
                if (i < freshGuids.GetSize ()) {
                    subelement = {};
                    subelement.header.guid = freshGuids[i];
                    err = ACAPI_Element_Get (&subelement);
                }
            }
            ACAPI_DisposeElemMemoHdls (&freshMemo);
        }
        if (err == NoError) {
            API_Element mask;
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            apply (subelement, mask);
            err = ACAPI_Element_Change (&subelement, &mask, nullptr, 0, true);
        }
        if (err != NoError && firstError == NoError) {
            firstError = err;
        }
    }
    return firstError;
}

static GS::UniString GetRailingCallError (const GS::UniString& call, GSErrCode err)
{
    return call + GS::UniString::Printf (" returned error %d", static_cast<int> (err));
}

ModifyRailingDetailsCommand::ModifyRailingDetailsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyRailingDetailsCommand::GetName () const
{
    return "ModifyRailingDetails";
}

GS::Optional<GS::UniString> ModifyRailingDetailsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "railings": {
                "type": "array",
                "description": "The Railings to change, each with the fields to change. Omitted fields are left as they are. Every field is applied to all segments of the railing.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "height": {
                            "type": "number",
                            "description": "Height of the railing segments (the top rail runs at this height).",
                            "exclusiveMinimum": 0.0
                        },
                        "postSpacing": {
                            "type": "number",
                            "description": "Length of the railing pattern, which places one set of inner posts per pattern: the distance between the posts.",
                            "exclusiveMinimum": 0.0
                        },
                        "postDistribution": {
                            "type": "string",
                            "enum": ["FixedLength", "BestDivision"],
                            "description": "How the pattern is laid along a segment: FixedLength repeats postSpacing exactly (the last field is shorter), BestDivision divides the segment into equal fields of at most postSpacing. When omitted, the current way is kept, except that a pattern divided into a fixed number of fields becomes BestDivision."
                        },
                        "toprail": {
                            "type": "object",
                            "properties": {
                                "visible": { "type": "boolean", "description": "Whether the railing has a top rail." }
                            },
                            "additionalProperties": false
                        },
                        "handrail": {
                            "type": "object",
                            "description": "Applied to every handrail of the railing.",
                            "properties": {
                                "visible": { "type": "boolean" },
                                "height": { "type": "number", "exclusiveMinimum": 0.0, "description": "Height of the handrail." },
                                "horizontalOffset": { "type": "number", "description": "Horizontal offset of the handrail from the segment." },
                                "bothSides": { "type": "boolean", "description": "Handrail on both sides of the railing." }
                            },
                            "additionalProperties": false
                        },
                        "rail": {
                            "type": "object",
                            "description": "Applied to every rail of the railing.",
                            "properties": {
                                "visible": { "type": "boolean" },
                                "height": { "type": "number", "exclusiveMinimum": 0.0, "description": "Height of the rail." },
                                "horizontalOffset": { "type": "number", "description": "Horizontal offset of the rail from the segment." }
                            },
                            "additionalProperties": false
                        },
                        "panel": {
                            "type": "object",
                            "description": "The infill panels of the pattern.",
                            "properties": {
                                "visible": { "type": "boolean", "description": "Whether the pattern has its infill panel. Turning panels on works only where the pattern has a panel (shown or hidden); balusters cannot be added or removed by the API." }
                            },
                            "additionalProperties": false
                        },
                        "balusterSpacing": {
                            "type": "number",
                            "description": "Distance between the balusters of the baluster sets of the pattern.",
                            "exclusiveMinimum": 0.0
                        }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["railings"]
    })";
}

GS::Optional<GS::UniString> ModifyRailingDetailsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "results": {
                "type": "array",
                "description": "One item per input railing, in the same order.",
                "items": {
                    "oneOf": [
                        {
                            "type": "object",
                            "properties": {
                                "elementId": { "$ref": "#/ElementId" },
                                "changed": {
                                    "type": "array",
                                    "description": "The input fields Archicad kept on every subelement (read back after the change).",
                                    "items": { "type": "string" }
                                },
                                "notChanged": {
                                    "type": "array",
                                    "description": "The input fields Archicad did not keep, with the reason. Absent when everything was kept.",
                                    "items": {
                                        "type": "object",
                                        "properties": {
                                            "field": { "type": "string" },
                                            "reason": { "type": "string" }
                                        },
                                        "additionalProperties": false,
                                        "required": ["field", "reason"]
                                    }
                                },
                                "state": {
                                    "type": "object",
                                    "description": "The railing read back after the change.",
                                    "properties": {
                                        "segmentHeights": { "type": "array", "items": { "type": "number" } },
                                        "postSpacings": { "type": "array", "items": { "type": "number" }, "description": "The pattern length of each pattern." },
                                        "postDistributions": { "type": "array", "items": { "type": "string" } },
                                        "posts": { "type": "integer", "description": "Number of posts (at the nodes)." },
                                        "innerPosts": { "type": "integer", "description": "Number of inner posts (in the patterns)." },
                                        "panels": { "type": "integer" },
                                        "visiblePanels": { "type": "integer" },
                                        "balusterSets": { "type": "integer" },
                                        "balusters": { "type": "integer" },
                                        "toprails": { "type": "integer" },
                                        "visibleToprails": { "type": "integer" },
                                        "handrailHeights": { "type": "array", "items": { "type": "number" } },
                                        "railHeights": { "type": "array", "items": { "type": "number" } }
                                    },
                                    "additionalProperties": false
                                }
                            },
                            "additionalProperties": false,
                            "required": ["elementId", "changed", "state"]
                        },
                        { "$ref": "#/ErrorItem" }
                    ]
                }
            }
        },
        "additionalProperties": false,
        "required": ["results"]
    })";
}

static const char* GetRailingDistributionName (API_DistribTypeID type)
{
    switch (type) {
        case APIDT_Divisions:            return "Divisions";
        case APIDT_PatternLength:        return "FixedLength";
        case APIDT_BestDivisionByLength: return "BestDivision";
        default:                         return "Unknown";
    }
}

static GS::ObjectState ModifyRailingDetails (const API_Guid& railingGuid, const RailingDetailsRequest& request)
{
    API_Element railing = {};
    railing.header.guid = railingGuid;
    GSErrCode err = ACAPI_Element_Get (&railing);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to find the element.");
    }
    if (GetElemTypeId (railing.header) != API_RailingID) {
        return CreateErrorResponse (APIERR_BADPARS, "The element is not a Railing.");
    }

    // 1. The railing's own defaults of its segments (Do_Railing_Edit).
    API_Element mask;
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    ApplyRailingSegmentRequest (railing.railing.defSegment, request, mask, true);
    ApplyRailingPatternRequest (railing.railing.defSegment.defPattern, request, mask, true);
    if (request.toprailVisible.HasValue ()) {
        railing.railing.defSegment.defToprail.visible = request.toprailVisible.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defToprail.visible);
    }
    if (request.ChangesHandrail ()) {
        ApplyRailingHandrailRequest (railing.railing.defSegment.defDefaultHandrail, request);
        ApplyRailingHandrailRequest (railing.railing.defSegment.defHandrails, request);
        // The mask macro marks one field (its first byte), so every field of the structs is marked.
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defDefaultHandrail.visible);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defDefaultHandrail.doubleHandrail);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defDefaultHandrail.horizontalOffset);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defDefaultHandrail.height);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defHandrails.visible);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defHandrails.doubleHandrail);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defHandrails.horizontalOffset);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defHandrails.height);
    }
    if (request.ChangesRail ()) {
        ApplyRailingRailRequest (railing.railing.defSegment.defDefaultRail, request);
        ApplyRailingRailRequest (railing.railing.defSegment.defRails, request);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defDefaultRail.visible);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defDefaultRail.horizontalOffset);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defDefaultRail.height);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defRails.visible);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defRails.horizontalOffset);
        ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, defSegment.defRails.height);
    }
    const GSErrCode railingErr = ACAPI_Element_Change (&railing, &mask, nullptr, 0, true);

    // 2. Each existing subelement (Do_Railing_Elevate_Node).
    GSErrCode segmentErr = NoError;
    GSErrCode patternErr = NoError;
    GSErrCode toprailErr = NoError;
    GSErrCode handrailErr = NoError;
    GSErrCode railErr = NoError;
    GSErrCode panelErr = NoError;
    GSErrCode balusterSetErr = NoError;
    if (request.ChangesSegment ()) {
        segmentErr = ChangeRailingSubelements (railingGuid, APIMemoMask_RailingSegment,
            [] (const API_ElementMemo& memo) { return GetRailingSubelementGuids (memo.railingSegments); },
            [&] (API_Element& elem, API_Element& elemMask) { ApplyRailingSegmentRequest (elem.railingSegment, request, elemMask, false); });
    }
    if (request.ChangesPattern () || request.panelVisible.HasValue () || request.balusterSpacing.HasValue ()) {
        patternErr = ChangeRailingSubelements (railingGuid, APIMemoMask_RailingPattern,
            [] (const API_ElementMemo& memo) { return GetRailingSubelementGuids (memo.railingPatterns); },
            [&] (API_Element& elem, API_Element& elemMask) { ApplyRailingPatternRequest (elem.railingPattern, request, elemMask, false); });
    }
    if (request.toprailVisible.HasValue ()) {
        toprailErr = ChangeRailingSubelements (railingGuid, APIMemoMask_RailingToprail,
            [] (const API_ElementMemo& memo) { return GetRailingSubelementGuids (memo.railingToprails); },
            [&] (API_Element& elem, API_Element& elemMask) {
                elem.railingToprail.visible = request.toprailVisible.Get ();
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingToprailType, visible);
            });
    }
    if (request.ChangesHandrail ()) {
        handrailErr = ChangeRailingSubelements (railingGuid, APIMemoMask_RailingHandrail,
            [] (const API_ElementMemo& memo) { return GetRailingSubelementGuids (memo.railingHandrails); },
            [&] (API_Element& elem, API_Element& elemMask) {
                ApplyRailingHandrailRequest (elem.railingHandrail, request);
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingHandrailType, visible);
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingHandrailType, doubleHandrail);
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingHandrailType, horizontalOffset);
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingHandrailType, height);
            });
    }
    if (request.ChangesRail ()) {
        railErr = ChangeRailingSubelements (railingGuid, APIMemoMask_RailingRail,
            [] (const API_ElementMemo& memo) { return GetRailingSubelementGuids (memo.railingRails); },
            [&] (API_Element& elem, API_Element& elemMask) {
                ApplyRailingRailRequest (elem.railingRail, request);
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingRailType, visible);
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingRailType, horizontalOffset);
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingRailType, height);
            });
    }
    if (request.panelVisible.HasValue ()) {
        panelErr = ChangeRailingSubelements (railingGuid, APIMemoMask_RailingPanel,
            [] (const API_ElementMemo& memo) { return GetRailingSubelementGuids (memo.railingPanels); },
            [&] (API_Element& elem, API_Element& elemMask) {
                elem.railingPanel.visible = request.panelVisible.Get ();
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingPanelType, visible);
            });
    }
    if (request.balusterSpacing.HasValue ()) {
        balusterSetErr = ChangeRailingSubelements (railingGuid, APIMemoMask_RailingBalusterSet,
            [] (const API_ElementMemo& memo) { return GetRailingSubelementGuids (memo.railingBalusterSets); },
            [&] (API_Element& elem, API_Element& elemMask) {
                elem.railingBalusterSet.distribution.length = request.balusterSpacing.Get ();
                if (elem.railingBalusterSet.distribution.type == APIDT_Divisions) {
                    elem.railingBalusterSet.distribution.type = APIDT_BestDivisionByLength;
                }
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingBalusterSetType, distribution.type);
                ACAPI_ELEMENT_MASK_SET (elemMask, API_RailingBalusterSetType, distribution.length);
            });
    }

    // 3. Read the railing back.
    API_ElementMemo memo = {};
    const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    err = ACAPI_Element_GetMemo (railingGuid, &memo,
        APIMemoMask_RailingSegment | APIMemoMask_RailingPattern | APIMemoMask_RailingPost | APIMemoMask_RailingInnerPost |
        APIMemoMask_RailingToprail | APIMemoMask_RailingHandrail | APIMemoMask_RailingRail | APIMemoMask_RailingPanel |
        APIMemoMask_RailingBalusterSet | APIMemoMask_RailingBaluster);
    if (err != NoError) {
        return CreateErrorResponse (err, "The railing was changed, but reading it back failed.");
    }

    const UInt32 nSegments = GetRailingSubelementCount (memo.railingSegments);
    const UInt32 nPatterns = GetRailingSubelementCount (memo.railingPatterns);
    const UInt32 nToprails = GetRailingSubelementCount (memo.railingToprails);
    const UInt32 nHandrails = GetRailingSubelementCount (memo.railingHandrails);
    const UInt32 nRails = GetRailingSubelementCount (memo.railingRails);
    const UInt32 nPanels = GetRailingSubelementCount (memo.railingPanels);
    const UInt32 nBalusterSets = GetRailingSubelementCount (memo.railingBalusterSets);

    GS::ObjectState state;
    UInt32 visiblePanels = 0;
    UInt32 visibleToprails = 0;
    {
        const auto& segmentHeights = state.AddList<double> ("segmentHeights");
        for (UInt32 i = 0; i < nSegments; ++i) {
            segmentHeights (memo.railingSegments[i].height);
        }
        const auto& postSpacings = state.AddList<double> ("postSpacings");
        const auto& postDistributions = state.AddList<GS::UniString> ("postDistributions");
        for (UInt32 i = 0; i < nPatterns; ++i) {
            postSpacings (memo.railingPatterns[i].distribution.length);
            postDistributions (GS::UniString (GetRailingDistributionName (memo.railingPatterns[i].distribution.type)));
        }
        const auto& handrailHeights = state.AddList<double> ("handrailHeights");
        for (UInt32 i = 0; i < nHandrails; ++i) {
            handrailHeights (memo.railingHandrails[i].height);
        }
        const auto& railHeights = state.AddList<double> ("railHeights");
        for (UInt32 i = 0; i < nRails; ++i) {
            railHeights (memo.railingRails[i].height);
        }
        for (UInt32 i = 0; i < nPanels; ++i) {
            visiblePanels += memo.railingPanels[i].visible ? 1 : 0;
        }
        for (UInt32 i = 0; i < nToprails; ++i) {
            visibleToprails += memo.railingToprails[i].visible ? 1 : 0;
        }
    }
    state.Add ("posts", static_cast<Int32> (GetRailingSubelementCount (memo.railingPosts)));
    state.Add ("innerPosts", static_cast<Int32> (GetRailingSubelementCount (memo.railingInnerPosts)));
    state.Add ("panels", static_cast<Int32> (nPanels));
    state.Add ("visiblePanels", static_cast<Int32> (visiblePanels));
    state.Add ("balusterSets", static_cast<Int32> (nBalusterSets));
    state.Add ("balusters", static_cast<Int32> (GetRailingSubelementCount (memo.railingBalusters)));
    state.Add ("toprails", static_cast<Int32> (nToprails));
    state.Add ("visibleToprails", static_cast<Int32> (visibleToprails));

    // Per field: kept when every subelement of that kind has it (and there is at least one).
    GS::Array<GS::UniString> changed;
    GS::Array<GS::ObjectState> notChanged;
    const auto report = [&] (const char* field, UInt32 count, const std::function<bool (UInt32)>& isKept, GSErrCode subelementErr, const char* subelementName) {
        UInt32 kept = 0;
        for (UInt32 i = 0; i < count; ++i) {
            kept += isKept (i) ? 1 : 0;
        }
        if (count > 0 && kept == count) {
            changed.Push (field);
            return;
        }
        GS::UniString reason = count == 0
            ? GS::UniString::Printf ("the railing has no %s subelement to carry it", subelementName)
            : GS::UniString::Printf ("%u of %u %s subelements have it", kept, count, subelementName);
        if (railingErr != NoError) {
            reason += "; " + GetRailingCallError ("ACAPI_Element_Change (Railing)", railingErr);
        }
        if (subelementErr != NoError) {
            reason += "; " + GetRailingCallError (GS::UniString ("ACAPI_Element_Change (") + subelementName + ")", subelementErr);
        }
        notChanged.Push (GS::ObjectState ("field", GS::UniString (field), "reason", reason));
    };

    if (request.height.HasValue ()) {
        const double h = request.height.Get ();
        report ("height", nSegments, [&] (UInt32 i) { return std::abs (memo.railingSegments[i].height - h) <= 1e-6; }, segmentErr, "RailingSegment");
    }
    if (request.postSpacing.HasValue ()) {
        const double l = request.postSpacing.Get ();
        report ("postSpacing", nPatterns, [&] (UInt32 i) { return std::abs (memo.railingPatterns[i].distribution.length - l) <= 1e-6; }, patternErr, "RailingPattern");
    }
    if (request.postDistribution.HasValue ()) {
        const API_DistribTypeID t = request.postDistribution.Get ();
        report ("postDistribution", nPatterns, [&] (UInt32 i) { return memo.railingPatterns[i].distribution.type == t; }, patternErr, "RailingPattern");
    }
    if (request.toprailVisible.HasValue ()) {
        const bool v = request.toprailVisible.Get ();
        report ("toprail.visible", nToprails, [&] (UInt32 i) { return memo.railingToprails[i].visible == v; }, toprailErr, "RailingToprail");
    }
    if (request.handrailVisible.HasValue ()) {
        const bool v = request.handrailVisible.Get ();
        report ("handrail.visible", nHandrails, [&] (UInt32 i) { return memo.railingHandrails[i].visible == v; }, handrailErr, "RailingHandrail");
    }
    if (request.handrailHeight.HasValue ()) {
        const double h = request.handrailHeight.Get ();
        report ("handrail.height", nHandrails, [&] (UInt32 i) { return std::abs (memo.railingHandrails[i].height - h) <= 1e-6; }, handrailErr, "RailingHandrail");
    }
    if (request.handrailOffset.HasValue ()) {
        const double o = request.handrailOffset.Get ();
        report ("handrail.horizontalOffset", nHandrails, [&] (UInt32 i) { return std::abs (memo.railingHandrails[i].horizontalOffset - o) <= 1e-6; }, handrailErr, "RailingHandrail");
    }
    if (request.handrailDouble.HasValue ()) {
        const bool v = request.handrailDouble.Get ();
        report ("handrail.bothSides", nHandrails, [&] (UInt32 i) { return memo.railingHandrails[i].doubleHandrail == v; }, handrailErr, "RailingHandrail");
    }
    if (request.railVisible.HasValue ()) {
        const bool v = request.railVisible.Get ();
        report ("rail.visible", nRails, [&] (UInt32 i) { return memo.railingRails[i].visible == v; }, railErr, "RailingRail");
    }
    if (request.railHeight.HasValue ()) {
        const double h = request.railHeight.Get ();
        report ("rail.height", nRails, [&] (UInt32 i) { return std::abs (memo.railingRails[i].height - h) <= 1e-6; }, railErr, "RailingRail");
    }
    if (request.railOffset.HasValue ()) {
        const double o = request.railOffset.Get ();
        report ("rail.horizontalOffset", nRails, [&] (UInt32 i) { return std::abs (memo.railingRails[i].horizontalOffset - o) <= 1e-6; }, railErr, "RailingRail");
    }
    if (request.panelVisible.HasValue ()) {
        const bool v = request.panelVisible.Get ();
        report ("panel.visible", nPanels, [&] (UInt32 i) { return memo.railingPanels[i].visible == v; }, panelErr, "RailingPanel");
    }
    if (request.balusterSpacing.HasValue ()) {
        const double l = request.balusterSpacing.Get ();
        report ("balusterSpacing", nBalusterSets, [&] (UInt32 i) { return std::abs (memo.railingBalusterSets[i].distribution.length - l) <= 1e-6; }, balusterSetErr, "RailingBalusterSet");
    }

    GS::ObjectState result;
    result.Add ("elementId", CreateGuidObjectState (railingGuid));
    const auto& changedList = result.AddList<GS::UniString> ("changed");
    for (const GS::UniString& field : changed) {
        changedList (field);
    }
    if (!notChanged.IsEmpty ()) {
        const auto& notChangedList = result.AddList<GS::ObjectState> ("notChanged");
        for (const GS::ObjectState& item : notChanged) {
            notChangedList (item);
        }
    }
    result.Add ("state", state);
    return result;
}

GS::ObjectState ModifyRailingDetailsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> railings;
    parameters.Get ("railings", railings);

    GS::ObjectState response;
    const auto& results = response.AddList<GS::ObjectState> ("results");

    ACAPI_CallUndoableCommand ("ModifyRailingDetails", [&] () -> GSErrCode {
        for (const GS::ObjectState& item : railings) {
            const GS::ObjectState* elementId = item.Get ("elementId");
            if (elementId == nullptr) {
                results (CreateErrorResponse (APIERR_BADPARS, "elementId is missing."));
                continue;
            }
            RailingDetailsRequest request;
            const auto error = ParseRailingDetailsRequest (item, request);
            if (error.HasValue ()) {
                results (CreateErrorResponse (APIERR_BADPARS, error.Get ()));
                continue;
            }
            results (ModifyRailingDetails (GetGuidFromObjectState (*elementId), request));
        }
        return NoError;
    });

    return response;
}

// ============================================================================
// Railing reference line with a height per node (sloped railings) - CreateRailings,
// ModifyRailings, GetRailingDetails (docs/private/railing-field-map.md).
//
// What the C API gives (AC29 APIdefs_Elements.h): the reference line of a Railing is the memo
// polyline (coords / parcs) with a z value per vertex (memo.polyZCoords, filled with zeros by the
// Do_CreateRailing example), the railing base is header.floorInd + API_RailingType::bottomOffset,
// and every node (API_RailingNodeType, one per vertex) has an 'elevation' ("Vertical offset";
// Do_Railing_Elevate_Node changes it with ACAPI_Element_Change on the node). A segment between
// two vertices at different heights is a sloped segment - posts stay vertical, the rails, the top
// rail, the handrails and the infill follow the slope. There is NO member that binds a railing to
// a stair (no host / reference element in API_RailingType, its memo or its segments), so a
// railing "on a stair" is a railing whose nodes are placed at the stair's heights (followStair).
//
// Height model (read on live railings 2026-12-05, Kamenne models, port 19724): memo.polyZCoords[i]
// is the ABSOLUTE height of vertex i (a piece at 15.2167 m on the story at 15.05 m: polyZ 15.2167,
// its 3D bottom 15.2167), the node elevation is the same height above the home story (0.1667) and
// for a flat railing bottomOffset equals it. So nodeZ = polyZ; 1.7.3 added story + bottomOffset
// to it and got 30.6 m. A sloped railing is made the way Do_Railing_Elevate_Node shows: each node
// gets elevation = nodeZ - story level (ACAPI_Element_Change on the node); the result is read back
// from polyZCoords AND from the 3D model (the top of the railing must follow the nodes).
// ============================================================================

namespace {

struct RailingLineRequest {
    GS::Array<API_Coord>    coords;
    GS::Array<double>       nodeZ;          // absolute, one per coord; empty = flat
    bool                    fromStair = false;
    GS::ObjectState         stairDiagnostics;
};

struct RailingLineState {
    short                   floorInd = 0;
    double                  storyLevel = 0.0;
    double                  bottomOffset = 0.0;
    GS::Array<API_Coord>    coords;
    GS::Array<double>       polyZ;          // raw memo.polyZCoords, 0-based per vertex
    GS::Array<double>       nodeElevation;  // memo.railingNodes[i].elevation
    GS::Array<API_Guid>     nodeGuids;
    GS::Array<double>       nodeZ;          // absolute (= polyZ)
    bool                    hasPolyZ = false;
};

double RailingStoryLevel (short floorInd, const Stories& stories)
{
    return GetZPos (floorInd, 0.0, stories);
}

GS::Optional<GS::UniString> ParseRailingLine (const GS::ObjectState& item, RailingLineRequest& line, bool& given)
{
    given = false;
    GS::Array<GS::ObjectState> coordinates;
    const bool hasCoordinates = item.Get ("coordinates", coordinates);
    const GS::ObjectState* follow = item.Get ("followStair");
    if (hasCoordinates && follow != nullptr) {
        return GS::UniString ("Give either coordinates or followStair, not both.");
    }
    GS::Array<double> nodeZ;
    const bool hasNodeZ = item.Get ("nodeZCoordinates", nodeZ);
    if (follow != nullptr) {
        if (hasNodeZ) {
            return GS::UniString ("followStair computes the node heights; nodeZCoordinates cannot be given with it.");
        }
        const GS::ObjectState* stairId = follow->Get ("stairId");
        if (stairId == nullptr) {
            return GS::UniString ("followStair.stairId is missing.");
        }
        GS::UniString side ("Right");
        follow->Get ("side", side);
        if (side != "Left" && side != "Right") {
            return GS::UniString ("followStair.side must be Left or Right.");
        }
        double inset = 0.0;
        follow->Get ("inset", inset);
        if (!std::isfinite (inset) || std::fabs (inset) > 5.0) {
            return GS::UniString ("followStair.inset must be a number in -5..5 m.");
        }
        GS::Array<API_Coord3D> points;
        GS::ObjectState diagnostics;
        if (auto err = ComputeStairSideRailingLine (GetGuidFromObjectState (*stairId), side == "Right", inset, points, diagnostics); err.HasValue ()) {
            return "followStair: " + err.Get ();
        }
        for (const API_Coord3D& p : points) {
            line.coords.Push (API_Coord { p.x, p.y });
            line.nodeZ.Push (p.z);
        }
        line.fromStair = true;
        line.stairDiagnostics = diagnostics;
        given = true;
    } else if (hasCoordinates) {
        for (const GS::ObjectState& c : coordinates) {
            line.coords.Push (Get2DCoordinateFromObjectState (c));
        }
        if (hasNodeZ) {
            if (nodeZ.GetSize () != coordinates.GetSize ()) {
                return GS::UniString::Printf ("nodeZCoordinates has %u values for %u coordinates.", nodeZ.GetSize (), coordinates.GetSize ());
            }
            line.nodeZ = nodeZ;
        }
        given = true;
    } else if (hasNodeZ) {
        line.nodeZ = nodeZ;     // heights of the current reference line (ModifyRailings)
        given = true;
    }
    if (line.coords.GetSize () == 1 || (line.coords.IsEmpty () && given && line.nodeZ.IsEmpty ())) {
        return GS::UniString ("The reference line needs at least 2 points.");
    }
    for (UIndex i = 0; i < line.coords.GetSize (); ++i) {
        if (!std::isfinite (line.coords[i].x) || !std::isfinite (line.coords[i].y)) {
            return GS::UniString::Printf ("coordinates[%u] is not finite.", i);
        }
        if (i > 0 && IsSame2DCoordinate (line.coords[i - 1], line.coords[i])) {
            return GS::UniString::Printf ("Zero-length segment: coordinates[%u] and coordinates[%u] are identical.", i - 1, i);
        }
    }
    for (UIndex i = 0; i < line.nodeZ.GetSize (); ++i) {
        if (!std::isfinite (line.nodeZ[i])) {
            return GS::UniString::Printf ("nodeZCoordinates[%u] is not finite.", i);
        }
    }
    return {};
}

double MinOf (const GS::Array<double>& values)
{
    double m = 1e30;
    for (double v : values) m = std::min (m, v);
    return m;
}

// Writes the reference line into a create memo: coords (1-based), no arcs, the ABSOLUTE z of every
// vertex (polyZCoords; `level` = the base for a flat railing).
void FillRailingLineMemo (API_ElementMemo& memo, const GS::Array<API_Coord>& coords, const GS::Array<double>& nodeZ, double level)
{
    if (memo.coords != nullptr) BMKillHandle (reinterpret_cast<GSHandle*> (&memo.coords));
    if (memo.parcs != nullptr) BMKillHandle (reinterpret_cast<GSHandle*> (&memo.parcs));
    if (memo.polyZCoords != nullptr) BMKillHandle (reinterpret_cast<GSHandle*> (&memo.polyZCoords));
    const UInt32 n = coords.GetSize ();
    memo.coords = reinterpret_cast<API_Coord**> (BMAllocateHandle ((n + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    memo.polyZCoords = reinterpret_cast<double**> (BMAllocateHandle ((n + 1) * sizeof (double), ALLOCATE_CLEAR, 0));
    if (memo.coords == nullptr || memo.polyZCoords == nullptr) return;
    for (UInt32 i = 0; i < n; ++i) {
        (*memo.coords)[i + 1] = coords[i];
        (*memo.polyZCoords)[i + 1] = nodeZ.IsEmpty () ? level : nodeZ[i];
    }
}

GSErrCode ReadRailingLineState (const API_Guid& guid, const Stories& stories, RailingLineState& s)
{
    API_Element railing = {};
    railing.header.guid = guid;
    GSErrCode err = ACAPI_Element_Get (&railing);
    if (err != NoError) return err;
    s = RailingLineState ();
    s.floorInd = railing.header.floorInd;
    s.storyLevel = RailingStoryLevel (railing.header.floorInd, stories);
    s.bottomOffset = railing.railing.bottomOffset;
    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    err = ACAPI_Element_GetMemo (guid, &memo, APIMemoMask_Polygon | APIMemoMask_MeshPolyZ | APIMemoMask_RailingNode);
    if (err == NoError && memo.polyZCoords == nullptr) {
        ACAPI_DisposeElemMemoHdls (&memo);
        memo = {};
        err = ACAPI_Element_GetMemo (guid, &memo, APIMemoMask_All);
    }
    if (err != NoError) return err;
    const UInt32 nVertices = railing.railing.nVertices;
    const GSSize nCoordsHandle = memo.coords == nullptr ? 0 : BMGetHandleSize (reinterpret_cast<GSConstHandle> (memo.coords)) / static_cast<GSSize> (sizeof (API_Coord));
    const GSSize nZHandle = memo.polyZCoords == nullptr ? 0 : BMGetHandleSize (reinterpret_cast<GSConstHandle> (memo.polyZCoords)) / static_cast<GSSize> (sizeof (double));
    s.hasPolyZ = nZHandle > static_cast<GSSize> (nVertices);
    for (UInt32 k = 1; k <= nVertices && static_cast<GSSize> (k) < nCoordsHandle; ++k) {
        s.coords.Push ((*memo.coords)[k]);
        s.polyZ.Push (static_cast<GSSize> (k) < nZHandle ? (*memo.polyZCoords)[k] : 0.0);
    }
    const UInt32 nNodes = GetRailingSubelementCount (memo.railingNodes);
    for (UInt32 i = 0; i < nNodes; ++i) {
        s.nodeElevation.Push (memo.railingNodes[i].elevation);
        s.nodeGuids.Push (memo.railingNodes[i].head.guid);
    }
    for (UIndex i = 0; i < s.coords.GetSize (); ++i) {
        if (s.hasPolyZ) {
            s.nodeZ.Push (s.polyZ[i]);
        } else {
            const double elevation = i < s.nodeElevation.GetSize () ? s.nodeElevation[i] : s.bottomOffset;
            s.nodeZ.Push (s.storyLevel + elevation);
        }
    }
    return NoError;
}

GS::ObjectState RailingNodeZObjectState (const RailingLineState& s)
{
    GS::ObjectState os;
    const auto& z = os.AddList<double> ("nodeZCoordinates");
    for (double v : s.nodeZ) z (v);
    const auto& raw = os.AddList<double> ("polyZCoordinates");
    for (double v : s.polyZ) raw (v);
    const auto& elevations = os.AddList<double> ("nodeElevations");
    for (double v : s.nodeElevation) elevations (v);
    os.Add ("storyLevel", s.storyLevel);
    os.Add ("bottomOffset", s.bottomOffset);
    os.Add ("zModel", GS::UniString (s.hasPolyZ ? "nodeZ = polyZCoords (absolute; node elevation = nodeZ - story level)" : "nodeZ = story level + node elevation (no polyZCoords)"));
    return os;
}

// Brings the node heights of a placed railing to `nodeZ` (absolute): every node whose height is
// off gets elevation = nodeZ - story level (ACAPI_Element_Change on the node, as
// Do_Railing_Elevate_Node; node i = vertex i). Returns the largest remaining difference (m) read
// back from polyZCoords. Inside an undoable command.
double FitRailingNodeHeights (const API_Guid& railingGuid, const GS::Array<double>& nodeZ, const Stories& stories, GS::Array<GS::UniString>& errors, GS::UniString& method)
{
    RailingLineState s;
    if (ReadRailingLineState (railingGuid, stories, s) != NoError || s.nodeZ.GetSize () != nodeZ.GetSize ()) {
        errors.Push (GS::UniString::Printf ("node heights: the railing reads back %u vertices for %u heights", s.nodeZ.GetSize (), nodeZ.GetSize ()));
        return 1e9;
    }
    double worst = 0.0;
    for (UIndex i = 0; i < nodeZ.GetSize (); ++i) worst = std::max (worst, std::fabs (s.nodeZ[i] - nodeZ[i]));
    if (worst <= 0.001) {
        method = "polyZCoords";
        return worst;
    }
    if (s.nodeGuids.GetSize () != nodeZ.GetSize ()) {
        errors.Push (GS::UniString::Printf ("node heights: %u nodes for %u vertices, the node elevations cannot be matched", s.nodeGuids.GetSize (), nodeZ.GetSize ()));
        return worst;
    }
    for (UIndex i = 0; i < nodeZ.GetSize (); ++i) {
        if (std::fabs (s.nodeZ[i] - nodeZ[i]) <= 0.0005) continue;
        API_Element node = {};
        node.header.guid = s.nodeGuids[i];
        GSErrCode err = ACAPI_Element_Get (&node);
        if (err == NoError) {
            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            ACAPI_ELEMENT_MASK_SET (mask, API_RailingNodeType, elevation);
            node.railingNode.elevation = nodeZ[i] - s.storyLevel;
            err = ACAPI_Element_Change (&node, &mask, nullptr, 0, true);
        }
        if (err != NoError) {
            errors.Push (GS::UniString::Printf ("node %u: changing the elevation failed (%d)", i, static_cast<int> (err)));
        }
    }
    method = "nodeElevation";
    if (ReadRailingLineState (railingGuid, stories, s) != NoError || s.nodeZ.GetSize () != nodeZ.GetSize ()) {
        errors.Push ("node heights: reading the railing back failed");
        return 1e9;
    }
    worst = 0.0;
    for (UIndex i = 0; i < nodeZ.GetSize (); ++i) worst = std::max (worst, std::fabs (s.nodeZ[i] - nodeZ[i]));
    return worst;
}

// The 3D check of a sloped railing: at the middle of every segment the top of the railing's 3D
// model (vertices within 5 cm along / 35 cm across the line) must be the same distance above the
// node line - a railing left flat or stepped gives different distances. `spread` = largest minus
// smallest distance (0 for a single measured segment); false when no segment had 3D vertices.
bool CheckRailing3D (const API_Guid& railingGuid, const GS::Array<API_Coord>& coords, const GS::Array<double>& nodeZ, double& spread, double& meanAbove, GS::UniString& detail)
{
    spread = 0.0;
    meanAbove = 0.0;
    API_Elem_Head head = {};
    head.guid = railingGuid;
    GS::Array<API_Coord3D> vertices;
    if (ACAPI_Element_GetHeader (&head) != NoError || GetElementVertices3D (head, vertices) != NoError || vertices.IsEmpty ()) {
        detail = "no 3D model of the railing";
        return false;
    }
    GS::Array<double> above;
    for (UIndex i = 0; i + 1 < coords.GetSize () && i + 1 < nodeZ.GetSize (); ++i) {
        const double len = std::hypot (coords[i + 1].x - coords[i].x, coords[i + 1].y - coords[i].y);
        if (len < 0.2) continue;
        const double ux = (coords[i + 1].x - coords[i].x) / len, uy = (coords[i + 1].y - coords[i].y) / len;
        const double mx = (coords[i].x + coords[i + 1].x) / 2.0, my = (coords[i].y + coords[i + 1].y) / 2.0;
        const double mz = (nodeZ[i] + nodeZ[i + 1]) / 2.0;
        double top = -1e30;
        for (const API_Coord3D& v : vertices) {
            const double dx = v.x - mx, dy = v.y - my;
            if (std::fabs (dx * ux + dy * uy) <= 0.05 && std::fabs (-dx * uy + dy * ux) <= 0.35) top = std::max (top, v.z);
        }
        if (top > -1e29) above.Push (top - mz);
    }
    if (above.GetSize () < 1) {
        detail = "no 3D vertices near the segment middles";
        return false;
    }
    double lo = 1e30, hi = -1e30, sum = 0.0;
    for (double a : above) { lo = std::min (lo, a); hi = std::max (hi, a); sum += a; }
    spread = hi - lo;
    meanAbove = sum / static_cast<double> (above.GetSize ());
    detail = GS::UniString::Printf ("%u segments, top %.3f..%.3f m above the node line", above.GetSize (), lo, hi);
    return true;
}

// Sets the home story and base offset of a placed railing (ACAPI_Element_Create puts a railing on
// the active story with the default base offset - confirmed live in AC29, see ChangeAfterCreation).
GSErrCode SetRailingBase (API_Guid& railingGuid, short floorInd, double bottomOffset)
{
    API_Element changed = {};
    changed.header.guid = railingGuid;
    GSErrCode err = ACAPI_Element_Get (&changed);
    if (err != NoError) return err;
    if (changed.header.floorInd == floorInd && std::fabs (changed.railing.bottomOffset - bottomOffset) <= 1e-9) return NoError;
    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    changed.header.floorInd = floorInd;
    changed.railing.bottomOffset = bottomOffset;
    ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, floorInd);
    ACAPI_ELEMENT_MASK_SET (mask, API_RailingType, bottomOffset);
    err = ACAPI_Element_Change (&changed, &mask, nullptr, 0, true);
    if (err == NoError) railingGuid = changed.header.guid;
    return err;
}

GS::Optional<GS::UniString> ParseLayerIndex (const GS::ObjectState& item, GS::Optional<API_AttributeIndex>& layer)
{
    Int32 layerIndex = 0;
    if (!item.Get ("layerIndex", layerIndex)) return {};
    API_Attribute attr = {};
    attr.header.typeID = API_LayerID;
    attr.header.index = ACAPI_CreateAttributeIndex (layerIndex);
    if (ACAPI_Attribute_Get (&attr) != NoError) {
        return GS::UniString::Printf ("layerIndex %d is not an existing layer.", layerIndex);
    }
    layer = attr.header.index;
    return {};
}

const char* RailingRefLineLocationName (API_RailingRefLineLocationID location)
{
    switch (location) {
        case APIRLL_Left:   return "Left";
        case APIRLL_Center: return "Center";
        case APIRLL_Right:  return "Right";
        default:            return "Unknown";
    }
}

GS::ObjectState RailingSegmentObjectState (const API_RailingSegmentType& s)
{
    GS::ObjectState os;
    os.Add ("visible", s.visible);
    os.Add ("refLineLocation", GS::UniString (RailingRefLineLocationName (s.refLineLocation)));
    os.Add ("height", s.height);
    os.Add ("yOffset", s.yOffset);
    os.Add ("zOffset", s.zOffset);
    os.Add ("slantAngle", s.slantAngle);
    os.Add ("skewAngle", s.skewAngle);
    os.Add ("relativeSkewingAngle", s.relativeSkewingAngle);
    GS::ObjectState pattern;
    pattern.Add ("distribution", GS::UniString (GetRailingDistributionName (s.defPattern.distribution.type)));
    pattern.Add ("length", s.defPattern.distribution.length);
    pattern.Add ("patternAmount", static_cast<Int32> (s.defPattern.distribution.patternAmount));
    pattern.Add ("panelVisible", s.defPattern.defPanel.visible);
    os.Add ("pattern", pattern);
    os.Add ("handrailVisible", s.defDefaultHandrail.visible);
    os.Add ("handrailHeight", s.defDefaultHandrail.height);
    os.Add ("toprailVisible", s.defToprail.visible);
    return os;
}

GS::ObjectState RailingNodeObjectState (const API_RailingNodeType& n)
{
    GS::ObjectState os;
    os.Add ("visible", n.visible);
    os.Add ("unifyPatterns", n.unifyPatterns);
    os.Add ("isStatic", n.isStatic);
    os.Add ("visiblePostNum", static_cast<Int32> (n.visiblePostNum));
    os.Add ("elevation", n.elevation);
    os.Add ("postOffset", n.postOffset);
    os.Add ("autoConnectionOffset", n.autoConnectionOffset);
    os.Add ("tiltedPost", n.tiltedPost);
    os.Add ("connectionOffset", n.connectionOffset);
    os.Add ("endingOffset", n.endingOffset);
    return os;
}

} // namespace

void AddRailingDetails (GS::ObjectState& details, const API_Element& railing, const Stories& stories)
{
    const API_RailingType& r = railing.railing;
    details.Add ("floorIndex", static_cast<Int32> (railing.header.floorInd));
    details.Add ("storyLevel", RailingStoryLevel (railing.header.floorInd, stories));
    details.Add ("bottomOffset", r.bottomOffset);
    details.Add ("zCoordinate", RailingStoryLevel (railing.header.floorInd, stories) + r.bottomOffset);
    details.Add ("linkToSettings", GS::ObjectState ("homeStoryDifference", static_cast<Int32> (r.linkToSettings.homeStoryDifference), "newCreationMode", r.linkToSettings.newCreationMode));
    details.Add ("visibility", CreateStoryVisibilityObjectState (r.visibility));
    details.Add ("isAutoOnStoryVisibility", r.isAutoOnStoryVisibility);
    details.Add ("referenceLinePen", static_cast<Int32> (r.referenceLinePen));
    details.Add ("contourPen", static_cast<Int32> (r.contourPen));
    details.Add ("nVertices", static_cast<Int32> (r.nVertices));
    details.Add ("nNodes", static_cast<Int32> (r.nNodes));
    details.Add ("nSegments", static_cast<Int32> (r.nSegments));
    details.Add ("defSegment", RailingSegmentObjectState (r.defSegment));
    details.Add ("defNode", RailingNodeObjectState (r.defNode));
    details.Add ("layerIndex", GetAttributeIndex (railing.header.layer));
    details.Add ("id", GetElementInfoString (railing.header.guid));

    RailingLineState s;
    if (ReadRailingLineState (railing.header.guid, stories, s) == NoError) {
        const auto& coords = details.AddList<GS::ObjectState> ("coordinates");
        for (const API_Coord& c : s.coords) coords (Create2DCoordinateObjectState (c));
        details.Add ("heights", RailingNodeZObjectState (s));
        GS::ObjectState request;
        const auto& rc = request.AddList<GS::ObjectState> ("coordinates");
        for (const API_Coord& c : s.coords) rc (Create2DCoordinateObjectState (c));
        const auto& rz = request.AddList<double> ("nodeZCoordinates");
        for (double z : s.nodeZ) rz (z);
        request.Add ("floorIndex", static_cast<Int32> (railing.header.floorInd));
        request.Add ("height", r.defSegment.height);
        request.Add ("layerIndex", GetAttributeIndex (railing.header.layer));
        details.Add ("createRequest", request);
    }
    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    if (ACAPI_Element_GetMemo (railing.header.guid, &memo, APIMemoMask_RailingNode | APIMemoMask_RailingSegment) == NoError) {
        const auto& nodes = details.AddList<GS::ObjectState> ("nodes");
        for (UInt32 i = 0; i < GetRailingSubelementCount (memo.railingNodes); ++i) {
            GS::ObjectState n = RailingNodeObjectState (memo.railingNodes[i]);
            n.Add ("elementId", CreateGuidObjectState (memo.railingNodes[i].head.guid));
            nodes (n);
        }
        const auto& segments = details.AddList<GS::ObjectState> ("segments");
        for (UInt32 i = 0; i < GetRailingSubelementCount (memo.railingSegments); ++i) {
            GS::ObjectState sg = RailingSegmentObjectState (memo.railingSegments[i]);
            sg.Add ("elementId", CreateGuidObjectState (memo.railingSegments[i].head.guid));
            segments (sg);
        }
    }
}

// ---- CreateRailings ------------------------------------------------------------------------

CreateRailingsCommand::CreateRailingsCommand () :
    CreateElementsCommandBase ("CreateRailings", API_RailingID, "railingsData")
{
}

static const char* RailingLineSchemaProperties = R"(
                    "coordinates": {
                        "type": "array",
                        "description": "The reference line of the railing on the floor plan, at least 2 points. Every pair of consecutive points becomes one railing segment; every point becomes a railing node. Give it or followStair.",
                        "items": { "$ref": "#/Coordinate2D" },
                        "minItems": 2
                    },
                    "nodeZCoordinates": {
                        "type": "array",
                        "description": "Optional absolute height of the reference line at every point (one per coordinate). A segment between two points at different heights is sloped: the rails, top rail, handrails and infill follow it, the posts stay vertical - e.g. the nosing line of a stair flight, horizontal on a landing. The railing goes on the story of the lowest point (or floorIndex); the heights are written as the absolute z of the reference line (polyZCoords) and, when Archicad does not keep them, as node elevations (height above the story), then read back from polyZCoords and checked on the 3D model - a railing that does not follow them is deleted and the item fails. Cannot be combined with zCoordinate.",
                        "items": { "type": "number" },
                        "minItems": 2
                    },
                    "followStair": {
                        "type": "object",
                        "description": "Instead of coordinates: the railing runs along one side of a stair - the stair boundary of that side, at the height of the nosings and landings, moved 'inset' meters inwards; straight runs become one sloped segment, landings horizontal ones. The C API has no railing-to-stair association, so the railing does NOT follow later changes of the stair (run ModifyRailings with followStair again). With height 1.0 the top of the railing is 1.0 m above the nosing line.",
                        "properties": {
                            "stairId": { "$ref": "#/ElementId" },
                            "side": { "type": "string", "enum": ["Left", "Right"], "description": "Side in the walking direction (stair boundary 0 = Left, 1 = Right). Default Right." },
                            "inset": { "type": "number", "description": "Distance from the stair edge towards the inside of the stair, in meters (default 0)." }
                        },
                        "additionalProperties": false,
                        "required": ["stairId"]
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Optional layer (attribute index)."
                    },
                    "id": {
                        "type": "string",
                        "description": "Optional element ID (the 'id' of GetDetailsOfElements)."
                    },)";

GS::Optional<GS::UniString> CreateRailingsCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
    "type": "object",
    "properties": {
        "railingsData": {
            "type": "array",
            "description": "Array of data to create Railings.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Railing. Everything not given here - the posts, rails, top rail, handrails, panels, balusters, their distribution and the end finishes - comes from the favorite or from the Railing tool defaults of the open project.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on (e.g. a custom FS_Railing favorite). Its settings are applied first, then the explicitly given fields override them - the node heights are written after the create."
                    },)") + RailingLineSchemaProperties + R"(
                    "zCoordinate": {
                        "type": "number",
                        "description": "Optional absolute elevation of the railing base (a flat railing). The home story is derived from it unless floorIndex is given; the remainder becomes the base offset of the railing from that story. Without it the base offset of the favorite (or of the tool defaults) is kept."
                    },
                    "floorIndex": {
                        "type": "integer",
                        "description": "Optional home story of the railing. Without zCoordinate the railing keeps the base offset of the favorite or of the tool defaults on this story."
                    },
                    "height": {
                        "type": "number",
                        "description": "Optional height of the railing segments above the reference line. Without it the height of the favorite (or of the tool defaults) is kept. ModifyRailingDetails / ModifyRailings change it, and more, on an existing railing.",
                        "exclusiveMinimum": 0.0
                    },
                    "postSpacing": {
                        "type": "number",
                        "description": "Optional length of the railing pattern - the distance between the posts, as in ModifyRailingDetails. Without it the pattern of the favorite (or of the tool defaults) is kept.",
                        "exclusiveMinimum": 0.0
                    },
                    "postDistribution": {
                        "type": "string",
                        "enum": ["FixedLength", "BestDivision"],
                        "description": "Optional way the pattern is laid along a segment, as in ModifyRailingDetails."
                    },
                    "useExtDefaults": {
                        "type": "boolean",
                        "description": "Experimental (not verified live): apply the favorite with ACAPI_Element_ChangeDefaultsExt including its subelement defaults (rails, panels, posts...). ACAPI_Element_GetDefaultsExt is not documented for the Railing and crashed Archicad 29 in GetRailingSystemDefaults. The default is false (the verified ACAPI_Element_ChangeDefaults)."
                    }
                },
                "additionalProperties": false
            }
        }
    },
    "additionalProperties": false,
    "required": ["railingsData"]
})";
}

GS::Optional<GS::ObjectState> CreateRailingsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    RailingLineRequest line;
    bool lineGiven = false;
    if (auto err = ParseRailingLine (parameters, line, lineGiven); err.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, err.Get ());
    }
    if (line.coords.GetSize () < 2) {
        return CreateErrorResponse (APIERR_BADPARS, "Give coordinates (at least 2 points) or followStair.");
    }
    if (!line.nodeZ.IsEmpty () && parameters.Contains ("zCoordinate")) {
        return CreateErrorResponse (APIERR_BADPARS, "Give either zCoordinate (a flat railing) or node heights (nodeZCoordinates / followStair), not both.");
    }
    GS::Optional<API_AttributeIndex> layer;
    if (auto err = ParseLayerIndex (parameters, layer); err.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, err.Get ());
    }
    if (layer.HasValue ()) {
        element.header.layer = layer.Get ();
    }

    // The base of the railing: bottomOffset is the base height relative to the home story level.
    // Without zCoordinate the base offset of the favorite (or of the tool defaults) is kept; with
    // node heights the railing sits on the story of its lowest point with base offset 0.
    double level = 0.0;
    double zCoordinate = 0.0;
    short floorIndex = 0;
    if (!line.nodeZ.IsEmpty ()) {
        const double lowest = MinOf (line.nodeZ);
        const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", lowest, stories);
        element.header.floorInd = floorIndexAndOffset.first;
        element.railing.bottomOffset = floorIndexAndOffset.second;     // the lowest node above its story
    } else if (parameters.Get ("zCoordinate", zCoordinate)) {
        const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", zCoordinate, stories);
        element.header.floorInd = floorIndexAndOffset.first;
        element.railing.bottomOffset = floorIndexAndOffset.second;
    } else if (parameters.Get ("floorIndex", floorIndex)) {
        element.header.floorInd = floorIndex;
    }

    // The element arrives filled from the Railing tool defaults, with the item's favorite already
    // applied by CreateElementsCommandBase: defNode and defSegment (posts, rails, panels, balusters,
    // distribution) come from there, and ACAPI_Element_Create generates every node and segment of
    // the new reference line from them. This follows Do_CreateRailing in the Element_Test example of
    // the API DevKit: only the reference line (coords, parcs, polyZCoords) and nVertices are set.
    // The favorite's own reference line must not survive into the new railing (see #576).
    FillRailingLineMemo (memo, line.coords, line.nodeZ, level);
    if (memo.coords == nullptr || memo.polyZCoords == nullptr) {
        return CreateErrorResponse (APIERR_MEMFULL, "Allocating the railing reference line failed.");
    }
    element.railing.nVertices = line.coords.GetSize ();

    // The segments are generated from defSegment, so its height and pattern give every segment the
    // asked height and post spacing (the fields ModifyRailingDetails writes on an existing railing).
    RailingDetailsRequest request;
    double value = 0.0;
    if (parameters.Get ("height", value)) {
        request.height = value;
    }
    if (parameters.Get ("postSpacing", value)) {
        request.postSpacing = value;
    }
    GS::UniString distribution;
    if (parameters.Get ("postDistribution", distribution)) {
        if (distribution == "FixedLength") {
            request.postDistribution = APIDT_PatternLength;
        } else if (distribution == "BestDivision") {
            request.postDistribution = APIDT_BestDivisionByLength;
        } else {
            return CreateErrorResponse (APIERR_BADPARS, "postDistribution must be 'FixedLength' or 'BestDivision'.");
        }
    }
    API_Element unusedMask;
    ACAPI_ELEMENT_MASK_CLEAR (unusedMask);
    ApplyRailingSegmentRequest (element.railing.defSegment, request, unusedMask, true);
    ApplyRailingPatternRequest (element.railing.defSegment.defPattern, request, unusedMask, true);

    return {};
}

GS::Optional<GS::ObjectState> CreateRailingsCommand::ChangeAfterCreation (API_Element& element, const Stories& stories, const GS::ObjectState& parameters) const
{
    // Confirmed live in AC29: ACAPI_Element_Create puts a railing on the active story with the
    // base offset of the defaults, whatever header.floorInd and railing.bottomOffset say. An
    // ACAPI_Element_Change afterwards does move it, so the home story and the offset are set here.
    RailingLineRequest line;
    bool lineGiven = false;
    ParseRailingLine (parameters, line, lineGiven);     // validated in SetTypeSpecificParameters
    double zCoordinate = 0.0;
    short floorIndex = 0;
    const bool hasZCoordinate = parameters.Get ("zCoordinate", zCoordinate);
    const bool hasFloorIndex = parameters.Get ("floorIndex", floorIndex);

    pendingHeights = GS::ObjectState ();
    pendingWarnings.Clear ();
    if (!line.nodeZ.IsEmpty ()) {
        // The story (Archicad creates on the active one), then every node height, then the 3D
        // check; a railing that does not follow the asked heights is deleted (no silent flat one).
        const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", MinOf (line.nodeZ), stories);
        API_Element placed = {};
        placed.header.guid = element.header.guid;
        GSErrCode err = ACAPI_Element_Get (&placed);
        if (err == NoError && placed.header.floorInd != floorIndexAndOffset.first) {
            err = SetRailingBase (element.header.guid, floorIndexAndOffset.first, floorIndexAndOffset.second);
        }
        const auto failCreated = [&] (GSErrCode code, const GS::UniString& why) {
            ACAPI_Element_Delete ({ element.header.guid });
            GS::ObjectState failure = CreateErrorResponse (code, "The Railing did not get the asked node heights and was deleted: " + why);
            if (!pendingHeights.IsEmpty ()) failure.Add ("heights", pendingHeights);     // what the deleted railing read back
            return failure;
        };
        if (err != NoError) {
            return failCreated (err, "setting its story failed");
        }
        GS::UniString method;
        const double worst = FitRailingNodeHeights (element.header.guid, line.nodeZ, stories, pendingWarnings, method);
        RailingLineState s;
        if (ReadRailingLineState (element.header.guid, stories, s) == NoError) {
            pendingHeights = RailingNodeZObjectState (s);
        }
        const auto& asked = pendingHeights.AddList<double> ("askedNodeZCoordinates");
        for (double z : line.nodeZ) asked (z);
        pendingHeights.Add ("heightsKept", worst <= 0.001);
        pendingHeights.Add ("largestHeightDifference", worst);
        pendingHeights.Add ("writtenAs", method);
        if (worst > 0.001) {
            return failCreated (APIERR_GENERAL, GS::UniString::Printf ("the node heights read back are up to %.4f m off (written as %s)", worst, method.ToCStr ().Get ()));
        }
        double spread = 0.0, meanAbove = 0.0;
        GS::UniString detail;
        if (CheckRailing3D (element.header.guid, line.coords, line.nodeZ, spread, meanAbove, detail)) {
            pendingHeights.Add ("check3D", detail);
            pendingHeights.Add ("topAboveNodeLine", meanAbove);
            if (spread > 0.03) {
                return failCreated (APIERR_GENERAL, "its 3D model does not follow the node heights (" + detail + ")");
            }
        } else {
            pendingHeights.Add ("check3D", GS::UniString (GS::UniString ("not verified: ") + detail));
            pendingWarnings.Push ("the 3D model of the railing could not be checked: " + detail);
        }
    } else if (hasZCoordinate || hasFloorIndex) {
        API_Element changed = {};
        changed.header.guid = element.header.guid;
        GSErrCode err = ACAPI_Element_Get (&changed);
        if (err != NoError) {
            return CreateErrorResponse (err, "The Railing was created, but reading it back to set its story failed.");
        }
        double bottomOffset = changed.railing.bottomOffset;
        short floor = floorIndex;
        if (hasZCoordinate) {
            const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", zCoordinate, stories);
            floor = floorIndexAndOffset.first;
            bottomOffset = floorIndexAndOffset.second;
        }
        err = SetRailingBase (element.header.guid, floor, bottomOffset);
        if (err != NoError) {
            return CreateErrorResponse (err, "The Railing was created, but setting its story and base offset failed.");
        }
    }
    GS::UniString id;
    if (parameters.Get ("id", id)) {
        if (auto err = SetElementInfoString (element.header.guid, id); err.HasValue ()) {
            return CreateErrorResponse (APIERR_GENERAL, "The Railing was created (" + APIGuidToString (element.header.guid) + "), but its ID was not written: " + err.Get ());
        }
    }
    return {};
}

void CreateRailingsCommand::AddCreationDetails (GS::ObjectState& createdElement, const API_Element& /*element*/, const GS::ObjectState& parameters) const
{
    RailingLineRequest line;
    bool lineGiven = false;
    ParseRailingLine (parameters, line, lineGiven);
    if (!pendingHeights.IsEmpty ()) {
        createdElement.Add ("heights", pendingHeights);
    }
    if (line.fromStair) {
        createdElement.Add ("followStair", line.stairDiagnostics);
    }
    AddWarningsToResult (createdElement, pendingWarnings);
    pendingHeights = GS::ObjectState ();
    pendingWarnings.Clear ();
}

// ---- ModifyRailings ------------------------------------------------------------------------

ModifyRailingsCommand::ModifyRailingsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyRailingsCommand::GetName () const
{
    return "ModifyRailings";
}

GS::Optional<GS::UniString> ModifyRailingsCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
    "type": "object",
    "properties": {
        "railings": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {
                    "elementId": { "$ref": "#/ElementId" },)") + RailingLineSchemaProperties + R"(
                    "zCoordinate": { "type": "number", "description": "New absolute base of a flat railing (story from it unless floorIndex)." },
                    "floorIndex": { "type": "integer", "description": "New home story." },
                    "forceRecreate": { "type": "boolean", "description": "Recreate the railing (new GUID) even when the change could be made in place." },
                    "height": { "type": "number", "exclusiveMinimum": 0.0, "description": "As in ModifyRailingDetails." },
                    "postSpacing": { "type": "number", "exclusiveMinimum": 0.0, "description": "As in ModifyRailingDetails." },
                    "postDistribution": { "type": "string", "enum": ["FixedLength", "BestDivision"], "description": "As in ModifyRailingDetails." },
                    "toprail": { "type": "object", "description": "As in ModifyRailingDetails." },
                    "handrail": { "type": "object", "description": "As in ModifyRailingDetails." },
                    "rail": { "type": "object", "description": "As in ModifyRailingDetails." },
                    "panel": { "type": "object", "description": "As in ModifyRailingDetails." },
                    "balusterSpacing": { "type": "number", "exclusiveMinimum": 0.0, "description": "As in ModifyRailingDetails." }
                },
                "additionalProperties": false,
                "required": ["elementId"]
            }
        }
    },
    "additionalProperties": false,
    "required": ["railings"]
})";
}

GS::Optional<GS::UniString> ModifyRailingsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "railings": {
                "type": "array",
                "description": "Per railing: status 'modifiedInPlace' / 'recreated' / 'unchanged' / 'failed' (then 'error' at the item level and originalUnchanged), method, elementId (new after a recreate), previousElementId, heights (node heights read back with the asked ones), details (the ModifyRailingDetails result), identityWarnings, warnings. A new reference line (coordinates / followStair / another number of points) recreates the railing from its own settings (defNode / defSegment): customized single segments or nodes are not carried over.",
                "items": { "type": "object" }
            }
        },
        "additionalProperties": false,
        "required": ["railings"]
    })";
}

static GS::ObjectState CreateRailingFailure (GSErrCode code, const GS::UniString& message, const API_Guid& guid, bool originalUnchanged)
{
    GS::ObjectState failure = CreateErrorResponse (code, message);
    failure.Add ("status", GS::UniString ("failed"));
    failure.Add ("previousElementId", CreateGuidObjectState (guid));
    failure.Add ("originalUnchanged", originalUnchanged);
    return failure;
}

GS::ObjectState ModifyRailingsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> items;
    parameters.Get ("railings", items);
    GS::ObjectState response;
    const auto& results = response.AddList<GS::ObjectState> ("railings");
    const Stories stories = GetStories ();

    for (const GS::ObjectState& item : items) {
        const GS::ObjectState* elementId = item.Get ("elementId");
        if (elementId == nullptr) { results (CreateErrorResponse (APIERR_BADPARS, "elementId is missing.")); continue; }
        const API_Guid originalGuid = GetGuidFromObjectState (*elementId);
        API_Element railing = {};
        railing.header.guid = originalGuid;
        if (ACAPI_Element_Get (&railing) != NoError || GetElemTypeId (railing.header) != API_RailingID) {
            results (CreateRailingFailure (APIERR_BADID, "The element is not a Railing.", originalGuid, true));
            continue;
        }
        RailingLineRequest line;
        bool lineGiven = false;
        GS::Optional<GS::UniString> inputError = ParseRailingLine (item, line, lineGiven);
        RailingDetailsRequest details;
        if (!inputError.HasValue ()) inputError = ParseRailingDetailsRequest (item, details);
        GS::Optional<API_AttributeIndex> layer;
        if (!inputError.HasValue ()) inputError = ParseLayerIndex (item, layer);
        if (!inputError.HasValue () && !line.nodeZ.IsEmpty () && item.Contains ("zCoordinate")) {
            inputError = GS::UniString ("Give either zCoordinate (a flat railing) or node heights, not both.");
        }
        RailingLineState current;
        if (!inputError.HasValue () && ReadRailingLineState (originalGuid, stories, current) != NoError) {
            inputError = GS::UniString ("Reading the railing reference line failed.");
        }
        if (!inputError.HasValue () && line.coords.IsEmpty () && !line.nodeZ.IsEmpty () && line.nodeZ.GetSize () != current.coords.GetSize ()) {
            inputError = GS::UniString::Printf ("nodeZCoordinates has %u values; the railing has %u reference line points (give coordinates too to change them).", line.nodeZ.GetSize (), current.coords.GetSize ());
        }
        if (inputError.HasValue ()) {
            results (CreateRailingFailure (APIERR_BADPARS, inputError.Get (), originalGuid, true));
            continue;
        }

        bool forceRecreate = false;
        item.Get ("forceRecreate", forceRecreate);
        bool newLine = !line.coords.IsEmpty () && line.coords.GetSize () != current.coords.GetSize ();
        for (UIndex i = 0; i < line.coords.GetSize () && !newLine; ++i) {
            newLine = std::hypot (line.coords[i].x - current.coords[i].x, line.coords[i].y - current.coords[i].y) > 0.0005;
        }
        const bool recreate = newLine || forceRecreate;
        const GS::Array<API_Coord> coords = line.coords.IsEmpty () ? current.coords : line.coords;
        GS::Array<double> nodeZ = line.nodeZ;
        if (recreate && nodeZ.IsEmpty () && !item.Contains ("zCoordinate") && !newLine) {
            nodeZ = current.nodeZ;     // forceRecreate keeps the heights
        }

        GS::ObjectState result;
        result.Add ("previousElementId", CreateGuidObjectState (originalGuid));
        GS::Array<GS::UniString> warnings;
        GS::Array<GS::UniString> identityWarnings;
        GS::UniString failure;
        GS::UniString method ("none");
        GS::ObjectState heights;
        GS::ObjectState detailsResult;
        API_Guid finalGuid = originalGuid;
        bool changedSomething = false;

        ACAPI_CallUndoableCommand ("Modify Railing", [&] () -> GSErrCode {
            // The base: the story of the lowest node (base offset 0) with node heights; zCoordinate
            // / floorIndex for a flat railing; otherwise as it is.
            short floorInd = current.floorInd;
            double bottomOffset = current.bottomOffset;
            if (!nodeZ.IsEmpty ()) {
                const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (item, "floorIndex", MinOf (nodeZ), stories);
                floorInd = floorIndexAndOffset.first;
                // the base offset only for a recreate or another story: in place the node
                // elevations carry the heights (a base offset change may flatten the railing)
                if (recreate || floorInd != current.floorInd) bottomOffset = floorIndexAndOffset.second;
            } else if (item.Contains ("zCoordinate")) {
                double z = 0.0;
                item.Get ("zCoordinate", z);
                const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (item, "floorIndex", z, stories);
                floorInd = floorIndexAndOffset.first;
                bottomOffset = floorIndexAndOffset.second;
            } else if (item.Contains ("floorIndex")) {
                Int32 f = 0;
                item.Get ("floorIndex", f);
                floorInd = static_cast<short> (f);
            }

            if (recreate) {
                // A new reference line: created from the railing's own settings (defNode /
                // defSegment) with the new line and heights; the old one is deleted after.
                ElementIdentity identity;
                for (const GS::UniString& e : CaptureElementIdentity (originalGuid, identity)) identityWarnings.Push ("capture: " + e);
                if (layer.HasValue ()) identity.layer = layer.Get ();
                GS::UniString id;
                if (item.Get ("id", id)) { identity.hasInfoString = true; identity.infoString = id; }
                API_Element created = railing;
                created.header.guid = APINULLGuid;
                created.header.floorInd = floorInd;
                created.railing.bottomOffset = bottomOffset;
                created.railing.nVertices = coords.GetSize ();
                if (layer.HasValue ()) created.header.layer = layer.Get ();
                API_ElementMemo memo = {};
                const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
                FillRailingLineMemo (memo, coords, nodeZ, RailingStoryLevel (floorInd, stories) + bottomOffset);
                if (memo.coords == nullptr || memo.polyZCoords == nullptr) {
                    failure = "allocating the reference line failed";
                    return APIERR_MEMFULL;
                }
                GSErrCode err = ACAPI_Element_Create (&created, &memo);
                if (err != NoError) {
                    failure = GS::UniString::Printf ("ACAPI_Element_Create of the new railing failed (%d)", static_cast<int> (err));
                    return err;
                }
                API_Guid newGuid = created.header.guid;
                const auto dropNew = [&] (const GS::UniString& why, GSErrCode code) {
                    failure = why;
                    ACAPI_Element_Delete ({ newGuid });
                    return code;
                };
                err = SetRailingBase (newGuid, floorInd, bottomOffset);
                if (err != NoError) return dropNew (GS::UniString::Printf ("setting the story of the new railing failed (%d)", static_cast<int> (err)), err);
                if (!nodeZ.IsEmpty ()) {
                    GS::Array<GS::UniString> fitErrors;
                    GS::UniString fitMethod;
                    const double worst = FitRailingNodeHeights (newGuid, nodeZ, stories, fitErrors, fitMethod);
                    for (const GS::UniString& e : fitErrors) warnings.Push (e);
                    heights.Add ("writtenAs", fitMethod);
                    if (worst > 0.001) return dropNew (GS::UniString::Printf ("the node heights of the new railing are %.4f m off", worst), APIERR_GENERAL);
                    double spread = 0.0, meanAbove = 0.0;
                    GS::UniString detail;
                    if (CheckRailing3D (newGuid, coords, nodeZ, spread, meanAbove, detail)) {
                        heights.Add ("check3D", detail);
                        if (spread > 0.03) return dropNew ("the 3D model of the new railing does not follow the node heights (" + detail + ")", APIERR_GENERAL);
                    } else {
                        heights.Add ("check3D", GS::UniString (GS::UniString ("not verified: ") + detail));
                    }
                }
                for (const GS::UniString& w : ApplyElementIdentity (newGuid, identity)) identityWarnings.Push (w);
                err = ACAPI_Element_Delete ({ originalGuid });
                if (err != NoError) return dropNew (GS::UniString::Printf ("deleting the replaced railing failed (%d)", static_cast<int> (err)), err);
                finalGuid = newGuid;
                method = "recreate";
                changedSomething = true;
            } else {
                API_Guid guid = originalGuid;
                if (floorInd != current.floorInd || std::fabs (bottomOffset - current.bottomOffset) > 1e-9) {
                    const GSErrCode err = SetRailingBase (guid, floorInd, bottomOffset);
                    if (err != NoError) {
                        failure = GS::UniString::Printf ("changing the story / base offset failed (%d)", static_cast<int> (err));
                        return err;
                    }
                    changedSomething = true;
                }
                if (!nodeZ.IsEmpty ()) {
                    GS::Array<GS::UniString> fitErrors;
                    GS::UniString fitMethod;
                    const double worst = FitRailingNodeHeights (guid, nodeZ, stories, fitErrors, fitMethod);
                    for (const GS::UniString& e : fitErrors) warnings.Push (e);
                    heights.Add ("writtenAs", fitMethod);
                    if (worst > 0.001) {
                        failure = GS::UniString::Printf ("the node heights could not be set in place (%.4f m off); give forceRecreate to rebuild the railing with them", worst);
                        return APIERR_CANCEL;
                    }
                    double spread = 0.0, meanAbove = 0.0;
                    GS::UniString detail;
                    if (CheckRailing3D (guid, coords, nodeZ, spread, meanAbove, detail)) {
                        heights.Add ("check3D", detail);
                        if (spread > 0.03) {
                            failure = "the 3D model does not follow the node heights (" + detail + ")";
                            return APIERR_CANCEL;
                        }
                    } else {
                        heights.Add ("check3D", GS::UniString (GS::UniString ("not verified: ") + detail));
                    }
                    changedSomething = true;
                }
                if (layer.HasValue () && layer.Get () != railing.header.layer) {
                    API_Element changed = {};
                    changed.header.guid = guid;
                    API_Element mask = {};
                    ACAPI_ELEMENT_MASK_CLEAR (mask);
                    GSErrCode err = ACAPI_Element_Get (&changed);
                    if (err == NoError) {
                        changed.header.layer = layer.Get ();
                        ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, layer);
                        err = ACAPI_Element_Change (&changed, &mask, nullptr, 0, true);
                        if (err == NoError) guid = changed.header.guid;
                    }
                    if (err != NoError) {
                        failure = GS::UniString::Printf ("changing the layer failed (%d)", static_cast<int> (err));
                        return err;
                    }
                    changedSomething = true;
                }
                GS::UniString id;
                if (item.Get ("id", id)) {
                    if (auto err = SetElementInfoString (guid, id); err.HasValue ()) {
                        failure = err.Get ();
                        return APIERR_GENERAL;
                    }
                    changedSomething = true;
                }
                finalGuid = guid;
                method = changedSomething ? "inPlace" : "none";
            }
            if (details.ChangesSegment () || details.ChangesPattern () || details.ChangesHandrail () || details.ChangesRail ()
                || details.toprailVisible.HasValue () || details.panelVisible.HasValue () || details.balusterSpacing.HasValue ()) {
                detailsResult = ModifyRailingDetails (finalGuid, details);
                changedSomething = true;
            }
            return NoError;
        });

        if (!failure.IsEmpty ()) {
            // The undo step returned an error, so Archicad drops what it changed (NOT verified
            // live); the railing is read again and compared to tell.
            API_Elem_Head head = {};
            head.guid = originalGuid;
            const bool originalExists = ACAPI_Element_GetHeader (&head) == NoError;
            bool unchanged = false;
            RailingLineState now;
            if (originalExists && ReadRailingLineState (originalGuid, stories, now) == NoError) {
                unchanged = now.floorInd == current.floorInd && std::fabs (now.bottomOffset - current.bottomOffset) <= 1e-9
                    && now.nodeZ.GetSize () == current.nodeZ.GetSize () && now.coords.GetSize () == current.coords.GetSize ();
                for (UIndex i = 0; unchanged && i < now.nodeZ.GetSize (); ++i) {
                    unchanged = std::fabs (now.nodeZ[i] - current.nodeZ[i]) <= 1e-6
                        && std::hypot (now.coords[i].x - current.coords[i].x, now.coords[i].y - current.coords[i].y) <= 1e-6;
                }
            }
            GS::ObjectState f = CreateRailingFailure (APIERR_GENERAL, "Modifying the railing failed: " + failure + ".", originalGuid, unchanged);
            f.Add ("originalExists", originalExists);
            AddWarningsToResult (f, warnings);
            results (f);
            continue;
        }
        RailingLineState after;
        if (ReadRailingLineState (finalGuid, stories, after) == NoError) {
            GS::ObjectState readBack = RailingNodeZObjectState (after);
            GS::UniString writtenAs;
            if (heights.Get ("writtenAs", writtenAs)) readBack.Add ("writtenAs", writtenAs);
            GS::UniString check3D;
            if (heights.Get ("check3D", check3D)) readBack.Add ("check3D", check3D);
            if (!nodeZ.IsEmpty ()) {
                const auto& asked = readBack.AddList<double> ("askedNodeZCoordinates");
                for (double z : nodeZ) asked (z);
            }
            result.Add ("heights", readBack);
        }
        result.Add ("status", GS::UniString (method == "recreate" ? "recreated" : (changedSomething ? "modifiedInPlace" : "unchanged")));
        result.Add ("method", method);
        result.Add ("elementId", CreateGuidObjectState (finalGuid));
        if (line.fromStair) result.Add ("followStair", line.stairDiagnostics);
        if (!detailsResult.IsEmpty ()) result.Add ("details", detailsResult);
        if (!identityWarnings.IsEmpty ()) {
            const auto& list = result.AddList<GS::UniString> ("identityWarnings");
            for (const GS::UniString& w : identityWarnings) list (w);
        }
        if (method == "recreate") {
            warnings.Push ("The railing was recreated from its own settings: customized single nodes or segments are not carried over, and so is no association to other elements.");
        }
        AddWarningsToResult (result, warnings);
        results (result);
    }
    return response;
}

// ---- GetRailingDetails ---------------------------------------------------------------------

GetRailingDetailsCommand::GetRailingDetailsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String GetRailingDetailsCommand::GetName () const
{
    return "GetRailingDetails";
}

GS::Optional<GS::UniString> GetRailingDetailsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": { "elementId": { "$ref": "#/ElementId" } },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::Optional<GS::UniString> GetRailingDetailsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "railings": {
                "type": "array",
                "description": "Per railing: floorIndex, storyLevel, bottomOffset, zCoordinate (base), linkToSettings, visibility, isAutoOnStoryVisibility, referenceLinePen, contourPen, nVertices / nNodes / nSegments, defSegment and defNode (the templates), layerIndex, id, coordinates (reference line), heights (nodeZCoordinates absolute, the raw polyZCoordinates and nodeElevations, zModel), nodes[] and segments[] (with elementId), createRequest (a CreateRailings item that rebuilds the line and heights); or an error.",
                "items": { "type": "object" }
            }
        },
        "additionalProperties": false,
        "required": ["railings"]
    })";
}

GS::ObjectState GetRailingDetailsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);
    GS::ObjectState response;
    const auto& railings = response.AddList<GS::ObjectState> ("railings");
    const Stories stories = GetStories ();
    for (const GS::ObjectState& e : elements) {
        const GS::ObjectState* elementId = e.Get ("elementId");
        if (elementId == nullptr) { railings (CreateErrorResponse (APIERR_BADPARS, "elementId is missing.")); continue; }
        API_Element railing = {};
        railing.header.guid = GetGuidFromObjectState (*elementId);
        if (ACAPI_Element_Get (&railing) != NoError || GetElemTypeId (railing.header) != API_RailingID) {
            railings (CreateErrorResponse (APIERR_BADID, "The element is not a Railing."));
            continue;
        }
        GS::ObjectState details;
        details.Add ("elementId", CreateGuidObjectState (railing.header.guid));
        AddRailingDetails (details, railing, stories);
        railings (details);
    }
    return response;
}

// ============================================================================
// Railing tool defaults (ADR-001 R1): GetRailingSystemDefaults reads them - the Railing defaults
// themselves (defNode / defSegment, API_RailingType), their memo and every subelement default
// Archicad gives through ACAPI_Element_GetDefaultsExt - or the same of a Railing Favorite;
// SetRailingSystemDefaults writes them and reads them back.
//
// What the headers (AC29 APIdefs_Elements.h) give: API_RailingType carries ONE template per kind -
// defNode.defPost, defSegment.defPattern (distribution, defPanel, defBalusterSet with defBaluster,
// defInnerPost, nPanels / nBalusterSets / nInnerPosts), defSegment.defDefaultHandrail / defHandrails,
// defToprail, defDefaultRail / defRails. No rail list, no surface, profile or size field: the
// subelements are GDL objects (symbID) whose look is in their GDL parameters, which live in the
// memo.params of the subelement defaults (API_SubElement, APISubElement_Railing*).
// ============================================================================

static constexpr double RailingDefaultsEps = 1e-6;

static GS::Optional<GS::UniString> GetLibraryPartNameOfSymbol (const API_Guid& symbID)
{
    if (symbID == APINULLGuid) {
        return {};
    }
    // ACAPI_LibraryPart_Search matches the main guid of ownUnID only (its revision may differ).
    API_LibPart libPart = {};
    const GS::UniString unID = GS::UniString ("{") + APIGuidToString (symbID) + "}-{00000000-0000-0000-0000-000000000000}";
    const std::string unIDStr (unID.ToCStr ().Get ());
    strncpy (libPart.ownUnID, unIDStr.c_str (), sizeof (libPart.ownUnID) - 1);
    const GSErrCode err = ACAPI_LibraryPart_Search (&libPart, false);
    delete libPart.location;
    if (err != NoError) {
        return {};
    }
    return GS::UniString (libPart.docu_UName);
}

// Whether CreateRailingSymbolOS looks up the library part name of a symbol
// (ACAPI_LibraryPart_Search by ownUnID): opt-in per command call (resolveLibraryPartNames).
static bool sResolveRailingSymbolNames = false;

static GS::ObjectState CreateRailingSymbolOS (const API_Guid& symbID)
{
    GS::ObjectState os;
    os.Add ("symbolId", APIGuidToString (symbID));
    if (!sResolveRailingSymbolNames) {
        return os;
    }
    const GS::Optional<GS::UniString> name = GetLibraryPartNameOfSymbol (symbID);
    if (name.HasValue ()) {
        os.Add ("libraryPartName", name.Get ());
    }
    return os;
}

static GS::ObjectState CreateRailingDistributionOS (const API_RailingDistributionData& distribution)
{
    GS::ObjectState os;
    os.Add ("type", GS::UniString (GetRailingDistributionName (distribution.type)));
    os.Add ("length", distribution.length);
    os.Add ("patternAmount", static_cast<Int32> (distribution.patternAmount));
    os.Add ("alignment", static_cast<Int32> (distribution.alignment));
    return os;
}

static GS::ObjectState CreateRailingFrameOS (const API_RailingFrameData& frame)
{
    GS::ObjectState os;
    os.Add ("yOffset", frame.yOffset);
    os.Add ("zTopOffset", frame.zTopOffset);
    os.Add ("zBottomOffset", frame.zBottomOffset);
    os.Add ("xBeginOffset", frame.xBeginOffset);
    os.Add ("xEndOffset", frame.xEndOffset);
    os.Add ("bottomRailIndex", static_cast<Int32> (frame.verticalPosition.bottomRailIndex));
    os.Add ("topRailIndex", static_cast<Int32> (frame.verticalPosition.topRailIndex));
    return os;
}

static GS::ObjectState CreateRailingRailOS (const API_RailingRailType& rail)
{
    GS::ObjectState os;
    os.Add ("visible", rail.visible);
    os.Add ("relative", rail.relative);
    os.Add ("height", rail.height);
    os.Add ("horizontalOffset", rail.horizontalOffset);
    os.Add ("symbol", CreateRailingSymbolOS (rail.symbID));
    return os;
}

static GS::ObjectState CreateRailingHandrailOS (const API_RailingHandrailType& handrail)
{
    GS::ObjectState os;
    os.Add ("visible", handrail.visible);
    os.Add ("bothSides", handrail.doubleHandrail);
    os.Add ("height", handrail.height);
    os.Add ("horizontalOffset", handrail.horizontalOffset);
    os.Add ("symbol", CreateRailingSymbolOS (handrail.symbID));
    return os;
}

static GS::ObjectState CreateRailingToprailOS (const API_RailingToprailType& toprail)
{
    GS::ObjectState os;
    os.Add ("visible", toprail.visible);
    os.Add ("symbol", CreateRailingSymbolOS (toprail.symbID));
    return os;
}

static GS::ObjectState CreateRailingPanelOS (const API_RailingPanelType& panel)
{
    GS::ObjectState os;
    os.Add ("visible", panel.visible);
    os.Add ("frame", CreateRailingFrameOS (panel.frame));
    os.Add ("symbol", CreateRailingSymbolOS (panel.symbID));
    return os;
}

static GS::ObjectState CreateRailingBalusterSetOS (const API_RailingBalusterSetType& balusterSet)
{
    GS::ObjectState os;
    os.Add ("distribution", CreateRailingDistributionOS (balusterSet.distribution));
    os.Add ("frame", CreateRailingFrameOS (balusterSet.frame));
    os.Add ("nBalusters", static_cast<Int32> (balusterSet.nBalusters));
    os.Add ("balusterSymbol", CreateRailingSymbolOS (balusterSet.defBaluster.symbID));
    return os;
}

static GS::ObjectState CreateRailingInnerPostOS (const API_RailingInnerPostType& innerPost)
{
    GS::ObjectState os;
    os.Add ("postNum", static_cast<Int32> (innerPost.postNum));
    os.Add ("doublePostOffset", innerPost.doublePostOffset);
    os.Add ("bottomRailIndex", static_cast<Int32> (innerPost.verticalPosition.bottomRailIndex));
    os.Add ("topRailIndex", static_cast<Int32> (innerPost.verticalPosition.topRailIndex));
    os.Add ("symbol", CreateRailingSymbolOS (innerPost.symbID));
    return os;
}

static GS::ObjectState CreateRailingPostOS (const API_RailingPostType& post)
{
    GS::ObjectState os;
    os.Add ("bottomRailIndex", static_cast<Int32> (post.verticalPosition.bottomRailIndex));
    os.Add ("topRailIndex", static_cast<Int32> (post.verticalPosition.topRailIndex));
    os.Add ("symbol", CreateRailingSymbolOS (post.symbID));
    return os;
}

static GS::ObjectState CreateRailingPatternOS (const API_RailingPatternType& pattern)
{
    GS::ObjectState os;
    os.Add ("distribution", CreateRailingDistributionOS (pattern.distribution));
    os.Add ("nPanels", static_cast<Int32> (pattern.nPanels));
    os.Add ("nBalusterSets", static_cast<Int32> (pattern.nBalusterSets));
    os.Add ("nInnerPosts", static_cast<Int32> (pattern.nInnerPosts));
    os.Add ("panel", CreateRailingPanelOS (pattern.defPanel));
    os.Add ("balusterSet", CreateRailingBalusterSetOS (pattern.defBalusterSet));
    os.Add ("innerPost", CreateRailingInnerPostOS (pattern.defInnerPost));
    return os;
}

static GS::ObjectState CreateRailingSegmentOS (const API_RailingSegmentType& segment)
{
    GS::ObjectState os;
    os.Add ("visible", segment.visible);
    os.Add ("height", segment.height);
    os.Add ("yOffset", segment.yOffset);
    os.Add ("zOffset", segment.zOffset);
    os.Add ("refLineLocation", static_cast<Int32> (segment.refLineLocation));
    os.Add ("pattern", CreateRailingPatternOS (segment.defPattern));
    os.Add ("handrail", CreateRailingHandrailOS (segment.defDefaultHandrail));
    os.Add ("additionalHandrails", CreateRailingHandrailOS (segment.defHandrails));
    os.Add ("toprail", CreateRailingToprailOS (segment.defToprail));
    os.Add ("rail", CreateRailingRailOS (segment.defDefaultRail));
    os.Add ("additionalRails", CreateRailingRailOS (segment.defRails));
    return os;
}

static GS::ObjectState CreateRailingNodeOS (const API_RailingNodeType& node)
{
    GS::ObjectState os;
    os.Add ("visible", node.visible);
    os.Add ("unifyPatterns", node.unifyPatterns);
    os.Add ("post", CreateRailingPostOS (node.defPost));
    os.Add ("visiblePostNum", static_cast<Int32> (node.visiblePostNum));
    os.Add ("postOffset", node.postOffset);
    os.Add ("elevation", node.elevation);
    os.Add ("nRailConnections", static_cast<Int32> (node.nRailConnections));
    os.Add ("nRailEnds", static_cast<Int32> (node.nRailEnds));
    return os;
}

static GS::ObjectState CreateRailingTypeOS (const API_RailingType& railing)
{
    GS::ObjectState os;
    os.Add ("bottomOffset", railing.bottomOffset);
    os.Add ("nVertices", static_cast<Int32> (railing.nVertices));
    os.Add ("nNodes", static_cast<Int32> (railing.nNodes));
    os.Add ("nSegments", static_cast<Int32> (railing.nSegments));
    os.Add ("node", CreateRailingNodeOS (railing.defNode));
    os.Add ("segment", CreateRailingSegmentOS (railing.defSegment));
    return os;
}

// The railing memo arrays: without `readArrays` only whether each pointer is set (nothing is
// dereferenced); with it the number of items (BMGetPtrSize, as for an element memo) and the rails,
// handrails, panels, baluster sets and patterns themselves, each read only below that number.
static GS::ObjectState CreateRailingMemoOS (const API_ElementMemo& memo, bool readArrays)
{
    GS::ObjectState os;
    GS::ObjectState arrays;
    const auto add = [&] (const char* name, const void* ptr, UInt32 itemSize) {
        if (!readArrays || ptr == nullptr) {
            arrays.Add (name, ptr == nullptr ? GS::UniString ("null") : GS::UniString ("set"));
            return;
        }
        arrays.Add (name, static_cast<Int32> (BMGetPtrSize (reinterpret_cast<GSPtr> (const_cast<void*> (ptr))) / itemSize));
    };
    add ("railingNodes", memo.railingNodes, sizeof (API_RailingNodeType));
    add ("railingSegments", memo.railingSegments, sizeof (API_RailingSegmentType));
    add ("railingPosts", memo.railingPosts, sizeof (API_RailingPostType));
    add ("railingRailEnds", memo.railingRailEnds, sizeof (API_RailingRailEndType));
    add ("railingRailConnections", memo.railingRailConnections, sizeof (API_RailingRailConnectionType));
    add ("railingHandrailEnds", memo.railingHandrailEnds, sizeof (API_RailingRailEndType));
    add ("railingHandrailConnections", memo.railingHandrailConnections, sizeof (API_RailingRailConnectionType));
    add ("railingToprailEnds", memo.railingToprailEnds, sizeof (API_RailingRailEndType));
    add ("railingToprailConnections", memo.railingToprailConnections, sizeof (API_RailingRailConnectionType));
    add ("railingRails", memo.railingRails, sizeof (API_RailingRailType));
    add ("railingToprails", memo.railingToprails, sizeof (API_RailingToprailType));
    add ("railingHandrails", memo.railingHandrails, sizeof (API_RailingHandrailType));
    add ("railingPatterns", memo.railingPatterns, sizeof (API_RailingPatternType));
    add ("railingInnerPosts", memo.railingInnerPosts, sizeof (API_RailingInnerPostType));
    add ("railingPanels", memo.railingPanels, sizeof (API_RailingPanelType));
    add ("railingBalusterSets", memo.railingBalusterSets, sizeof (API_RailingBalusterSetType));
    add ("railingBalusters", memo.railingBalusters, sizeof (API_RailingBalusterType));
    os.Add (readArrays ? "counts" : "pointers", arrays);
    os.Add ("hasParams", memo.params != nullptr);
    if (!readArrays) {
        return os;
    }

    const auto& rails = os.AddList<GS::ObjectState> ("rails");
    for (UInt32 i = 0; memo.railingRails != nullptr && i < GetRailingSubelementCount (memo.railingRails); ++i) {
        rails (CreateRailingRailOS (memo.railingRails[i]));
    }
    const auto& handrails = os.AddList<GS::ObjectState> ("handrails");
    for (UInt32 i = 0; memo.railingHandrails != nullptr && i < GetRailingSubelementCount (memo.railingHandrails); ++i) {
        handrails (CreateRailingHandrailOS (memo.railingHandrails[i]));
    }
    const auto& panels = os.AddList<GS::ObjectState> ("panels");
    for (UInt32 i = 0; memo.railingPanels != nullptr && i < GetRailingSubelementCount (memo.railingPanels); ++i) {
        panels (CreateRailingPanelOS (memo.railingPanels[i]));
    }
    const auto& balusterSets = os.AddList<GS::ObjectState> ("balusterSets");
    for (UInt32 i = 0; memo.railingBalusterSets != nullptr && i < GetRailingSubelementCount (memo.railingBalusterSets); ++i) {
        balusterSets (CreateRailingBalusterSetOS (memo.railingBalusterSets[i]));
    }
    const auto& patterns = os.AddList<GS::ObjectState> ("patterns");
    for (UInt32 i = 0; memo.railingPatterns != nullptr && i < GetRailingSubelementCount (memo.railingPatterns); ++i) {
        patterns (CreateRailingPatternOS (memo.railingPatterns[i]));
    }
    return os;
}

static const char* GetRailingAddParTypeName (API_AddParID typeID)
{
    switch (typeID) {
        case APIParT_Integer:           return "Integer";
        case APIParT_Length:            return "Length";
        case APIParT_Angle:             return "Angle";
        case APIParT_RealNum:           return "RealNumber";
        case APIParT_LightSw:           return "LightSwitch";
        case APIParT_ColRGB:            return "RGBColor";
        case APIParT_Intens:            return "Intensity";
        case APIParT_LineTyp:           return "LineType";
        case APIParT_Mater:             return "Material";
        case APIParT_FillPat:           return "FillPattern";
        case APIParT_PenCol:            return "PenColor";
        case APIParT_CString:           return "String";
        case APIParT_Boolean:           return "Boolean";
        case APIParT_Separator:         return "Separator";
        case APIParT_Title:             return "Title";
        case APIParT_BuildingMaterial:  return "BuildingMaterial";
        case APIParT_Profile:           return "Profile";
        case APIParT_Dictionary:        return "Dictionary";
        default:                        return "Unknown";
    }
}

static UInt32 GetAddParCount (API_AddParType** params)
{
    return params == nullptr ? 0 : static_cast<UInt32> (BMGetHandleSize (reinterpret_cast<GSHandle> (params)) / sizeof (API_AddParType));
}

static const API_AddParType* FindRailingAddPar (API_AddParType** params, const GS::String& name)
{
    const UInt32 n = GetAddParCount (params);
    for (UInt32 i = 0; i < n; ++i) {
        const API_AddParType& param = (*params)[i];
        if (param.typeID != APIParT_Separator && CHCompareCStrings (param.name, name.ToCStr ()) == 0) {
            return &param;
        }
    }
    return nullptr;
}

static void AddRailingAddParValue (GS::ObjectState& os, const API_AddParType& param)
{
    if (param.typeMod != API_ParSimple) {
        os.Add ("array", GS::ObjectState ("dim1", static_cast<Int32> (param.dim1), "dim2", static_cast<Int32> (param.dim2)));
        return;
    }
    switch (param.typeID) {
        case APIParT_CString:
        case APIParT_Title:
            os.Add ("value", GS::UniString (param.value.uStr));
            break;
        case APIParT_Boolean:
            os.Add ("value", param.value.real != 0.0);
            break;
        case APIParT_Separator:
        case APIParT_Dictionary:
            break;
        default:
            os.Add ("value", param.value.real);
            break;
    }
}

// The GDL parameters of a subelement default: their number, and with `withValues` the name, type,
// description and value of each.
static GS::ObjectState CreateRailingAddParsOS (API_AddParType** params, bool withValues)
{
    GS::ObjectState os;
    const UInt32 n = GetAddParCount (params);
    os.Add ("count", static_cast<Int32> (n));
    if (withValues && n > 0) {
        const auto& list = os.AddList<GS::ObjectState> ("parameters");
        for (UInt32 i = 0; i < n; ++i) {
            const API_AddParType& param = (*params)[i];
            if (param.typeID == APIParT_Separator) {
                continue;
            }
            GS::ObjectState item;
            item.Add ("name", GS::UniString (param.name));
            item.Add ("type", GS::UniString (GetRailingAddParTypeName (param.typeID)));
            item.Add ("description", GS::UniString (param.uDescname));
            AddRailingAddParValue (item, param);
            list (item);
        }
    }
    return os;
}

static GS::ObjectState CreateRailingSubElementOS (const API_SubElement& subElement, bool withValues)
{
    GS::ObjectState os;
    const GS::Optional<RailingSubElementKind> kind = FindRailingSubElementKind (subElement);
    os.Add ("kind", GS::UniString (kind.HasValue () ? kind->name : "Unknown"));
    os.Add ("subType", GS::UniString::Printf ("0x%llx", static_cast<unsigned long long> (subElement.subType)));
    os.Add ("subIndex", static_cast<Int32> (subElement.subIndex));
    os.Add ("subSubIndex", static_cast<Int32> (subElement.subSubIndex));
    os.Add ("subElemFlags", static_cast<Int32> (subElement.subElemFlags));
    const API_ElemTypeID typeId = GetElemTypeId (subElement.subElem.header);
    os.Add ("elementType", GetElementTypeNonLocalizedName (typeId));
    switch (typeId) {
        case API_RailingRailID:         os.Add ("details", CreateRailingRailOS (subElement.subElem.railingRail)); break;
        case API_RailingHandrailID:     os.Add ("details", CreateRailingHandrailOS (subElement.subElem.railingHandrail)); break;
        case API_RailingToprailID:      os.Add ("details", CreateRailingToprailOS (subElement.subElem.railingToprail)); break;
        case API_RailingPanelID:        os.Add ("details", CreateRailingPanelOS (subElement.subElem.railingPanel)); break;
        case API_RailingBalusterSetID:  os.Add ("details", CreateRailingBalusterSetOS (subElement.subElem.railingBalusterSet)); break;
        case API_RailingBalusterID:     os.Add ("details", GS::ObjectState ("symbol", CreateRailingSymbolOS (subElement.subElem.railingBaluster.symbID))); break;
        case API_RailingInnerPostID:    os.Add ("details", CreateRailingInnerPostOS (subElement.subElem.railingInnerPost)); break;
        case API_RailingPostID:         os.Add ("details", CreateRailingPostOS (subElement.subElem.railingPost)); break;
        case API_RailingPatternID:      os.Add ("details", CreateRailingPatternOS (subElement.subElem.railingPattern)); break;
        case API_RailingSegmentID:      os.Add ("details", CreateRailingSegmentOS (subElement.subElem.railingSegment)); break;
        case API_RailingNodeID:         os.Add ("details", CreateRailingNodeOS (subElement.subElem.railingNode)); break;
        default: break;
    }
    os.Add ("gdlParameters", CreateRailingAddParsOS (subElement.memo.params, withValues));
    return os;
}

// ---------------------------------------------------------------------------------------------
// GetRailingSystemDefaults
// ---------------------------------------------------------------------------------------------

GetRailingSystemDefaultsCommand::GetRailingSystemDefaultsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String GetRailingSystemDefaultsCommand::GetName () const
{
    return "GetRailingSystemDefaults";
}

GS::Optional<GS::UniString> GetRailingSystemDefaultsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "description": "Every step beyond the plain ACAPI_Element_GetDefaults read (the one the API example Do_CreateRailing uses) is opt-in, so the probe can be run step by step: the first version, which did all of them, crashed Archicad 29.",
        "properties": {
            "readMemoArrays": {
                "type": "boolean",
                "description": "Count the items of the railing memo arrays of the defaults (BMGetPtrSize) and list the rails, handrails, panels, baluster sets and patterns in them. The default is false: only whether each array pointer is set."
            },
            "resolveLibraryPartNames": {
                "type": "boolean",
                "description": "Look up the library part name of every subelement symbol (ACAPI_LibraryPart_Search by unique id). The default is false: only the symbol guids."
            },
            "useExt": {
                "type": "boolean",
                "description": "Also read the defaults with ACAPI_Element_GetDefaultsExt (Railing, memo, no subelements), which the API does not document for the Railing. The default is false."
            },
            "probeSubElements": {
                "type": "boolean",
                "description": "Ask ACAPI_Element_GetDefaultsExt for Railing subelement defaults one by one (one API_SubElement per call, its element type in the header). Not documented for the Railing. The default is false."
            },
            "subElementKinds": {
                "type": "array",
                "items": { "type": "string" },
                "description": "With probeSubElements: only these kinds (Node, Segment, Post, InnerPost, Rail, AdditionalRail, Handrail, AdditionalHandrail, Toprail, Panel, Pattern, BalusterSet, Baluster, RailEnd, HandrailEnd, ToprailEnd, RailConnection, HandrailConnection, ToprailConnection, Finish). Without it all kinds."
            },
            "retryWithoutType": {
                "type": "boolean",
                "description": "With probeSubElements: when a call fails, repeat it with an empty subelement header. The default is false."
            },
            "includeParameters": {
                "type": "boolean",
                "description": "List the GDL parameters (name, type, description, value) of every subelement default read. The default is false (only their number)."
            },
            "favoriteName": {
                "type": "string",
                "description": "Optional name of a Railing Favorite to read (ACAPI_Favorite_Get with its memo)."
            },
            "favoriteSubElements": {
                "type": "boolean",
                "description": "With favoriteName: also ask ACAPI_Favorite_Get for the Favorite's subElements. The default is false."
            }
        },
        "additionalProperties": false
    })";
}

GS::Optional<GS::UniString> GetRailingSystemDefaultsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "description": "The Railing tool defaults as the API gives them. A diagnostic command: the structure follows the API structures (API_RailingType, API_ElementMemo, API_SubElement) and may grow.",
        "properties": {
            "steps": { "type": "array", "items": { "type": "string" }, "description": "The steps that ran, in order." },
            "getDefaults": { "type": "object", "description": "ACAPI_Element_GetDefaults (Railing, memo): ok and the error code when it failed." },
            "railing": { "type": "object", "description": "API_RailingType of the defaults (ACAPI_Element_GetDefaults): node and segment templates with the symbol of each subelement." },
            "memo": { "type": "object", "description": "The railing memo arrays of ACAPI_Element_GetDefaults: pointers set or (readMemoArrays) their counts and items." },
            "getDefaultsExt": { "type": "object", "description": "With useExt: ACAPI_Element_GetDefaultsExt (Railing, memo, no subelements)." },
            "railingExt": { "type": "object" },
            "memoExt": { "type": "object" },
            "subElementProbe": { "type": "array", "items": { "type": "object" }, "description": "With probeSubElements: one item per kind: kind, defaultDefault, errorWithType, errorWithoutType and the subelement default when a call worked." },
            "favorite": { "type": "object", "description": "With favoriteName: the Favorite's railing, memo and (favoriteSubElements) subElements, or its error." }
        },
        "additionalProperties": true
    })";
}

static GS::ObjectState CreateRailingCallOS (GSErrCode err)
{
    GS::ObjectState os;
    os.Add ("ok", err == NoError);
    if (err != NoError) {
        os.Add ("error", static_cast<Int32> (err));
    }
    return os;
}

GS::ObjectState GetRailingSystemDefaultsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    bool readMemoArrays = false;
    parameters.Get ("readMemoArrays", readMemoArrays);
    bool resolveNames = false;
    parameters.Get ("resolveLibraryPartNames", resolveNames);
    bool useExt = false;
    parameters.Get ("useExt", useExt);
    bool probeSubElements = false;
    parameters.Get ("probeSubElements", probeSubElements);
    GS::Array<GS::UniString> kindFilter;
    const bool hasKindFilter = parameters.Get ("subElementKinds", kindFilter);
    bool retryWithoutType = false;
    parameters.Get ("retryWithoutType", retryWithoutType);
    bool includeParameters = false;
    parameters.Get ("includeParameters", includeParameters);
    bool favoriteSubElements = false;
    parameters.Get ("favoriteSubElements", favoriteSubElements);

    sResolveRailingSymbolNames = resolveNames;
    const GS::OnExit resetNames ([] () { sResolveRailingSymbolNames = false; });

    GS::ObjectState response;
    const auto& steps = response.AddList<GS::UniString> ("steps");

    // 1. The plain read, as Do_CreateRailing of the API examples (and CreateRailings) does it.
    steps (GS::UniString ("GetDefaults"));
    API_Element basicElement = {};
    API_ElementMemo basicMemo = {};
    const GS::OnExit basicGuard ([&basicMemo] () { ACAPI_DisposeElemMemoHdls (&basicMemo); });
    SetElemHeadType (basicElement.header, API_RailingID);
    const GSErrCode basicErr = ACAPI_Element_GetDefaults (&basicElement, &basicMemo);
    response.Add ("getDefaults", CreateRailingCallOS (basicErr));
    if (basicErr == NoError) {
        response.Add ("railing", CreateRailingTypeOS (basicElement.railing));
        response.Add ("memo", CreateRailingMemoOS (basicMemo, readMemoArrays));
    }

    // 2. Opt-in: the Ext read, which the API documents only for CW, Stair, Window/Door, markers.
    if (useExt) {
        steps (GS::UniString ("GetDefaultsExt"));
        API_Element extElement = {};
        API_ElementMemo extMemo = {};
        const GS::OnExit extGuard ([&extMemo] () { ACAPI_DisposeElemMemoHdls (&extMemo); });
        SetElemHeadType (extElement.header, API_RailingID);
        const GSErrCode extErr = ACAPI_Element_GetDefaultsExt (&extElement, &extMemo, 0, nullptr);
        response.Add ("getDefaultsExt", CreateRailingCallOS (extErr));
        if (extErr == NoError) {
            response.Add ("railingExt", CreateRailingTypeOS (extElement.railing));
            response.Add ("memoExt", CreateRailingMemoOS (extMemo, readMemoArrays));
        }
    }

    // 3. Opt-in: the subelement defaults, one kind per call.
    if (probeSubElements) {
        const auto& probe = response.AddList<GS::ObjectState> ("subElementProbe");
        for (const RailingSubElementKind& kind : GetRailingSubElementKinds ()) {
            if (hasKindFilter && !kindFilter.Contains (GS::UniString (kind.name))) {
                continue;
            }
            steps (GS::UniString ("SubElement:") + kind.name);
            API_SubElement subElement = {};
            GSErrCode withType = NoError;
            GSErrCode withoutType = NoError;
            const GSErrCode err = GetRailingSubElementDefault (kind, subElement, withType, withoutType, retryWithoutType);
            GS::ObjectState item;
            item.Add ("kind", GS::UniString (kind.name));
            item.Add ("defaultDefault", (kind.flags & APISubElemFlag_DefaultDefault) != 0);
            item.Add ("errorWithType", static_cast<Int32> (withType));
            if (withType != NoError && retryWithoutType) {
                item.Add ("errorWithoutType", static_cast<Int32> (withoutType));
            }
            if (err == NoError) {
                item.Add ("subElement", CreateRailingSubElementOS (subElement, includeParameters));
            }
            ACAPI_DisposeElemMemoHdls (&subElement.memo);
            probe (item);
        }
    }

    // 4. Optional: a Favorite, its subElements only on request.
    GS::UniString favoriteName;
    if (parameters.Get ("favoriteName", favoriteName) && !favoriteName.IsEmpty ()) {
        steps (GS::UniString (favoriteSubElements ? "FavoriteWithSubElements" : "Favorite"));
        API_Favorite favorite (favoriteName);
        favorite.memo.New ();
        if (favoriteSubElements) {
            favorite.subElements.New ();
        }
        const GSErrCode err = ACAPI_Favorite_Get (&favorite);
        GS::ObjectState favoriteOS;
        favoriteOS.Add ("name", favoriteName);
        favoriteOS.Add ("get", CreateRailingCallOS (err));
        if (err == NoError) {
            const API_ElemTypeID typeId = GetElemTypeId (favorite.element.header);
            favoriteOS.Add ("elementType", GetElementTypeNonLocalizedName (typeId));
            if (typeId == API_RailingID) {
                favoriteOS.Add ("railing", CreateRailingTypeOS (favorite.element.railing));
                favoriteOS.Add ("memo", CreateRailingMemoOS (favorite.memo.Get (), readMemoArrays));
            }
            if (favoriteSubElements) {
                const auto& subList = favoriteOS.AddList<GS::ObjectState> ("subElements");
                if (favorite.subElements.HasValue ()) {
                    for (const API_SubElement& subElement : favorite.subElements.Get ()) {
                        subList (CreateRailingSubElementOS (subElement, includeParameters));
                    }
                }
            }
        }
        ACAPI_DisposeElemMemoHdls (favorite.memo.GetPtr ());
        if (favorite.subElements.HasValue ()) {
            DisposeSubElements (favorite.subElements.Get ());
        }
        response.Add ("favorite", favoriteOS);
    }

    return response;
}

// ---------------------------------------------------------------------------------------------
// SetRailingSystemDefaults
// ---------------------------------------------------------------------------------------------

// The library part and GDL parameters asked for one kind of subelement.
struct RailingGdlRequest {
    GS::Optional<GS::UniString> libraryPartName;
    Int32 libInd = 0;
    API_Guid symbol = APINULLGuid;
    GS::Array<GS::ObjectState> parameters;

    bool HasSymbol () const { return libraryPartName.HasValue (); }
    bool HasAny () const { return libraryPartName.HasValue () || !parameters.IsEmpty (); }
};

struct RailingDefaultsRequest {
    GS::Optional<double> height;
    GS::Optional<double> postSpacing;
    GS::Optional<API_DistribTypeID> postDistribution;
    RailingGdlRequest post;
    RailingGdlRequest innerPost;
    GS::Optional<bool> toprailVisible;
    RailingGdlRequest toprail;
    GS::Optional<bool> handrailVisible;
    GS::Optional<double> handrailHeight;
    GS::Optional<double> handrailOffset;
    GS::Optional<bool> handrailBothSides;
    RailingGdlRequest handrail;
    GS::Optional<bool> railVisible;
    GS::Optional<UInt32> railCount;
    GS::Array<double> railHeights;
    GS::Optional<double> railOffset;
    RailingGdlRequest rail;
    GS::Optional<GS::UniString> infillKind;
    RailingGdlRequest panel;
    GS::Optional<double> balusterSpacing;
    RailingGdlRequest baluster;
    bool writeRailList = false;     // opt-in: write memo.railingRails into the defaults
    bool railListWritten = false;   // set by ApplyRailingDefaultsRequest
};

static GS::Optional<GS::UniString> ParseRailingGdlRequest (const GS::ObjectState& os, const GS::UniString& path, RailingGdlRequest& request)
{
    GS::UniString name;
    if (os.Get ("libraryPartName", name)) {
        Int32 libInd = 0;
        API_Guid symbol = APINULLGuid;
        const auto error = ResolveCWLibraryPart (name, libInd, symbol);
        if (error.HasValue ()) {
            return path + ".libraryPartName: " + error.Get ();
        }
        if (symbol == APINULLGuid) {
            return path + ".libraryPartName: the library part has no unique id to refer to it by.";
        }
        request.libraryPartName = name;
        request.libInd = libInd;
        request.symbol = symbol;
    }
    os.Get ("parameters", request.parameters);
    for (UIndex i = 0; i < request.parameters.GetSize (); ++i) {
        GS::UniString paramName;
        if (!request.parameters[i].Get ("name", paramName) || paramName.IsEmpty ()) {
            return path + GS::UniString::Printf (".parameters[%u]: missing name.", i);
        }
        if (!request.parameters[i].Contains ("value")) {
            return path + GS::UniString::Printf (".parameters[%u]: missing value.", i);
        }
    }
    return {};
}

static GS::Optional<GS::UniString> ParseRailingDefaultsRequest (const GS::ObjectState& parameters, RailingDefaultsRequest& request)
{
    double value = 0.0;
    bool flag = false;
    const GS::ObjectState* segment = parameters.Get ("segment");
    if (segment != nullptr && segment->Get ("height", value)) {
        if (value <= 0.0) {
            return GS::UniString ("segment.height must be positive.");
        }
        request.height = value;
    }

    const GS::ObjectState* posts = parameters.Get ("posts");
    if (posts != nullptr) {
        if (posts->Get ("spacing", value)) {
            if (value <= 0.0) {
                return GS::UniString ("posts.spacing must be positive.");
            }
            request.postSpacing = value;
        }
        GS::UniString distribution;
        if (posts->Get ("distribution", distribution)) {
            if (distribution == "FixedLength") {
                request.postDistribution = APIDT_PatternLength;
            } else if (distribution == "BestDivision") {
                request.postDistribution = APIDT_BestDivisionByLength;
            } else {
                return GS::UniString ("posts.distribution must be 'FixedLength' or 'BestDivision'.");
            }
        }
        auto error = ParseRailingGdlRequest (*posts, "posts", request.post);
        if (error.HasValue ()) {
            return error;
        }
        const GS::ObjectState* innerPosts = posts->Get ("innerPosts");
        if (innerPosts != nullptr) {
            error = ParseRailingGdlRequest (*innerPosts, "posts.innerPosts", request.innerPost);
            if (error.HasValue ()) {
                return error;
            }
        }
    }

    const GS::ObjectState* toprail = parameters.Get ("toprail");
    if (toprail != nullptr) {
        if (toprail->Get ("visible", flag)) {
            request.toprailVisible = flag;
        }
        const auto error = ParseRailingGdlRequest (*toprail, "toprail", request.toprail);
        if (error.HasValue ()) {
            return error;
        }
    }

    const GS::ObjectState* handrail = parameters.Get ("handrail");
    if (handrail != nullptr) {
        if (handrail->Get ("visible", flag)) {
            request.handrailVisible = flag;
        }
        if (handrail->Get ("height", value)) {
            if (value <= 0.0) {
                return GS::UniString ("handrail.height must be positive.");
            }
            request.handrailHeight = value;
        }
        if (handrail->Get ("horizontalOffset", value)) {
            request.handrailOffset = value;
        }
        if (handrail->Get ("bothSides", flag)) {
            request.handrailBothSides = flag;
        }
        const auto error = ParseRailingGdlRequest (*handrail, "handrail", request.handrail);
        if (error.HasValue ()) {
            return error;
        }
    }

    const GS::ObjectState* rails = parameters.Get ("rails");
    if (rails != nullptr) {
        if (rails->Get ("visible", flag)) {
            request.railVisible = flag;
        }
        if (rails->Get ("horizontalOffset", value)) {
            request.railOffset = value;
        }
        GS::Array<double> heights;
        Int32 count = -1;
        const bool hasHeights = rails->Get ("heights", heights);
        const bool hasCount = rails->Get ("count", count);
        if (hasHeights && hasCount && static_cast<Int32> (heights.GetSize ()) != count) {
            return GS::UniString ("rails.count and the number of rails.heights differ.");
        }
        if (hasHeights) {
            for (UIndex i = 0; i < heights.GetSize (); ++i) {
                if (heights[i] <= 0.0) {
                    return GS::UniString::Printf ("rails.heights[%u] must be positive.", i);
                }
            }
            request.railHeights = heights;
            request.railCount = heights.GetSize ();
        } else if (hasCount) {
            if (count < 0) {
                return GS::UniString ("rails.count must not be negative.");
            }
            // Evenly between bottom (default 0) and top (default: the handrail height, else the
            // segment height), both bounds excluded: h_i = bottom + (i + 1) * (top - bottom) / (count + 1).
            double bottom = 0.0;
            rails->Get ("bottom", bottom);
            double top = 0.0;
            if (!rails->Get ("top", top)) {
                if (request.handrailHeight.HasValue ()) {
                    top = request.handrailHeight.Get ();
                } else if (request.height.HasValue ()) {
                    top = request.height.Get ();
                } else {
                    return GS::UniString ("rails.count without rails.heights needs rails.top, handrail.height or segment.height.");
                }
            }
            if (top <= bottom) {
                return GS::UniString ("rails.top must be above rails.bottom.");
            }
            for (Int32 i = 0; i < count; ++i) {
                request.railHeights.Push (bottom + (i + 1) * (top - bottom) / (count + 1));
            }
            request.railCount = static_cast<UInt32> (count);
        }
        const auto error = ParseRailingGdlRequest (*rails, "rails", request.rail);
        if (error.HasValue ()) {
            return error;
        }
    }

    const GS::ObjectState* infill = parameters.Get ("infill");
    if (infill != nullptr) {
        GS::UniString kind;
        if (infill->Get ("kind", kind)) {
            if (kind != "panel" && kind != "balusters" && kind != "none") {
                return GS::UniString ("infill.kind must be 'panel', 'balusters' or 'none'.");
            }
            request.infillKind = kind;
        }
        const GS::ObjectState* panel = infill->Get ("panel");
        if (panel != nullptr) {
            const auto error = ParseRailingGdlRequest (*panel, "infill.panel", request.panel);
            if (error.HasValue ()) {
                return error;
            }
        }
        const GS::ObjectState* balusters = infill->Get ("balusters");
        if (balusters != nullptr) {
            if (balusters->Get ("spacing", value)) {
                if (value <= 0.0) {
                    return GS::UniString ("infill.balusters.spacing must be positive.");
                }
                request.balusterSpacing = value;
            }
            const auto error = ParseRailingGdlRequest (*balusters, "infill.balusters", request.baluster);
            if (error.HasValue ()) {
                return error;
            }
        }
    }
    return {};
}

// Writes one GDL parameter into a parameter list. Attribute parameters (material, building
// material, profile, fill, line type) take an attribute index or an attribute name.
static GS::Optional<GS::UniString> SetRailingGdlParameter (API_AddParType** params, const GS::ObjectState& item)
{
    GS::String name;
    item.Get ("name", name);
    const UInt32 n = GetAddParCount (params);
    API_AddParType* param = nullptr;
    for (UInt32 i = 0; i < n; ++i) {
        API_AddParType& candidate = (*params)[i];
        if (candidate.typeID != APIParT_Separator && CHCompareCStrings (candidate.name, name.ToCStr ()) == 0) {
            param = &candidate;
            break;
        }
    }
    if (param == nullptr) {
        return GS::UniString::Printf ("'%s' is not a parameter of the subelement's library part", name.ToCStr ());
    }
    if (param->typeMod != API_ParSimple) {
        return GS::UniString::Printf ("'%s' is an array parameter, which is not supported", name.ToCStr ());
    }

    API_AttrTypeID attributeType = API_ZombieAttrID;
    switch (param->typeID) {
        case APIParT_Mater:             attributeType = API_MaterialID; break;
        case APIParT_BuildingMaterial:  attributeType = API_BuildingMaterialID; break;
        case APIParT_Profile:           attributeType = API_ProfileID; break;
        case APIParT_FillPat:           attributeType = API_FilltypeID; break;
        case APIParT_LineTyp:           attributeType = API_LinetypeID; break;
        default: break;
    }

    double number = 0.0;
    Int32 integer = 0;
    bool flag = false;
    GS::UniString text;
    switch (param->typeID) {
        case APIParT_CString:
        case APIParT_Title:
            if (!item.Get ("value", text)) {
                return GS::UniString::Printf ("'%s' needs a string value", name.ToCStr ());
            }
            GS::ucscpy (param->value.uStr, text.ToUStr (0, GS::Min (text.GetLength (), static_cast<USize> (API_UAddParStrLen - 1))).Get ());
            return {};
        case APIParT_Boolean:
        case APIParT_LightSw:
            if (item.Get ("value", flag)) {
                param->value.real = flag ? 1.0 : 0.0;
                return {};
            }
            if (item.Get ("value", integer)) {
                param->value.real = integer != 0 ? 1.0 : 0.0;
                return {};
            }
            return GS::UniString::Printf ("'%s' needs a boolean value", name.ToCStr ());
        case APIParT_Dictionary:
        case APIParT_Separator:
            return GS::UniString::Printf ("the type of '%s' is not supported", name.ToCStr ());
        default:
            break;
    }

    if (attributeType != API_ZombieAttrID && item.Get ("value", text)) {
        API_Attribute attribute = {};
        attribute.header.typeID = attributeType;
        attribute.header.uniStringNamePtr = &text;
        if (ACAPI_Attribute_Get (&attribute) != NoError) {
            return GS::UniString::Printf ("no attribute named '%s' for '%s'", text.ToCStr ().Get (), name.ToCStr ());
        }
        param->value.real = GetAttributeIndex (attribute.header.index);
        return {};
    }
    if (item.Get ("value", number)) {
        param->value.real = number;
        return {};
    }
    if (item.Get ("value", integer)) {
        param->value.real = integer;
        return {};
    }
    return GS::UniString::Printf ("'%s' needs a number%s", name.ToCStr (), attributeType != API_ZombieAttrID ? " or an attribute name" : "");
}

// Replaces the parameter list of a subelement default with the defaults of a new library part.
static GSErrCode LoadRailingLibPartParams (Int32 libInd, API_AddParType**& params)
{
    double a = 0.0;
    double b = 0.0;
    Int32 addParNum = 0;
    API_AddParType** addPars = nullptr;
    const GSErrCode err = ACAPI_LibraryPart_GetParams (libInd, &a, &b, &addParNum, &addPars);
    if (err != NoError || addPars == nullptr) {
        return err != NoError ? err : APIERR_GENERAL;
    }
    if (params != nullptr) {
        ACAPI_DisposeAddParHdl (&params);
    }
    params = addPars;
    return NoError;
}

// A field the command asked for, and what became of it.
struct RailingFieldResult {
    GS::Array<GS::UniString> kept;
    GS::Array<GS::ObjectState> notKept;
    GS::Array<GS::ObjectState> unverified;

    void Report (const GS::UniString& field, bool isKept, const GS::UniString& reason)
    {
        if (isKept) {
            kept.Push (field);
        } else {
            notKept.Push (GS::ObjectState ("field", field, "reason", reason));
        }
    }
    void Unverified (const GS::UniString& field, const GS::UniString& reason)
    {
        unverified.Push (GS::ObjectState ("field", field, "reason", reason));
    }
};

// The subelement default of a kind in `subElements`, or nullptr.
static API_SubElement* FindRailingSubElement (GS::Array<API_SubElement>& subElements, const char* kindName)
{
    for (API_SubElement& subElement : subElements) {
        const GS::Optional<RailingSubElementKind> kind = FindRailingSubElementKind (subElement);
        if (kind.HasValue () && CHCompareCStrings (kind->name, kindName) == 0) {
            return &subElement;
        }
    }
    return nullptr;
}

// Applies the library part and parameters of `request` to the subelement default of a kind (and
// its symbol to `symbID`, the field of the Railing defaults that names the same library part).
// Parameter errors are collected in `errors` as {field, reason}.
static void ApplyRailingGdlRequest (const RailingGdlRequest& request, const GS::UniString& field, const char* kindName,
                                    GS::Array<API_SubElement>& subElements, API_Guid& symbID, API_Guid* subSymbID,
                                    GS::Array<GS::ObjectState>& errors)
{
    if (request.HasSymbol ()) {
        symbID = request.symbol;
    }
    API_SubElement* subElement = FindRailingSubElement (subElements, kindName);
    if (subElement == nullptr) {
        if (!request.parameters.IsEmpty ()) {
            errors.Push (GS::ObjectState ("field", GS::UniString (field + ".parameters"),
                "reason", GS::UniString::Printf ("no '%s' subelement default was read (needs experimental.useExt and experimental.subElements: ACAPI_Element_GetDefaultsExt with APISubElement_Railing*), where the GDL parameters of the Railing defaults live", kindName)));
        }
        return;
    }
    if (request.HasSymbol ()) {
        if (subSymbID != nullptr) {
            *subSymbID = request.symbol;
        }
        const GSErrCode err = LoadRailingLibPartParams (request.libInd, subElement->memo.params);
        if (err != NoError) {
            errors.Push (GS::ObjectState ("field", GS::UniString (field + ".libraryPartName"),
                "reason", GS::UniString::Printf ("ACAPI_LibraryPart_GetParams returned error %d, the parameters of the old library part are kept", static_cast<int> (err))));
        }
    }
    for (const GS::ObjectState& item : request.parameters) {
        GS::UniString paramName;
        item.Get ("name", paramName);
        if (subElement->memo.params == nullptr) {
            errors.Push (GS::ObjectState ("field", GS::UniString (field + ".parameters." + paramName), "reason", GS::UniString ("the subelement default has no GDL parameters (memo.params)")));
            continue;
        }
        const auto error = SetRailingGdlParameter (subElement->memo.params, item);
        if (error.HasValue ()) {
            errors.Push (GS::ObjectState ("field", GS::UniString (field + ".parameters." + paramName), "reason", error.Get ()));
        }
    }
}

static void ApplyRailingHandrailRequestTo (API_RailingHandrailType& handrail, const RailingDefaultsRequest& request)
{
    if (request.handrailVisible.HasValue ()) {
        handrail.visible = request.handrailVisible.Get ();
    }
    if (request.handrailHeight.HasValue ()) {
        handrail.height = request.handrailHeight.Get ();
    }
    if (request.handrailOffset.HasValue ()) {
        handrail.horizontalOffset = request.handrailOffset.Get ();
    }
    if (request.handrailBothSides.HasValue ()) {
        handrail.doubleHandrail = request.handrailBothSides.Get ();
    }
    if (request.handrail.HasSymbol ()) {
        handrail.symbID = request.handrail.symbol;
    }
}

static void ApplyRailingRailRequestTo (API_RailingRailType& rail, const RailingDefaultsRequest& request, GS::Optional<double> height)
{
    if (request.railCount.HasValue ()) {
        rail.visible = request.railCount.Get () > 0;
    }
    if (request.railVisible.HasValue ()) {
        rail.visible = request.railVisible.Get ();
    }
    if (height.HasValue ()) {
        rail.height = height.Get ();
        rail.relative = false;
    }
    if (request.railOffset.HasValue ()) {
        rail.horizontalOffset = request.railOffset.Get ();
    }
    if (request.rail.HasSymbol ()) {
        rail.symbID = request.rail.symbol;
    }
}

// Applies the request to the pattern template (posts spacing, infill, baluster spacing, symbols).
static void ApplyRailingPatternRequestTo (API_RailingPatternType& pattern, const RailingDefaultsRequest& request)
{
    if (request.postSpacing.HasValue () || request.postDistribution.HasValue ()) {
        RailingDetailsRequest details;
        details.postSpacing = request.postSpacing;
        details.postDistribution = request.postDistribution;
        pattern.distribution.type = GetRailingPostDistribution (details, pattern.distribution.type);
        if (request.postSpacing.HasValue ()) {
            pattern.distribution.length = request.postSpacing.Get ();
        }
    }
    if (request.infillKind.HasValue ()) {
        const GS::UniString& kind = request.infillKind.Get ();
        pattern.defPanel.visible = kind == "panel";
        pattern.nPanels = kind == "panel" ? GS::Max<UInt32> (pattern.nPanels, 1) : 0;
        pattern.nBalusterSets = kind == "balusters" ? GS::Max<UInt32> (pattern.nBalusterSets, 1) : 0;
    }
    if (request.balusterSpacing.HasValue ()) {
        pattern.defBalusterSet.distribution.length = request.balusterSpacing.Get ();
        if (pattern.defBalusterSet.distribution.type == APIDT_Divisions) {
            pattern.defBalusterSet.distribution.type = APIDT_BestDivisionByLength;
        }
    }
    if (request.panel.HasSymbol ()) {
        pattern.defPanel.symbID = request.panel.symbol;
    }
    if (request.baluster.HasSymbol ()) {
        pattern.defBalusterSet.defBaluster.symbID = request.baluster.symbol;
    }
    if (request.innerPost.HasSymbol ()) {
        pattern.defInnerPost.symbID = request.innerPost.symbol;
    }
}

// Applies the whole request to the Railing defaults (element), their memo (the rail list) and
// their subelement defaults. The element-level templates and the matching subelement defaults
// get the same values, because it is not documented which of them Archicad builds a new railing from.
static void ApplyRailingDefaultsRequest (RailingDefaultsRequest& request, API_Element& element, API_ElementMemo& memo,
                                         GS::Array<API_SubElement>& subElements, GS::Array<GS::ObjectState>& errors)
{
    API_RailingSegmentType& segment = element.railing.defSegment;
    if (request.height.HasValue ()) {
        segment.height = request.height.Get ();
    }
    ApplyRailingPatternRequestTo (segment.defPattern, request);
    if (request.toprailVisible.HasValue ()) {
        segment.defToprail.visible = request.toprailVisible.Get ();
    }
    if (request.toprail.HasSymbol ()) {
        segment.defToprail.symbID = request.toprail.symbol;
    }
    ApplyRailingHandrailRequestTo (segment.defDefaultHandrail, request);
    ApplyRailingHandrailRequestTo (segment.defHandrails, request);

    GS::Optional<double> firstHeight;
    GS::Optional<double> secondHeight;
    if (!request.railHeights.IsEmpty ()) {
        firstHeight = request.railHeights[0];
        secondHeight = request.railHeights.GetSize () > 1 ? request.railHeights[1] : request.railHeights[0];
    }
    ApplyRailingRailRequestTo (segment.defDefaultRail, request, firstHeight);
    ApplyRailingRailRequestTo (segment.defRails, request, secondHeight);

    // The rail list: one rail per height, from the template of the added rails - only when the
    // defaults read have a rail list (memo.railingRails); one is never invented, because it is
    // not documented that ChangeDefaultsExt takes one.
    if (request.railCount.HasValue () && (!request.writeRailList || memo.railingRails == nullptr)) {
        errors.Push (GS::ObjectState ("field", GS::UniString ("rails.count"), "reason",
            GS::UniString (!request.writeRailList
                ? "the rail list is written only with experimental.writeRailList; API_RailingSegmentType has no number of rails, "
                  "only the default rail (defDefaultRail: heights[0]) and the template of added rails (defRails: heights[1]) were written"
                : "the Railing defaults have no rail list to write the rails into (memo.railingRails is empty); "
                  "only the default rail (defDefaultRail: heights[0]) and the template of added rails (defRails: heights[1]) were written")));
    }
    if (request.railCount.HasValue () && request.writeRailList && memo.railingRails != nullptr) {
        request.railListWritten = true;
        GS::Array<API_RailingRailType> rails;
        for (UIndex i = 0; i < request.railHeights.GetSize (); ++i) {
            API_RailingRailType rail = i == 0 ? segment.defDefaultRail : segment.defRails;
            rail.visible = request.railVisible.HasValue () ? request.railVisible.Get () : true;
            rail.relative = false;
            rail.height = request.railHeights[i];
            rails.Push (rail);
        }
        SetCWClassArray (memo.railingRails, rails);
    }

    // The subelement defaults: the same values, plus the GDL parameters.
    API_SubElement* sub = FindRailingSubElement (subElements, "Segment");
    if (sub != nullptr && request.height.HasValue ()) {
        sub->subElem.railingSegment.height = request.height.Get ();
    }
    sub = FindRailingSubElement (subElements, "Pattern");
    if (sub != nullptr) {
        ApplyRailingPatternRequestTo (sub->subElem.railingPattern, request);
    }
    sub = FindRailingSubElement (subElements, "Toprail");
    if (sub != nullptr && request.toprailVisible.HasValue ()) {
        sub->subElem.railingToprail.visible = request.toprailVisible.Get ();
    }
    for (const char* kindName : { "Handrail", "AdditionalHandrail" }) {
        sub = FindRailingSubElement (subElements, kindName);
        if (sub != nullptr) {
            ApplyRailingHandrailRequestTo (sub->subElem.railingHandrail, request);
        }
    }
    sub = FindRailingSubElement (subElements, "Rail");
    if (sub != nullptr) {
        ApplyRailingRailRequestTo (sub->subElem.railingRail, request, firstHeight);
    }
    sub = FindRailingSubElement (subElements, "AdditionalRail");
    if (sub != nullptr) {
        ApplyRailingRailRequestTo (sub->subElem.railingRail, request, secondHeight);
    }
    sub = FindRailingSubElement (subElements, "Panel");
    if (sub != nullptr && request.infillKind.HasValue ()) {
        sub->subElem.railingPanel.visible = request.infillKind.Get () == "panel";
    }
    sub = FindRailingSubElement (subElements, "BalusterSet");
    if (sub != nullptr && request.balusterSpacing.HasValue ()) {
        sub->subElem.railingBalusterSet.distribution.length = request.balusterSpacing.Get ();
        if (sub->subElem.railingBalusterSet.distribution.type == APIDT_Divisions) {
            sub->subElem.railingBalusterSet.distribution.type = APIDT_BestDivisionByLength;
        }
    }

    const auto subSymbol = [&] (const char* kindName, API_ElemTypeID typeId) -> API_Guid* {
        API_SubElement* found = FindRailingSubElement (subElements, kindName);
        if (found == nullptr) {
            return nullptr;
        }
        switch (typeId) {
            case API_RailingPostID:         return &found->subElem.railingPost.symbID;
            case API_RailingInnerPostID:    return &found->subElem.railingInnerPost.symbID;
            case API_RailingToprailID:      return &found->subElem.railingToprail.symbID;
            case API_RailingHandrailID:     return &found->subElem.railingHandrail.symbID;
            case API_RailingRailID:         return &found->subElem.railingRail.symbID;
            case API_RailingPanelID:        return &found->subElem.railingPanel.symbID;
            case API_RailingBalusterID:     return &found->subElem.railingBaluster.symbID;
            default:                        return nullptr;
        }
    };
    ApplyRailingGdlRequest (request.post, "posts", "Post", subElements, element.railing.defNode.defPost.symbID, subSymbol ("Post", API_RailingPostID), errors);
    ApplyRailingGdlRequest (request.innerPost, "posts.innerPosts", "InnerPost", subElements, segment.defPattern.defInnerPost.symbID, subSymbol ("InnerPost", API_RailingInnerPostID), errors);
    ApplyRailingGdlRequest (request.toprail, "toprail", "Toprail", subElements, segment.defToprail.symbID, subSymbol ("Toprail", API_RailingToprailID), errors);
    ApplyRailingGdlRequest (request.handrail, "handrail", "Handrail", subElements, segment.defDefaultHandrail.symbID, subSymbol ("Handrail", API_RailingHandrailID), errors);
    if (request.handrail.HasAny ()) {
        GS::Array<GS::ObjectState> ignored;
        ApplyRailingGdlRequest (request.handrail, "handrail", "AdditionalHandrail", subElements, segment.defHandrails.symbID, subSymbol ("AdditionalHandrail", API_RailingHandrailID), ignored);
    }
    ApplyRailingGdlRequest (request.rail, "rails", "Rail", subElements, segment.defDefaultRail.symbID, subSymbol ("Rail", API_RailingRailID), errors);
    if (request.rail.HasAny ()) {
        GS::Array<GS::ObjectState> ignored;
        ApplyRailingGdlRequest (request.rail, "rails", "AdditionalRail", subElements, segment.defRails.symbID, subSymbol ("AdditionalRail", API_RailingRailID), ignored);
    }
    ApplyRailingGdlRequest (request.panel, "infill.panel", "Panel", subElements, segment.defPattern.defPanel.symbID, subSymbol ("Panel", API_RailingPanelID), errors);
    ApplyRailingGdlRequest (request.baluster, "infill.balusters", "Baluster", subElements, segment.defPattern.defBalusterSet.defBaluster.symbID, subSymbol ("Baluster", API_RailingBalusterID), errors);
}

static bool IsSameRailingValue (double a, double b)
{
    return std::abs (a - b) <= RailingDefaultsEps;
}

// Compares the GDL parameters asked for with the subelement default read back.
static void CheckRailingGdlRequest (const RailingGdlRequest& request, const GS::UniString& field, const char* kindName,
                                    GS::Array<API_SubElement>& readBack, const API_Guid& symbID, RailingFieldResult& result)
{
    if (request.HasSymbol ()) {
        result.Report (field + ".libraryPartName", symbID == request.symbol,
            GS::UniString::Printf ("the defaults name library part %T", APIGuidToString (symbID).ToPrintf ()));
    }
    if (request.parameters.IsEmpty ()) {
        return;
    }
    API_SubElement* subElement = FindRailingSubElement (readBack, kindName);
    for (const GS::ObjectState& item : request.parameters) {
        GS::UniString paramName;
        item.Get ("name", paramName);
        const GS::UniString paramField = field + ".parameters." + paramName;
        if (subElement == nullptr || subElement->memo.params == nullptr) {
            result.Unverified (paramField, GS::UniString::Printf ("Archicad gives no '%s' subelement default with GDL parameters to read it back from", kindName));
            continue;
        }
        const API_AddParType* param = FindRailingAddPar (subElement->memo.params, GS::String (paramName.ToCStr ().Get ()));
        if (param == nullptr) {
            result.Report (paramField, false, "the parameter is not in the subelement default read back");
            continue;
        }
        // Compare by writing the asked value into a copy of the parameter.
        API_AddParType** probe = reinterpret_cast<API_AddParType**> (BMAllocateHandle (sizeof (API_AddParType), ALLOCATE_CLEAR, 0));
        (*probe)[0] = *param;
        const auto error = SetRailingGdlParameter (probe, item);
        bool same = false;
        if (!error.HasValue ()) {
            const API_AddParType& asked = (*probe)[0];
            same = (param->typeID == APIParT_CString || param->typeID == APIParT_Title)
                ? GS::UniString (asked.value.uStr) == GS::UniString (param->value.uStr)
                : IsSameRailingValue (asked.value.real, param->value.real);
        }
        BMKillHandle (reinterpret_cast<GSHandle*> (&probe));
        result.Report (paramField, same, error.HasValue () ? error.Get () : GS::UniString ("the subelement default read back has another value"));
    }
}

// Reads the defaults back and reports per asked field whether Archicad kept it.
static void CheckRailingDefaultsRequest (const RailingDefaultsRequest& request, const API_Element& element, const API_ElementMemo& memo,
                                         GS::Array<API_SubElement>& subElements, RailingFieldResult& result)
{
    const API_RailingSegmentType& segment = element.railing.defSegment;
    const API_RailingPatternType& pattern = segment.defPattern;
    if (request.height.HasValue ()) {
        result.Report ("segment.height", IsSameRailingValue (segment.height, request.height.Get ()),
            GS::UniString::Printf ("defSegment.height is %.4f", segment.height));
    }
    if (request.postSpacing.HasValue ()) {
        result.Report ("posts.spacing", IsSameRailingValue (pattern.distribution.length, request.postSpacing.Get ()),
            GS::UniString::Printf ("defSegment.defPattern.distribution.length is %.4f", pattern.distribution.length));
    }
    if (request.postDistribution.HasValue ()) {
        result.Report ("posts.distribution", pattern.distribution.type == request.postDistribution.Get (),
            GS::UniString ("defSegment.defPattern.distribution.type is ") + GetRailingDistributionName (pattern.distribution.type));
    }
    if (request.toprailVisible.HasValue ()) {
        result.Report ("toprail.visible", segment.defToprail.visible == request.toprailVisible.Get (), "defSegment.defToprail.visible differs");
    }
    if (request.handrailVisible.HasValue ()) {
        result.Report ("handrail.visible", segment.defDefaultHandrail.visible == request.handrailVisible.Get (), "defSegment.defDefaultHandrail.visible differs");
    }
    if (request.handrailHeight.HasValue ()) {
        result.Report ("handrail.height", IsSameRailingValue (segment.defDefaultHandrail.height, request.handrailHeight.Get ()),
            GS::UniString::Printf ("defSegment.defDefaultHandrail.height is %.4f", segment.defDefaultHandrail.height));
    }
    if (request.handrailOffset.HasValue ()) {
        result.Report ("handrail.horizontalOffset", IsSameRailingValue (segment.defDefaultHandrail.horizontalOffset, request.handrailOffset.Get ()),
            GS::UniString::Printf ("defSegment.defDefaultHandrail.horizontalOffset is %.4f", segment.defDefaultHandrail.horizontalOffset));
    }
    if (request.handrailBothSides.HasValue ()) {
        result.Report ("handrail.bothSides", segment.defDefaultHandrail.doubleHandrail == request.handrailBothSides.Get (), "defSegment.defDefaultHandrail.doubleHandrail differs");
    }
    if (request.railVisible.HasValue ()) {
        result.Report ("rails.visible", segment.defDefaultRail.visible == request.railVisible.Get (), "defSegment.defDefaultRail.visible differs");
    }
    if (request.railOffset.HasValue ()) {
        result.Report ("rails.horizontalOffset", IsSameRailingValue (segment.defDefaultRail.horizontalOffset, request.railOffset.Get ()),
            GS::UniString::Printf ("defSegment.defDefaultRail.horizontalOffset is %.4f", segment.defDefaultRail.horizontalOffset));
    }
    if (request.railCount.HasValue ()) {
        const UInt32 nRails = GetRailingSubelementCount (memo.railingRails);
        if (nRails == 0) {
            // Only the two templates can be compared then.
            const bool firstKept = request.railHeights.IsEmpty () || IsSameRailingValue (segment.defDefaultRail.height, request.railHeights[0]);
            result.Report ("rails.heights[0]", firstKept, GS::UniString::Printf ("defSegment.defDefaultRail.height is %.4f", segment.defDefaultRail.height));
            if (request.railListWritten) {
                result.Report ("rails.count", false,
                    "the rail list written (memo.railingRails) is not in the defaults read back: API_RailingSegmentType "
                    "has only defDefaultRail and defRails (templates), no number of rails");
            }
        } else {
            bool same = nRails == request.railHeights.GetSize ();
            for (UInt32 i = 0; same && i < nRails; ++i) {
                same = IsSameRailingValue (memo.railingRails[i].height, request.railHeights[i]);
            }
            result.Report ("rails.heights", same, GS::UniString::Printf ("memo.railingRails read back has %u rails", nRails));
        }
    }
    if (request.infillKind.HasValue ()) {
        const GS::UniString& kind = request.infillKind.Get ();
        const bool kept = kind == "panel" ? (pattern.defPanel.visible && pattern.nPanels > 0 && pattern.nBalusterSets == 0)
                        : kind == "balusters" ? (pattern.nBalusterSets > 0 && (pattern.nPanels == 0 || !pattern.defPanel.visible))
                        : (pattern.nBalusterSets == 0 && (pattern.nPanels == 0 || !pattern.defPanel.visible));
        result.Report ("infill.kind", kept, GS::UniString::Printf ("defPattern read back: nPanels %u, defPanel.visible %s, nBalusterSets %u",
            pattern.nPanels, pattern.defPanel.visible ? "true" : "false", pattern.nBalusterSets));
    }
    if (request.balusterSpacing.HasValue ()) {
        result.Report ("infill.balusters.spacing", IsSameRailingValue (pattern.defBalusterSet.distribution.length, request.balusterSpacing.Get ()),
            GS::UniString::Printf ("defPattern.defBalusterSet.distribution.length is %.4f", pattern.defBalusterSet.distribution.length));
    }
    CheckRailingGdlRequest (request.post, "posts", "Post", subElements, element.railing.defNode.defPost.symbID, result);
    CheckRailingGdlRequest (request.innerPost, "posts.innerPosts", "InnerPost", subElements, pattern.defInnerPost.symbID, result);
    CheckRailingGdlRequest (request.toprail, "toprail", "Toprail", subElements, segment.defToprail.symbID, result);
    CheckRailingGdlRequest (request.handrail, "handrail", "Handrail", subElements, segment.defDefaultHandrail.symbID, result);
    CheckRailingGdlRequest (request.rail, "rails", "Rail", subElements, segment.defDefaultRail.symbID, result);
    CheckRailingGdlRequest (request.panel, "infill.panel", "Panel", subElements, pattern.defPanel.symbID, result);
    CheckRailingGdlRequest (request.baluster, "infill.balusters", "Baluster", subElements, pattern.defBalusterSet.defBaluster.symbID, result);
}

SetRailingSystemDefaultsCommand::SetRailingSystemDefaultsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String SetRailingSystemDefaultsCommand::GetName () const
{
    return "SetRailingSystemDefaults";
}

static const char* RailingGdlRequestProperties = R"(
                    "libraryPartName": {
                        "type": "string",
                        "description": "The library part (GDL object) of this kind of subelement, by its name in the loaded libraries. Its own default parameters replace the old ones before 'parameters' are written."
                    },
                    "parameters": {
                        "type": "array",
                        "description": "GDL parameters of the subelement default, e.g. the profile, size and surfaces of a rail or the thickness and material of a panel. The names depend on the library part; GetRailingSystemDefaults with includeParameters lists them.",
                        "items": {
                            "type": "object",
                            "properties": {
                                "name": { "type": "string", "description": "Parameter name (not the description)." },
                                "value": {
                                    "description": "Number, boolean or string. Material, building material, profile, fill and line type parameters also take the name of the attribute.",
                                    "oneOf": [ { "type": "number" }, { "type": "boolean" }, { "type": "string" } ]
                                }
                            },
                            "additionalProperties": false,
                            "required": ["name", "value"]
                        }
                    })";

GS::Optional<GS::UniString> SetRailingSystemDefaultsCommand::GetInputParametersSchema () const
{
    GS::UniString schema = R"({
        "type": "object",
        "description": "Every field is optional; only the given ones are written. The Railing defaults (API_RailingType) carry one template per kind of subelement, so a field applies to all segments and patterns of a railing created from the defaults.",
        "properties": {
            "segment": {
                "type": "object",
                "properties": {
                    "height": { "type": "number", "exclusiveMinimum": 0.0, "description": "Height of the railing segments." }
                },
                "additionalProperties": false
            },
            "posts": {
                "type": "object",
                "description": "The posts at the nodes, the length of the pattern (one set of inner posts per pattern) and the inner posts.",
                "properties": {
                    "spacing": { "type": "number", "exclusiveMinimum": 0.0, "description": "Length of the railing pattern: the distance between the posts." },
                    "distribution": { "type": "string", "enum": ["FixedLength", "BestDivision"], "description": "As in ModifyRailingDetails.postDistribution." },)";
    schema += RailingGdlRequestProperties;
    schema += R"(,
                    "innerPosts": {
                        "type": "object",
                        "description": "The posts inside the pattern.",
                        "properties": {)";
    schema += RailingGdlRequestProperties;
    schema += R"(
                        },
                        "additionalProperties": false
                    }
                },
                "additionalProperties": false
            },
            "toprail": {
                "type": "object",
                "properties": {
                    "visible": { "type": "boolean" },)";
    schema += RailingGdlRequestProperties;
    schema += R"(
                },
                "additionalProperties": false
            },
            "handrail": {
                "type": "object",
                "properties": {
                    "visible": { "type": "boolean" },
                    "height": { "type": "number", "exclusiveMinimum": 0.0 },
                    "horizontalOffset": { "type": "number" },
                    "bothSides": { "type": "boolean" },)";
    schema += RailingGdlRequestProperties;
    schema += R"(
                },
                "additionalProperties": false
            },
            "rails": {
                "type": "object",
                "description": "The horizontal rails between the bottom of the segment and the top rail.",
                "properties": {
                    "visible": { "type": "boolean" },
                    "count": { "type": "integer", "minimum": 0, "description": "Number of rails. Without heights they are spaced evenly between bottom and top, both excluded." },
                    "heights": { "type": "array", "items": { "type": "number", "exclusiveMinimum": 0.0 }, "description": "Height of each rail above the bottom of the segment (absolute, not relative)." },
                    "bottom": { "type": "number", "description": "Lower bound for count without heights. The default is 0." },
                    "top": { "type": "number", "description": "Upper bound for count without heights. The default is handrail.height, else segment.height." },
                    "horizontalOffset": { "type": "number" },)";
    schema += RailingGdlRequestProperties;
    schema += R"(
                },
                "additionalProperties": false
            },
            "infill": {
                "type": "object",
                "properties": {
                    "kind": { "type": "string", "enum": ["panel", "balusters", "none"], "description": "What fills the pattern: a panel (glass, sheet), balusters, or nothing." },
                    "panel": {
                        "type": "object",
                        "properties": {)";
    schema += RailingGdlRequestProperties;
    schema += R"(
                        },
                        "additionalProperties": false
                    },
                    "balusters": {
                        "type": "object",
                        "properties": {
                            "spacing": { "type": "number", "exclusiveMinimum": 0.0, "description": "Distance between the balusters." },)";
    schema += RailingGdlRequestProperties;
    schema += R"(
                        },
                        "additionalProperties": false
                    }
                },
                "additionalProperties": false
            },
            "favorite": {
                "type": "object",
                "description": "Optional Favorite saved from the Railing defaults after the change, as CreateFavoritesFromDefaults does (with the subelement defaults).",
                "properties": {
                    "name": { "type": "string", "description": "Name of the Favorite." },
                    "folder": { "type": "array", "items": { "type": "string" }, "description": "Optional folder hierarchy in the Favorites palette." },
                    "overwriteExisting": { "type": "boolean", "description": "Overwrite a Favorite of the same name. The default is false." },
                    "useExtDefaults": { "type": "boolean", "description": "Experimental (not verified live): save the Favorite from ACAPI_Element_GetDefaultsExt with the subelement defaults. The default is false." }
                },
                "additionalProperties": false,
                "required": ["name"]
            },
            "restoreDefaults": {
                "type": "boolean",
                "description": "Put the Railing tool defaults back as they were at the end, e.g. when only the favorite is wanted. The default is false."
            },
            "experimental": {
                "type": "object",
                "description": "Opt-in steps that are not verified live. Without them the defaults are read and written with ACAPI_Element_GetDefaults / ChangeDefaults (as the API example Do_CreateRailing reads them): the templates of API_RailingType only, so GDL parameters and the number of rails end in notKept with the reason. ACAPI_Element_GetDefaultsExt is not documented for the Railing and crashed Archicad 29 once (GetRailingSystemDefaults, 2026-10-20) - run the spike step by step first.",
                "properties": {
                    "useExt": { "type": "boolean", "description": "Read and write the defaults with ACAPI_Element_GetDefaultsExt / ChangeDefaultsExt." },
                    "subElements": { "type": "boolean", "description": "With useExt: read and write the subelement defaults (APISubElement_Railing*), where the GDL parameters live." },
                    "writeRailList": { "type": "boolean", "description": "Write the rail list (memo.railingRails, one rail per height) when the defaults read have one." }
                },
                "additionalProperties": false
            }
        },
        "additionalProperties": false
    })";
    return schema;
}

GS::Optional<GS::UniString> SetRailingSystemDefaultsCommand::GetRawResponseSchema () const
{
    return R"({
        "oneOf": [
            {
                "type": "object",
                "properties": {
                    "apiPath": {
                        "type": "object",
                        "description": "How the defaults were read and written.",
                        "properties": {
                            "read": { "type": "string", "enum": ["Ext", "Basic"], "description": "ACAPI_Element_GetDefaultsExt or ACAPI_Element_GetDefaults." },
                            "write": { "type": "string", "enum": ["ExtWithSubElements", "Ext", "Basic"] },
                            "subElements": { "type": "array", "items": { "type": "string" }, "description": "The kinds of subelement defaults Archicad gave and that were written back." }
                        },
                        "additionalProperties": false
                    },
                    "kept": { "type": "array", "items": { "type": "string" }, "description": "The input fields read back with the asked value." },
                    "notKept": {
                        "type": "array",
                        "description": "The input fields Archicad did not keep (read back from the defaults), or could not be written, with the reason.",
                        "items": {
                            "type": "object",
                            "properties": { "field": { "type": "string" }, "reason": { "type": "string" } },
                            "additionalProperties": false,
                            "required": ["field", "reason"]
                        }
                    },
                    "unverified": {
                        "type": "array",
                        "description": "The input fields that were written but cannot be read back from the defaults, with the reason (check them on a railing created from the defaults).",
                        "items": {
                            "type": "object",
                            "properties": { "field": { "type": "string" }, "reason": { "type": "string" } },
                            "additionalProperties": false,
                            "required": ["field", "reason"]
                        }
                    },
                    "railing": { "type": "object", "description": "The Railing defaults read back (as GetRailingSystemDefaults.railing)." },
                    "favorite": {
                        "oneOf": [
                            {
                                "type": "object",
                                "properties": {
                                    "name": { "type": "string" },
                                    "result": { "type": "string", "enum": ["created", "overwritten"] },
                                    "subElements": { "type": "integer" },
                                    "subElementsSaved": { "type": "boolean" }
                                },
                                "additionalProperties": false,
                                "required": ["name", "result"]
                            },
                            { "$ref": "#/ErrorItem" }
                        ]
                    },
                    "defaultsRestored": { "type": "boolean", "description": "Present when restoreDefaults was asked: whether the defaults were put back." }
                },
                "additionalProperties": false,
                "required": ["apiPath", "kept", "notKept", "unverified"]
            },
            { "$ref": "#/ErrorItem" }
        ]
    })";
}

GS::ObjectState SetRailingSystemDefaultsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    RailingDefaultsRequest request;
    const auto parseError = ParseRailingDefaultsRequest (parameters, request);
    if (parseError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, parseError.Get ());
    }
    bool restoreDefaults = false;
    parameters.Get ("restoreDefaults", restoreDefaults);
    // Opt-in steps (NOT verified live; GetDefaultsExt for the Railing crashed Archicad 29 in the
    // first GetRailingSystemDefaults): without them the plain Get/ChangeDefaults of the API example.
    bool useExt = false;
    bool withSubElements = false;
    const GS::ObjectState* experimental = parameters.Get ("experimental");
    if (experimental != nullptr) {
        experimental->Get ("useExt", useExt);
        experimental->Get ("subElements", withSubElements);
        experimental->Get ("writeRailList", request.writeRailList);
    }
    withSubElements = withSubElements && useExt;

    GS::ObjectState response;

    ACAPI_CallUndoableCommand ("SetRailingSystemDefaults", [&] () -> GSErrCode {
        API_Element element = {};
        API_ElementMemo memo = {};
        GS::Array<API_SubElement> subElements;
        bool usedExt = false;
        const GS::OnExit guard ([&] () {
            ACAPI_DisposeElemMemoHdls (&memo);
            DisposeSubElements (subElements);
        });
        GSErrCode err = GetToolDefaultsWithSubElements (API_RailingID, element, memo, subElements, usedExt, useExt, withSubElements);
        if (err != NoError) {
            response = CreateErrorResponse (err, "Failed to read the Railing tool defaults.");
            return NoError;
        }

        // The defaults as they were, for restoreDefaults.
        API_Element snapshot = {};
        API_ElementMemo snapshotMemo = {};
        GS::Array<API_SubElement> snapshotSubElements;
        bool snapshotUsedExt = false;
        const GS::OnExit snapshotGuard ([&] () {
            ACAPI_DisposeElemMemoHdls (&snapshotMemo);
            DisposeSubElements (snapshotSubElements);
        });
        if (restoreDefaults) {
            GetToolDefaultsWithSubElements (API_RailingID, snapshot, snapshotMemo, snapshotSubElements, snapshotUsedExt, useExt, withSubElements);
        }
        const auto restore = [&] () -> GSErrCode {
            GS::UniString path;
            return ChangeToolDefaultsWithSubElements (snapshot, snapshotMemo, snapshotSubElements, snapshotUsedExt, path);
        };

        GS::Array<GS::ObjectState> writeErrors;
        ApplyRailingDefaultsRequest (request, element, memo, subElements, writeErrors);

        GS::UniString writePath;
        err = ChangeToolDefaultsWithSubElements (element, memo, subElements, usedExt, writePath);
        if (err != NoError) {
            response = CreateErrorResponse (err, "Archicad refused to change the Railing tool defaults (ACAPI_Element_ChangeDefaultsExt and ACAPI_Element_ChangeDefaults).");
            return NoError;
        }

        GS::ObjectState apiPath;
        apiPath.Add ("read", GS::UniString (usedExt ? "Ext" : "Basic"));
        apiPath.Add ("write", writePath);
        const auto& kinds = apiPath.AddList<GS::UniString> ("subElements");
        if (writePath == "ExtWithSubElements") {
            for (const API_SubElement& subElement : subElements) {
                const GS::Optional<RailingSubElementKind> kind = FindRailingSubElementKind (subElement);
                kinds (GS::UniString (kind.HasValue () ? kind->name : "Unknown"));
            }
        }
        response.Add ("apiPath", apiPath);

        // Read the defaults back as a new railing and a Favorite read them.
        API_Element check = {};
        API_ElementMemo checkMemo = {};
        GS::Array<API_SubElement> checkSubElements;
        bool checkUsedExt = false;
        const GS::OnExit checkGuard ([&] () {
            ACAPI_DisposeElemMemoHdls (&checkMemo);
            DisposeSubElements (checkSubElements);
        });
        err = GetToolDefaultsWithSubElements (API_RailingID, check, checkMemo, checkSubElements, checkUsedExt, useExt, withSubElements);
        RailingFieldResult result;
        for (const GS::ObjectState& item : writeErrors) {
            result.notKept.Push (item);
        }
        if (err != NoError) {
            result.notKept.Push (GS::ObjectState ("field", GS::UniString ("*"), "reason",
                GS::UniString::Printf ("reading the defaults back failed with error %d", static_cast<int> (err))));
        } else {
            CheckRailingDefaultsRequest (request, check, checkMemo, checkSubElements, result);
            response.Add ("railing", CreateRailingTypeOS (check.railing));
        }

        const auto& keptList = response.AddList<GS::UniString> ("kept");
        for (const GS::UniString& field : result.kept) {
            keptList (field);
        }
        const auto& notKeptList = response.AddList<GS::ObjectState> ("notKept");
        for (const GS::ObjectState& item : result.notKept) {
            notKeptList (item);
        }
        const auto& unverifiedList = response.AddList<GS::ObjectState> ("unverified");
        for (const GS::ObjectState& item : result.unverified) {
            unverifiedList (item);
        }

        const GS::ObjectState* favoriteOS = parameters.Get ("favorite");
        if (favoriteOS != nullptr) {
            GS::UniString favoriteName;
            favoriteOS->Get ("name", favoriteName);
            GS::Array<GS::UniString> folderParts;
            favoriteOS->Get ("folder", folderParts);
            bool overwriteExisting = false;
            favoriteOS->Get ("overwriteExisting", overwriteExisting);
            bool useExtDefaults = false;
            favoriteOS->Get ("useExtDefaults", useExtDefaults);
            response.Add ("favorite", SaveToolDefaultsAsFavorite (favoriteName, API_RailingID, folderParts, overwriteExisting, useExtDefaults));
        }

        if (restoreDefaults) {
            response.Add ("defaultsRestored", restore () == NoError);
        }
        return NoError;
    });

    return response;
}

CreateLabelsCommand::CreateLabelsCommand () :
    CreateElementsCommandBase ("CreateLabels", API_LabelID, "labelsData")
{
}

GS::Optional<GS::UniString> CreateLabelsCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "labelsData": {
            "type": "array",
            "description": "Array of data to create Labels.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Label.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "parentElementId": {
                        "$ref": "#/ElementId",
                        "description" : "The parent element if the label is an associative label."
                    },
                    "labelClass": {
                        "$ref": "#/LabelClass",
                        "description": "Optional; if omitted, inherits the current Label tool default (which may silently resolve to either class - explicitly setting this avoids ambiguity)."
                    },
                    "text": {
                        "type": "string",
                        "description": "The text content if the label is a text label. Newlines create multiple lines; Windows-style CRLF (and bare CR) line endings are normalized to LF. Ignored if 'runs' is also given."
                    },
                    "runs": {
                        "type": "array",
                        "description": "Multi-style text content for a text label: an array of styled runs, concatenated in order. Takes precedence over 'text' if both are given.",
                        "items": { "$ref": "#/TextRunDetails" },
                        "minItems": 1
                    },
                    "style": {
                        "$ref": "#/TextStyleSettableDetails",
                        "description": "Ignored for symbol labels."
                    },
                    "symbolStyle": {
                        "$ref": "#/LabelSymbolStyleSettableDetails",
                        "description": "Ignored for text labels."
                    },
                    "leaderLine": {
                        "$ref": "#/LabelLeaderLineSettableDetails"
                    },
                    "begCoordinate": {
                        "$ref": "#/Coordinate2D",
                        "description": "The begin coordinate of leader line. Optional parameter, but either begCoordinate or parentElementId must be provided."
                    },
                    "midCoordinate": {
                        "$ref": "#/Coordinate2D",
                        "description": "The mid coordinate of leader line. Optional parameter."
                    },
                    "endCoordinate": {
                        "$ref": "#/Coordinate2D",
                        "description": "The end coordinate of leader line. Optional parameter."
                    },

                    "floorInd": {
                        "type": "number",
                        "description" : "The identifier of the floor. Optional parameter, by default the current floor or the floor of the parent element is used."	
                    }
                },
                "additionalProperties": false,
                "required": [
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "labelsData"
    ]
})";
}

static GSErrCode SetParagraph (API_ParagraphType** paragraph, UInt32 parNum, Int32 from, Int32 range, Int32 numOfTabs, Int32 numOfRuns,
							   Int32 numOfeolPos)
{
	if (paragraph == nullptr || parNum >= (BMhGetSize (reinterpret_cast<GSHandle> (paragraph)) / sizeof (API_ParagraphType)))
		return APIERR_BADPARS;

	if (numOfTabs < 1 || numOfRuns < 1 || numOfeolPos < 0)
		return APIERR_BADPARS;

	(*paragraph)[parNum].from = from;
	(*paragraph)[parNum].range = range;

	(*paragraph)[parNum].tab = reinterpret_cast<API_TabType*> (BMpAllClear (numOfTabs * sizeof (API_TabType)));
	(*paragraph)[parNum].run = reinterpret_cast<API_RunType*> (BMpAllClear (numOfRuns * sizeof (API_RunType)));

	if (numOfeolPos > 0) {
		(*paragraph)[parNum].eolPos = reinterpret_cast<Int32*> (BMpAllClear (numOfeolPos * sizeof (Int32)));
	}

	return NoError;
}

static GSErrCode SetRun (API_ParagraphType** paragraph, UInt32 parNum, UInt32 runNum, Int32 from, Int32 range, short pen, unsigned short faceBits,
						 short font, Int32 effectBits, double size)
{
	if (paragraph == nullptr || parNum >= (BMhGetSize (reinterpret_cast<GSHandle> (paragraph)) / sizeof (API_ParagraphType)))
		return APIERR_BADPARS;

	if (runNum >= BMGetPtrSize (reinterpret_cast<GSPtr> ((*paragraph)[parNum].run)) / sizeof (API_RunType))
		return APIERR_BADPARS;

	(*paragraph)[parNum].run[runNum].from	    = from;
	(*paragraph)[parNum].run[runNum].range	    = range;
	(*paragraph)[parNum].run[runNum].pen	    = pen;
	(*paragraph)[parNum].run[runNum].faceBits   = faceBits;
	(*paragraph)[parNum].run[runNum].font	    = font;
	(*paragraph)[parNum].run[runNum].effectBits = (unsigned short)effectBits;
	(*paragraph)[parNum].run[runNum].size	    = size;

	return NoError;
}

static GSErrCode SetEOL (API_ParagraphType** paragraph, UInt32 parNum, UInt32 eolNum, Int32 offset)
{
	if (paragraph == nullptr || parNum >= (BMhGetSize (reinterpret_cast<GSHandle> (paragraph)) / sizeof (API_ParagraphType)))
		return APIERR_BADPARS;

	if (eolNum >= BMGetPtrSize (reinterpret_cast<GSPtr> ((*paragraph)[parNum].eolPos)) / sizeof (Int32))
		return APIERR_BADPARS;

	if (offset < 0)
		return APIERR_BADPARS;

	(*paragraph)[parNum].eolPos[eolNum] = offset;

	return NoError;
}

API_JustID ParseJustificationString (const GS::UniString& justification)
{
    if (justification == "Center") {
        return APIJust_Center;
    } else if (justification == "Right") {
        return APIJust_Right;
    } else if (justification == "Full") {
        return APIJust_Full;
    }
    return APIJust_Left;
}

// The content writers below treat '\n' as the only line separator when counting nLine and
// filling eolPos, so a Windows-style "\r\n" (or a bare '\r') arriving through the JSON
// interface would leave stray CR characters inside memo.textContent while the line
// bookkeeping only accounts for the LFs - an inconsistent memo. Every write path normalizes
// the incoming content to '\n' separators first. (The "only the first character appears"
// report on Archicad 25-27 was the missing charCode = CC_UniCode, see ApplyTextContent.)
static GS::UniString NormalizeLineBreaks (const GS::UniString& text)
{
    GS::UniString normalized = text;
    normalized.ReplaceAll ("\r\n", "\n");
    normalized.ReplaceAll ("\r", "\n");
    return normalized;
}

// Used by SetDetailsOfElementsCommand's generic Text/Label write case (upstream official fix);
// TextLabelDetails::ApplyTextContent below is Tapir's own, richer equivalent used by
// CreateTexts/CreateLabels/ModifyTexts/ModifyLabels - both build memo.textContent/paragraphs but
// only ApplyTextContent supports multi-run content.
void SetTextContentAndParagraphs (API_ElementMemo& memo, API_TextType& textData, const GS::UniString& rawText)
{
    const GS::UniString text = NormalizeLineBreaks (rawText);
#ifdef ServerMainVers_2800
    delete memo.textContent;
    memo.textContent = new GS::UniString { text };
#else
    memo.textContent = BMhAllClear ((text.GetLength () + 1) * sizeof (GS::uchar_t));
    GS::ucscpy (reinterpret_cast<GS::uchar_t*> (*memo.textContent), text.ToUStr ());
    // See ApplyTextContent: the content above is UTF-16, which Archicad only reads as such with charCode CC_UniCode.
    textData.charCode = CC_UniCode;
#endif

    const GS::UniChar newlineChar = GS::UniChar (char ('\n'));
    textData.nLine = text.Count (newlineChar) + 1;
    const Int32 numOfParagraphs = 1;
    memo.paragraphs = reinterpret_cast<API_ParagraphType**> (BMhAll (numOfParagraphs * sizeof (API_ParagraphType)));
    SetParagraph (memo.paragraphs, 0, 0, text.GetLength (), 1, 1, textData.nLine);
    SetRun (memo.paragraphs, 0, 0, 0, text.GetLength (), textData.pen, textData.faceBits, textData.font, textData.effectsBits, textData.size);
    Int32 lastEolPos = 0;
    for (Int32 eolIndex = 0; eolIndex < textData.nLine; ++eolIndex) {
        Int32 eolPos = text.FindFirst (newlineChar, eolIndex == 0 ? 0 : lastEolPos + 1);
        Int32 offset = (eolPos != MaxUIndex ? eolPos : text.GetLength ()) - lastEolPos - 1;
        lastEolPos = eolPos;
        SetEOL (memo.paragraphs, 0, eolIndex, offset);
    }

    textData.width = 0;
    textData.height = 0;
    textData.nonBreaking = true;
    textData.useEolPos = true;
}

const char* JustificationToString (API_JustID just)
{
    switch (just) {
        case APIJust_Center: return "Center";
        case APIJust_Right:  return "Right";
        case APIJust_Full:   return "Full";
        default:             return "Left";
    }
}

static const char* AnchorToString (API_AnchorID anchor)
{
    switch (anchor) {
        case APIAnc_MT: return "MiddleTop";
        case APIAnc_RT: return "RightTop";
        case APIAnc_LM: return "LeftMiddle";
        case APIAnc_MM: return "MiddleMiddle";
        case APIAnc_RM: return "RightMiddle";
        case APIAnc_LB: return "LeftBottom";
        case APIAnc_MB: return "MiddleBottom";
        case APIAnc_RB: return "RightBottom";
        default:        return "LeftTop";
    }
}

static API_AnchorID StringToAnchor (const GS::UniString& s)
{
    if (s == "MiddleTop")    return APIAnc_MT;
    if (s == "RightTop")     return APIAnc_RT;
    if (s == "LeftMiddle")   return APIAnc_LM;
    if (s == "MiddleMiddle") return APIAnc_MM;
    if (s == "RightMiddle")  return APIAnc_RM;
    if (s == "LeftBottom")   return APIAnc_LB;
    if (s == "MiddleBottom") return APIAnc_MB;
    if (s == "RightBottom")  return APIAnc_RB;
    return APIAnc_LT;
}

#ifdef ServerMainVers_2800
static const char* TextFrameShapeToString (API_TextFrameShapeTypeID shape)
{
    switch (shape) {
        case API_TextFrameShapeType_Circle:          return "Circle";
        case API_TextFrameShapeType_RoundedRectangle: return "RoundedRectangle";
        case API_TextFrameShapeType_Pill:             return "Pill";
        default:                                      return "Rectangle";
    }
}

static API_TextFrameShapeTypeID StringToTextFrameShape (const GS::UniString& s)
{
    if (s == "Circle")           return API_TextFrameShapeType_Circle;
    if (s == "RoundedRectangle") return API_TextFrameShapeType_RoundedRectangle;
    if (s == "Pill")             return API_TextFrameShapeType_Pill;
    return API_TextFrameShapeType_Rectangle;
}
#endif

static const char* LabelAnchorPointToString (API_LblAnchorID a)
{
    switch (a) {
        case APILbl_TopAnchor:    return "Top";
        case APILbl_BottomAnchor: return "Bottom";
        case APILbl_Underlined:   return "Underlined";
        default:                  return "Middle";
    }
}

static API_LblAnchorID StringToLabelAnchorPoint (const GS::UniString& s)
{
    if (s == "Top")        return APILbl_TopAnchor;
    if (s == "Bottom")     return APILbl_BottomAnchor;
    if (s == "Underlined") return APILbl_Underlined;
    return APILbl_MiddleAnchor;
}

static const char* LeaderShapeToString (API_LeaderLineShapeID s)
{
    switch (s) {
        case API_Splinear:   return "Splinear";
        case API_SquareRoot: return "SquareRoot";
        default:             return "Segmented";
    }
}

static API_LeaderLineShapeID StringToLeaderShape (const GS::UniString& s)
{
    if (s == "Splinear")   return API_Splinear;
    if (s == "SquareRoot") return API_SquareRoot;
    return API_Segmented;
}

static const char* LabelTextWayToString (API_DirID d)
{
    switch (d) {
        case APIDir_Horizontal: return "Horizontal";
        case APIDir_Vertical:   return "Vertical";
        case APIDir_General:    return "General";
        default:                return "Parallel";
    }
}

static API_DirID StringToLabelTextWay (const GS::UniString& s)
{
    if (s == "Horizontal") return APIDir_Horizontal;
    if (s == "Vertical")   return APIDir_Vertical;
    if (s == "General")    return APIDir_General;
    return APIDir_Parallel;
}

// API_ArrowID has 31 sequential values starting at APIArr_EmptyCirc (= 0, no explicit
// initialisers); this array is index-parallel to it. Checked against APIdefs_Elements.h of every
// supported DevKit (AC25 to AC29): the order is the same in all of them, and APIArr_SlashLine75
// is the LAST value, not adjacent to APIArr_SlashLine90, despite the two looking like they should
// pair up by name. #/LabelArrowType's enum in CommonSchemaDefinitions.json is documentation only
// (JSON Schema enum membership doesn't care about order) but is kept in this same order.
static const char* const kArrowTypeNames[] = {
    "EmptyCircle", "CrossCircle", "FullCircle",
    "SlashLine15", "OpenArrow15", "ClosedArrow15", "FullArrow15",
    "SlashLine30", "OpenArrow30", "ClosedArrow30", "FullArrow30",
    "SlashLine45", "OpenArrow45", "ClosedArrow45", "FullArrow45",
    "SlashLine60", "OpenArrow60", "ClosedArrow60", "FullArrow60",
    "SlashLine90",
    "PepitaCircle", "BandArrow",
    "HalfArrowCcw15", "HalfArrowCw15", "HalfArrowCcw30", "HalfArrowCw30",
    "HalfArrowCcw45", "HalfArrowCw45", "HalfArrowCcw60", "HalfArrowCw60",
    "SlashLine75"
};
constexpr int kArrowTypeCount = sizeof (kArrowTypeNames) / sizeof (kArrowTypeNames[0]);

static const char* ArrowTypeToString (API_ArrowID arrowType)
{
    const int idx = static_cast<int> (arrowType);
    return (idx >= 0 && idx < kArrowTypeCount) ? kArrowTypeNames[idx] : kArrowTypeNames[0];
}

static API_ArrowID StringToArrowType (const GS::UniString& s)
{
    for (int i = 0; i < kArrowTypeCount; ++i) {
        if (s == kArrowTypeNames[i]) {
            return static_cast<API_ArrowID> (i);
        }
    }
    return APIArr_EmptyCirc;
}

namespace TextLabelDetails {

// The font a style or a run gives: fontName resolved to the index of the loaded font of that name,
// otherwise fontIndex as given; fontName wins when both are present. A fontName no loaded font has
// is an error rather than a silently kept default (issue #844). NoValue when neither is given.
static GS::Optional<GS::ObjectState> GetFontIndexFromDetails (const GS::ObjectState& details, GS::Optional<short>& fontIndex)
{
    GS::UniString fontName;
    if (details.Get ("fontName", fontName)) {
        fontIndex = GetFontIndexFromName (fontName);
        if (!fontIndex.HasValue ()) {
            return CreateErrorResponse (APIERR_BADNAME, GS::UniString::Printf ("No loaded font is named '%T'. fontName takes the name of a Font attribute, as GetDetailsOfElements reports it in fontName; use fontIndex to give the font by its index instead.", fontName.ToPrintf ()));
        }
        return {};
    }

    short index = 0;
    if (details.Get ("fontIndex", index)) {
        fontIndex = index;
    }
    return {};
}

static void AddFontName (GS::ObjectState& os, short fontIndex)
{
    const GS::Optional<GS::UniString> fontName = GetFontNameFromIndex (fontIndex);
    if (fontName.HasValue ()) {
        os.Add ("fontName", *fontName);
    }
}

void AddTextStyleDetails (GS::ObjectState& os, const API_TextType& text, bool includeReadOnly)
{
    os.Add ("penIndex", text.pen);
    os.Add ("fontIndex", text.font);
    AddFontName (os, text.font);
    os.Add ("bold", (text.faceBits & APIFace_Bold) != 0);
    os.Add ("italic", (text.faceBits & APIFace_Italic) != 0);
    os.Add ("underline", (text.faceBits & APIFace_Underline) != 0);
    os.Add ("justification", JustificationToString (text.just));
    os.Add ("height", text.size);
    os.Add ("spacing", text.spacing);
    os.Add ("angle", text.angle);
    os.Add ("effectStrikeout", (text.effectsBits & APIEffect_StrikeOut) != 0);
    os.Add ("effectSuperscript", (text.effectsBits & APIEffect_SuperScript) != 0);
    os.Add ("effectSubscript", (text.effectsBits & APIEffect_SubScript) != 0);
    os.Add ("effectProtected", (text.effectsBits & APIEffect_Protected) != 0);
    os.Add ("widthFactor", text.widthFactor);
    os.Add ("charSpaceFactor", text.charSpaceFactor);
    os.Add ("fixedSize", text.fixedSize);
    os.Add ("usedContour", text.usedContour);
    os.Add ("usedFill", text.usedFill);
    os.Add ("contourPenIndex", text.contourPen);
    os.Add ("fillPenIndex", text.fillPen);
    os.Add ("anchor", AnchorToString (text.anchor));
    os.Add ("fixedAngle", text.fixedAngle);
    os.Add ("contourOffset", text.contourOffset);
    os.Add ("flipEnabled", text.flipEnabled);
#ifdef ServerMainVers_2800
    os.Add ("textFrameShape", TextFrameShapeToString (text.textFrame.shapeType));
    os.Add ("textFrameSizeFixed", text.textFrame.isSizeFixed);
    os.Add ("textFrameFixedWidth", text.textFrame.fixedWidth);
    os.Add ("textFrameFixedHeight", text.textFrame.fixedHeight);
#else
    os.Add ("textFrameShape", "Rectangle");
    os.Add ("textFrameSizeFixed", false);
    os.Add ("textFrameFixedWidth", 0.0);
    os.Add ("textFrameFixedHeight", 0.0);
#endif

    if (includeReadOnly) {
        os.Add ("lineCount", text.nLine);
        os.Add ("boxWidth", text.width);
        os.Add ("boxHeight", text.height);
    }
}

GS::Optional<GS::ObjectState> ApplyTextStyleSettableDetails (const GS::ObjectState& details, API_TextType& text, API_Element* mask, bool isLabelUnion)
{
    // Mask bits must target the real top-level union member (API_TextType for a standalone
    // Text element, API_LabelType::u.text for a text-class Label) - both share byte layout for
    // 'text' vs 'u.text' (the union starts at offset 0 of API_LabelType), but the macro needs
    // the exact type name, hence the isLabelUnion branch on every mask line.
#define TEXT_MASK_SET(fieldPath) \
    if (mask != nullptr) { \
        if (isLabelUnion) { ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, u.text.fieldPath); } \
        else { ACAPI_ELEMENT_MASK_SET (*mask, API_TextType, fieldPath); } \
    }

    if (details.Get ("penIndex", text.pen)) { TEXT_MASK_SET (pen) }
    {
        GS::Optional<short> fontIndex;
        const auto fontErr = GetFontIndexFromDetails (details, fontIndex);
        if (fontErr.HasValue ()) {
            return fontErr;
        }
        if (fontIndex.HasValue ()) {
            text.font = *fontIndex;
            TEXT_MASK_SET (font)
        }
    }

    bool bold = (text.faceBits & APIFace_Bold) != 0;
    bool italic = (text.faceBits & APIFace_Italic) != 0;
    bool underline = (text.faceBits & APIFace_Underline) != 0;
    bool faceChanged = false;
    faceChanged |= details.Get ("bold", bold);
    faceChanged |= details.Get ("italic", italic);
    faceChanged |= details.Get ("underline", underline);
    if (faceChanged) {
        text.faceBits = static_cast<unsigned short> ((bold ? APIFace_Bold : 0) | (italic ? APIFace_Italic : 0) | (underline ? APIFace_Underline : 0));
        TEXT_MASK_SET (faceBits)
    }

    GS::UniString strVal;
    if (details.Get ("justification", strVal)) {
        text.just = ParseJustificationString (strVal);
        TEXT_MASK_SET (just)
    }
    if (details.Get ("height", text.size)) { TEXT_MASK_SET (size) }
    if (details.Get ("spacing", text.spacing)) { TEXT_MASK_SET (spacing) }
    if (details.Get ("angle", text.angle)) { TEXT_MASK_SET (angle) }

    bool strikeout = (text.effectsBits & APIEffect_StrikeOut) != 0;
    bool superscript = (text.effectsBits & APIEffect_SuperScript) != 0;
    bool subscript = (text.effectsBits & APIEffect_SubScript) != 0;
    bool protectedFlag = (text.effectsBits & APIEffect_Protected) != 0;
    bool effectsChanged = false;
    effectsChanged |= details.Get ("effectStrikeout", strikeout);
    effectsChanged |= details.Get ("effectSuperscript", superscript);
    effectsChanged |= details.Get ("effectSubscript", subscript);
    effectsChanged |= details.Get ("effectProtected", protectedFlag);
    if (effectsChanged) {
        text.effectsBits = (strikeout ? APIEffect_StrikeOut : 0) | (superscript ? APIEffect_SuperScript : 0) | (subscript ? APIEffect_SubScript : 0) | (protectedFlag ? APIEffect_Protected : 0);
        TEXT_MASK_SET (effectsBits)
    }

    if (details.Get ("widthFactor", text.widthFactor)) { TEXT_MASK_SET (widthFactor) }
    if (details.Get ("charSpaceFactor", text.charSpaceFactor)) { TEXT_MASK_SET (charSpaceFactor) }
    if (details.Get ("fixedSize", text.fixedSize)) { TEXT_MASK_SET (fixedSize) }
    if (details.Get ("usedContour", text.usedContour)) { TEXT_MASK_SET (usedContour) }
    if (details.Get ("usedFill", text.usedFill)) { TEXT_MASK_SET (usedFill) }
    if (details.Get ("contourPenIndex", text.contourPen)) { TEXT_MASK_SET (contourPen) }
    if (details.Get ("fillPenIndex", text.fillPen)) { TEXT_MASK_SET (fillPen) }
    if (details.Get ("anchor", strVal)) {
        text.anchor = StringToAnchor (strVal);
        TEXT_MASK_SET (anchor)
    }
    if (details.Get ("fixedAngle", text.fixedAngle)) { TEXT_MASK_SET (fixedAngle) }
    if (details.Get ("contourOffset", text.contourOffset)) { TEXT_MASK_SET (contourOffset) }
    if (details.Get ("flipEnabled", text.flipEnabled)) { TEXT_MASK_SET (flipEnabled) }

#ifdef ServerMainVers_2800
    // ACAPI_ELEMENT_MASK_SET flags one byte at the field's own address, so masking the whole
    // textFrame struct would flag its first member only (see arrowData below); every touched
    // sub-field is masked on its own.
    if (details.Get ("textFrameShape", strVal)) {
        text.textFrame.shapeType = StringToTextFrameShape (strVal);
        TEXT_MASK_SET (textFrame.shapeType)
    }
    if (details.Get ("textFrameSizeFixed", text.textFrame.isSizeFixed)) { TEXT_MASK_SET (textFrame.isSizeFixed) }
    if (details.Get ("textFrameFixedWidth", text.textFrame.fixedWidth)) { TEXT_MASK_SET (textFrame.fixedWidth) }
    if (details.Get ("textFrameFixedHeight", text.textFrame.fixedHeight)) { TEXT_MASK_SET (textFrame.fixedHeight) }
#endif

#undef TEXT_MASK_SET

    return {};
}

GS::Optional<GS::ObjectState> ApplyTextContent (API_ElementMemo& memo, API_TextType& textData, const GS::ObjectState& parameters)
{
    GS::Array<GS::ObjectState> runsData;
    const bool hasRuns = parameters.Get ("runs", runsData) && !runsData.IsEmpty ();

    GS::UniString text;
    GS::Array<GS::UniString> runTexts;
    GS::Array<short> runPens;
    GS::Array<short> runFonts;
    GS::Array<unsigned short> runFaceBits;
    GS::Array<Int32> runEffects;
    GS::Array<double> runSizes;

    if (hasRuns) {
        for (const GS::ObjectState& runOS : runsData) {
            GS::UniString runText;
            if (!runOS.Get ("text", runText)) {
                return CreateErrorResponse (APIERR_BADPARS, "Each entry in 'runs' requires a 'text' field.");
            }
            // Normalized per run, before the run lengths are taken, so the run ranges set
            // below stay consistent with the concatenated content.
            runText = NormalizeLineBreaks (runText);
            short pen = textData.pen;
            runOS.Get ("penIndex", pen);
            GS::Optional<short> runFont;
            const auto fontErr = GetFontIndexFromDetails (runOS, runFont);
            if (fontErr.HasValue ()) {
                return fontErr;
            }
            const short font = runFont.HasValue () ? *runFont : textData.font;
            bool bold = (textData.faceBits & APIFace_Bold) != 0;
            bool italic = (textData.faceBits & APIFace_Italic) != 0;
            bool underline = (textData.faceBits & APIFace_Underline) != 0;
            runOS.Get ("bold", bold);
            runOS.Get ("italic", italic);
            runOS.Get ("underline", underline);
            double size = textData.size;
            runOS.Get ("heightOverride", size);
            bool strikeout = (textData.effectsBits & APIEffect_StrikeOut) != 0;
            bool superscript = (textData.effectsBits & APIEffect_SuperScript) != 0;
            bool subscript = (textData.effectsBits & APIEffect_SubScript) != 0;
            bool protectedFlag = (textData.effectsBits & APIEffect_Protected) != 0;
            runOS.Get ("effectStrikeout", strikeout);
            runOS.Get ("effectSuperscript", superscript);
            runOS.Get ("effectSubscript", subscript);
            runOS.Get ("effectProtected", protectedFlag);

            runTexts.Push (runText);
            runPens.Push (pen);
            runFonts.Push (font);
            runFaceBits.Push (static_cast<unsigned short> ((bold ? APIFace_Bold : 0) | (italic ? APIFace_Italic : 0) | (underline ? APIFace_Underline : 0)));
            runEffects.Push ((strikeout ? APIEffect_StrikeOut : 0) | (superscript ? APIEffect_SuperScript : 0) | (subscript ? APIEffect_SubScript : 0) | (protectedFlag ? APIEffect_Protected : 0));
            runSizes.Push (size);
            text += runText;
        }
    } else if (!parameters.Get ("text", text)) {
        return CreateErrorResponse (APIERR_BADPARS, "Missing 'text' (or 'runs') parameter");
    } else {
        text = NormalizeLineBreaks (text);
    }

    // 'memo' may already carry content: the Create path gets its memo from ACAPI_Element_GetDefaults,
    // and a modify may pass one fetched via ACAPI_Element_GetMemo. Replace, never leak.
#ifdef ServerMainVers_2800
    delete memo.textContent;
    memo.textContent = new GS::UniString { text };
#else
    if (memo.textContent != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.textContent));
    }
    memo.textContent = BMhAllClear ((text.GetLength () + 1) * sizeof (GS::uchar_t));
    GS::ucscpy (reinterpret_cast<GS::uchar_t*> (*memo.textContent), text.ToUStr ());
    // Before Archicad 28 textContent is a char handle that Archicad reads as an 8-bit string
    // unless the element's charCode is CC_UniCode (APIdefs_Elements.h of the AC25-AC27 DevKits,
    // and their Element_Test example's CreateMultiTextElement, which writes UTF-16 the same way).
    // Without it the UTF-16 content above ends at the first character's high zero byte, so only
    // the first character of every text appeared. CC_UniCode also makes the paragraph/run/eolPos
    // offsets below character offsets, as they are computed.
    textData.charCode = CC_UniCode;
#endif

    const GS::UniChar newlineChar = GS::UniChar (char ('\n'));
    textData.nLine = text.Count (newlineChar) + 1;
    const Int32 numOfParagraphs = 1;
    const Int32 numOfRuns = hasRuns ? static_cast<Int32> (runTexts.GetSize ()) : 1;

    // Existing paragraphs (sized for the old content) and textLineStarts - a separate short** array
    // of line-start indices into textContent, distinct from each paragraph's own eolPos - must go
    // before the new content is set: leaving textLineStarts stale while textContent/paragraphs get
    // replaced produces an inconsistent memo that ACAPI_Element_Change silently refuses to persist
    // (confirmed live). Archicad rebuilds textLineStarts from the new paragraphs, as it does on a
    // brand new element. The paragraphs handle owns each paragraph's separately allocated run/tab/
    // eolPos arrays, so it is disposed with ACAPI_DisposeParagraphsHdl (the DevKit's own way, see
    // the Element_Test example), not with a plain BMKillHandle that would leak those inner arrays.
    if (memo.paragraphs != nullptr) {
        ACAPI_DisposeParagraphsHdl (&memo.paragraphs);
        memo.paragraphs = nullptr;
    }
    if (memo.textLineStarts != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.textLineStarts));
    }

    memo.paragraphs = reinterpret_cast<API_ParagraphType**> (BMhAll (numOfParagraphs * sizeof (API_ParagraphType)));
    SetParagraph (memo.paragraphs, 0, 0, text.GetLength (), 1, numOfRuns, textData.nLine);
    // A paragraph carries its own justification (API_ParagraphType::just, see the DevKit's
    // Element_Test example); keep it in step with the element-level setting.
    (*memo.paragraphs)[0].just = textData.just;

    if (hasRuns) {
        // Each run carries its own pen/face/font/size/effects; a field a run does not give
        // defaults to the element-level style, as for a single-run content.
        Int32 runFrom = 0;
        for (Int32 i = 0; i < numOfRuns; ++i) {
            const Int32 runRange = runTexts[i].GetLength ();
            SetRun (memo.paragraphs, 0, static_cast<UInt32> (i), runFrom, runRange, runPens[i], runFaceBits[i], runFonts[i], runEffects[i], runSizes[i]);
            runFrom += runRange;
        }
    } else {
        SetRun (memo.paragraphs, 0, 0, 0, text.GetLength (), textData.pen, textData.faceBits, textData.font, textData.effectsBits, textData.size);
    }

    Int32 lastEolPos = 0;
    for (Int32 eolIndex = 0; eolIndex < textData.nLine; ++eolIndex) {
        Int32 eolPos = text.FindFirst (newlineChar, eolIndex == 0 ? 0 : lastEolPos + 1);
        Int32 offset = (eolPos != MaxUIndex ? eolPos : text.GetLength ()) - lastEolPos - 1;
        lastEolPos = eolPos;
        SetEOL (memo.paragraphs, 0, eolIndex, offset);
    }

    textData.width = 0;
    textData.height = 0;
    textData.nonBreaking = true;
    textData.useEolPos = true;

    return {};
}

GSErrCode AddTextContent (GS::ObjectState& os, const API_Guid& elemGuid)
{
    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
#ifdef ServerMainVers_2800
    const GSErrCode err = ACAPI_Element_GetMemo (elemGuid, &memo, APIMemoMask_TextContent | APIMemoMask_Paragraph);
#else
    // Before Archicad 28 the plain masks may return the content as an 8-bit string with byte
    // offsets; the *Uni masks return it as UTF-16 with character offsets, as it is read below.
    const GSErrCode err = ACAPI_Element_GetMemo (elemGuid, &memo, APIMemoMask_TextContentUni | APIMemoMask_ParagraphUni);
#endif
    if (err != NoError) {
        return err;
    }

#ifdef ServerMainVers_2800
    const GS::UniString content = (memo.textContent != nullptr) ? *memo.textContent : GS::EmptyUniString;
#else
    GS::UniString content;
    if (memo.textContent != nullptr) {
        // The handle holds the characters and a terminator (the inverse of ApplyTextContent's
        // write). Its size bounds the read, so an unterminated handle cannot be over-read, and the
        // first terminator inside it ends the content, so any slack Archicad may allocate past the
        // terminator is not taken as text.
        const GSSize byteSize = BMGetHandleSize (reinterpret_cast<GSHandle> (memo.textContent));
        const USize charCount = static_cast<USize> (byteSize / sizeof (GS::uchar_t));
        const GS::uchar_t* chars = reinterpret_cast<const GS::uchar_t*> (*memo.textContent);
        USize contentCharCount = 0;
        while (contentCharCount < charCount && chars[contentCharCount] != 0) {
            ++contentCharCount;
        }
        content = GS::UniString (reinterpret_cast<const GS::UniChar::Layout*> (chars), contentCharCount);
    }
#endif
    os.Add ("text", content);

    const UInt32 nParagraphs = (memo.paragraphs != nullptr) ? static_cast<UInt32> (BMhGetSize (reinterpret_cast<GSHandle> (memo.paragraphs)) / sizeof (API_ParagraphType)) : 0;
    os.Add ("paragraphCount", static_cast<int> (nParagraphs));
    if (nParagraphs == 0) {
        return NoError;
    }

    // Every paragraph is read, not only the first: a text placed from the UI may carry one paragraph
    // per line, and a style-only ModifyTexts/ModifyLabels rebuilds the content from what is returned
    // here, so anything skipped would be lost. A run's `from` is relative to its paragraph (DevKit
    // Element_Test example: paragraph 1 starts at 16, its runs at 0 and 9), and neither the runs nor
    // the paragraph ranges cover the line-end characters between them, so each run's text extends
    // to the start of the next run - concatenating the runs gives back the whole content.
    struct RunSpan { UIndex start; const API_RunType* run; };
    GS::Array<RunSpan> spans;
    for (UInt32 p = 0; p < nParagraphs; ++p) {
        const API_ParagraphType& paragraph = (*memo.paragraphs)[p];
        const UInt32 nRuns = (paragraph.run != nullptr) ? static_cast<UInt32> (BMGetPtrSize (reinterpret_cast<GSPtr> (paragraph.run)) / sizeof (API_RunType)) : 0;
        for (UInt32 i = 0; i < nRuns; ++i) {
            spans.Push (RunSpan { static_cast<UIndex> (paragraph.from + paragraph.run[i].from), &paragraph.run[i] });
        }
    }
    // Every run is reported, a single one too: a run created with its own pen/font/face/size keeps
    // that only in the run, so leaving it out would hide the override and a style-only modify,
    // which rebuilds from this read-back, would revert it to the element-level fields.
    if (spans.IsEmpty ()) {
        return NoError;
    }

    const USize contentLength = content.GetLength ();
    const auto& runList = os.AddList<GS::ObjectState> ("runs");
    for (UIndex i = 0; i < spans.GetSize (); ++i) {
        const UIndex start = (i == 0) ? 0 : GS::Min (spans[i].start, contentLength);
        const UIndex end = (i + 1 < spans.GetSize ()) ? GS::Min (spans[i + 1].start, contentLength) : contentLength;
        const API_RunType& run = *spans[i].run;
        GS::ObjectState runOS;
        runOS.Add ("text", GS::UniString (content.GetSubstring (start, end > start ? end - start : 0)));
        runOS.Add ("penIndex", run.pen);
        runOS.Add ("fontIndex", run.font);
        AddFontName (runOS, run.font);
        runOS.Add ("bold", (run.faceBits & APIFace_Bold) != 0);
        runOS.Add ("italic", (run.faceBits & APIFace_Italic) != 0);
        runOS.Add ("underline", (run.faceBits & APIFace_Underline) != 0);
        runOS.Add ("heightOverride", run.size);
        runOS.Add ("effectStrikeout", (run.effectBits & APIEffect_StrikeOut) != 0);
        runOS.Add ("effectSuperscript", (run.effectBits & APIEffect_SuperScript) != 0);
        runOS.Add ("effectSubscript", (run.effectBits & APIEffect_SubScript) != 0);
        runOS.Add ("effectProtected", (run.effectBits & APIEffect_Protected) != 0);
        runList (runOS);
    }

    return NoError;
}

bool StyleNeedsContentRebuild (const GS::ObjectState& style)
{
    static const char* const runLevelFields[] = { "penIndex", "fontIndex", "fontName", "bold", "italic", "underline", "height",
                                                  "effectStrikeout", "effectSuperscript", "effectSubscript", "effectProtected" };
    for (const char* field : runLevelFields) {
        if (style.Contains (GS::String (field))) {
            return true;
        }
    }
    return false;
}

GS::Optional<GS::ObjectState> ReadContentForStyleOnlyModify (const API_Guid& elemGuid, const GS::ObjectState& style, GS::ObjectState& contentParams)
{
    GS::ObjectState readBack;
    const GSErrCode err = AddTextContent (readBack, elemGuid);
    if (err != NoError) {
        return CreateErrorResponse (err, "Failed to read the content of the element.");
    }

    GS::UniString text;
    readBack.Get ("text", text);
    contentParams.Add ("text", text);

    GS::Array<GS::ObjectState> runs;
    if (!readBack.Get ("runs", runs) || runs.IsEmpty ()) {
        // No run information at all (a memo without paragraphs): the content is rebuilt as one
        // run from the element-level fields, which already carry the style. A single styled run
        // is reported by AddTextContent and merged below like any other.
        return {};
    }

    // A protected run is an autotext reference. Whether the memo reads such a run back as its
    // key or as its resolved value is not established, so the rebuild is refused rather than
    // risk turning the reference into static text.
    for (const GS::ObjectState& run : runs) {
        bool protectedRun = false;
        if (run.Get ("effectProtected", protectedRun) && protectedRun) {
            return CreateErrorResponse (APIERR_REFUSEDCMD, "The content has an autotext run; a change of pen, font, faces, height or effects would rebuild it from its read-back. Give the content explicitly (text or runs), or change only the element-level style fields.");
        }
    }

    // Every run keeps its own values except the ones the style names: those are set on all runs,
    // otherwise a style-only "bold": true would be overridden by the runs' read-back faces.
    // The style's font comes as fontName or fontIndex; the runs get it as the index either way.
    GS::Optional<short> styleFontIndex;
    const auto fontErr = GetFontIndexFromDetails (style, styleFontIndex);
    if (fontErr.HasValue ()) {
        return fontErr;
    }
    static const char* const boolFields[] = { "bold", "italic", "underline",
                                              "effectStrikeout", "effectSuperscript", "effectSubscript", "effectProtected" };
    const auto& runList = contentParams.AddList<GS::ObjectState> ("runs");
    for (const GS::ObjectState& run : runs) {
        GS::ObjectState mergedRun;
        GS::UniString runText;
        run.Get ("text", runText);
        mergedRun.Add ("text", runText);
        short penIndex = 0;
        if (style.Get ("penIndex", penIndex) || run.Get ("penIndex", penIndex)) {
            mergedRun.Add ("penIndex", penIndex);
        }
        short fontIndex = 0;
        if (styleFontIndex.HasValue ()) {
            mergedRun.Add ("fontIndex", *styleFontIndex);
        } else if (run.Get ("fontIndex", fontIndex)) {
            mergedRun.Add ("fontIndex", fontIndex);
        }
        for (const char* field : boolFields) {
            bool value = false;
            if (style.Get (field, value) || run.Get (field, value)) {
                mergedRun.Add (field, value);
            }
        }
        double height = 0.0;
        if (style.Get ("height", height) || run.Get ("heightOverride", height)) {
            mergedRun.Add ("heightOverride", height);
        }
        runList (mergedRun);
    }
    return {};
}

void AddLabelLeaderLineDetails (GS::ObjectState& os, const API_LabelType& label)
{
    os.Add ("penIndex", label.pen);
    os.Add ("lineTypeId", CreateGuidObjectState (GetAttributeGuidFromIndex (API_LinetypeID, label.ltypeInd)));
    os.Add ("contourOffset", label.contourOffset);
    os.Add ("framed", label.framed);
    os.Add ("hasLeaderLine", label.hasLeaderLine);
    os.Add ("anchorPoint", LabelAnchorPointToString (label.anchorPoint));
    os.Add ("leaderShape", LeaderShapeToString (label.leaderShape));
    os.Add ("squareRootAngle", label.squareRootAngle);
    os.Add ("arrowType", ArrowTypeToString (label.arrowData.arrowType));
#ifdef ServerMainVers_2900
    os.Add ("arrowVisible", label.arrowData.arrowVisibility);
#else
    // A label's arrow head sits at the leader line's beginning: the DevKit's own label example
    // (Element_Test, Do_CreateLabel_FixedFrame) sets begArrow and leaves endArrow alone.
    os.Add ("arrowVisible", label.arrowData.begArrow);
#endif
    os.Add ("arrowPenIndex", label.arrowData.arrowPen);
    os.Add ("arrowSize", label.arrowData.arrowSize);
    os.Add ("hideWithBaseElem", label.hideWithBaseElem);
    os.Add ("begCoordinate", Create2DCoordinateObjectState (label.begC));
    os.Add ("midCoordinate", Create2DCoordinateObjectState (label.midC));
    os.Add ("endCoordinate", Create2DCoordinateObjectState (label.endC));
}

GS::Optional<GS::ObjectState> ApplyLabelLeaderLineSettableDetails (const GS::ObjectState& details, API_LabelType& label, API_Element* mask)
{
    if (details.Get ("penIndex", label.pen)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, pen);
    }
    {
        const GS::ObjectState* attrId = details.Get ("lineTypeId");
        if (attrId != nullptr) {
            if (!ResolveAttributeIndex (*attrId, API_LinetypeID, label.ltypeInd)) {
                return CreateErrorResponse (APIERR_BADPARS, "Invalid 'lineTypeId' line type reference.");
            }
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, ltypeInd);
        }
    }
    if (details.Get ("contourOffset", label.contourOffset)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, contourOffset);
    }
    if (details.Get ("framed", label.framed)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, framed);
    }
    if (details.Get ("hasLeaderLine", label.hasLeaderLine)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, hasLeaderLine);
    }
    GS::UniString strVal;
    if (details.Get ("anchorPoint", strVal)) {
        label.anchorPoint = StringToLabelAnchorPoint (strVal);
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, anchorPoint);
    }
    if (details.Get ("leaderShape", strVal)) {
        label.leaderShape = StringToLeaderShape (strVal);
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, leaderShape);
    }
    if (details.Get ("squareRootAngle", label.squareRootAngle)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, squareRootAngle);
    }
    // NOTE: mask each arrowData sub-field individually - ACAPI_ELEMENT_MASK_SET only marks a
    // single byte at the given field's own address, so masking the whole 'arrowData' struct only
    // ever flags its first member (arrowType) as changed; arrowVisibility/arrowPen/arrowSize
    // further into the struct were silently ignored by ACAPI_Element_Change without their own
    // mask entries. That alone was NOT enough either though: confirmed live that even with its own
    // individual mask entry, arrowVisibility changes were still dropped on ModifyLabels unless
    // EVERY other arrowData sub-field is ALSO masked (and reasserted with its current value) in the
    // same call - Archicad's internal validation for this nested struct seems to require the whole
    // unit asserted together, not just the one field actually changing. So: once any arrowData
    // sub-field is touched, mask all of them, re-populating the untouched ones from the element as
    // already fetched via ACAPI_Element_Get (so their value doesn't actually change).
    bool arrowDataTouched = false;
    if (details.Get ("arrowType", strVal)) {
        label.arrowData.arrowType = StringToArrowType (strVal);
        arrowDataTouched = true;
    }
#ifdef ServerMainVers_2900
    if (details.Get ("arrowVisible", label.arrowData.arrowVisibility)) {
        arrowDataTouched = true;
    }
#else
    // begArrow is the label's arrow head (see AddLabelLeaderLineDetails); endArrow is left as it is.
    if (details.Get ("arrowVisible", label.arrowData.begArrow)) {
        arrowDataTouched = true;
    }
#endif
    if (details.Get ("arrowPenIndex", label.arrowData.arrowPen)) {
        arrowDataTouched = true;
    }
    if (details.Get ("arrowSize", label.arrowData.arrowSize)) {
        arrowDataTouched = true;
    }
    if (arrowDataTouched && mask != nullptr) {
        ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, arrowData.arrowType);
        ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, arrowData.arrowPen);
        ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, arrowData.arrowSize);
#ifdef ServerMainVers_2900
        ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, arrowData.arrowVisibility);
#else
        ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, arrowData.begArrow);
        ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, arrowData.endArrow);
#endif
    }
    if (details.Get ("hideWithBaseElem", label.hideWithBaseElem)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, hideWithBaseElem);
    }

    return {};
}

void AddLabelSymbolStyleDetails (GS::ObjectState& os, const API_LabelType& label)
{
    os.Add ("textWay", LabelTextWayToString (label.textWay));
    os.Add ("fontIndex", label.font);
    AddFontName (os, label.font);
    os.Add ("bold", (label.faceBits & APIFace_Bold) != 0);
    os.Add ("italic", (label.faceBits & APIFace_Italic) != 0);
    os.Add ("underline", (label.faceBits & APIFace_Underline) != 0);
    os.Add ("flipEnabled", label.flipEnabled);
    os.Add ("nonBreaking", label.nonBreaking);
    os.Add ("textSize", label.textSize);
    os.Add ("useBackgroundFill", label.useBgFill);
    os.Add ("backgroundFillPenIndex", label.fillBgPen);
    os.Add ("effectStrikeout", (label.effectsBits & APIEffect_StrikeOut) != 0);
    os.Add ("effectSuperscript", (label.effectsBits & APIEffect_SuperScript) != 0);
    os.Add ("effectSubscript", (label.effectsBits & APIEffect_SubScript) != 0);
    os.Add ("effectProtected", (label.effectsBits & APIEffect_Protected) != 0);
}

GS::Optional<GS::ObjectState> ApplyLabelSymbolStyleSettableDetails (const GS::ObjectState& details, API_LabelType& label, API_Element* mask)
{
    GS::UniString strVal;
    if (details.Get ("textWay", strVal)) {
        label.textWay = StringToLabelTextWay (strVal);
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, textWay);
    }
    {
        GS::Optional<short> fontIndex;
        const auto fontErr = GetFontIndexFromDetails (details, fontIndex);
        if (fontErr.HasValue ()) {
            return fontErr;
        }
        if (fontIndex.HasValue ()) {
            label.font = *fontIndex;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, font);
        }
    }
    bool bold = (label.faceBits & APIFace_Bold) != 0;
    bool italic = (label.faceBits & APIFace_Italic) != 0;
    bool underline = (label.faceBits & APIFace_Underline) != 0;
    bool faceChanged = false;
    faceChanged |= details.Get ("bold", bold);
    faceChanged |= details.Get ("italic", italic);
    faceChanged |= details.Get ("underline", underline);
    if (faceChanged) {
        label.faceBits = static_cast<unsigned short> ((bold ? APIFace_Bold : 0) | (italic ? APIFace_Italic : 0) | (underline ? APIFace_Underline : 0));
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, faceBits);
    }
    if (details.Get ("flipEnabled", label.flipEnabled)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, flipEnabled);
    }
    if (details.Get ("nonBreaking", label.nonBreaking)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, nonBreaking);
    }
    if (details.Get ("textSize", label.textSize)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, textSize);
    }
    if (details.Get ("useBackgroundFill", label.useBgFill)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, useBgFill);
    }
    if (details.Get ("backgroundFillPenIndex", label.fillBgPen)) {
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, fillBgPen);
    }
    bool strikeout = (label.effectsBits & APIEffect_StrikeOut) != 0;
    bool superscript = (label.effectsBits & APIEffect_SuperScript) != 0;
    bool subscript = (label.effectsBits & APIEffect_SubScript) != 0;
    bool protectedFlag = (label.effectsBits & APIEffect_Protected) != 0;
    bool effectsChanged = false;
    effectsChanged |= details.Get ("effectStrikeout", strikeout);
    effectsChanged |= details.Get ("effectSuperscript", superscript);
    effectsChanged |= details.Get ("effectSubscript", subscript);
    effectsChanged |= details.Get ("effectProtected", protectedFlag);
    if (effectsChanged) {
        label.effectsBits = (strikeout ? APIEffect_StrikeOut : 0) | (superscript ? APIEffect_SuperScript : 0) | (subscript ? APIEffect_SubScript : 0) | (protectedFlag ? APIEffect_Protected : 0);
        if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_LabelType, effectsBits);
    }

    return {};
}

} // namespace TextLabelDetails

// For a Slab, ACAPI_Element_CalcBounds goes through Archicad's 2D bound calculation, which
// dereferences the current window's draw environment - null when the slab is not drawn in
// that window (another story is displayed, its layer is hidden, or a non-floor-plan window
// is active), so Archicad dies with a SIGSEGV instead of returning an error (#686). A Slab's
// 2D extent is the extent of its polygon, so take it from the element memo instead - that is
// available no matter what the current window shows. Curved slab edges bulge slightly beyond
// the polygon vertices, but for a default label position the vertex extent is close enough.
static void CalcLabelParentBounds (const API_Elem_Head& parentElemHead, API_Box3D& box)
{
    if (GetElemTypeId (parentElemHead) != API_SlabID) {
        // const_cast: before AC27 ACAPI_Element_CalcBounds maps to ACAPI_Database, which takes void*
        ACAPI_Element_CalcBounds (const_cast<API_Elem_Head*> (&parentElemHead), &box);
        return;
    }

    bool isFirstCoord = true;
    for (const PolygonData& polygon : GetPolygonsFromMemoCoords (parentElemHead.guid)) {
        for (const API_Coord& coord : polygon.coords) {
            if (isFirstCoord || coord.x < box.xMin) box.xMin = coord.x;
            if (isFirstCoord || coord.x > box.xMax) box.xMax = coord.x;
            if (isFirstCoord || coord.y < box.yMin) box.yMin = coord.y;
            if (isFirstCoord || coord.y > box.yMax) box.yMax = coord.y;
            isFirstCoord = false;
        }
    }
}

GS::Optional<GS::ObjectState> CreateLabelsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories&, const GS::ObjectState& parameters) const
{
    parameters.Get ("floorInd", element.header.floorInd);

    const GS::ObjectState* begCOS = parameters.Get ("begCoordinate");
    const GS::ObjectState* midCOS = parameters.Get ("midCoordinate");
    const GS::ObjectState* endCOS = parameters.Get ("endCoordinate");

    element.label.parent = GetGuidFromArrayItem ("parentElementId", parameters);
    API_Elem_Head parentElemHead = {};
    if (element.label.parent != APINULLGuid) {
        parentElemHead.guid = element.label.parent;
        if (ACAPI_Element_GetHeader (&parentElemHead) == NoError) {
#ifdef ServerMainVers_2600
            element.label.parentType = parentElemHead.type;
#else
            element.label.parentType = parentElemHead.typeID;
#endif
        } else {
            return CreateErrorResponse (APIERR_BADPARS, "Invalid parent element GUID");
        }

        element.header.floorInd = parentElemHead.floorInd;
    }

    if (begCOS != nullptr) {
        element.label.begC = Get2DCoordinateFromObjectState (*begCOS);
    } else if (parentElemHead.guid != APINULLGuid) {
        API_Box3D box = {};
        CalcLabelParentBounds (parentElemHead, box);
        element.label.begC.x = (box.xMin + box.xMax) / 2.0;
        element.label.begC.y = (box.yMin + box.yMax) / 2.0;
    } else {
        return CreateErrorResponse (APIERR_BADPARS, "Missing 'begCoordinate' parameter");
    }


    if (midCOS != nullptr && endCOS != nullptr) {
        element.label.midC = Get2DCoordinateFromObjectState (*midCOS);
        element.label.endC = Get2DCoordinateFromObjectState (*endCOS);
        element.label.createAtDefaultPosition = false;
    } else {
        element.label.createAtDefaultPosition = true;
    }

    GS::UniString labelClassStr;
    if (parameters.Get ("labelClass", labelClassStr)) {
        element.label.labelClass = (labelClassStr == "Symbol") ? APILblClass_Symbol : APILblClass_Text;
    }

    const GS::ObjectState* leaderLineOS = parameters.Get ("leaderLine");
    if (leaderLineOS != nullptr) {
        auto leaderLineErr = TextLabelDetails::ApplyLabelLeaderLineSettableDetails (*leaderLineOS, element.label, nullptr);
        if (leaderLineErr.HasValue ()) {
            return leaderLineErr;
        }
    }

    if (element.label.labelClass == APILblClass_Text) {
        // Style MUST be applied before content: CreateExt builds paragraphs/runs from
        // element.label.u.text.pen/faceBits/font/size at the time ApplyTextContent runs, and
        // Archicad ignores those top-level fields afterwards for a multistyle (paragraph-based)
        // element - only the run's own copies matter once paragraphs exist.
        const GS::ObjectState* styleOS = parameters.Get ("style");
        if (styleOS != nullptr) {
            auto styleErr = TextLabelDetails::ApplyTextStyleSettableDetails (*styleOS, element.label.u.text, nullptr, true);
            if (styleErr.HasValue ()) {
                return styleErr;
            }
        }
        auto err = TextLabelDetails::ApplyTextContent (memo, element.label.u.text, parameters);
        if (err.HasValue ()) {
            return err;
        }
    } else {
        const GS::ObjectState* symbolStyleOS = parameters.Get ("symbolStyle");
        if (symbolStyleOS != nullptr) {
            auto symbolStyleErr = TextLabelDetails::ApplyLabelSymbolStyleSettableDetails (*symbolStyleOS, element.label, nullptr);
            if (symbolStyleErr.HasValue ()) {
                return symbolStyleErr;
            }
        }
    }

    return {};
}

CreateTextsCommand::CreateTextsCommand () :
    CreateElementsCommandBase ("CreateTexts", API_TextID, "textsData")
{
}

GS::Optional<GS::UniString> CreateTextsCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "textsData": {
            "type": "array",
            "description": "Array of data to create Texts.",
            "items": {
                "type": "object",
                "description": "The parameters of the new Text element.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                    },
                    "coordinate": {
                        "$ref": "#/Coordinate3D",
                        "description": "The placement position of the text. The z value is used to determine the floor when floorIndex is omitted."
                    },
                    "text": {
                        "type": "string",
                        "description": "The text content. Newlines create multiple lines; Windows-style CRLF (and bare CR) line endings are normalized to LF. Ignored if 'runs' is also given."
                    },
                    "runs": {
                        "type": "array",
                        "description": "Multi-style text content: an array of styled runs, concatenated in order. Takes precedence over 'text' if both are given.",
                        "items": { "$ref": "#/TextRunDetails" },
                        "minItems": 1
                    },
                    "height": {
                        "type": "number",
                        "description": "The character height in millimeters. Optional; defaults to the Text tool default. Equivalent to style.height."
                    },
                    "pen": {
                        "type": "integer",
                        "description": "Optional pen attribute index. Equivalent to style.penIndex."
                    },
                    "angle": {
                        "type": "number",
                        "description": "Optional rotation angle in radians. Equivalent to style.angle."
                    },
                    "justification": {
                        "$ref": "#/Justification",
                        "description": "Optional; equivalent to style.justification."
                    },
                    "style": {
                        "$ref": "#/TextStyleSettableDetails",
                        "description": "height/pen/angle/justification above take precedence over the same fields here if both are given."
                    },
                    "floorIndex": {
                        "type": "integer",
                        "description": "Optional floor index. If omitted, derived from the coordinate's z value."
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Optional layer attribute index. If omitted, the Text tool default layer is used."
                    }
                },
                "additionalProperties": false,
                "required": [
                    "coordinate"
                ],
                "anyOf": [
                    { "required": ["text"] },
                    { "required": ["runs"] }
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "textsData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateTextsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    const GS::ObjectState* coordinateOS = parameters.Get ("coordinate");
    if (coordinateOS == nullptr) {
        return CreateErrorResponse (APIERR_BADPARS, "Missing 'coordinate' parameter");
    }
    API_Coord3D apiCoordinate = Get3DCoordinateFromObjectState (*coordinateOS);

    short floorIndex = 0;
    if (parameters.Get ("floorIndex", floorIndex)) {
        element.header.floorInd = floorIndex;
    } else {
        const auto floorIndexAndOffset = GetFloorIndexAndOffset (apiCoordinate.z, stories);
        element.header.floorInd = floorIndexAndOffset.first;
    }

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    element.text.loc.x = apiCoordinate.x;
    element.text.loc.y = apiCoordinate.y;

    const GS::ObjectState* styleOS = parameters.Get ("style");
    if (styleOS != nullptr) {
        auto styleErr = TextLabelDetails::ApplyTextStyleSettableDetails (*styleOS, element.text, nullptr, false);
        if (styleErr.HasValue ()) {
            return styleErr;
        }
    }

    // Top-level height/pen/angle/justification take precedence over 'style' for backward
    // compatibility with the original CreateTexts shape.
    parameters.Get ("height", element.text.size);
    parameters.Get ("pen", element.text.pen);
    parameters.Get ("angle", element.text.angle);
    GS::UniString justification;
    if (parameters.Get ("justification", justification)) {
        element.text.just = ParseJustificationString (justification);
    }

    auto err = TextLabelDetails::ApplyTextContent (memo, element.text, parameters);
    if (err.HasValue ()) {
        return err;
    }

    return {};
}

const char* DimensionOriginToString (API_DimOriginID origin)
{
    switch (origin) {
        case APIDimOrigin_RefLevel1:    return "ReferenceLevel1";
        case APIDimOrigin_RefLevel2:    return "ReferenceLevel2";
        case APIDimOrigin_StoredOrigin: return "StoredOrigin";
        case APIDimOrigin_Altitude:     return "Altitude";
        case APIDimOrigin_ProjectZero:
        default:                        return "ProjectZero";
    }
}

bool ParseDimensionOriginString (const GS::UniString& origin, API_DimOriginID& result)
{
    if (origin == "ProjectZero") {
        result = APIDimOrigin_ProjectZero;
    } else if (origin == "ReferenceLevel1") {
        result = APIDimOrigin_RefLevel1;
    } else if (origin == "ReferenceLevel2") {
        result = APIDimOrigin_RefLevel2;
    } else if (origin == "StoredOrigin") {
        result = APIDimOrigin_StoredOrigin;
    } else if (origin == "Altitude") {
        result = APIDimOrigin_Altitude;
    } else {
        return false;
    }
    return true;
}

CreateLevelDimensionsCommand::CreateLevelDimensionsCommand () :
    CreateElementsCommandBase ("CreateLevelDimensions", API_LevelDimensionID, "levelDimensionsData")
{
}

GS::Optional<GS::UniString> CreateLevelDimensionsCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "levelDimensionsData": {
            "type": "array",
            "description": "Array of data to create Level Dimensions (the Level Dimension tool of the floor plan).",
            "items": {
                "type": "object",
                "description": "The parameters of the new Level Dimension.",
                "properties": {
                    "favoriteName": {
                        "type": "string",
                        "description": "Optional name of a Level Dimension favorite to base the new element on. Its settings (marker, format, text style, layer, pen) are applied first, then the explicitly given fields override them."
                    },
                    "position": {
                        "$ref": "#/Coordinate2D",
                        "description": "The location of the marker on the floor plan. With a parentElementId it must lie on that element, the measured level is the parent's height at this point. Outside the parent's outline Archicad still creates the dimension, but without a height (GetDetailsOfElements reads a level of -110000000)."
                    },
                    "parentElementId": {
                        "$ref": "#/ElementId",
                        "description": "Optional element the level dimension is associated with (Mesh, Slab, Roof, Shell, Morph, Beam, Column, Wall, Object, Stair ...). The dimension then shows the element's height at the position and follows the element when it changes. Without it the dimension measures the floor level, or the given static level."
                    },
                    "level": {
                        "type": "number",
                        "description": "Optional fixed level value in meters (absolute, from the project zero). Only used without parentElementId; the dimension then shows this value instead of the floor level."
                    },
                    "floorIndex": {
                        "type": "integer",
                        "description": "The index of the floor to place the dimension on. Optional parameter, by default the floor of the parent element, otherwise the current floor is used."
                    },
                    "layerIndex": {
                        "type": "integer",
                        "description": "Layer attribute index to place the dimension on. Optional parameter, by default the layer of the favorite or the Level Dimension tool default is used."
                    },
                    "pen": {
                        "type": "integer",
                        "description": "Pen index of the marker. Optional parameter."
                    },
                    "textHeight": {
                        "type": "number",
                        "description": "Height of the dimension text in millimeters (paper size). Optional parameter."
                    },
                    "textPen": {
                        "type": "integer",
                        "description": "Pen index of the dimension text. Optional parameter."
                    },
                    "dimForm": {
                        "type": "integer",
                        "minimum": 0,
                        "maximum": 19,
                        "description": "Marker type of the Level Dimension tool, 0-19 as Archicad stores it (read it back with GetDetailsOfElements from an existing level dimension or one placed with a favorite). Optional parameter."
                    },
                    "needPlus": {
                        "type": "boolean",
                        "description": "Show a plus sign for positive values. Optional parameter."
                    },
                    "markerSize": {
                        "type": "number",
                        "description": "Size of the marker in millimeters (paper size). Optional parameter."
                    },
                    "angle": {
                        "type": "number",
                        "description": "Rotation angle of the marker in radians. Optional parameter."
                    },
                    "origin": {
                        "$ref": "#/DimensionOrigin",
                        "description": "The origin the level is measured from. Optional parameter."
                    }
                },
                "additionalProperties": false,
                "required": [
                    "position"
                ]
            }
        }
    },
    "additionalProperties": false,
    "required": [
        "levelDimensionsData"
    ]
})";
}

GS::Optional<GS::ObjectState> CreateLevelDimensionsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& /*memo*/, const Stories&, const GS::ObjectState& parameters) const
{
    const GS::ObjectState* positionOS = parameters.Get ("position");
    if (positionOS == nullptr) {
        return CreateErrorResponse (APIERR_BADPARS, "Missing 'position' parameter");
    }
    element.levelDimension.loc = Get2DCoordinateFromObjectState (*positionOS);

    // An associative level dimension refers to its parent by type and GUID; Archicad then
    // measures the parent's height at loc itself and keeps the value up to date (the same
    // way the Level Dimension tool does when clicked on a mesh or slab). Without a parent
    // the dimension refers to the floor (API_ZombieElemID), or holds a static level.
    const API_Guid parentGuid = GetGuidFromArrayItem ("parentElementId", parameters);
    if (parentGuid != APINULLGuid) {
        API_Elem_Head parentElemHead = {};
        parentElemHead.guid = parentGuid;
        if (ACAPI_Element_GetHeader (&parentElemHead) != NoError) {
            return CreateErrorResponse (APIERR_BADPARS, "Invalid parent element GUID");
        }
#ifdef ServerMainVers_2600
        element.levelDimension.parentType = parentElemHead.type;
#else
        element.levelDimension.parentType = parentElemHead.typeID;
#endif
        element.levelDimension.parentGuid = parentGuid;
        element.levelDimension.staticLevel = false;
        element.header.floorInd = parentElemHead.floorInd;
    } else {
        element.levelDimension.parentType = API_ZombieElemID;
        element.levelDimension.parentGuid = APINULLGuid;
        double level = 0.0;
        if (parameters.Get ("level", level)) {
            element.levelDimension.staticLevel = true;
            element.levelDimension.level = level;
        }
    }

    Int32 floorIndex = 0;
    if (parameters.Get ("floorIndex", floorIndex)) {
        element.header.floorInd = static_cast<short> (floorIndex);
    }

    Int32 layerIndex = 0;
    if (parameters.Get ("layerIndex", layerIndex) && layerIndex > 0) {
        element.header.layer = ACAPI_CreateAttributeIndex (layerIndex);
    }

    Int32 pen = 0;
    if (parameters.Get ("pen", pen) && pen > 0) {
        element.levelDimension.pen = static_cast<short> (pen);
    }

    double textHeight = 0.0;
    if (parameters.Get ("textHeight", textHeight) && textHeight > 0.0) {
        element.levelDimension.note1.noteSize = textHeight;
        element.levelDimension.note2.noteSize = textHeight;
    }

    Int32 textPen = 0;
    if (parameters.Get ("textPen", textPen) && textPen > 0) {
        element.levelDimension.note1.notePen = static_cast<short> (textPen);
        element.levelDimension.note2.notePen = static_cast<short> (textPen);
    }

    Int32 dimForm = 0;
    if (parameters.Get ("dimForm", dimForm)) {
        // Archicad 29 knows the marker types 0-19 and silently replaces any other value by 0.
        if (dimForm < 0 || dimForm > 19) {
            return CreateErrorResponse (APIERR_BADPARS, "'dimForm' must be between 0 and 19");
        }
        element.levelDimension.dimForm = static_cast<short> (dimForm);
    }

    parameters.Get ("needPlus", element.levelDimension.needPlus);

    double markerSize = 0.0;
    if (parameters.Get ("markerSize", markerSize) && markerSize > 0.0) {
        element.levelDimension.markerSize = markerSize;
    }

    parameters.Get ("angle", element.levelDimension.angle);

    GS::UniString originStr;
    if (parameters.Get ("origin", originStr)) {
        API_DimOriginID origin = APIDimOrigin_ProjectZero;
        if (!ParseDimensionOriginString (originStr, origin)) {
            return CreateErrorResponse (APIERR_BADPARS, "Unknown 'origin' value: " + originStr);
        }
        element.levelDimension.origin = origin;
    }

    return {};
}
