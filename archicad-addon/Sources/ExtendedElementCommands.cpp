// Model3D/MeshBody.hpp MUST be included before ExtendedElementCommands.hpp/ACAPinc.h, not after -
// confirmed live: including it afterward makes GDLDefs.h/PropertyListImp.hpp fail to parse
// ("'GS' n'est pas membre de 'GS'"), a GDL header ordering conflict between ACAPinc.h's own GDL
// declarations and the GDLWrapping.hpp pulled in transitively by MeshBody.hpp. Root cause not
// fully understood beyond "order matters"; isolated and confirmed via standalone cl.exe repro.
#include "Model3D/MeshBody.hpp"

#include "ExtendedElementCommands.hpp"

#include "MigrationHelper.hpp"
#include "NotificationCommands.hpp"

#ifdef ServerMainVers_2900
#include	"ACAPI/Element/Opening/OpeningDefault.hpp"
#include	"ACAPI/Element/Opening/Opening.hpp"
#include "Polygon2D.hpp"
#include "StairRailingGeometry.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr double DegreesToRadians = 3.14159265358979323846 / 180.0;

enum class StructureSelectionKind {
    Unspecified,
    Basic,
    Composite,
    Profile
};

struct StructureSelection {
    StructureSelectionKind kind = StructureSelectionKind::Unspecified;
    API_AttributeIndex buildingMaterial = APIInvalidAttributeIndex;
    API_AttributeIndex composite = APIInvalidAttributeIndex;
    API_AttributeIndex profile = APIInvalidAttributeIndex;
};

struct AssociativeDimensionPoint {
    API_Guid elementGuid = APINULLGuid;
    API_ElemTypeID elementType = API_ZombieElemID;
    bool line = false;
    Int32 inIndex = 0;
    char special = 0;
    short nodeType = 0;
    short nodeStatus = 0;
    UInt32 nodeId = 0;
};

enum class SectionAssociativeDimensionPreset {
    WallCompositeFaces,
    WallSkinBorders,
    SlabCompositeFaces,
    SlabSkinBorders,
    BeamOrColumnRefLineEndPoints,
    BeamOrColumnBoundingBoxCorners,
    DoorWindowWallHoleCorners,
    DoorWindowModelHotspots
};

GS::Optional<double> GetOptionalDouble (const GS::ObjectState& parameters, const char* fieldName)
{
    double value = 0.0;
    if (parameters.Get (fieldName, value)) {
        return value;
    }
    return {};
}

GS::Optional<GS::ObjectState> GetOptionalObjectState (const GS::ObjectState& parameters, const char* fieldName)
{
    const GS::ObjectState* value = parameters.Get (fieldName);
    if (value == nullptr) {
        return {};
    }
    return *value;
}

GS::Optional<API_Coord> GetOptionalCoordinate2D (const GS::ObjectState& parameters, const char* fieldName)
{
    const GS::ObjectState* coord = parameters.Get (fieldName);
    if (coord == nullptr) {
        return {};
    }
    return Get2DCoordinateFromObjectState (*coord);
}

GS::Optional<GS::UniString> GetElementArray (const GS::ObjectState& parameters, const char* fieldName, GS::Array<GS::ObjectState>& outArray)
{
    if (!parameters.Get (fieldName, outArray)) {
        return GS::UniString::Printf ("Missing required array field '%s'.", fieldName);
    }
    return {};
}

GS::Optional<API_Coord3D> GetOptionalCoordinate3D (const GS::ObjectState& parameters, const char* fieldName)
{
    const GS::ObjectState* coord = parameters.Get (fieldName);
    if (coord == nullptr) {
        return {};
    }
    return Get3DCoordinateFromObjectState (*coord);
}

bool ResolveAttributeIndex (const GS::ObjectState& attributeId, API_AttrTypeID attributeType, API_AttributeIndex& attributeIndex)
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

GS::Optional<GS::UniString> TryResolveAttributeField (
    const GS::ObjectState& parameters,
    const char* fieldName,
    API_AttrTypeID attributeType,
    bool& hasValue,
    API_AttributeIndex& outIndex)
{
    hasValue = false;

    const GS::ObjectState* attributeId = parameters.Get (fieldName);
    if (attributeId == nullptr) {
        return {};
    }

    hasValue = true;
    if (!ResolveAttributeIndex (*attributeId, attributeType, outIndex)) {
        return GS::UniString::Printf ("Invalid attribute reference in '%s'.", fieldName);
    }

    return {};
}

GS::Optional<GS::UniString> ParseStructureSelection (
    const GS::ObjectState& parameters,
    bool allowComposite,
    bool allowProfile,
    StructureSelection& selection)
{
    GS::UniString structureType;
    const bool hasStructureType = parameters.Get ("structureType", structureType);

    bool hasBuildingMaterial = false;
    bool hasComposite = false;
    bool hasProfile = false;

    {
        auto err = TryResolveAttributeField (parameters, "buildingMaterialId", API_BuildingMaterialID, hasBuildingMaterial, selection.buildingMaterial);
        if (err.HasValue ()) {
            return err;
        }
    }
    {
        auto err = TryResolveAttributeField (parameters, "compositeId", API_CompWallID, hasComposite, selection.composite);
        if (err.HasValue ()) {
            return err;
        }
    }
    {
        auto err = TryResolveAttributeField (parameters, "profileId", API_ProfileID, hasProfile, selection.profile);
        if (err.HasValue ()) {
            return err;
        }
    }

    const int explicitlyProvidedKinds = static_cast<int> (hasBuildingMaterial) + static_cast<int> (hasComposite) + static_cast<int> (hasProfile);
    if (explicitlyProvidedKinds > 1) {
        return "Only one of 'buildingMaterialId', 'compositeId' or 'profileId' may be provided at a time.";
    }

    if (hasComposite && !allowComposite) {
        return "'compositeId' is not supported for this element type.";
    }
    if (hasProfile && !allowProfile) {
        return "'profileId' is not supported for this element type.";
    }

    if (hasStructureType) {
        if (structureType == "Basic") {
            selection.kind = StructureSelectionKind::Basic;
        } else if (structureType == "Composite") {
            if (!allowComposite) {
                return "'structureType=Composite' is not supported for this element type.";
            }
            selection.kind = StructureSelectionKind::Composite;
        } else if (structureType == "Profile") {
            if (!allowProfile) {
                return "'structureType=Profile' is not supported for this element type.";
            }
            selection.kind = StructureSelectionKind::Profile;
        } else {
            return "Invalid 'structureType'. Use 'Basic', 'Composite' or 'Profile'.";
        }
    } else if (hasBuildingMaterial) {
        selection.kind = StructureSelectionKind::Basic;
    } else if (hasComposite) {
        selection.kind = StructureSelectionKind::Composite;
    } else if (hasProfile) {
        selection.kind = StructureSelectionKind::Profile;
    }

    if (selection.kind == StructureSelectionKind::Basic && (hasComposite || hasProfile)) {
        return "'structureType=Basic' cannot be combined with 'compositeId' or 'profileId'.";
    }
    if (selection.kind == StructureSelectionKind::Composite && (hasBuildingMaterial || hasProfile)) {
        return "'structureType=Composite' cannot be combined with 'buildingMaterialId' or 'profileId'.";
    }
    if (selection.kind == StructureSelectionKind::Profile && (hasBuildingMaterial || hasComposite)) {
        return "'structureType=Profile' cannot be combined with 'buildingMaterialId' or 'compositeId'.";
    }

    return {};
}

void SetOpeningSizeMask (API_Element& mask)
{
    ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, openingBase.width);
    ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, openingBase.height);
}

bool DoesWallExist (const API_Guid& wallGuid)
{
    return DoesElementExist (wallGuid, API_WallID);
}

// Archicad cannot put an opening into a polygonal wall - the DevKit's own
// Do_CreateWindow refuses the case outright ("No way to put openings into polygonal
// walls") before it ever reaches ACAPI_Element_CreateExt. Creating one anyway does not
// fail: the window or door is placed at a fixed spot inside the wall and every
// centerOffset lands in the same place, which is what #453 reports. Refusing it here
// turns a silently wrong result into an answerable error.
bool IsPolygonalWall (const API_Guid& wallGuid)
{
    API_Element wall = {};
#ifdef ServerMainVers_2600
    wall.header.type = API_WallID;
#else
    wall.header.typeID = API_WallID;
#endif
    wall.header.guid = wallGuid;
    if (ACAPI_Element_Get (&wall) != NoError) {
        return false;
    }
    return wall.wall.type == APIWtyp_Poly;
}

// An opening's base polygon is built from width and height, so a missing one reaches
// Archicad as an empty polygon and comes back as "Can't use empty polygon!", which says
// nothing about the field that was left out (#453). Windows and doors are NOT checked
// this way on purpose: there the size is optional and the tool defaults or the named
// favorite supply it.
GS::Optional<GS::UniString> CheckOpeningSize (const GS::ObjectState& data)
{
    const auto width = GetOptionalDouble (data, "width");
    const auto height = GetOptionalDouble (data, "height");
    if (!width.HasValue () || !height.HasValue ()) {
        return GS::UniString ("Both 'width' and 'height' are required to create an opening.");
    }
    if (width.Get () <= 0.0 || height.Get () <= 0.0) {
        return GS::UniString ("'width' and 'height' must be greater than zero.");
    }
    return {};
}

// A window or a door is created together with its Main Marker sub-element, and that marker
// lives on the floor plan: ACAPI_Element_CreateExt refuses the whole create with
// APIERR_BADDATABASE (-2130313110) when the current database is anything else, whatever the
// caller sent. That is what #532 turned out to be - the very same script created walls,
// columns, slabs and openings from the 3D window without complaint and only CreateWindows /
// CreateDoors failed, and the identical payload worked as soon as the floor plan was active.
//
// So switch the CURRENT DATABASE - not the visible window - to the floor plan around the
// create, and let the caller put the previous one back. This is the same
// ACAPI_Database_ChangeCurrentDatabase dance CreateDrawingsCommand and ChangeWindowToViewCommand
// already do, and the note in ApplicationCommands.cpp calls the current database the one
// "used by ACAPI element creation".
//
// `switched` says whether anything has to be restored: when the floor plan is already the
// current database nothing is touched, so the path that works today stays exactly as it is.
GSErrCode SwitchCurrentDatabaseToFloorPlan (API_DatabaseInfo& previousDatabase, bool& switched)
{
    switched = false;

    GSErrCode err = ACAPI_Database_GetCurrentDatabase (&previousDatabase);
    if (err != NoError) {
        return err;
    }
    if (previousDatabase.typeID == APIWind_FloorPlanID) {
        return NoError;
    }

    API_DatabaseInfo floorPlanDatabase = {};
    floorPlanDatabase.typeID = APIWind_FloorPlanID;
    err = ACAPI_Window_GetDatabaseInfo (&floorPlanDatabase);
    if (err != NoError) {
        return err;
    }

    err = ACAPI_Database_ChangeCurrentDatabase (&floorPlanDatabase);
    if (err != NoError) {
        return err;
    }

    switched = true;
    return NoError;
}

GSErrCode PrepareWindowOrDoorDefaults (API_ElemTypeID elemTypeId, API_Element& element, API_ElementMemo& memo, API_SubElement& marker)
{
    element = {};
    marker = {};
#ifdef ServerMainVers_2600
    element.header.type = elemTypeId;
#else
    element.header.typeID = elemTypeId;
#endif
    marker.subType = APISubElement_MainMarker;

    GSErrCode err = ACAPI_Element_GetDefaultsExt (&element, &memo, 1UL, &marker);
    if (err != NoError) {
        return err;
    }

    // `marker.subType` was NOT asked for with `APISubElement_NoParams`, so the call above
    // already returned the parameters of the TOOL DEFAULT marker - the window/door stamp
    // as the template, the user or a just-applied favorite configured it. Overwriting them
    // with the marker parent library part's factory values silently threw those settings
    // away (#551), and leaked the handle `GetDefaultsExt` had allocated. Keep them, and
    // leave the marker object's pen alone: `useObjPens` / `pen` are part of the very same
    // tool default. Compare `CreateSectionsCommand`, which passes the marker straight from
    // `GetDefaultsExt` to `CreateExt` without touching its parameters.
    const GSSize markerParamNum = marker.memo.params != nullptr
        ? BMGetHandleSize ((GSHandle) marker.memo.params) / sizeof (API_AddParType)
        : 0;
    if (markerParamNum > 0) {
        return NoError;
    }

    // No tool default marker parameters (a project where the Window / Door tool has never
    // been opened): fall back to the marker parent's library part, as the DevKit's own
    // window/door creation sample does. Without parameters `ACAPI_Element_CreateExt`
    // refuses the marker, so an unset pen is filled in here too.
    API_LibPart libPart = {};
#ifdef ServerMainVers_2700
    err = ACAPI_LibraryPart_GetMarkerParent (element.header.type, libPart);
#elif ServerMainVers_2600
    err = ACAPI_Goodies_GetMarkerParent (element.header.type, libPart);
#else
    err = ACAPI_Goodies (APIAny_GetMarkerParentID, (void*)&element.header.typeID, (void*)&libPart);
#endif
    if (err != NoError) {
        return NoError;
    }

    err = ACAPI_LibraryPart_Search (&libPart, false, true);
    delete libPart.location;
    if (err != NoError) {
        return err;
    }

    double a = 0.0;
    double b = 0.0;
    Int32 addParNum = 0;
    API_AddParType** markAddPars = nullptr;
    err = ACAPI_LibraryPart_GetParams (libPart.index, &a, &b, &addParNum, &markAddPars);
    if (err != NoError) {
        return err;
    }

    marker.memo.params = markAddPars;
    if (marker.subElem.object.pen <= 0) {
        marker.subElem.object.pen = 166;
    }
    marker.subElem.object.useObjPens = true;
    return NoError;
}

// Apply a named FAVORITE to the Door/Window tool defaults BEFORE
// the caller clones element/memo/marker via PrepareWindowOrDoorDefaults.
//
// The parameter is a FAVORITE name (as returned by `GetFavoritesByType
// (elementType=Door|Window)`), NOT a libpart `docu_UName`. To place a
// library part by its name instead, `libraryPartName` goes through
// ApplyWindowOrDoorLibraryPartToDefaults; a favorite also carries the
// settings saved with it.
//
// This is the workaround for `-2130313110 Failed to create door` /
// `Failed to create window` on a fresh project where the user has
// never opened the Door / Window tool — without the favorite-apply,
// `PrepareWindowOrDoorDefaults` clones empty/invalid tool defaults
// that AC's `ACAPI_Element_CreateExt` rejects. Calling this helper
// first pushes a known-good defaults snapshot into the tool, then
// the caller's PrepareWindowOrDoorDefaults clones the favorite-applied
// state (libpart, marker memo, all openingBase fields).
//
// Flow (mirrors `ApplyFavoritesToElementDefaultsCommand`):
//   1. `ACAPI_Favorite_Get(&favorite)` by name
//   2. `ACAPI_Element_ChangeDefaultsExt` with mask FULL — also passes
//      the favorite's `elementMarker` / `memoMarker` as a Main Marker
//      sub-element when present, since AC25+ recommends ChangeDefaultsExt
//      for markered element types (Door / Window).
//   3. Replay classifications, category values, user properties via
//      the existing TAPIR_Element_* helpers in `MigrationHelper.hpp`.
//      Required: some Door favorites (e.g. `Porte d'entrée`) still
//      return REFUSEDPAR after ChangeDefaultsExt alone if the
//      classifications are missing.
//
// IMPORTANT: must be invoked BEFORE PrepareWindowOrDoorDefaults so
// the marker built from `ACAPI_LibraryPart_GetMarkerParent` matches
// the favorite-applied libpart. Calling it AFTER leaves the outer
// marker stale and CreateExt fails with REFUSEDPAR.
//
// Returns NoError on success or when `favoriteName` is absent
// (caller falls back to the cloned tool defaults). Returns
// APIERR_REFUSEDPAR when the favorite resolves to a different
// element type than `expectedTypeId` (e.g. passing a Window favorite
// to CreateDoors). Otherwise returns the underlying Favorite_Get /
// ChangeDefaultsExt error code.
static GSErrCode ApplyWindowOrDoorFavoriteToDefaults (const GS::ObjectState& data, API_ElemTypeID expectedTypeId)
{
    GS::UniString favoriteName;
    if (!data.Get ("favoriteName", favoriteName)) {
        return NoError; // field absent — keep tool defaults as-is
    }
    if (favoriteName.IsEmpty ()) {
        return NoError;
    }

    API_Favorite favorite;
    favorite.name = favoriteName;
    favorite.memo.New ();
    favorite.elementMarker.New ();
    favorite.memoMarker.New ();
    favorite.properties.New ();
    favorite.classifications.New ();
    favorite.elemCategoryValues.New ();

    GSErrCode err = ACAPI_Favorite_Get (&favorite);
    const auto disposeFavoriteMemos = [&]() {
        ACAPI_DisposeElemMemoHdls (&favorite.memo.Get ());
        if (favorite.memoMarker.HasValue ()) {
            ACAPI_DisposeElemMemoHdls (&favorite.memoMarker.Get ());
        }
    };
    if (err != NoError) {
        disposeFavoriteMemos ();
        return err;
    }

    // Guard against type mismatch: a Window favorite applied to the
    // Door tool defaults (or vice versa) would silently corrupt the
    // tool state and leave the caller's PrepareWindowOrDoorDefaults
    // operating on the wrong subtype. Reject early.
#ifdef ServerMainVers_2600
    const API_ElemTypeID favoriteTypeId = favorite.element.header.type.typeID;
#else
    const API_ElemTypeID favoriteTypeId = favorite.element.header.typeID;
#endif
    if (favoriteTypeId != expectedTypeId) {
        disposeFavoriteMemos ();
        return APIERR_REFUSEDPAR;
    }

    // Push the favorite's full element state into the Door/Window tool
    // defaults. AC25+ recommends `ACAPI_Element_ChangeDefaultsExt` for
    // markered element types (API_DoorID / API_WindowID) so the marker
    // sub-element is updated in lock-step with the main element. If the
    // favorite carries a marker (`elementMarker` / `memoMarker`), pass
    // it as a Main Marker sub-element; otherwise pass `nSubElems = 0`
    // and the existing tool marker is preserved.
    API_Element mask;
    ACAPI_ELEMENT_MASK_SETFULL (mask);

    API_SubElement markerSubElement = {};
    UInt32 nSubElems = 0;
    API_SubElement* subElemsPtr = nullptr;
    if (favorite.elementMarker.HasValue () && favorite.memoMarker.HasValue ()) {
        markerSubElement.subType = APISubElement_MainMarker;
        markerSubElement.subElem = favorite.elementMarker.Get ();
        markerSubElement.memo = favorite.memoMarker.Get ();
        ACAPI_ELEMENT_MASK_SETFULL (markerSubElement.mask);
        nSubElems = 1;
        subElemsPtr = &markerSubElement;
    }

    err = ACAPI_Element_ChangeDefaultsExt (&favorite.element, favorite.memo.GetPtr (), &mask, nSubElems, subElemsPtr);
    disposeFavoriteMemos ();
    if (err != NoError) {
        return err;
    }

    // Mirror the full ApplyFavoritesToElementDefaultsCommand flow so the
    // tool defaults include the favorite's classifications, category
    // values and user-defined properties. Some Door favorites (e.g.
    // "Porte d'entrée") will not survive a subsequent CreateExt without
    // this extra metadata: ChangeDefaults alone gets accepted, but the
    // create fails with APIERR_REFUSEDPAR because mandatory classification
    // or category fields remain unset on the tool defaults.
    for (const GS::Pair<API_Guid, API_Guid>& pair : *favorite.classifications) {
        TAPIR_Element_AddClassificationItemDefault (favorite.element.header, pair.second);
    }
    for (const API_ElemCategoryValue& categoryValue : *favorite.elemCategoryValues) {
        TAPIR_Element_SetCategoryValueDefault (favorite.element.header, categoryValue);
    }
    TAPIR_Element_SetPropertiesOfDefaultElem (favorite.element.header, *favorite.properties);

    return NoError;
}

void FillDimensionDefaults (API_Element& element, const API_Coord& referencePoint, const API_Vector& direction)
{
    element.dimension.dimAppear = APIApp_Normal;
    element.dimension.textPos = APIPos_Above;
    element.dimension.textWay = APIDir_Parallel;
    element.dimension.defStaticDim = false;
    element.dimension.usedIn3D = false;
    element.dimension.horizontalText = false;
    element.dimension.refC = referencePoint;
    element.dimension.direction = direction;
}

GS::Optional<GS::UniString> ParseAssociativeDimensionPoint (const GS::ObjectState& pointData, AssociativeDimensionPoint& point)
{
    const GS::ObjectState* elementId = pointData.Get ("elementId");
    if (elementId == nullptr) {
        return "Missing required field 'elementId'.";
    }

    point.elementGuid = GetGuidFromObjectState (*elementId);
    if (point.elementGuid == APINULLGuid) {
        return "Invalid element identifier for associative dimension point.";
    }

    API_Elem_Head elementHeader = {};
    if (!LoadElementHeaderByGuid (point.elementGuid, elementHeader)) {
        return "Failed to load referenced element for associative dimension point.";
    }
    point.elementType = GetElemTypeId (elementHeader);

    pointData.Get ("line", point.line);
    pointData.Get ("inIndex", point.inIndex);

    Int32 special = 0;
    if (pointData.Get ("special", special)) {
        point.special = static_cast<char> (special);
    }

    Int32 nodeType = 0;
    if (pointData.Get ("nodeType", nodeType)) {
        point.nodeType = static_cast<short> (nodeType);
    }

    Int32 nodeStatus = 0;
    if (pointData.Get ("nodeStatus", nodeStatus)) {
        point.nodeStatus = static_cast<short> (nodeStatus);
    }

    auto nodeId = GetOptionalDouble (pointData, "nodeId");

    if (nodeId.HasValue ()) {
        if (nodeId.Get () < 0.0 || nodeId.Get () > static_cast<double> (std::numeric_limits<UInt32>::max ())) {
            return "The 'nodeId' field must be between 0 and 4294967295.";
        }
        point.nodeId = static_cast<UInt32> (nodeId.Get ());
    }

    return {};
}

GS::Optional<GS::UniString> PopulateAssociativeDimensionMemo (
    const GS::Array<AssociativeDimensionPoint>& points,
    API_Element& element,
    API_ElementMemo& memo)
{
    element.dimension.nDimElem = static_cast<Int32> (points.GetSize ());
    memo.dimElems = reinterpret_cast<API_DimElem**> (BMhAllClear (element.dimension.nDimElem * sizeof (API_DimElem)));
    if (memo.dimElems == nullptr || *memo.dimElems == nullptr) {
        return "Failed to allocate associative dimension witness data.";
    }

    for (UIndex pointIndex = 0; pointIndex < points.GetSize (); ++pointIndex) {
        const AssociativeDimensionPoint& point = points[pointIndex];
        API_DimElem& dimElem = (*memo.dimElems)[pointIndex];
#ifdef ServerMainVers_2600
        dimElem.base.base.type = API_ElemType (point.elementType);
#else
        dimElem.base.base.typeID = point.elementType;
#endif
        dimElem.base.base.guid = point.elementGuid;
        dimElem.base.base.line = point.line;
        dimElem.base.base.inIndex = point.inIndex;
        dimElem.base.base.special = point.special;
        dimElem.base.base.node_typ = point.nodeType;
        dimElem.base.base.node_status = point.nodeStatus;
        dimElem.base.base.node_id = point.nodeId;
        dimElem.note = element.dimension.defNote;
        dimElem.witnessVal = element.dimension.defWitnessVal;
        dimElem.witnessForm = element.dimension.defWitnessForm;
    }

    return {};
}

void TryApplyDimensionFloorIndex (
    const GS::Array<AssociativeDimensionPoint>& points,
    const GS::Optional<double>& floorIndex,
    API_Element& element)
{
    if (floorIndex.HasValue ()) {
        element.header.floorInd = static_cast<short> (floorIndex.Get ());
        return;
    }

    for (const AssociativeDimensionPoint& point : points) {
        API_Elem_Head elementHeader = {};
        if (LoadElementHeaderByGuid (point.elementGuid, elementHeader)) {
            element.header.floorInd = elementHeader.floorInd;
            return;
        }
    }
}

GS::Optional<GS::UniString> ParseSectionAssociativeDimensionPreset (
    const GS::UniString& presetName,
    SectionAssociativeDimensionPreset& preset)
{
    if (presetName == "WallCompositeFaces") {
        preset = SectionAssociativeDimensionPreset::WallCompositeFaces;
    } else if (presetName == "WallSkinBorders") {
        preset = SectionAssociativeDimensionPreset::WallSkinBorders;
    } else if (presetName == "SlabCompositeFaces") {
        preset = SectionAssociativeDimensionPreset::SlabCompositeFaces;
    } else if (presetName == "SlabSkinBorders") {
        preset = SectionAssociativeDimensionPreset::SlabSkinBorders;
    } else if (presetName == "BeamOrColumnRefLineEndPoints") {
        preset = SectionAssociativeDimensionPreset::BeamOrColumnRefLineEndPoints;
    } else if (presetName == "BeamOrColumnBoundingBoxCorners") {
        preset = SectionAssociativeDimensionPreset::BeamOrColumnBoundingBoxCorners;
    } else if (presetName == "DoorWindowWallHoleCorners") {
        preset = SectionAssociativeDimensionPreset::DoorWindowWallHoleCorners;
    } else if (presetName == "DoorWindowModelHotspots") {
        preset = SectionAssociativeDimensionPreset::DoorWindowModelHotspots;
    } else {
        return "Invalid 'preset' value for section associative dimension.";
    }

    return {};
}

GS::Optional<GS::UniString> LoadSectionElementAndParent (
    const API_Guid& sectionElementGuid,
    API_Element& sectionElement,
    API_Element& parentElement)
{
    sectionElement = {};
    sectionElement.header.guid = sectionElementGuid;
    if (ACAPI_Element_Get (&sectionElement) != NoError || GetElemTypeId (sectionElement.header) != API_SectElemID) {
        return "The referenced 'sectionElementId' is not a valid section element.";
    }

    parentElement = {};
#ifdef ServerMainVers_2600
    parentElement.header.type = sectionElement.sectElem.parentType;
#endif
    parentElement.header.guid = sectionElement.sectElem.parentGuid;
    if (parentElement.header.guid == APINULLGuid || ACAPI_Element_Get (&parentElement) != NoError) {
        return "Failed to load the parent element for the referenced section element.";
    }

    return {};
}

void AddSectionAssociativePoint (
    GS::Array<AssociativeDimensionPoint>& points,
    const API_Guid& sectionElementGuid,
    bool line,
    short nodeType,
    short nodeStatus,
    UInt32 nodeId,
    Int32 inIndex = 0,
    char special = 0)
{
    AssociativeDimensionPoint point;
    point.elementGuid = sectionElementGuid;
    point.elementType = API_SectElemID;
    point.line = line;
    point.inIndex = inIndex;
    point.special = special;
    point.nodeType = nodeType;
    point.nodeStatus = nodeStatus;
    point.nodeId = nodeId;
    points.Push (point);
}

GS::Optional<GS::UniString> AppendSectionAssociativeDimensionPoints (
    const GS::ObjectState& data,
    SectionAssociativeDimensionPreset preset,
    const API_Guid& sectionElementGuid,
    GS::Array<AssociativeDimensionPoint>& points,
    API_Vector& defaultDirection)
{
    API_Element sectionElement = {};
    API_Element parentElement = {};
    {
        auto error = LoadSectionElementAndParent (sectionElementGuid, sectionElement, parentElement);
        if (error.HasValue ()) {
            return error;
        }
    }

    auto requireParentType = [&] (std::initializer_list<API_ElemTypeID> allowedTypes, const char* message) -> GS::Optional<GS::UniString> {
        const API_ElemTypeID parentTypeId = GetElemTypeId (parentElement.header);
        for (API_ElemTypeID allowedType : allowedTypes) {
            if (parentTypeId == allowedType) {
                return {};
            }
        }
        return message;
    };

    switch (preset) {
        case SectionAssociativeDimensionPreset::WallCompositeFaces: {
            auto error = requireParentType ({API_WallID}, "The 'WallCompositeFaces' preset requires a wall section element.");
            if (error.HasValue ()) {
                return error;
            }
            defaultDirection = {1.0, 0.0};
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 256, 0);
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 1024, 0);
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 512, 0);
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 768, 0);
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 131, 0, 0);
            break;
        }

        case SectionAssociativeDimensionPreset::WallSkinBorders: {
            auto error = requireParentType ({API_WallID}, "The 'WallSkinBorders' preset requires a wall section element.");
            if (error.HasValue ()) {
                return error;
            }
            GS::Array<Int32> skinBorderIndices;
            if (!data.Get ("skinBorderIndices", skinBorderIndices) || skinBorderIndices.IsEmpty ()) {
                return "The 'WallSkinBorders' preset requires a non-empty 'skinBorderIndices' array.";
            }
            defaultDirection = {1.0, 0.0};
            for (Int32 skinBorderIndex : skinBorderIndices) {
                AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 1280, static_cast<UInt32> (skinBorderIndex));
            }
            break;
        }

        case SectionAssociativeDimensionPreset::SlabCompositeFaces: {
            auto error = requireParentType ({API_SlabID}, "The 'SlabCompositeFaces' preset requires a slab section element.");
            if (error.HasValue ()) {
                return error;
            }
            defaultDirection = {0.0, 1.0};
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 256, 0);
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 1024, 0);
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 512, 0);
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 768, 0);
            AddSectionAssociativePoint (points, sectionElement.header.guid, true, 131, 0, 0);
            break;
        }

        case SectionAssociativeDimensionPreset::SlabSkinBorders: {
            auto error = requireParentType ({API_SlabID}, "The 'SlabSkinBorders' preset requires a slab section element.");
            if (error.HasValue ()) {
                return error;
            }
            GS::Array<Int32> skinBorderIndices;
            if (!data.Get ("skinBorderIndices", skinBorderIndices) || skinBorderIndices.IsEmpty ()) {
                return "The 'SlabSkinBorders' preset requires a non-empty 'skinBorderIndices' array.";
            }
            defaultDirection = {0.0, 1.0};
            for (Int32 skinBorderIndex : skinBorderIndices) {
                AddSectionAssociativePoint (points, sectionElement.header.guid, true, 130, 1280, static_cast<UInt32> (skinBorderIndex));
            }
            break;
        }

        case SectionAssociativeDimensionPreset::BeamOrColumnRefLineEndPoints: {
            auto error = requireParentType ({API_BeamID, API_ColumnID}, "The 'BeamOrColumnRefLineEndPoints' preset requires a beam or column section element.");
            if (error.HasValue ()) {
                return error;
            }
            defaultDirection = {1.0, 0.0};
            AddSectionAssociativePoint (points, sectionElement.header.guid, false, 0, 0, 1049586);
            AddSectionAssociativePoint (points, sectionElement.header.guid, false, 0, 0, 2099172);
            break;
        }

        case SectionAssociativeDimensionPreset::BeamOrColumnBoundingBoxCorners: {
            auto error = requireParentType ({API_BeamID, API_ColumnID}, "The 'BeamOrColumnBoundingBoxCorners' preset requires a beam or column section element.");
            if (error.HasValue ()) {
                return error;
            }
            bool beginPlane = true;
            data.Get ("beginPlane", beginPlane);
            bool totalSizePlane = false;
            data.Get ("totalSizePlane", totalSizePlane);

            defaultDirection = {1.0, 2.0};

            const UInt32 planePart = beginPlane ? 4128768U : 8257537U;
            const UInt32 offsets[] = {0U, 12U, 4U, 48U, 60U, 52U, 16U, 28U, 20U};
            for (UInt32 offset : offsets) {
                UInt32 nodeId = planePart + offset;
                if (totalSizePlane) {
                    nodeId += 2U;
                }
                AddSectionAssociativePoint (points, sectionElement.header.guid, false, 0, 0, nodeId);
            }
            break;
        }

        case SectionAssociativeDimensionPreset::DoorWindowWallHoleCorners: {
            auto error = requireParentType ({API_WindowID, API_DoorID}, "The 'DoorWindowWallHoleCorners' preset requires a door or window section element.");
            if (error.HasValue ()) {
                return error;
            }
            bool placeOnTop = false;
            data.Get ("placeOnTop", placeOnTop);

            defaultDirection = {1.0, 0.0};
            for (Int32 pointIndex = 0; pointIndex < 4; ++pointIndex) {
                const short nodeStatus = static_cast<short> (2 + 2 * pointIndex + (placeOnTop ? 1 : 0));
                AddSectionAssociativePoint (points, sectionElement.header.guid, false, 2100, nodeStatus, 0);
            }
            break;
        }

        case SectionAssociativeDimensionPreset::DoorWindowModelHotspots: {
            auto error = requireParentType ({API_WindowID, API_DoorID}, "The 'DoorWindowModelHotspots' preset requires a door or window section element.");
            if (error.HasValue ()) {
                return error;
            }
            defaultDirection = {1.0, 0.0};
            AddSectionAssociativePoint (points, sectionElement.header.guid, false, 0, 0, 11111);
            AddSectionAssociativePoint (points, sectionElement.header.guid, false, 0, 0, 11113);
            break;
        }
    }

    return {};
}

GS::Optional<GS::UniString> BuildSectionAssociativeDimensionPoints (
    const GS::ObjectState& data,
    GS::Array<AssociativeDimensionPoint>& points,
    API_Vector& defaultDirection)
{
    GS::Array<API_Guid> sectionElementGuids;
    const GS::ObjectState* sectionElementId = data.Get ("sectionElementId");
    GS::Array<GS::ObjectState> sectionElementIds;
    const bool hasSectionElementIds = data.Get ("sectionElementIds", sectionElementIds);
    if (sectionElementId != nullptr && hasSectionElementIds) {
        return "Only one of 'sectionElementId' and 'sectionElementIds' can be given.";
    }
    if (sectionElementId != nullptr) {
        sectionElementGuids.Push (GetGuidFromObjectState (*sectionElementId));
    } else {
        for (const GS::ObjectState& sectionElementIdItem : sectionElementIds) {
            sectionElementGuids.Push (GetGuidFromObjectState (sectionElementIdItem));
        }
    }
    if (sectionElementGuids.IsEmpty ()) {
        return "Missing required field 'sectionElementId' or 'sectionElementIds'.";
    }

    GS::UniString presetName;
    if (!data.Get ("preset", presetName)) {
        return "Missing required field 'preset'.";
    }

    SectionAssociativeDimensionPreset preset;
    {
        auto error = ParseSectionAssociativeDimensionPreset (presetName, preset);
        if (error.HasValue ()) {
            return error;
        }
    }

    for (const API_Guid& sectionElementGuid : sectionElementGuids) {
        auto error = AppendSectionAssociativeDimensionPoints (data, preset, sectionElementGuid, points, defaultDirection);
        if (error.HasValue ()) {
            return error;
        }
    }

    return {};
}

GS::ObjectState CreateElementListResponse (const GS::Array<GS::ObjectState>& elementResults)
{
    GS::ObjectState response;
    const auto& elements = response.AddList<GS::ObjectState> ("elements");
    for (const auto& result : elementResults) {
        elements (result);
    }
    return response;
}

GS::ObjectState CreateExecutionResultResponse (const GS::Array<GS::ObjectState>& results)
{
    GS::ObjectState response;
    const auto& executionResults = response.AddList<GS::ObjectState> ("executionResults");
    for (const auto& result : results) {
        executionResults (result);
    }
    return response;
}

template<typename Func>
GS::ObjectState ExecuteCreateWithElements (const GS::String& commandName, Func&& createFunc)
{
    GS::Array<GS::ObjectState> results;

    API_NotifyElementType notification = {};
    notification.notifID = APINotifyElement_BeginEvents;
    AddElementNotificationClientCommand::ElementEventHandlerProc (&notification);

    ACAPI_CallUndoableCommand (commandName, [&]() -> GSErrCode {
        createFunc (results);
        return NoError;
    });

    notification = {};
    notification.notifID = APINotifyElement_EndEvents;
    AddElementNotificationClientCommand::ElementEventHandlerProc (&notification);

    return CreateElementListResponse (results);
}

template<typename Func>
GS::ObjectState ExecuteModifyWithResults (const GS::String& commandName, Func&& modifyFunc, const bool* undoRequested = nullptr)
{
    GS::Array<GS::ObjectState> results;

    ACAPI_CallUndoableCommand (commandName, [&]() -> GSErrCode {
        modifyFunc (results);
        return undoRequested != nullptr && *undoRequested ? APIERR_CANCEL : NoError;
    });

    return CreateExecutionResultResponse (results);
}

}

GS::Optional<GS::UniString> BuildSlabMemoFromGeometry (
    API_Element& element,
    API_ElementMemo& memo,
    GS::Array<GS::ObjectState>& polygonOutline,
    const GS::Array<GS::ObjectState>& polygonArcs,
    const GS::Array<GS::ObjectState>& holes)
{
    if (polygonOutline.GetSize () < 3) {
        return "'polygonOutline' must contain at least 3 coordinates.";
    }

    if (IsSame2DCoordinate (polygonOutline.GetFirst (), polygonOutline.GetLast ())) {
        polygonOutline.Pop ();
    }

    auto holesError = ValidateHoles (holes);
    if (holesError.HasValue ()) {
        return holesError;
    }

    const API_Polygon oldPoly = element.slab.poly;
    element.slab.poly.nCoords = polygonOutline.GetSize () + 1;
    element.slab.poly.nSubPolys = 1;
    element.slab.poly.nArcs = polygonArcs.GetSize ();

    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holePolygonOutline;
        GS::Array<GS::ObjectState> holePolygonArcs;
        if (GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs)) {
            element.slab.poly.nCoords += holePolygonOutline.GetSize () + 1;
            ++element.slab.poly.nSubPolys;
            element.slab.poly.nArcs += holePolygonArcs.GetSize ();
        }
    }

    // ACAPI_Element_GetDefaults does not always allocate the polygon memo handles for
    // slabs (e.g. the default slab reports nCoords but leaves memo.coords == nullptr).
    // The original size-change-only guards skipped allocation whenever the requested
    // polygon matched the default size, leaving memo.coords null and crashing
    // AddPolyToMemo with a null dereference.
    //
    // Each handle below is checked independently rather than bundled behind a single
    // coords-based guard: ACAPI_Element_GetMemo can legitimately return edgeTrims/
    // sideMaterials/vertexIDs as null even when coords itself is populated (e.g. a slab
    // that has never had a custom edge trim never materializes memo.edgeTrims), and
    // AddPolyToMemo below unconditionally writes through edgeTrims/sideMaterials whenever
    // a non-null override pointer is passed in (as it is here).
    //
    // On a real size change, existing handles are freed with BMKillHandle/BMKillPtr and
    // reallocated fresh, not resized in place with BMReallocHandle/BMReallocPtr - confirmed
    // via a real crash report (issue #452, "Fatal memory error in BMReallocPtr... Requested
    // memory size is 48 bytes" / BNValidWritePtr failure) that a handle coming back from
    // ACAPI_Element_GetMemo is not safe to hand to BMRealloc*, even though it reads back
    // non-null and its contents are valid. This is the same free-then-allocate pattern
    // already used for the Stair baseline memo rebuild elsewhere in this file.
    const Int32 nCoords    = element.slab.poly.nCoords;
    const Int32 nSubPolys  = element.slab.poly.nSubPolys;
    const Int32 nArcs      = element.slab.poly.nArcs;
    const bool  sizeChanged = (oldPoly.nCoords != nCoords);

    if (memo.coords != nullptr && sizeChanged) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.coords));
    }
    if (memo.coords == nullptr) {
        memo.coords = reinterpret_cast<API_Coord**> (BMAllocateHandle ((nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    }
    if (memo.vertexIDs != nullptr && sizeChanged) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.vertexIDs));
    }
    if (memo.vertexIDs == nullptr) {
        memo.vertexIDs = reinterpret_cast<UInt32**> (BMAllocateHandle ((nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    }
    if (memo.edgeTrims != nullptr && sizeChanged) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.edgeTrims));
    }
    if (memo.edgeTrims == nullptr) {
        memo.edgeTrims = reinterpret_cast<API_EdgeTrim**> (BMAllocateHandle ((nCoords + 1) * sizeof (API_EdgeTrim), ALLOCATE_CLEAR, 0));
    }
    if (memo.sideMaterials != nullptr && sizeChanged) {
        BMKillPtr (reinterpret_cast<GSPtr*> (&memo.sideMaterials));
    }
    if (memo.sideMaterials == nullptr) {
        memo.sideMaterials = reinterpret_cast<API_OverriddenAttribute*> (BMAllocatePtr ((nCoords + 1) * sizeof (API_OverriddenAttribute), ALLOCATE_CLEAR, 0));
    }
    const bool subPolysChanged = (oldPoly.nSubPolys != nSubPolys);
    if (memo.pends != nullptr && subPolysChanged) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.pends));
    }
    if (memo.pends == nullptr) {
        memo.pends = reinterpret_cast<Int32**> (BMAllocateHandle ((nSubPolys + 1) * sizeof (Int32), ALLOCATE_CLEAR, 0));
    }
    if (nArcs > 0) {
        const bool arcsChanged = (oldPoly.nArcs != nArcs);
        if (memo.parcs != nullptr && arcsChanged) {
            BMKillHandle (reinterpret_cast<GSHandle*> (&memo.parcs));
        }
        if (memo.parcs == nullptr) {
            memo.parcs = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (nArcs * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0));
        }
    }
    // Always rewrite vertex IDs: with the free-then-allocate pattern above, any size change
    // yields freshly zeroed (and therefore always-stale) vertex ID slots, and a same-size
    // in-place reuse still needs correct IDs recomputed for the new geometry.
    const bool needToProcessVertexIDs = true;

    const API_EdgeTrimID edgeTrimSideType = APIEdgeTrim_Vertical;
    Int32 iCoord = 1;
    Int32 iArc = 0;
    Int32 iPends = 1;
    AddPolyToMemo (polygonOutline, polygonArcs, iCoord, iArc, iPends, memo, &edgeTrimSideType, &element.slab.sideMat, needToProcessVertexIDs);

    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holePolygonOutline;
        GS::Array<GS::ObjectState> holePolygonArcs;
        if (GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs)) {
            AddPolyToMemo (holePolygonOutline, holePolygonArcs, iCoord, iArc, iPends, memo, &edgeTrimSideType, &element.slab.sideMat, needToProcessVertexIDs);
        }
    }

    // vertexIDs[0] must hold the max vertex ID used across the whole shape - an undocumented
    // ACAPI_Element_Change requirement (confirmed live in this repo's PolyLine/Hatch geometry
    // SET work) without which ACAPI_Element_Change rejects the polygon with APIERR_BADPOLY.
    // AddPolyToMemo never writes index 0 itself, so it is filled in here by scanning the IDs
    // it did write.
    if (memo.vertexIDs != nullptr) {
        UInt32 maxVertexID = 0;
        for (Int32 i = 1; i <= nCoords; ++i) {
            maxVertexID = std::max (maxVertexID, (*memo.vertexIDs)[i]);
        }
        (*memo.vertexIDs)[0] = maxVertexID;
    }

    return {};
}

// The new-style ACAPI_Polygon_InsertPolyNode/DeletePolyNode/InsertSubPoly/DeleteSubPoly functions
// (declared in ACAPI_Goodies.h) do not exist before Archicad 27 - confirmed via the DevKit headers
// directly, AC25/26 have no ACAPI_Goodies.h at all. Pre-27, the same operations are reached through
// the older, untyped ACAPI_Goodies (API_GoodiesID, void*, void*, void*, void*) dispatcher with the
// APIAny_*PolyNodeID/APIAny_*SubPolyID constants (APIdefs_Goodies.h) - these wrappers keep
// ApplySlabPolygonChange version-agnostic, mirroring the TAPIR_Browser_* pattern in
// ScriptUIPalette.cpp for the same AC25/26-vs-27+ split.
#ifdef ServerMainVers_2700
static GSErrCode TAPIR_Polygon_InsertPolyNode (API_ElementMemo* memo, Int32* nodeIndex, API_Coord* coord)
{
    return ACAPI_Polygon_InsertPolyNode (memo, nodeIndex, coord);
}
static GSErrCode TAPIR_Polygon_DeletePolyNode (API_ElementMemo* memo, Int32* nodeIndex)
{
    return ACAPI_Polygon_DeletePolyNode (memo, nodeIndex);
}
static GSErrCode TAPIR_Polygon_InsertSubPoly (API_ElementMemo* memo, API_ElementMemo* insMemo)
{
    return ACAPI_Polygon_InsertSubPoly (memo, insMemo);
}
static GSErrCode TAPIR_Polygon_DeleteSubPoly (API_ElementMemo* memo, Int32* subPolyIndex)
{
    return ACAPI_Polygon_DeleteSubPoly (memo, subPolyIndex);
}
#else
static GSErrCode TAPIR_Polygon_InsertPolyNode (API_ElementMemo* memo, Int32* nodeIndex, API_Coord* coord)
{
    return ACAPI_Goodies (APIAny_InsertPolyNodeID, memo, nodeIndex, coord);
}
static GSErrCode TAPIR_Polygon_DeletePolyNode (API_ElementMemo* memo, Int32* nodeIndex)
{
    return ACAPI_Goodies (APIAny_DeletePolyNodeID, memo, nodeIndex);
}
static GSErrCode TAPIR_Polygon_InsertSubPoly (API_ElementMemo* memo, API_ElementMemo* insMemo)
{
    return ACAPI_Goodies (APIAny_InsertSubPolyID, memo, insMemo);
}
static GSErrCode TAPIR_Polygon_DeleteSubPoly (API_ElementMemo* memo, Int32* subPolyIndex)
{
    return ACAPI_Goodies (APIAny_DeleteSubPolyID, memo, subPolyIndex);
}
#endif

// Applies a new outline/arcs/holes shape to an EXISTING slab's memo (already populated via
// ACAPI_Element_GetMemo), for use with ACAPI_Element_ChangeMemo. Uses Graphisoft's own
// polygon-editing primitives - TAPIR_Polygon_InsertPolyNode/DeletePolyNode/InsertSubPoly/
// DeleteSubPoly above, matching the DevKit's own Element_Test/Element_Modify_Polygon.cpp reference
// example for these exact element types (including API_SlabID) - to keep the coords/pends/parcs/
// vertexIDs handles obtained from GetMemo internally consistent under a point/hole count change.
// A from-scratch memo rebuild (the same approach BuildSlabMemoFromGeometry above uses for a fresh
// Create) reliably failed with APIERR_BADPOLY via ACAPI_Element_Change here whenever the point or
// subpoly count actually changed - even with every vertexIDs numbering scheme tried (sequential,
// per-contour, mirrored closing duplicates) - while these primitives, paired with
// ACAPI_Element_ChangeMemo and vertexIDs left untouched/zero for new vertices (see
// API_ElementMemo's own documented convention - existing IDs must never be renumbered, new ones
// get ID 0 for Archicad to assign), work correctly for every case tested (issue #452).
static GS::Optional<GS::UniString> ApplySlabPolygonChange (
    API_ElementMemo& memo,
    const API_OverriddenAttribute& sideMat,
    GS::Array<GS::ObjectState>& polygonOutline,
    const GS::Array<GS::ObjectState>& polygonArcs,
    const GS::Array<GS::ObjectState>& holes)
{
    if (polygonOutline.GetSize () < 3) {
        return "'polygonOutline' must contain at least 3 coordinates.";
    }
    if (IsSame2DCoordinate (polygonOutline.GetFirst (), polygonOutline.GetLast ())) {
        polygonOutline.Pop ();
    }
    if (memo.coords == nullptr || memo.pends == nullptr) {
        return "Slab has no polygon data to modify.";
    }
    // Validate before Step 1 below deletes the existing holes - a mis-shaped hole entry must fail
    // the item instead of being skipped after the original holes are already gone.
    auto holesError = ValidateHoles (holes);
    if (holesError.HasValue ()) {
        return holesError;
    }

    // A from-scratch memo rebuild (matching CreateSlabs, and BuildMeshPolyMemoFromGeometry's own
    // proven-working pattern for ModifyMeshes) plus ACAPI_Element_Change reliably fails with
    // APIERR_BADPOLY here whenever nCoords changes at all - confirmed live on the plain point-count
    // case alone (no holes involved), so this is not a vertexIDs-numbering issue as first assumed
    // (tried: global sequential, global with the closing duplicate mirroring the first point, and
    // per-contour restart - all three failed identically). Graphisoft's own polygon-editing
    // primitives - ACAPI_Polygon_InsertPolyNode/DeletePolyNode/InsertSubPoly/DeleteSubPoly, used by
    // the DevKit's own reference example (Element_Test/Element_Modify_Polygon.cpp, targeting the
    // same element types including API_SlabID) together with ACAPI_Element_ChangeMemo - keep the
    // existing GetMemo-provided handles' internal consistency intact across a size change, which a
    // full replacement apparently cannot always reproduce. They document that memo's coords/pends/
    // parcs/vertexIDs handles "must be initialized"; ACAPI_Element_GetMemo can legitimately leave
    // vertexIDs/parcs null (e.g. a slab with no per-edge customization/arcs), so those are seeded
    // here first.
    if (memo.vertexIDs == nullptr) {
        // Per Graphisoft's own API_ElementMemo documentation: "If you retrieve an array of
        // vertices, edges or contours with ACAPI_Element_GetMemo, do not change the IDs in these
        // arrays. New vertices, edges and contours should be inserted with ID = 0." "Initialized"
        // (as InsertPolyNode/DeleteSubPoly/etc. require) means the handle must exist at the right
        // size, not that it must be pre-filled with a manually invented ID scheme - Archicad
        // itself assigns real IDs to zero-ID vertices. Earlier attempts at manually numbering this
        // (global sequential, per-contour restart, with/without mirroring the closing duplicate)
        // were all guesses at an ID scheme Archicad was never asking for.
        const Int32 existingNCoords = (Int32) (BMGetHandleSize ((GSHandle) memo.coords) / sizeof (API_Coord)) - 1;
        memo.vertexIDs = reinterpret_cast<UInt32**> (BMAllocateHandle ((existingNCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    }
    if (memo.parcs == nullptr) {
        memo.parcs = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (0, ALLOCATE_CLEAR, 0));
    }

    // Step 1: remove every existing hole (subpoly index >= 2), highest index first so earlier
    // deletions don't shift the indices of subpolys not yet processed.
    const Int32 nSubPolys = (Int32) (BMGetHandleSize ((GSHandle) memo.pends) / sizeof (Int32)) - 1;
    for (Int32 subPolyIndex = nSubPolys; subPolyIndex >= 2; --subPolyIndex) {
        Int32 idx = subPolyIndex;
        GSErrCode err = TAPIR_Polygon_DeleteSubPoly (&memo, &idx);
        if (err != NoError) {
            return "Failed to remove an existing slab hole.";
        }
    }

    // Step 2: resize the main outline (subpoly 1) to the requested point count by repeatedly
    // inserting/deleting node 1 - the coordinate value used for an inserted placeholder node does
    // not matter, every point is overwritten with the real final coordinates right after.
    Int32 outlineCount = (*memo.pends)[1] - 1; // real points, excluding the closing duplicate
    const Int32 desiredOutlineCount = (Int32) polygonOutline.GetSize ();
    while (outlineCount > desiredOutlineCount) {
        Int32 idx = 1;
        GSErrCode err = TAPIR_Polygon_DeletePolyNode (&memo, &idx);
        if (err != NoError) {
            return "Failed to adjust the slab outline's point count.";
        }
        --outlineCount;
    }
    while (outlineCount < desiredOutlineCount) {
        // Per Graphisoft's own DevKit reference example (Do_Poly_InsertNode), nodeIndex is set to
        // the clicked edge's begin-node index + 1 - i.e. the position the NEW node will occupy
        // (shifting what was there up by one), not "insert after this existing node" as the header
        // doc's wording alone suggests. To insert between existing nodes 1 and 2, that means
        // nodeIndex = 2, not 1.
        Int32 idx = 2;
        const API_Coord& p1 = (*memo.coords)[1];
        const API_Coord& p2 = (*memo.coords)[2];
        API_Coord placeholder = {(p1.x + p2.x) / 2.0, (p1.y + p2.y) / 2.0};
        GSErrCode err = TAPIR_Polygon_InsertPolyNode (&memo, &idx, &placeholder);
        if (err != NoError) {
            return "Failed to adjust the slab outline's point count.";
        }
        ++outlineCount;
    }

    for (Int32 i = 0; i < desiredOutlineCount; ++i) {
        (*memo.coords)[i + 1] = Get2DCoordinateFromObjectState (polygonOutline[i]);
    }
    (*memo.coords)[desiredOutlineCount + 1] = (*memo.coords)[1];

    // Resized to the EXACT new arc count, not just overwritten in place: reusing a stale-sized
    // handle left old arc entries beyond the new count untouched (e.g. going from 2 arcs to 1, or
    // to 0, silently kept the old 2nd arc around) - confirmed live, arcs "stuck" across modify
    // calls that were supposed to remove/replace them.
    {
        const GS::Array<API_PolyArc> arcs = GetPolyArcs (polygonArcs, 1);
        if (memo.parcs != nullptr) {
            BMKillHandle (reinterpret_cast<GSHandle*> (&memo.parcs));
        }
        if (!arcs.IsEmpty ()) {
            memo.parcs = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (arcs.GetSize () * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0));
            for (UIndex i = 0; i < arcs.GetSize (); ++i) {
                (*memo.parcs)[i] = arcs[i];
            }
        } else {
            memo.parcs = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (0, ALLOCATE_CLEAR, 0));
        }
    }

    // Step 3: add the requested holes back, each as a fresh subpoly.
    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holePolygonOutline;
        GS::Array<GS::ObjectState> holePolygonArcs;
        if (!GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs) || holePolygonOutline.GetSize () < 3) {
            continue;
        }
        const Int32 holeNCoords = (Int32) holePolygonOutline.GetSize ();
        API_ElementMemo insMemo = {};
        const GS::OnExit insCleanup ([&insMemo] () { ACAPI_DisposeElemMemoHdls (&insMemo); });
        // +2, not +1: index 0 is the unused dummy slot and index holeNCoords+1 holds the closing
        // duplicate point written below - allocating only holeNCoords+1 slots left that last write
        // one element past the end of the handle, corrupting adjacent heap memory (a delayed,
        // hard-to-diagnose C0000374 crash reported by Archicad much later during an unrelated
        // commit - confirmed live by reproducing it on a plain hole-add).
        insMemo.coords = reinterpret_cast<API_Coord**> (BMAllocateHandle ((holeNCoords + 2) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
        for (Int32 i = 0; i < holeNCoords; ++i) {
            (*insMemo.coords)[i + 1] = Get2DCoordinateFromObjectState (holePolygonOutline[i]);
        }
        (*insMemo.coords)[holeNCoords + 1] = (*insMemo.coords)[1];
        insMemo.pends = reinterpret_cast<Int32**> (BMAllocateHandle (2 * sizeof (Int32), ALLOCATE_CLEAR, 0));
        (*insMemo.pends)[0] = 0;
        (*insMemo.pends)[1] = holeNCoords + 1;
        if (!holePolygonArcs.IsEmpty ()) {
            const GS::Array<API_PolyArc> holeArcs = GetPolyArcs (holePolygonArcs, 1);
            insMemo.parcs = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (holeArcs.GetSize () * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0));
            for (UIndex i = 0; i < holeArcs.GetSize (); ++i) {
                (*insMemo.parcs)[i] = holeArcs[i];
            }
        }
        GSErrCode err = TAPIR_Polygon_InsertSubPoly (&memo, &insMemo);
        if (err != NoError) {
            return "Failed to add a slab hole.";
        }
    }

    // edgeTrims/sideMaterials are not touched by the Insert/Delete primitives above (per their own
    // documentation - "other memo handles are not touched"), so they are resized fresh to match the
    // final coordinate count. edgeTrims is a plain Handle (BMKillHandle+BMAllocateHandle is safe);
    // sideMaterials is a raw Ptr, and BMReallocPtr on a GetMemo-provided one reliably corrupted the
    // heap (issue #452's original crash report) - so it is freed and reallocated fresh too, never
    // resized in place. Despite the DevKit's own Do_Poly_InsertNode/DeleteNode reference example
    // treating this as unnecessary for API_SlabID and using APIMemoMask_Polygon alone for
    // ACAPI_Element_ChangeMemo, using that narrower mask here reproducibly failed with
    // APIERR_BADPARS on this exact hole-removal case - live-confirmed; the combined mask plus this
    // rebuild is what actually works for hole add/remove, multi-hole, and arcs.
    const Int32 finalNCoords = (Int32) (BMGetHandleSize ((GSHandle) memo.coords) / sizeof (API_Coord)) - 1;
    if (memo.edgeTrims != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.edgeTrims));
    }
    memo.edgeTrims = reinterpret_cast<API_EdgeTrim**> (BMAllocateHandle ((finalNCoords + 1) * sizeof (API_EdgeTrim), ALLOCATE_CLEAR, 0));
    if (memo.sideMaterials != nullptr) {
        BMKillPtr (reinterpret_cast<GSPtr*> (&memo.sideMaterials));
    }
    memo.sideMaterials = reinterpret_cast<API_OverriddenAttribute*> (BMAllocatePtr ((finalNCoords + 1) * sizeof (API_OverriddenAttribute), ALLOCATE_CLEAR, 0));
    for (Int32 i = 1; i <= finalNCoords; ++i) {
        (*memo.edgeTrims)[i].sideType = APIEdgeTrim_Vertical;
        memo.sideMaterials[i] = sideMat;
    }

    return {};
}

// Global scope (not the anonymous namespace below) - these implement the CommandBase.hpp
// declarations shared with ElementCommands.cpp (Wall's Get side); a definition inside the
// anonymous namespace has internal linkage and is a distinct entity from the header's
// external-linkage declaration, which made every call site ambiguous between the two.
GS::UniString ElemDisplayOptionToString (API_ElemDisplayOptionsID displayOption)
{
    switch (displayOption) {
        case API_StandardWithAbstract: return "StandardWithAbstract";
        case API_CutOnly:              return "CutOnly";
        case API_OutLinesOnly:         return "OutLinesOnly";
        case API_AbstractAll:          return "AbstractAll";
        case API_CutAll:               return "CutAll";
        case API_Standard:
        default:                       return "Standard";
    }
}

bool ElemDisplayOptionFromString (const GS::UniString& s, API_ElemDisplayOptionsID& out)
{
    if (s == "Standard")                { out = API_Standard; return true; }
    if (s == "StandardWithAbstract")     { out = API_StandardWithAbstract; return true; }
    if (s == "CutOnly")                  { out = API_CutOnly; return true; }
    if (s == "OutLinesOnly")             { out = API_OutLinesOnly; return true; }
    if (s == "AbstractAll")              { out = API_AbstractAll; return true; }
    if (s == "CutAll")                   { out = API_CutAll; return true; }
    return false;
}

GS::UniString ViewDepthLimitationToString (API_ElemViewDepthLimitationsID viewDepthLimitation)
{
    switch (viewDepthLimitation) {
        case API_ToAbsoluteLimit: return "ToAbsoluteLimit";
        case API_EntireElement:   return "EntireElement";
        case API_ToFloorPlanRange:
        default:                  return "ToFloorPlanRange";
    }
}

bool ViewDepthLimitationFromString (const GS::UniString& s, API_ElemViewDepthLimitationsID& out)
{
    if (s == "ToFloorPlanRange") { out = API_ToFloorPlanRange; return true; }
    if (s == "ToAbsoluteLimit")  { out = API_ToAbsoluteLimit; return true; }
    if (s == "EntireElement")    { out = API_EntireElement; return true; }
    return false;
}

GS::UniString BeamVisibleLinesToString (API_BeamVisibleLinesID value)
{
    switch (value) {
        case APIBeamLineHideAlways: return "HideAlways";
        case APIBeamLineByMVO:      return "ByMVO";
        case APIBeamLineShowAlways:
        default:                    return "ShowAlways";
    }
}

bool BeamVisibleLinesFromString (const GS::UniString& s, API_BeamVisibleLinesID& out)
{
    if (s == "ShowAlways") { out = APIBeamLineShowAlways; return true; }
    if (s == "HideAlways") { out = APIBeamLineHideAlways; return true; }
    if (s == "ByMVO")      { out = APIBeamLineByMVO; return true; }
    return false;
}

GS::UniString ElemProjectionModeToString (API_ElemProjectionModesID value)
{
    switch (value) {
        case API_Projected: return "Projected";
        case API_Hybrid:    return "Hybrid";
        case API_Symbolic:
        default:            return "Symbolic";
    }
}

bool ElemProjectionModeFromString (const GS::UniString& s, API_ElemProjectionModesID& out)
{
    if (s == "Symbolic")  { out = API_Symbolic; return true; }
    if (s == "Projected") { out = API_Projected; return true; }
    if (s == "Hybrid")    { out = API_Hybrid; return true; }
    return false;
}

namespace {

void AddAdditionalPolyToMemo (
    const GS::Array<GS::ObjectState>& coords,
    const GS::Array<GS::ObjectState>& arcs,
    Int32& iCoord,
    Int32& iArc,
    Int32& iPends,
    API_ElementMemo& memo)
{
    const Int32 startIndex = iCoord;
    for (const GS::ObjectState& coord : coords) {
        (*memo.additionalPolyCoords)[iCoord++] = Get2DCoordinateFromObjectState (coord);
    }

    (*memo.additionalPolyCoords)[iCoord] = (*memo.additionalPolyCoords)[startIndex];
    (*memo.additionalPolyPends)[iPends++] = iCoord;
    ++iCoord;

    const GS::Array<API_PolyArc> polyArcs = GetPolyArcs (arcs, startIndex);
    for (const API_PolyArc& polyArc : polyArcs) {
        (*memo.additionalPolyParcs)[iArc++] = polyArc;
    }
}

GS::Optional<GS::UniString> BuildRoofMemoFromGeometry (
    API_Element& element,
    API_ElementMemo& memo,
    GS::Array<GS::ObjectState>& polygonOutline,
    const GS::Array<GS::ObjectState>& polygonArcs,
    const GS::Array<GS::ObjectState>& holes)
{
    if (polygonOutline.GetSize () < 3) {
        return "'polygonOutline' must contain at least 3 coordinates.";
    }

    if (IsSame2DCoordinate (polygonOutline.GetFirst (), polygonOutline.GetLast ())) {
        polygonOutline.Pop ();
    }

    auto holesError = ValidateHoles (holes);
    if (holesError.HasValue ()) {
        return holesError;
    }

    element.roof.u.polyRoof.pivotPolygon.nCoords = polygonOutline.GetSize () + 1;
    element.roof.u.polyRoof.pivotPolygon.nSubPolys = 1;
    element.roof.u.polyRoof.pivotPolygon.nArcs = polygonArcs.GetSize ();

    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holePolygonOutline;
        GS::Array<GS::ObjectState> holePolygonArcs;
        if (GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs)) {
            element.roof.u.polyRoof.pivotPolygon.nCoords += holePolygonOutline.GetSize () + 1;
            ++element.roof.u.polyRoof.pivotPolygon.nSubPolys;
            element.roof.u.polyRoof.pivotPolygon.nArcs += holePolygonArcs.GetSize ();
        }
    }

    // GetDefaults typically leaves the roof pivot-polygon memo handles null, and
    // BMReallocHandle does not allocate from a null handle (it returns null), which would
    // crash AddAdditionalPolyToMemo with a null dereference. Allocate fresh when null
    // (same fix as the slab path); only resize an existing handle with BMReallocHandle.
    const Int32 roofNCoords   = element.roof.u.polyRoof.pivotPolygon.nCoords;
    const Int32 roofNSubPolys = element.roof.u.polyRoof.pivotPolygon.nSubPolys;
    const Int32 roofNArcs     = element.roof.u.polyRoof.pivotPolygon.nArcs;
    memo.additionalPolyCoords = reinterpret_cast<API_Coord**> (memo.additionalPolyCoords == nullptr
        ? BMAllocateHandle ((roofNCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0)
        : BMReallocHandle (reinterpret_cast<GSHandle> (memo.additionalPolyCoords), (roofNCoords + 1) * sizeof (API_Coord), REALLOC_CLEAR, 0));
    memo.additionalPolyPends = reinterpret_cast<Int32**> (memo.additionalPolyPends == nullptr
        ? BMAllocateHandle ((roofNSubPolys + 1) * sizeof (Int32), ALLOCATE_CLEAR, 0)
        : BMReallocHandle (reinterpret_cast<GSHandle> (memo.additionalPolyPends), (roofNSubPolys + 1) * sizeof (Int32), REALLOC_CLEAR, 0));
    if (roofNArcs > 0) {
        memo.additionalPolyParcs = reinterpret_cast<API_PolyArc**> (memo.additionalPolyParcs == nullptr
            ? BMAllocateHandle (roofNArcs * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0)
            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.additionalPolyParcs), roofNArcs * sizeof (API_PolyArc), REALLOC_CLEAR, 0));
    }

    Int32 iCoord = 1;
    Int32 iArc = 0;
    Int32 iPends = 1;
    AddAdditionalPolyToMemo (polygonOutline, polygonArcs, iCoord, iArc, iPends, memo);

    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holePolygonOutline;
        GS::Array<GS::ObjectState> holePolygonArcs;
        if (GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs)) {
            AddAdditionalPolyToMemo (holePolygonOutline, holePolygonArcs, iCoord, iArc, iPends, memo);
        }
    }

    // A multi-plane roof (API_PolyRoofData) needs a pivot polygon (set above via the
    // additionalPoly* memo) and a contour polygon. With API_OffsetOverhang the contour
    // polygon is derived automatically by offsetting the pivot polygon (see
    // Do_CreatePolyRoof in the DevKit's Element_Test example), so no contour memo has to
    // be built here. The tool default can be API_ContourOverhang, which would require
    // explicit contour data - force the offset mode instead; eavesOverHang keeps the tool
    // default unless the optional 'eavesOverhang' parameter was applied.
    element.roof.u.polyRoof.overHangType = API_OffsetOverhang;

    return {};
}

GS::Optional<GS::UniString> BuildPlaneRoofMemoFromGeometry (
    API_Element& element,
    API_ElementMemo& memo,
    GS::Array<GS::ObjectState>& polygonOutline,
    const GS::Array<GS::ObjectState>& polygonArcs,
    const GS::Array<GS::ObjectState>& holes)
{
    if (polygonOutline.GetSize () < 3) {
        return "'polygonOutline' must contain at least 3 coordinates.";
    }

    if (IsSame2DCoordinate (polygonOutline.GetFirst (), polygonOutline.GetLast ())) {
        polygonOutline.Pop ();
    }

    auto holesError = ValidateHoles (holes);
    if (holesError.HasValue ()) {
        return holesError;
    }

    element.roof.u.planeRoof.poly.nCoords = polygonOutline.GetSize () + 1;
    element.roof.u.planeRoof.poly.nSubPolys = 1;
    element.roof.u.planeRoof.poly.nArcs = polygonArcs.GetSize ();

    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holePolygonOutline;
        GS::Array<GS::ObjectState> holePolygonArcs;
        if (GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs)) {
            element.roof.u.planeRoof.poly.nCoords += holePolygonOutline.GetSize () + 1;
            ++element.roof.u.planeRoof.poly.nSubPolys;
            element.roof.u.planeRoof.poly.nArcs += holePolygonArcs.GetSize ();
        }
    }

    // GetDefaults typically leaves the roof polygon memo handles null; BMReallocHandle
    // does not allocate from a null handle, so allocate fresh when null (same pattern as
    // the slab path). The edge trims / side materials are optional for roofs and left out.
    const Int32 nCoords   = element.roof.u.planeRoof.poly.nCoords;
    const Int32 nSubPolys = element.roof.u.planeRoof.poly.nSubPolys;
    const Int32 nArcs     = element.roof.u.planeRoof.poly.nArcs;
    memo.coords = reinterpret_cast<API_Coord**> (memo.coords == nullptr
        ? BMAllocateHandle ((nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0)
        : BMReallocHandle (reinterpret_cast<GSHandle> (memo.coords), (nCoords + 1) * sizeof (API_Coord), REALLOC_CLEAR, 0));
    memo.pends = reinterpret_cast<Int32**> (memo.pends == nullptr
        ? BMAllocateHandle ((nSubPolys + 1) * sizeof (Int32), ALLOCATE_CLEAR, 0)
        : BMReallocHandle (reinterpret_cast<GSHandle> (memo.pends), (nSubPolys + 1) * sizeof (Int32), REALLOC_CLEAR, 0));
    if (nArcs > 0) {
        memo.parcs = reinterpret_cast<API_PolyArc**> (memo.parcs == nullptr
            ? BMAllocateHandle (nArcs * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0)
            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.parcs), nArcs * sizeof (API_PolyArc), REALLOC_CLEAR, 0));
    }

    Int32 iCoord = 1;
    Int32 iArc = 0;
    Int32 iPends = 1;
    AddPolyToMemo (polygonOutline, polygonArcs, iCoord, iArc, iPends, memo, nullptr, nullptr, false);

    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holePolygonOutline;
        GS::Array<GS::ObjectState> holePolygonArcs;
        if (GetHoleGeometry (hole, holePolygonOutline, holePolygonArcs)) {
            AddPolyToMemo (holePolygonOutline, holePolygonArcs, iCoord, iArc, iPends, memo, nullptr, nullptr, false);
        }
    }

    return {};
}

GS::Optional<GS::UniString> ApplyWallStructure (
    API_Element& element,
    API_Element* mask,
    const GS::ObjectState& details,
    bool& changed)
{
    StructureSelection selection;
    auto error = ParseStructureSelection (details, true, true, selection);
    if (error.HasValue ()) {
        return error;
    }

    if (selection.kind == StructureSelectionKind::Unspecified) {
        return {};
    }

    switch (selection.kind) {
        case StructureSelectionKind::Basic:
            element.wall.modelElemStructureType = API_BasicStructure;
            if (selection.buildingMaterial != APIInvalidAttributeIndex) {
                element.wall.buildingMaterial = selection.buildingMaterial;
            }
            element.wall.composite = APIInvalidAttributeIndex;
            element.wall.profileAttr = APIInvalidAttributeIndex;
            if (element.wall.type == APIWtyp_Poly) {
                element.wall.type = APIWtyp_Normal;
            }
            break;
        case StructureSelectionKind::Composite:
            element.wall.modelElemStructureType = API_CompositeStructure;
            if (selection.composite != APIInvalidAttributeIndex) {
                element.wall.composite = selection.composite;
            }
            element.wall.profileAttr = APIInvalidAttributeIndex;
            if (element.wall.type == APIWtyp_Poly) {
                element.wall.type = APIWtyp_Normal;
            }
            break;
        case StructureSelectionKind::Profile:
            element.wall.modelElemStructureType = API_ProfileStructure;
            if (selection.profile != APIInvalidAttributeIndex) {
                element.wall.profileAttr = selection.profile;
            }
            // Note: unlike Basic/Composite above, wall.type (the plan outline shape) is left
            // untouched here - it is orthogonal to modelElemStructureType (the cross section),
            // same relationship as profileType/slantAlpha for a Slanted/Trapez wall. Forcing
            // APIWtyp_Poly here previously made ACAPI_Element_Create/_Change fail outright,
            // since a Poly wall needs an actual polygon memo that neither CreateWalls nor
            // ModifyWalls builds.
            break;
        case StructureSelectionKind::Unspecified:
            break;
    }

    if (mask != nullptr) {
        ACAPI_ELEMENT_MASK_SET ((*mask), API_WallType, modelElemStructureType);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_WallType, buildingMaterial);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_WallType, composite);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_WallType, profileAttr);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_WallType, type);
    }
    changed = true;
    return {};
}

GS::Optional<GS::UniString> ApplyRoofStructure (
    API_Element& element,
    API_Element* mask,
    const GS::ObjectState& details,
    bool& changed)
{
    StructureSelection selection;
    auto error = ParseStructureSelection (details, true, false, selection);
    if (error.HasValue ()) {
        return error;
    }

    if (selection.kind == StructureSelectionKind::Unspecified) {
        return {};
    }

    switch (selection.kind) {
        case StructureSelectionKind::Basic:
            element.roof.shellBase.modelElemStructureType = API_BasicStructure;
            if (selection.buildingMaterial != APIInvalidAttributeIndex) {
                element.roof.shellBase.buildingMaterial = selection.buildingMaterial;
            }
            element.roof.shellBase.composite = APIInvalidAttributeIndex;
            break;
        case StructureSelectionKind::Composite:
            element.roof.shellBase.modelElemStructureType = API_CompositeStructure;
            if (selection.composite != APIInvalidAttributeIndex) {
                element.roof.shellBase.composite = selection.composite;
            }
            break;
        case StructureSelectionKind::Profile:
        case StructureSelectionKind::Unspecified:
            break;
    }

    if (mask != nullptr) {
        ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, shellBase.modelElemStructureType);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, shellBase.buildingMaterial);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, shellBase.composite);
    }
    changed = true;
    return {};
}

} // namespace

// Defined OUTSIDE the anonymous namespace: ExtendedElementCommands.hpp declares it
// for CreateSlabsCommand in ElementCreationCommands.cpp, so it needs external linkage.
// Inside the namespace it would be a second, internal function: the call in
// ModifySlabsCommand becomes ambiguous (C2668) and the declared one is never defined.
GS::Optional<GS::UniString> ApplySlabStructure (
    API_Element& element,
    API_Element* mask,
    const GS::ObjectState& details,
    bool& changed)
{
    StructureSelection selection;
    auto error = ParseStructureSelection (details, true, false, selection);
    if (error.HasValue ()) {
        return error;
    }

    if (selection.kind == StructureSelectionKind::Unspecified) {
        return {};
    }

    switch (selection.kind) {
        case StructureSelectionKind::Basic:
            element.slab.modelElemStructureType = API_BasicStructure;
            if (selection.buildingMaterial != APIInvalidAttributeIndex) {
                element.slab.buildingMaterial = selection.buildingMaterial;
            }
            element.slab.composite = APIInvalidAttributeIndex;
            break;
        case StructureSelectionKind::Composite:
            element.slab.modelElemStructureType = API_CompositeStructure;
            if (selection.composite != APIInvalidAttributeIndex) {
                element.slab.composite = selection.composite;
            }
            break;
        case StructureSelectionKind::Profile:
        case StructureSelectionKind::Unspecified:
            break;
    }

    if (mask != nullptr) {
        ACAPI_ELEMENT_MASK_SET ((*mask), API_SlabType, modelElemStructureType);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_SlabType, buildingMaterial);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_SlabType, composite);
    }
    changed = true;
    return {};
}

namespace {

static void MergeStoryVisibility (const GS::ObjectState& os, API_StoryVisibility& visibility);

bool ApplyWallDetails (API_Element& element, API_Element& mask, const GS::ObjectState& details)
{
    bool changed = false;
    GS::UniString geometryType;
    if (details.Get ("geometryType", geometryType)) {
        // Only Straight/Trapezoid are settable here: Polygonal would need a full outline/arc
        // memo (like ModifySlabs' polygonOutline), which the wall's Modify command does not
        // take as input at all yet. This is the plan outline shape (wall.type), unrelated to
        // profileType/slantAlpha/slantBeta below (the cross section shape).
        if (geometryType == "Trapezoid") {
            element.wall.type = APIWtyp_Trapez;
            ACAPI_ELEMENT_MASK_SET (mask, API_WallType, type);
            changed = true;
        } else if (geometryType == "Straight") {
            element.wall.type = APIWtyp_Normal;
            ACAPI_ELEMENT_MASK_SET (mask, API_WallType, type);
            changed = true;
        }
    }
    auto begCoordinate = GetOptionalCoordinate2D (details, "begCoordinate");
    if (begCoordinate.HasValue ()) {
        element.wall.begC = begCoordinate.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, begC);
        changed = true;
    }
    auto endCoordinate = GetOptionalCoordinate2D (details, "endCoordinate");
    if (endCoordinate.HasValue ()) {
        element.wall.endC = endCoordinate.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, endC);
        changed = true;
    }
    auto arcAngle = GetOptionalDouble (details, "arcAngle");
    if (arcAngle.HasValue ()) {
        element.wall.angle = arcAngle.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, angle);
        changed = true;
    }
    auto height = GetOptionalDouble (details, "height");
    if (height.HasValue ()) {
        element.wall.height = height.Get ();
        element.wall.relativeTopStory = 0;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, height);
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, relativeTopStory);
        changed = true;
    }
    auto offset = GetOptionalDouble (details, "offset");
    if (offset.HasValue ()) {
        element.wall.offset = offset.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, offset);
        changed = true;
    }
    auto thickness = GetOptionalDouble (details, "thickness");
    if (thickness.HasValue ()) {
        element.wall.thickness = thickness.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, thickness);
        changed = true;
    }
    auto bottomOffset = GetOptionalDouble (details, "bottomOffset");
    if (bottomOffset.HasValue ()) {
        element.wall.bottomOffset = bottomOffset.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, bottomOffset);
        changed = true;
    }
    GS::UniString referenceLineLocationStr;
    if (details.Get ("referenceLineLocation", referenceLineLocationStr)) {
        element.wall.referenceLineLocation = WallReferenceLineLocationFromString (referenceLineLocationStr);
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, referenceLineLocation);
        changed = true;
    }
    GS::UniString profileTypeStr;
    if (details.Get ("profileType", profileTypeStr)) {
        // Distinct from geometryType/wall.type above: this is the cross section shape
        // (APISect_*), not the plan outline. slantAlpha/slantBeta only have an effect once
        // this is set to Slanted (Poly is not settable here - it needs a profile attribute
        // wired through a separate mechanism, out of scope).
        if (profileTypeStr == "Slanted") {
            element.wall.profileType = APISect_Slanted;
            ACAPI_ELEMENT_MASK_SET (mask, API_WallType, profileType);
            changed = true;
        } else if (profileTypeStr == "Trapez") {
            element.wall.profileType = APISect_Trapez;
            ACAPI_ELEMENT_MASK_SET (mask, API_WallType, profileType);
            changed = true;
        } else if (profileTypeStr == "Normal") {
            element.wall.profileType = APISect_Normal;
            ACAPI_ELEMENT_MASK_SET (mask, API_WallType, profileType);
            changed = true;
        }
    }
    auto slantAlpha = GetOptionalDouble (details, "slantAlpha");
    if (slantAlpha.HasValue ()) {
        element.wall.slantAlpha = slantAlpha.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, slantAlpha);
        changed = true;
    }
    auto slantBeta = GetOptionalDouble (details, "slantBeta");
    if (slantBeta.HasValue ()) {
        element.wall.slantBeta = slantBeta.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, slantBeta);
        changed = true;
    }
    auto topOffset = GetOptionalDouble (details, "topOffset");
    if (topOffset.HasValue ()) {
        element.wall.topOffset = topOffset.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, topOffset);
        changed = true;
    }
    auto relativeTopStory = GetOptionalDouble (details, "relativeTopStory");
    if (relativeTopStory.HasValue ()) {
        element.wall.relativeTopStory = static_cast<short> (relativeTopStory.Get ());
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, relativeTopStory);
        changed = true;
    }
    GS::UniString zoneRelStr;
    if (details.Get ("zoneRel", zoneRelStr)) {
        element.wall.zoneRel = ZoneRelFromString (zoneRelStr);
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, zoneRel);
        changed = true;
    }
    GS::ObjectState visibilityOs;
    if (details.Get ("visibility", visibilityOs)) {
        MergeStoryVisibility (visibilityOs, element.wall.visibility);
        // ACAPI_ELEMENT_MASK_SET would mark only the first member of the structure (showOnHome).
        std::memset (&reinterpret_cast<API_WallType*> (&mask)->visibility, 0xFF, sizeof (API_StoryVisibility));
        changed = true;
        if (!details.Contains ("isAutoOnStoryVisibility")) {
            // isAutoOnStoryVisibility defaults to true on a wall, in which case Archicad
            // recomputes 'visibility' from the wall's vertical extent and silently discards
            // whatever was just requested above - explicitly setting 'visibility' only makes
            // sense once auto mode is off, so turn it off unless the caller says otherwise.
            element.wall.isAutoOnStoryVisibility = false;
            ACAPI_ELEMENT_MASK_SET (mask, API_WallType, isAutoOnStoryVisibility);
        }
    }
    bool isAutoOnStoryVisibility = false;
    if (details.Get ("isAutoOnStoryVisibility", isAutoOnStoryVisibility)) {
        element.wall.isAutoOnStoryVisibility = isAutoOnStoryVisibility;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, isAutoOnStoryVisibility);
        changed = true;
    }
    GS::ObjectState referenceMaterialOs;
    if (details.Get ("referenceMaterial", referenceMaterialOs)) {
        element.wall.refMat = GetOverriddenMaterialFromObjectState (referenceMaterialOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, refMat);
        changed = true;
    }
    GS::ObjectState oppositeMaterialOs;
    if (details.Get ("oppositeMaterial", oppositeMaterialOs)) {
        element.wall.oppMat = GetOverriddenMaterialFromObjectState (oppositeMaterialOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, oppMat);
        changed = true;
    }
    GS::ObjectState sideMaterialOs;
    if (details.Get ("sideMaterial", sideMaterialOs)) {
        element.wall.sidMat = GetOverriddenMaterialFromObjectState (sideMaterialOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, sidMat);
        changed = true;
    }
#ifdef ServerMainVers_2700
    GS::ObjectState cutFillPenOs;
    if (details.Get ("cutFillPen", cutFillPenOs)) {
        element.wall.cutFillPen = GetOverriddenPenFromObjectState (cutFillPenOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, cutFillPen);
        changed = true;
    }
    GS::ObjectState cutFillBackgroundPenOs;
    if (details.Get ("cutFillBackgroundPen", cutFillBackgroundPenOs)) {
        element.wall.cutFillBackgroundPen = GetOverriddenPenFromObjectState (cutFillBackgroundPenOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, cutFillBackgroundPen);
        changed = true;
    }
#endif
    short contourPen = 0;
    if (details.Get ("contourPen", contourPen)) {
        element.wall.contPen = contourPen;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, contPen);
        changed = true;
    }
    short contourPen3D = 0;
    if (details.Get ("contourPen3D", contourPen3D)) {
        element.wall.contPen3D = contourPen3D;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, contPen3D);
        changed = true;
    }
    const GS::ObjectState* contourLineTypeId = details.Get ("contourLineTypeId");
    if (contourLineTypeId != nullptr) {
        element.wall.contLtype = GetAttributeIndexFromGuid (API_LinetypeID, GetGuidFromObjectState (*contourLineTypeId));
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, contLtype);
        changed = true;
    }
    const GS::ObjectState* belowViewLineTypeId = details.Get ("belowViewLineTypeId");
    if (belowViewLineTypeId != nullptr) {
        element.wall.belowViewLineType = GetAttributeIndexFromGuid (API_LinetypeID, GetGuidFromObjectState (*belowViewLineTypeId));
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, belowViewLineType);
        changed = true;
    }
    short aboveViewLinePen = 0;
    if (details.Get ("aboveViewLinePen", aboveViewLinePen)) {
        element.wall.aboveViewLinePen = aboveViewLinePen;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, aboveViewLinePen);
        changed = true;
    }
    const GS::ObjectState* aboveViewLineTypeId = details.Get ("aboveViewLineTypeId");
    if (aboveViewLineTypeId != nullptr) {
        element.wall.aboveViewLineType = GetAttributeIndexFromGuid (API_LinetypeID, GetGuidFromObjectState (*aboveViewLineTypeId));
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, aboveViewLineType);
        changed = true;
    }
    GS::UniString displayOptionStr;
    if (details.Get ("displayOption", displayOptionStr)) {
        API_ElemDisplayOptionsID displayOption;
        if (ElemDisplayOptionFromString (displayOptionStr, displayOption)) {
            element.wall.displayOption = displayOption;
            ACAPI_ELEMENT_MASK_SET (mask, API_WallType, displayOption);
            changed = true;
        }
    }
    GS::UniString viewDepthLimitationStr;
    if (details.Get ("viewDepthLimitation", viewDepthLimitationStr)) {
        API_ElemViewDepthLimitationsID viewDepthLimitation;
        if (ViewDepthLimitationFromString (viewDepthLimitationStr, viewDepthLimitation)) {
            element.wall.viewDepthLimitation = viewDepthLimitation;
            ACAPI_ELEMENT_MASK_SET (mask, API_WallType, viewDepthLimitation);
            changed = true;
        }
    }
    // connectionPriority and junctionSequence are deliberately not accepted here - confirmed
    // live, including with two walls forming an actual T junction, that Archicad ignores
    // writes to both. They are exposed read-only via GetDetailsOfElements instead.
    bool useCompositePriority = false;
    if (details.Get ("useCompositePriority", useCompositePriority)) {
        element.wall.useCompositePriority = useCompositePriority;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, useCompositePriority);
        changed = true;
    }
    const GS::ObjectState* linkToSettingsOs = details.Get ("linkToSettings");
    if (linkToSettingsOs != nullptr) {
        Int32 homeDiff = 0;
        if (linkToSettingsOs->Get ("homeStoryDifference", homeDiff)) {
            element.wall.linkToSettings.homeStoryDifference = static_cast<short> (homeDiff);
        }
        bool newCreationMode = false;
        if (linkToSettingsOs->Get ("newCreationMode", newCreationMode)) {
            element.wall.linkToSettings.newCreationMode = newCreationMode;
        }
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, linkToSettings);
        changed = true;
    }
    bool inheritEndSurface = false;
    if (details.Get ("inheritEndSurface", inheritEndSurface)) {
        element.wall.inheritEndSurface = inheritEndSurface;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, inheritEndSurface);
        changed = true;
    }
    bool alignTexture = false;
    if (details.Get ("alignTexture", alignTexture)) {
        element.wall.alignTexture = alignTexture;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, alignTexture);
        changed = true;
    }
    bool polyCanChange = false;
    if (details.Get ("polyCanChange", polyCanChange)) {
        element.wall.polyCanChange = polyCanChange;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, polyCanChange);
        changed = true;
    }
    bool materialsChained = false;
    if (details.Get ("materialsChained", materialsChained)) {
        element.wall.materialsChained = materialsChained;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, materialsChained);
        changed = true;
    }
    double logHeight = 0.0;
    if (details.Get ("logHeight", logHeight)) {
        element.wall.logHeight = logHeight;
        ACAPI_ELEMENT_MASK_SET (mask, API_WallType, logHeight);
        changed = true;
    }
    return changed;
}

GS::Optional<GS::UniString> ApplyRoofLevels (API_Element& element, API_Element* mask, const GS::ObjectState& details, bool& changed)
{
    GS::Array<GS::ObjectState> roofLevels;
    if (!details.Get ("levels", roofLevels)) {
        return {};
    }

    if (roofLevels.IsEmpty () || roofLevels.GetSize () > 16) {
        return "'levels' must contain between 1 and 16 level definitions.";
    }

    double previousHeight = -1.0e18;
    element.roof.u.polyRoof.levelNum = static_cast<short> (roofLevels.GetSize ());
    for (UIndex i = 0; i < roofLevels.GetSize (); ++i) {
        double levelHeight = 0.0;
        double levelAngle = 0.0;
        if (!roofLevels[i].Get ("levelHeight", levelHeight) || !roofLevels[i].Get ("levelAngle", levelAngle)) {
            return "Each roof level must contain 'levelHeight' and 'levelAngle'.";
        }
        if (levelAngle <= 0.0) {
            return "'levelAngle' must be greater than zero.";
        }
        if (levelHeight < previousHeight) {
            return "'levels' must be ordered by non-decreasing 'levelHeight'.";
        }

        element.roof.u.polyRoof.levelData[i].levelHeight = levelHeight;
        element.roof.u.polyRoof.levelData[i].levelAngle = levelAngle;
        previousHeight = levelHeight;
    }

    if (mask != nullptr) {
        ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, u.polyRoof.levelNum);
        ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, u.polyRoof.levelData);
    }
    changed = true;
    return {};
}

bool ApplySlabDetails (API_Element& element, API_Element& mask, const GS::ObjectState& details, const Stories& stories)
{
    bool changed = false;
    auto thickness = GetOptionalDouble (details, "thickness");
    if (thickness.HasValue ()) {
        element.slab.thickness = thickness.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, thickness);
        changed = true;
    }

    auto zCoordinate = GetOptionalDouble (details, "zCoordinate");

    if (zCoordinate.HasValue ()) {
        const auto floorIndexAndOffset = GetFloorIndexAndOffset (zCoordinate.Get (), stories);
        element.header.floorInd = floorIndexAndOffset.first;
        element.slab.level = floorIndexAndOffset.second;
        ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, floorInd);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, level);
        changed = true;
    }

    GS::UniString referencePlaneLocationStr;
    if (details.Get ("referencePlaneLocation", referencePlaneLocationStr)) {
        element.slab.referencePlaneLocation = SlabReferencePlaneLocationFromString (referencePlaneLocationStr);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, referencePlaneLocation);
        changed = true;
    }

    GS::ObjectState topMaterialOs;
    if (details.Get ("topMaterial", topMaterialOs)) {
        element.slab.topMat = GetOverriddenMaterialFromObjectState (topMaterialOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, topMat);
        changed = true;
    }
    GS::ObjectState sideMaterialOs;
    if (details.Get ("sideMaterial", sideMaterialOs)) {
        element.slab.sideMat = GetOverriddenMaterialFromObjectState (sideMaterialOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, sideMat);
        changed = true;
    }
    GS::ObjectState bottomMaterialOs;
    if (details.Get ("bottomMaterial", bottomMaterialOs)) {
        element.slab.botMat = GetOverriddenMaterialFromObjectState (bottomMaterialOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, botMat);
        changed = true;
    }
#ifdef ServerMainVers_2700
    GS::ObjectState cutFillPenOs;
    if (details.Get ("cutFillPen", cutFillPenOs)) {
        element.slab.cutFillPen = GetOverriddenPenFromObjectState (cutFillPenOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, cutFillPen);
        changed = true;
    }
    GS::ObjectState cutFillBackgroundPenOs;
    if (details.Get ("cutFillBackgroundPen", cutFillBackgroundPenOs)) {
        element.slab.cutFillBackgroundPen = GetOverriddenPenFromObjectState (cutFillBackgroundPenOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, cutFillBackgroundPen);
        changed = true;
    }
#endif

    GS::ObjectState floorFillOs;
    if (details.Get ("floorFill", floorFillOs)) {
        floorFillOs.Get ("use", element.slab.useFloorFill);
        Int32 foregroundPen = 0;
        if (floorFillOs.Get ("foregroundPen", foregroundPen)) {
            element.slab.floorFillPen = static_cast<short> (foregroundPen);
        }
        Int32 backgroundPen = 0;
        if (floorFillOs.Get ("backgroundPen", backgroundPen)) {
            element.slab.floorFillBGPen = static_cast<short> (backgroundPen);
        }
        GS::ObjectState fillIdOs;
        if (floorFillOs.Get ("fillId", fillIdOs)) {
            element.slab.floorFillInd = GetAttributeIndexFromGuid (API_FilltypeID, GetGuidFromObjectState (fillIdOs));
        }
        floorFillOs.Get ("use3DHatching", element.slab.use3DHatching);
        GS::ObjectState orientationOs;
        if (floorFillOs.Get ("orientation", orientationOs)) {
            element.slab.hatchOrientation = GetHatchOrientationFromObjectState (orientationOs);
        }
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, useFloorFill);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, floorFillPen);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, floorFillBGPen);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, floorFillInd);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, use3DHatching);
        ACAPI_ELEMENT_MASK_SET (mask, API_SlabType, hatchOrientation);
        changed = true;
    }

    return changed;
}

GS::Optional<GS::UniString> ApplyRoofDetails (
    API_Element& element,
    API_Element* mask,
    const GS::ObjectState& details,
    const Stories& stories,
    bool& changed)
{
    auto thickness = GetOptionalDouble (details, "thickness");
    if (thickness.HasValue ()) {
        element.roof.shellBase.thickness = thickness.Get ();
        if (mask != nullptr) {
            ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, shellBase.thickness);
        }
        changed = true;
    }

    auto level = GetOptionalDouble (details, "level");

    if (level.HasValue ()) {
        const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (details, "floorIndex", level.Get (), stories);
        element.header.floorInd = floorIndexAndOffset.first;
        element.roof.shellBase.level = floorIndexAndOffset.second;
        if (mask != nullptr) {
            ACAPI_ELEMENT_MASK_SET ((*mask), API_Elem_Head, floorInd);
            ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, shellBase.level);
        }
        changed = true;
    }

    auto eavesOverhang = GetOptionalDouble (details, "eavesOverhang");

    if (eavesOverhang.HasValue ()) {
        element.roof.u.polyRoof.overHangType = API_OffsetOverhang;
        element.roof.u.polyRoof.eavesOverHang = eavesOverhang.Get ();
        if (mask != nullptr) {
            ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, u.polyRoof.overHangType);
            ACAPI_ELEMENT_MASK_SET ((*mask), API_RoofType, u.polyRoof.eavesOverHang);
        }
        changed = true;
    }

    return ApplyRoofLevels (element, mask, details, changed);
}

bool ApplyColumnDetails (API_Element& element, API_Element& mask, const GS::ObjectState& details, const Stories& stories)
{
    bool changed = false;
    auto origin = GetOptionalCoordinate2D (details, "origin");
    if (origin.HasValue ()) {
        element.column.origoPos = origin.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, origoPos);
        changed = true;
    }
    auto zCoordinate = GetOptionalDouble (details, "zCoordinate");
    if (zCoordinate.HasValue ()) {
        const auto floorIndexAndOffset = GetFloorIndexAndOffset (zCoordinate.Get (), stories);
        element.header.floorInd = floorIndexAndOffset.first;
        element.column.bottomOffset = floorIndexAndOffset.second;
        ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, floorInd);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, bottomOffset);
        changed = true;
    }
    auto height = GetOptionalDouble (details, "height");
    if (height.HasValue ()) {
        element.column.height = height.Get ();
        element.column.relativeTopStory = 0;
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, height);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, relativeTopStory);
        changed = true;
    }
    auto bottomOffset = GetOptionalDouble (details, "bottomOffset");
    if (bottomOffset.HasValue ()) {
        element.column.bottomOffset = bottomOffset.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, bottomOffset);
        changed = true;
    }
    auto axisRotationAngle = GetOptionalDouble (details, "axisRotationAngle");
    if (axisRotationAngle.HasValue ()) {
        element.column.axisRotationAngle = axisRotationAngle.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, axisRotationAngle);
        changed = true;
    }
    GS::UniString coreAnchor;
    if (details.Get ("coreAnchor", coreAnchor)) {
        element.column.coreAnchor = static_cast<short> (AnchorIdFromString (coreAnchor));
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, coreAnchor);
        changed = true;
    }
    bool isSlanted = false;
    if (details.Get ("isSlanted", isSlanted)) {
        element.column.isSlanted = isSlanted;
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, isSlanted);
        changed = true;
    }
    auto slantAngle = GetOptionalDouble (details, "slantAngle");
    if (slantAngle.HasValue ()) {
        element.column.slantAngle = slantAngle.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, slantAngle);
        // Same as for beams: without isSlanted the column stays vertical and the angle is
        // discarded. An explicit isSlanted (handled above) wins over this default.
        bool explicitIsSlanted = false;
        if (!details.Get ("isSlanted", explicitIsSlanted)) {
            element.column.isSlanted = (slantAngle.Get () != 0.0);
            ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, isSlanted);
        }
        changed = true;
    }
    auto slantDirectionAngle = GetOptionalDouble (details, "slantDirectionAngle");
    if (slantDirectionAngle.HasValue ()) {
        element.column.slantDirectionAngle = slantDirectionAngle.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, slantDirectionAngle);
        changed = true;
    }
    bool isFlipped = false;
    if (details.Get ("isFlipped", isFlipped)) {
        element.column.isFlipped = isFlipped;
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, isFlipped);
        changed = true;
    }
    bool wrapping = false;
    if (details.Get ("wrapping", wrapping)) {
        element.column.wrapping = wrapping;
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, wrapping);
        changed = true;
    }
    auto topOffset = GetOptionalDouble (details, "topOffset");
    if (topOffset.HasValue ()) {
        element.column.topOffset = topOffset.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, topOffset);
        changed = true;
    }
    auto relativeTopStory = GetOptionalDouble (details, "relativeTopStory");
    if (relativeTopStory.HasValue ()) {
        element.column.relativeTopStory = static_cast<short> (relativeTopStory.Get ());
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, relativeTopStory);
        changed = true;
    }
#ifdef ServerMainVers_2700
    GS::ObjectState cutFillPenOs;
    if (details.Get ("cutFillPen", cutFillPenOs)) {
        element.column.cutFillPen = GetOverriddenPenFromObjectState (cutFillPenOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, cutFillPen);
        changed = true;
    }
    GS::ObjectState cutFillBackgroundPenOs;
    if (details.Get ("cutFillBackgroundPen", cutFillBackgroundPenOs)) {
        element.column.cutFillBackgroundPen = GetOverriddenPenFromObjectState (cutFillBackgroundPenOs);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, cutFillBackgroundPen);
        changed = true;
    }
#endif
    GS::ObjectState coverFillOs;
    if (details.Get ("coverFill", coverFillOs)) {
        coverFillOs.Get ("use", element.column.useCoverFill);
        coverFillOs.Get ("useFromSurface", element.column.useCoverFillFromSurface);
        coverFillOs.Get ("orientationComesFrom3D", element.column.coverFillOrientationComesFrom3D);
        GS::ObjectState fillIdOs;
        if (coverFillOs.Get ("fillId", fillIdOs)) {
            element.column.coverFillType = GetAttributeIndexFromGuid (API_FilltypeID, GetGuidFromObjectState (fillIdOs));
        }
        Int32 foregroundPen = 0;
        if (coverFillOs.Get ("foregroundPen", foregroundPen)) {
            element.column.coverFillForegroundPen = static_cast<short> (foregroundPen);
        }
        Int32 backgroundPen = 0;
        if (coverFillOs.Get ("backgroundPen", backgroundPen)) {
            element.column.coverFillBackgroundPen = static_cast<short> (backgroundPen);
        }
        GS::UniString transformationTypeStr;
        if (coverFillOs.Get ("transformationType", transformationTypeStr)) {
            element.column.coverFillTransformationType = CoverFillTransformationTypeFromString (transformationTypeStr);
        }
        GS::ObjectState transformationOs;
        if (coverFillOs.Get ("transformation", transformationOs)) {
            element.column.coverFillTransformation = GetCoverFillTransformationFromObjectState (transformationOs);
        }
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, useCoverFill);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, useCoverFillFromSurface);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, coverFillOrientationComesFrom3D);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, coverFillType);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, coverFillForegroundPen);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, coverFillBackgroundPen);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, coverFillTransformationType);
        ACAPI_ELEMENT_MASK_SET (mask, API_ColumnType, coverFillTransformation);
        changed = true;
    }
    return changed;
}

// Story visibility is merged, so that a partial object leaves the other members as they are.
static void MergeStoryVisibility (const GS::ObjectState& os, API_StoryVisibility& visibility)
{
    os.Get ("showOnHome", visibility.showOnHome);
    os.Get ("showAllAbove", visibility.showAllAbove);
    os.Get ("showAllBelow", visibility.showAllBelow);
    Int32 stories = 0;
    if (os.Get ("showRelAbove", stories)) {
        visibility.showRelAbove = static_cast<short> (stories);
    }
    if (os.Get ("showRelBelow", stories)) {
        visibility.showRelBelow = static_cast<short> (stories);
    }
}

static void MergeLinkToSettings (const GS::ObjectState& os, API_LinkToSettings& link)
{
    Int32 homeStoryDifference = 0;
    if (os.Get ("homeStoryDifference", homeStoryDifference)) {
        link.homeStoryDifference = static_cast<short> (homeStoryDifference);
    }
    os.Get ("newCreationMode", link.newCreationMode);
}

// layerIndex or layerId of a Beam or a Mesh. The layer has to exist and must not be locked.
static GS::Optional<GS::UniString> ApplyLayerFields (API_Element& element, API_Element& mask, const GS::ObjectState& os, bool& changed)
{
    const GS::ObjectState* layerIdOs = os.Get ("layerId");
    Int32 layerIndex = 0;
    const bool hasLayerIndex = os.Get ("layerIndex", layerIndex);
    if (layerIdOs == nullptr && !hasLayerIndex) {
        return {};
    }
    if (layerIdOs != nullptr && hasLayerIndex) {
        return GS::UniString ("Give either 'layerIndex' or 'layerId', not both.");
    }

    API_Attribute layer = {};
    layer.header.typeID = API_LayerID;
    if (layerIdOs != nullptr) {
        layer.header.guid = GetGuidFromObjectState (*layerIdOs);
    } else {
        layer.header.index = ACAPI_CreateAttributeIndex (layerIndex);
    }
    if (ACAPI_Attribute_Get (&layer) != NoError) {
        return GS::UniString ("'layerIndex' / 'layerId' does not refer to an existing layer.");
    }
    if ((layer.header.flags & APILay_Locked) != 0) {
        return GS::UniString ("The given layer is locked.");
    }
    element.header.layer = layer.header.index;
    ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, layer);
    changed = true;
    return {};
}

// The other settings of the element header that a tool dialog offers for a Beam or a Mesh.
static GS::Optional<GS::UniString> ApplyRenovationField (API_Element& element, API_Element& mask, const GS::ObjectState& os, bool& changed)
{
    GS::UniString status;
    if (!os.Get ("renovationStatus", status)) {
        return {};
    }
    if (status == "Existing") {
        element.header.renovationStatus = API_ExistingStatus;
    } else if (status == "New") {
        element.header.renovationStatus = API_NewStatus;
    } else if (status == "Demolished") {
        element.header.renovationStatus = API_DemolishedStatus;
    } else {
        return GS::UniString ("Invalid 'renovationStatus': ") + status;
    }
    ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, renovationStatus);
    changed = true;
    return {};
}

// Field setters of ApplyBeamSettings and ApplyMeshSettings: each one writes a member and its mask
// bit only when the JSON field is present. They expect 'os', 'mask' and 'changed' in scope.
#define TAPIR_PEN_FIELD(structType, target, jsonName, member) { \
    Int32 penValue = 0; \
    if (os.Get (jsonName, penValue)) { \
        target.member = static_cast<short> (penValue); \
        ACAPI_ELEMENT_MASK_SET (mask, structType, member); \
        changed = true; \
    } \
}
#define TAPIR_LINETYPE_FIELD(structType, target, jsonName, member) { \
    Int32 lineTypeValue = 0; \
    if (os.Get (jsonName, lineTypeValue)) { \
        if (lineTypeValue < 0) { \
            return GS::UniString ("'" jsonName "' must not be negative."); \
        } \
        target.member = ACAPI_CreateAttributeIndex (lineTypeValue); \
        ACAPI_ELEMENT_MASK_SET (mask, structType, member); \
        changed = true; \
    } \
}
#define TAPIR_BOOL_FIELD(structType, target, jsonName, member) { \
    bool boolValue = false; \
    if (os.Get (jsonName, boolValue)) { \
        target.member = boolValue; \
        ACAPI_ELEMENT_MASK_SET (mask, structType, member); \
        changed = true; \
    } \
}
#define TAPIR_ENUM_FIELD(structType, target, jsonName, member, enumType, fromString) { \
    GS::UniString enumString; \
    if (os.Get (jsonName, enumString)) { \
        enumType enumValue; \
        if (!fromString (enumString, enumValue)) { \
            return GS::UniString ("Invalid '" jsonName "': ") + enumString; \
        } \
        target.member = enumValue; \
        ACAPI_ELEMENT_MASK_SET (mask, structType, member); \
        changed = true; \
    } \
}
// ACAPI_ELEMENT_MASK_SET marks only the first byte of a member, and for a structure that selects
// only its first member: measured on API_StoryVisibility, where showOnHome changed and the others
// did not. This one marks the members of a structure too.
#define TAPIR_MASK_WHOLE_MEMBER(structType, member) \
    std::memset (&reinterpret_cast<structType*> (&mask)->member, 0xFF, sizeof (reinterpret_cast<structType*> (&mask)->member))
#define TAPIR_VISIBILITY_FIELD(structType, target, jsonName, member) { \
    GS::ObjectState visibilityOs; \
    if (os.Get (jsonName, visibilityOs)) { \
        MergeStoryVisibility (visibilityOs, target.member); \
        TAPIR_MASK_WHOLE_MEMBER (structType, member); \
        changed = true; \
    } \
}
#define TAPIR_LINK_FIELD(structType, target) { \
    GS::ObjectState linkOs; \
    if (os.Get ("linkToSettings", linkOs)) { \
        MergeLinkToSettings (linkOs, target.linkToSettings); \
        TAPIR_MASK_WHOLE_MEMBER (structType, linkToSettings); \
        changed = true; \
    } \
}
#define TAPIR_OVERRIDDEN_PEN_FIELD(structType, target, jsonName, member) { \
    GS::ObjectState overriddenPenOs; \
    if (os.Get (jsonName, overriddenPenOs)) { \
        target.member = GetOverriddenPenFromObjectState (overriddenPenOs); \
        ACAPI_ELEMENT_MASK_SET (mask, structType, member); \
        changed = true; \
    } \
}
#define TAPIR_MATERIAL_FIELD(structType, target, jsonName, member) { \
    GS::ObjectState materialOs; \
    if (os.Get (jsonName, materialOs)) { \
        target.member = GetOverriddenMaterialFromObjectState (materialOs); \
        ACAPI_ELEMENT_MASK_SET (mask, structType, member); \
        changed = true; \
    } \
}

// Every Beam setting that lives in API_BeamType and is written the same way by CreateBeams and
// ModifyBeams. See docs/private/beam-mesh-field-map.md.
static GS::Optional<GS::UniString> ApplyBeamSettings (API_Element& element, API_Element& mask, const GS::ObjectState& os, bool& changed)
{
    GS::Optional<GS::UniString> headerError = ApplyLayerFields (element, mask, os, changed);
    if (!headerError.HasValue ()) {
        headerError = ApplyRenovationField (element, mask, os, changed);
    }
    if (headerError.HasValue ()) {
        return headerError;
    }

    API_BeamType& beam = element.beam;
    TAPIR_ENUM_FIELD (API_BeamType, beam, "showReferenceAxis", showReferenceAxis, API_BeamVisibleLinesID, BeamVisibleLinesFromString);
    TAPIR_ENUM_FIELD (API_BeamType, beam, "showContourLines", showContourLines, API_BeamVisibleLinesID, BeamVisibleLinesFromString);
    TAPIR_PEN_FIELD (API_BeamType, beam, "referencePen", refPen);
    TAPIR_LINETYPE_FIELD (API_BeamType, beam, "referenceLineTypeIndex", refLtype);
    TAPIR_PEN_FIELD (API_BeamType, beam, "cutContourPen", cutContourLinePen);
    TAPIR_LINETYPE_FIELD (API_BeamType, beam, "cutContourLineTypeIndex", cutContourLineType);
    TAPIR_PEN_FIELD (API_BeamType, beam, "uncutLinePen", belowViewLinePen);
    TAPIR_LINETYPE_FIELD (API_BeamType, beam, "uncutLineTypeIndex", belowViewLineType);
    TAPIR_PEN_FIELD (API_BeamType, beam, "overheadLinePen", aboveViewLinePen);
    TAPIR_LINETYPE_FIELD (API_BeamType, beam, "overheadLineTypeIndex", aboveViewLineType);
    TAPIR_PEN_FIELD (API_BeamType, beam, "hiddenLinePen", hiddenLinePen);
    TAPIR_LINETYPE_FIELD (API_BeamType, beam, "hiddenLineTypeIndex", hiddenLineType);
    TAPIR_ENUM_FIELD (API_BeamType, beam, "displayOption", displayOption, API_ElemDisplayOptionsID, ElemDisplayOptionFromString);
    TAPIR_ENUM_FIELD (API_BeamType, beam, "viewDepthLimitation", viewDepthLimitation, API_ElemViewDepthLimitationsID, ViewDepthLimitationFromString);
    TAPIR_ENUM_FIELD (API_BeamType, beam, "uncutProjectionMode", uncutProjectionMode, API_ElemProjectionModesID, ElemProjectionModeFromString);
    TAPIR_ENUM_FIELD (API_BeamType, beam, "overheadProjectionMode", overheadProjectionMode, API_ElemProjectionModesID, ElemProjectionModeFromString);
    TAPIR_VISIBILITY_FIELD (API_BeamType, beam, "visibility", visibility);
    TAPIR_BOOL_FIELD (API_BeamType, beam, "isAutoOnStoryVisibility", isAutoOnStoryVisibility);
    // With the automatic visibility on, Archicad overwrites an explicit one.
    if (os.Contains ("visibility") && !os.Contains ("isAutoOnStoryVisibility")) {
        beam.isAutoOnStoryVisibility = false;
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, isAutoOnStoryVisibility);
    }
    TAPIR_LINK_FIELD (API_BeamType, beam);
    TAPIR_BOOL_FIELD (API_BeamType, beam, "isFlipped", isFlipped);

    Int32 sequence = 0;
    if (os.Get ("sequence", sequence)) {
        beam.sequence = sequence;
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, sequence);
        changed = true;
    }

    GS::UniString beamShapeStr;
    if (os.Get ("beamShape", beamShapeStr)) {
        if (beamShapeStr == "HorizontallyCurved") {
            beam.beamShape = API_HorizontallyCurvedBeam;
        } else if (beamShapeStr == "VerticallyCurved") {
            beam.beamShape = API_VerticallyCurvedBeam;
        } else if (beamShapeStr == "Straight") {
            beam.beamShape = API_StraightBeam;
            // Archicad derives the curved shape back from a remaining curve.
            if (!os.Contains ("arcAngle")) {
                beam.curveAngle = 0.0;
                ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, curveAngle);
            }
            if (!os.Contains ("verticalCurveHeight")) {
                beam.verticalCurveHeight = 0.0;
                ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, verticalCurveHeight);
            }
        } else {
            return GS::UniString ("Invalid 'beamShape': ") + beamShapeStr;
        }
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, beamShape);
        changed = true;
    }

    GS::ObjectState holeDefaultsOs;
    if (os.Get ("holeDefaults", holeDefaultsOs)) {
        GS::UniString holeType;
        if (holeDefaultsOs.Get ("type", holeType)) {
            beam.holeType = (holeType == "Circular") ? APIBHole_Circular : APIBHole_Rectangular;
            ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, holeType);
        }
        if (holeDefaultsOs.Get ("showContour", beam.holeContureOn)) {
            ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, holeContureOn);
        }
        if (holeDefaultsOs.Get ("width", beam.holeWidth)) {
            ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, holeWidth);
        }
        if (holeDefaultsOs.Get ("height", beam.holeHeight)) {
            ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, holeHeight);
        }
        if (holeDefaultsOs.Get ("level", beam.holeLevel)) {
            ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, holeLevel);
        }
        changed = true;
    }

#ifdef ServerMainVers_2700
    TAPIR_OVERRIDDEN_PEN_FIELD (API_BeamType, beam, "cutFillPen", cutFillPen);
    TAPIR_OVERRIDDEN_PEN_FIELD (API_BeamType, beam, "cutFillBackgroundPen", cutFillBackgroundPen);
#endif

    GS::ObjectState coverFillOs;
    if (os.Get ("coverFill", coverFillOs)) {
        coverFillOs.Get ("use", beam.useCoverFill);
        coverFillOs.Get ("useFromSurface", beam.useCoverFillFromSurface);
        coverFillOs.Get ("orientationComesFrom3D", beam.coverFillOrientationComesFrom3D);
        GS::ObjectState fillIdOs;
        if (coverFillOs.Get ("fillId", fillIdOs)) {
            if (!ResolveAttributeIndex (fillIdOs, API_FilltypeID, beam.coverFillType)) {
                return GS::UniString ("Invalid 'coverFill.fillId'.");
            }
        }
        Int32 foregroundPen = 0;
        if (coverFillOs.Get ("foregroundPen", foregroundPen)) {
            beam.coverFillForegroundPen = static_cast<short> (foregroundPen);
        }
        Int32 backgroundPen = 0;
        if (coverFillOs.Get ("backgroundPen", backgroundPen)) {
            beam.coverFillBackgroundPen = static_cast<short> (backgroundPen);
        }
        GS::UniString transformationTypeStr;
        if (coverFillOs.Get ("transformationType", transformationTypeStr)) {
            beam.coverFillTransformationType = CoverFillTransformationTypeFromString (transformationTypeStr);
        }
        GS::ObjectState transformationOs;
        if (coverFillOs.Get ("transformation", transformationOs)) {
            beam.coverFillTransformation = GetCoverFillTransformationFromObjectState (transformationOs);
        }
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, useCoverFill);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, useCoverFillFromSurface);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, coverFillOrientationComesFrom3D);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, coverFillType);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, coverFillForegroundPen);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, coverFillBackgroundPen);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, coverFillTransformationType);
        TAPIR_MASK_WHOLE_MEMBER (API_BeamType, coverFillTransformation);
        changed = true;
    }
    return {};
}

// Every Mesh setting of API_MeshType that CreateMeshes and ModifyMeshes did not have before. The
// existing fields (level, skirt, ridges, showLines, contourPen, levelPen, lineTypeIndex) stay where
// they were. See docs/private/beam-mesh-field-map.md.
static GS::Optional<GS::UniString> ApplyMeshSettingsImpl (API_Element& element, API_Element& mask, const GS::ObjectState& os, bool& changed)
{
    GS::Optional<GS::UniString> headerError = ApplyLayerFields (element, mask, os, changed);
    if (!headerError.HasValue ()) {
        headerError = ApplyRenovationField (element, mask, os, changed);
    }
    if (headerError.HasValue ()) {
        return headerError;
    }

    API_MeshType& mesh = element.mesh;
    // API_MeshType has two visibilities; 'visibility' is the shorthand for both.
    TAPIR_VISIBILITY_FIELD (API_MeshType, mesh, "visibility", visibilityCont);
    TAPIR_VISIBILITY_FIELD (API_MeshType, mesh, "visibility", visibilityFill);
    TAPIR_VISIBILITY_FIELD (API_MeshType, mesh, "contourVisibility", visibilityCont);
    TAPIR_VISIBILITY_FIELD (API_MeshType, mesh, "fillVisibility", visibilityFill);
    TAPIR_LINK_FIELD (API_MeshType, mesh);
    TAPIR_PEN_FIELD (API_MeshType, mesh, "sectionContourPen", sectContPen);
#ifdef ServerMainVers_2700
    TAPIR_OVERRIDDEN_PEN_FIELD (API_MeshType, mesh, "cutFillPen", cutFillPen);
    TAPIR_OVERRIDDEN_PEN_FIELD (API_MeshType, mesh, "cutFillBackgroundPen", cutFillBackgroundPen);
#endif
    TAPIR_MATERIAL_FIELD (API_MeshType, mesh, "topMaterial", topMat);
    TAPIR_MATERIAL_FIELD (API_MeshType, mesh, "sideMaterial", sideMat);
    TAPIR_MATERIAL_FIELD (API_MeshType, mesh, "bottomMaterial", botMat);
    TAPIR_BOOL_FIELD (API_MeshType, mesh, "materialsChained", materialsChained);

    GS::ObjectState coverFillOs;
    if (os.Get ("coverFill", coverFillOs)) {
        if (coverFillOs.Get ("use", mesh.useFloorFill)) {
            ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, useFloorFill);
        }
        Int32 pen = 0;
        if (coverFillOs.Get ("foregroundPen", pen)) {
            mesh.floorFillPen = static_cast<short> (pen);
            ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, floorFillPen);
        }
        if (coverFillOs.Get ("backgroundPen", pen)) {
            mesh.floorFillBGPen = static_cast<short> (pen);
            ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, floorFillBGPen);
        }
        GS::ObjectState fillIdOs;
        if (coverFillOs.Get ("fillId", fillIdOs)) {
            if (!ResolveAttributeIndex (fillIdOs, API_FilltypeID, mesh.floorFillInd)) {
                return GS::UniString ("Invalid 'coverFill.fillId'.");
            }
            ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, floorFillInd);
        }
        if (coverFillOs.Get ("useLocalOrigin", mesh.useLocalOrigo)) {
            ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, useLocalOrigo);
        }
        if (coverFillOs.Get ("use3DHatching", mesh.use3DHatching)) {
            ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, use3DHatching);
        }
        const GS::ObjectState* localOriginOs = coverFillOs.Get ("localOrigin");
        if (localOriginOs != nullptr) {
            mesh.locOrigo = Get2DCoordinateFromObjectState (*localOriginOs);
            TAPIR_MASK_WHOLE_MEMBER (API_MeshType, locOrigo);
        }
        if (coverFillOs.Get ("angle", mesh.fillAngle)) {
            ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, fillAngle);
        }
        changed = true;
    }
    return {};
}

// The fields of one BeamSegment item (API_BeamSegmentType); read-only ones of a GetDetailsOfElements
// item are ignored, so a segment read back can be sent again.
static GS::Optional<GS::UniString> ApplyBeamSegmentFields (API_BeamSegmentType& segment, const GS::ObjectState& os)
{
    API_AssemblySegmentData& data = segment.assemblySegmentData;
    os.Get ("isWidthAndHeightLinked", data.isWidthAndHeightLinked);
    os.Get ("width", data.nominalWidth);
    os.Get ("height", data.nominalHeight);
    os.Get ("isHomogeneous", data.isHomogeneous);
    os.Get ("isEndWidthAndHeightLinked", data.isEndWidthAndHeightLinked);
    os.Get ("endWidth", data.endWidth);
    os.Get ("endHeight", data.endHeight);
    os.Get ("circleBased", data.circleBased);

    const GS::ObjectState* profileIdOs = os.Get ("profileId");
    const GS::ObjectState* buildingMaterialIdOs = os.Get ("buildingMaterialId");
    if (profileIdOs != nullptr) {
        if (!ResolveAttributeIndex (*profileIdOs, API_ProfileID, data.profileAttr)) {
            return GS::UniString ("Invalid segment 'profileId'.");
        }
        data.modelElemStructureType = API_ProfileStructure;
        data.circleBased = false;
    } else if (buildingMaterialIdOs != nullptr) {
        if (!ResolveAttributeIndex (*buildingMaterialIdOs, API_BuildingMaterialID, data.buildingMaterial)) {
            return GS::UniString ("Invalid segment 'buildingMaterialId'.");
        }
        data.modelElemStructureType = API_BasicStructure;
    }

    const auto applyMaterial = [&os] (const char* name, API_OverriddenAttribute& material) {
        const GS::ObjectState* materialOs = os.Get (name);
        if (materialOs != nullptr) {
            material = GetOverriddenMaterialFromObjectState (*materialOs);
        }
    };
    applyMaterial ("leftMaterial", segment.leftMaterial);
    applyMaterial ("topMaterial", segment.topMaterial);
    applyMaterial ("rightMaterial", segment.rightMaterial);
    applyMaterial ("bottomMaterial", segment.bottomMaterial);
    applyMaterial ("endsMaterial", segment.endsMaterial);
    applyMaterial ("extrusionMaterial", segment.extrusionMaterial);
    os.Get ("materialsChained", segment.materialsChained);
    return {};
}

static bool HasBeamSegmentMemoFields (const GS::ObjectState& os)
{
    return os.Contains ("allSegments") || os.Contains ("segments") || os.Contains ("cuts") || os.Contains ("schemes");
}

template <typename ItemType>
static void ResizeAssemblyArray (ItemType*& items, GSSize oldCount, GSSize newCount)
{
    ItemType* resized = reinterpret_cast<ItemType*> (BMAllocatePtr (newCount * sizeof (ItemType), ALLOCATE_CLEAR, 0));
    for (GSSize i = 0; i < newCount; ++i) {
        resized[i] = items[GS::Min (i, oldCount - 1)];
    }
    GSPtr oldItems = reinterpret_cast<GSPtr> (items);
    BMKillPtr (&oldItems);
    items = resized;
}

// allSegments, segments, cuts and schemes on the memo the caller read or got from the tool defaults
// (the pattern of the Element_Test example: nSegments, nCuts and nSchemes follow the arrays). Sets
// the mask bits of the counts when the number of segments changes.
static GS::Optional<GS::UniString> ApplyBeamSegmentsToMemo (API_Element& element, API_Element& mask, API_ElementMemo& memo, const GS::ObjectState& os)
{
    if (memo.beamSegments == nullptr || memo.assemblySegmentCuts == nullptr || memo.assemblySegmentSchemes == nullptr) {
        return GS::UniString ("The beam has no segment data to change.");
    }

    GSSize nSegments = BMGetPtrSize (reinterpret_cast<GSPtr> (memo.beamSegments)) / sizeof (API_BeamSegmentType);
    GSSize nCuts = BMGetPtrSize (reinterpret_cast<GSPtr> (memo.assemblySegmentCuts)) / sizeof (API_AssemblySegmentCutData);
    GSSize nSchemes = BMGetPtrSize (reinterpret_cast<GSPtr> (memo.assemblySegmentSchemes)) / sizeof (API_AssemblySegmentSchemeData);
    if (nSegments <= 0 || nCuts <= 0 || nSchemes <= 0) {
        return GS::UniString ("The beam has no segment data to change.");
    }

    GS::Array<GS::ObjectState> segments;
    const bool hasSegments = os.Get ("segments", segments);
    if (hasSegments && static_cast<GSSize> (segments.GetSize ()) != nSegments) {
        const GSSize newCount = segments.GetSize ();
        // The end cut stays at the end, the inner cuts copy the first one.
        const API_AssemblySegmentCutData firstCut = memo.assemblySegmentCuts[0];
        const API_AssemblySegmentCutData endCut = memo.assemblySegmentCuts[nCuts - 1];
        ResizeAssemblyArray (memo.assemblySegmentCuts, nCuts, newCount + 1);
        for (GSSize i = 1; i < newCount; ++i) {
            memo.assemblySegmentCuts[i] = firstCut;
        }
        memo.assemblySegmentCuts[newCount] = endCut;
        ResizeAssemblyArray (memo.beamSegments, nSegments, newCount);
        ResizeAssemblyArray (memo.assemblySegmentSchemes, nSchemes, newCount);
        for (GSSize i = 0; i < newCount; ++i) {
            memo.assemblySegmentSchemes[i].lengthType = APIAssemblySegment_Proportional;
            memo.assemblySegmentSchemes[i].lengthProportion = 1.0 / static_cast<double> (newCount);
        }
        nSegments = newCount;
        nCuts = newCount + 1;
        nSchemes = newCount;
        element.beam.nSegments = static_cast<UInt32> (nSegments);
        element.beam.nCuts = static_cast<UInt32> (nCuts);
        element.beam.nSchemes = static_cast<UInt32> (nSchemes);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, nSegments);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, nCuts);
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, nSchemes);
    }

    const GS::ObjectState* allSegmentsOs = os.Get ("allSegments");
    if (allSegmentsOs != nullptr) {
        for (GSSize i = 0; i < nSegments; ++i) {
            GS::Optional<GS::UniString> error = ApplyBeamSegmentFields (memo.beamSegments[i], *allSegmentsOs);
            if (error.HasValue ()) {
                return error;
            }
        }
    }
    if (hasSegments) {
        for (GSSize i = 0; i < nSegments; ++i) {
            GS::Optional<GS::UniString> error = ApplyBeamSegmentFields (memo.beamSegments[i], segments[static_cast<UIndex> (i)]);
            if (error.HasValue ()) {
                return error;
            }
        }
    }

    GS::Array<GS::ObjectState> cuts;
    if (os.Get ("cuts", cuts)) {
        if (static_cast<GSSize> (cuts.GetSize ()) != nCuts) {
            return GS::UniString::Printf ("'cuts' must have %d items (segment count + 1).", static_cast<int> (nCuts));
        }
        for (GSSize i = 0; i < nCuts; ++i) {
            const GS::ObjectState& cutOs = cuts[static_cast<UIndex> (i)];
            API_AssemblySegmentCutData& cut = memo.assemblySegmentCuts[i];
            GS::UniString type;
            if (cutOs.Get ("type", type)) {
                if (type == "Horizontal") {
                    cut.cutType = APIAssemblySegmentCut_Horizontal;
                } else if (type == "Vertical") {
                    cut.cutType = APIAssemblySegmentCut_Vertical;
                } else if (type == "Custom") {
                    cut.cutType = APIAssemblySegmentCut_Custom;
                } else {
                    return GS::UniString ("Invalid cut 'type': ") + type;
                }
            }
            cutOs.Get ("customAngle", cut.customAngle);
        }
    }

    GS::Array<GS::ObjectState> schemes;
    if (os.Get ("schemes", schemes)) {
        if (static_cast<GSSize> (schemes.GetSize ()) != nSchemes) {
            return GS::UniString::Printf ("'schemes' must have %d items (the segment count).", static_cast<int> (nSchemes));
        }
        for (GSSize i = 0; i < nSchemes; ++i) {
            const GS::ObjectState& schemeOs = schemes[static_cast<UIndex> (i)];
            API_AssemblySegmentSchemeData& scheme = memo.assemblySegmentSchemes[i];
            GS::UniString lengthType;
            if (schemeOs.Get ("lengthType", lengthType)) {
                if (lengthType == "Fixed") {
                    scheme.lengthType = APIAssemblySegment_Fixed;
                } else if (lengthType == "Proportional") {
                    scheme.lengthType = APIAssemblySegment_Proportional;
                } else {
                    return GS::UniString ("Invalid scheme 'lengthType': ") + lengthType;
                }
            }
            schemeOs.Get ("fixedLength", scheme.fixedLength);
            schemeOs.Get ("lengthProportion", scheme.lengthProportion);
        }
    }
    return {};
}

static GS::Optional<GS::UniString> BuildBeamHolesMemo (API_ElementMemo& memo, const GS::Array<GS::ObjectState>& holes)
{
    if (memo.beamHoles != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.beamHoles));
    }
    const GSSize nHoles = holes.GetSize ();
    memo.beamHoles = reinterpret_cast<API_Beam_Hole**> (BMAllocateHandle (GS::Max<GSSize> (nHoles, 1) * sizeof (API_Beam_Hole), ALLOCATE_CLEAR, 0));
    if (memo.beamHoles == nullptr) {
        return GS::UniString ("Failed to allocate memory for beam holes.");
    }
    for (GSIndex i = 0; i < nHoles; ++i) {
        const GS::ObjectState& holeOs = holes[i];
        API_Beam_Hole& hole = (*memo.beamHoles)[i];
        hole = {};
        hole.holeID = static_cast<Int32> (i + 1);
        GS::UniString typeStr;
        holeOs.Get ("type", typeStr);
        hole.holeType = (typeStr == "Circular") ? APIBHole_Circular : APIBHole_Rectangular;
        holeOs.Get ("showContour", hole.holeContureOn);
        holeOs.Get ("centerX", hole.centerx);
        holeOs.Get ("centerZ", hole.centerz);
        holeOs.Get ("width", hole.width);
        holeOs.Get ("height", hole.height);
    }
    return {};
}

static GS::Optional<GS::UniString> BuildBeamGablesMemo (API_ElementMemo& memo, const GS::Array<GS::ObjectState>& gables)
{
    if (memo.gables != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.gables));
    }
    const GSSize nGables = gables.GetSize ();
    memo.gables = reinterpret_cast<API_Gable**> (BMAllocateHandle (nGables * sizeof (API_Gable), ALLOCATE_CLEAR, 0));
    if (memo.gables == nullptr) {
        return GS::UniString ("Failed to allocate memory for beam gables.");
    }
    for (GSIndex i = 0; i < nGables; ++i) {
        const GS::ObjectState& gableOs = gables[i];
        API_Gable& gable = (*memo.gables)[i];
        gableOs.Get ("a", gable.a);
        gableOs.Get ("b", gable.b);
        gableOs.Get ("c", gable.c);
        gableOs.Get ("d", gable.d);
        gableOs.Get ("xb", gable.xb);
        gableOs.Get ("xe", gable.xe);
        gableOs.Get ("nx", gable.nx);
        gableOs.Get ("ny", gable.ny);
    }
    return {};
}

bool ApplyBeamDetails (API_Element& element, API_Element& mask, const GS::ObjectState& details)
{
    bool changed = false;
    auto begCoordinate = GetOptionalCoordinate2D (details, "begCoordinate");
    if (begCoordinate.HasValue ()) {
        element.beam.begC = begCoordinate.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, begC);
        changed = true;
    }
    auto endCoordinate = GetOptionalCoordinate2D (details, "endCoordinate");
    if (endCoordinate.HasValue ()) {
        element.beam.endC = endCoordinate.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, endC);
        changed = true;
    }
    auto level = GetOptionalDouble (details, "level");
    if (level.HasValue ()) {
        element.beam.level = level.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, level);
        changed = true;
    }
    auto offset = GetOptionalDouble (details, "offset");
    if (offset.HasValue ()) {
        element.beam.offset = offset.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, offset);
        changed = true;
    }
    auto slantAngle = GetOptionalDouble (details, "slantAngle");
    if (slantAngle.HasValue ()) {
        element.beam.slantAngle = slantAngle.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, slantAngle);
        // Archicad keeps the beam in "Horizontal" mode and discards the angle unless isSlanted
        // is set too, so a slantAngle on its own used to report success and change nothing
        // (#508). Only derived when the caller does not state isSlanted explicitly - that one
        // is applied below and wins.
        bool explicitIsSlanted = false;
        if (!details.Get ("isSlanted", explicitIsSlanted)) {
            element.beam.isSlanted = (slantAngle.Get () != 0.0);
            ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, isSlanted);
        }
        changed = true;
    }
    auto arcAngle = GetOptionalDouble (details, "arcAngle");
    if (arcAngle.HasValue ()) {
        element.beam.curveAngle = arcAngle.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, curveAngle);
        changed = true;
    }
    auto curveHeight = GetOptionalDouble (details, "verticalCurveHeight");
    if (curveHeight.HasValue ()) {
        element.beam.verticalCurveHeight = curveHeight.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, verticalCurveHeight);
        changed = true;
    }
    bool isSlanted = false;
    if (details.Get ("isSlanted", isSlanted)) {
        element.beam.isSlanted = isSlanted;
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, isSlanted);
        changed = true;
    }
    auto profileAngle = GetOptionalDouble (details, "profileAngle");
    if (profileAngle.HasValue ()) {
        element.beam.profileAngle = profileAngle.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, profileAngle);
        changed = true;
    }
    GS::UniString anchorPointStr;
    if (details.Get ("anchorPoint", anchorPointStr)) {
        element.beam.anchorPoint = static_cast<short> (AnchorIdFromString (anchorPointStr));
        ACAPI_ELEMENT_MASK_SET (mask, API_BeamType, anchorPoint);
        changed = true;
    }
    return changed;
}

static bool ApplyColumnSectionToMemo (API_Guid elemGuid, const GS::ObjectState& details)
{
    auto width = GetOptionalDouble (details, "width");
    auto depth = GetOptionalDouble (details, "depth");
    bool circleBased = false;
    const bool hasCircleBased = details.Get ("circleBased", circleBased);
    bool isWidthAndHeightLinked = false;
    const bool hasIsWidthAndHeightLinked = details.Get ("isWidthAndHeightLinked", isWidthAndHeightLinked);
    const GS::ObjectState* buildingMaterialIdOs = details.Get ("buildingMaterialId");
    const GS::ObjectState* profileIdOs = details.Get ("profileId");
    if (!width.HasValue () && !depth.HasValue () && !hasCircleBased && !hasIsWidthAndHeightLinked && buildingMaterialIdOs == nullptr && profileIdOs == nullptr) {
        return true;
    }

    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    if (ACAPI_Element_GetMemo (elemGuid, &memo, APIMemoMask_ColumnSegment) != NoError || memo.columnSegments == nullptr) {
        return false;
    }

    const GSSize nSegments = BMGetPtrSize (reinterpret_cast<GSPtr> (memo.columnSegments)) / sizeof (API_ColumnSegmentType);
    for (GSSize i = 0; i < nSegments; ++i) {
        API_AssemblySegmentData& segment = memo.columnSegments[i].assemblySegmentData;
        if (hasIsWidthAndHeightLinked) {
            segment.isWidthAndHeightLinked = isWidthAndHeightLinked;
        }
        if (width.HasValue ()) {
            segment.nominalWidth = width.Get ();
        }
        if (depth.HasValue ()) {
            segment.nominalHeight = depth.Get ();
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

    return ACAPI_Element_ChangeMemo (elemGuid, APIMemoMask_ColumnSegment, &memo) == NoError;
}

static bool ApplyBeamSectionToMemo (API_Guid elemGuid, const GS::ObjectState& details)
{
    auto width = GetOptionalDouble (details, "width");
    auto height = GetOptionalDouble (details, "height");
    bool circleBased = false;
    const bool hasCircleBased = details.Get ("circleBased", circleBased);
    bool isWidthAndHeightLinked = false;
    const bool hasIsWidthAndHeightLinked = details.Get ("isWidthAndHeightLinked", isWidthAndHeightLinked);
    const GS::ObjectState* buildingMaterialIdOs = details.Get ("buildingMaterialId");
    const GS::ObjectState* profileIdOs = details.Get ("profileId");
    if (!width.HasValue () && !height.HasValue () && !hasCircleBased && !hasIsWidthAndHeightLinked && buildingMaterialIdOs == nullptr && profileIdOs == nullptr) {
        return true;
    }

    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    if (ACAPI_Element_GetMemo (elemGuid, &memo, APIMemoMask_BeamSegment) != NoError || memo.beamSegments == nullptr) {
        return false;
    }

    const GSSize nSegments = BMGetPtrSize (reinterpret_cast<GSPtr> (memo.beamSegments)) / sizeof (API_BeamSegmentType);
    for (GSSize i = 0; i < nSegments; ++i) {
        API_AssemblySegmentData& segment = memo.beamSegments[i].assemblySegmentData;
        if (hasIsWidthAndHeightLinked) {
            segment.isWidthAndHeightLinked = isWidthAndHeightLinked;
        }
        if (width.HasValue ()) {
            segment.nominalWidth = width.Get ();
        }
        if (height.HasValue ()) {
            segment.nominalHeight = height.Get ();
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

    return ACAPI_Element_ChangeMemo (elemGuid, APIMemoMask_BeamSegment, &memo) == NoError;
}

bool BuildCuboidMorphMemo (double sizeX, double sizeY, double sizeZ, API_AttributeIndex buildingMaterial, API_ElementMemo& memo, double topExpansion, API_AttributeIndex surface)
{
    void* bodyData = nullptr;
    if (ACAPI_Body_Create (nullptr, nullptr, &bodyData) != NoError || bodyData == nullptr) {
        return false;
    }

    const GS::OnExit disposeBody ([&]() {
        if (bodyData != nullptr) {
            ACAPI_Body_Dispose (&bodyData);
        }
    });

    // A topExpansion > 0 grows the top rectangle by that amount on all four sides, which makes
    // a frustum (for example an excavation with sloped sides).
    const double e = topExpansion;
    API_Coord3D coords[] = {
        {0.0,       0.0,       0.0},
        {sizeX,     0.0,       0.0},
        {sizeX,     sizeY,     0.0},
        {0.0,       sizeY,     0.0},
        {-e,        -e,        sizeZ},
        {sizeX + e, -e,        sizeZ},
        {sizeX + e, sizeY + e, sizeZ},
        {-e,        sizeY + e, sizeZ}
    };

    UInt32 vertices[8];
    for (UIndex i = 0; i < 8; ++i) {
        ACAPI_Body_AddVertex (bodyData, coords[i], vertices[i]);
    }

    Int32 edges[12];
    ACAPI_Body_AddEdge (bodyData, vertices[0], vertices[1], edges[0]);
    ACAPI_Body_AddEdge (bodyData, vertices[1], vertices[2], edges[1]);
    ACAPI_Body_AddEdge (bodyData, vertices[2], vertices[3], edges[2]);
    ACAPI_Body_AddEdge (bodyData, vertices[3], vertices[0], edges[3]);
    ACAPI_Body_AddEdge (bodyData, vertices[4], vertices[5], edges[4]);
    ACAPI_Body_AddEdge (bodyData, vertices[5], vertices[6], edges[5]);
    ACAPI_Body_AddEdge (bodyData, vertices[6], vertices[7], edges[6]);
    ACAPI_Body_AddEdge (bodyData, vertices[7], vertices[4], edges[7]);
    ACAPI_Body_AddEdge (bodyData, vertices[0], vertices[4], edges[8]);
    ACAPI_Body_AddEdge (bodyData, vertices[1], vertices[5], edges[9]);
    ACAPI_Body_AddEdge (bodyData, vertices[2], vertices[6], edges[10]);
    ACAPI_Body_AddEdge (bodyData, vertices[3], vertices[7], edges[11]);

    // Surface override of every face. This must be a surface (material) index: the AC27+ branch
    // used to put the building material index here, so whichever surface had the same index was
    // shown and surfaceId had no effect. Without a surface the faces show the building material's
    // own surface.
    (void) buildingMaterial;
    API_OverriddenAttribute material = {};
    if (surface != APIInvalidAttributeIndex) {
        SetOverriddenAttribute (material, surface);
    }
    // For a closed solid every edge has to run in opposite directions in its two faces. The
    // bottom face is therefore traversed 0, 3, 2, 1 (reversed) to match the side faces. With the
    // bottom in the same direction as the sides the morph was not a solid, and solid element
    // operations (for example a subtraction) failed on it.
    UInt32 polygon = 0;
    ACAPI_Body_AddPolygon (bodyData, {-edges[3], -edges[2], -edges[1], -edges[0]}, 0, material, polygon);
    ACAPI_Body_AddPolygon (bodyData, {edges[4], edges[5], edges[6], edges[7]}, 0, material, polygon);
    ACAPI_Body_AddPolygon (bodyData, {edges[0], edges[9], -edges[4], -edges[8]}, 0, material, polygon);
    ACAPI_Body_AddPolygon (bodyData, {edges[1], edges[10], -edges[5], -edges[9]}, 0, material, polygon);
    ACAPI_Body_AddPolygon (bodyData, {edges[2], edges[11], -edges[6], -edges[10]}, 0, material, polygon);
    ACAPI_Body_AddPolygon (bodyData, {edges[3], edges[8], -edges[7], -edges[11]}, 0, material, polygon);

    if (ACAPI_Body_Finish (bodyData, &memo.morphBody, &memo.morphMaterialMapTable) != NoError) {
        return false;
    }

    return true;
}

static GS::UniString MorphBodyTypeToString (API_MorphBodyTypeID bodyType)
{
    return bodyType == APIMorphBodyType_SolidBody ? "Solid" : "Surface";
}

static GS::UniString MorphEdgeTypeToString (API_MorphEdgeTypeID edgeType)
{
    switch (edgeType) {
        case APIMorphEdgeType_HardVisibleEdge: return "HardVisible";
        case APIMorphEdgeType_HardHiddenEdge:   return "HardHidden";
        case APIMorphEdgeType_SoftHiddenEdge:
        default:                                return "SoftHidden";
    }
}

static API_MorphEdgeTypeID MorphEdgeTypeFromString (const GS::UniString& edgeDefault)
{
    if (edgeDefault == "HardHidden") {
        return APIMorphEdgeType_HardHiddenEdge;
    }
    if (edgeDefault == "SoftHidden") {
        return APIMorphEdgeType_SoftHiddenEdge;
    }
    return APIMorphEdgeType_HardVisibleEdge;
}

// element.morph.edgeType is discarded by ACAPI_Element_Create/Change (see the note above
// ApplyWindowOrDoorDetails). Archicad 29 added ACAPI_Element_ChangeMorphEdgeType, which changes
// the edge type of every edge of an existing morph, so on AC29+ the requested edgeDefault is
// applied with it once the element exists. It must run inside the same undoable session as the
// Create/Change. On older versions there is nothing to call and the field stays a no-op.
static GSErrCode ApplyMorphEdgeType (const API_Guid& morphGuid, API_MorphEdgeTypeID edgeType)
{
#ifdef ServerMainVers_2900
    return ACAPI_Element_ChangeMorphEdgeType (morphGuid, edgeType);
#else
    UNUSED_PARAMETER (morphGuid);
    UNUSED_PARAMETER (edgeType);
    return NoError;
#endif
}

static GS::UniString TextureProjectionTypeToString (API_TextureProjectionTypeID projectionType)
{
    switch (projectionType) {
        case APITextureProjectionType_Planar:   return "Planar";
        case APITextureProjectionType_Default:  return "Default";
        case APITextureProjectionType_Cylindric: return "Cylindric";
        case APITextureProjectionType_Spheric:  return "Spheric";
        case APITextureProjectionType_Box:      return "Box";
        case APITextureProjectionType_Invalid:
        default:                                 return "Invalid";
    }
}

static bool TextureProjectionTypeFromString (const GS::UniString& s, API_TextureProjectionTypeID& out)
{
    if (s == "Invalid")   { out = APITextureProjectionType_Invalid; return true; }
    if (s == "Planar")    { out = APITextureProjectionType_Planar; return true; }
    if (s == "Default")   { out = APITextureProjectionType_Default; return true; }
    if (s == "Cylindric") { out = APITextureProjectionType_Cylindric; return true; }
    if (s == "Spheric")   { out = APITextureProjectionType_Spheric; return true; }
    if (s == "Box")       { out = APITextureProjectionType_Box; return true; }
    return false;
}

// Named distinctly from CommandBase.hpp's HatchOrientationTypeToString/FromString (added
// alongside the Slab cover-fill work): that pair has a different signature (returns the value
// directly, with a fallback default) and cannot report an invalid string, whereas Morph's own
// coverFillOrientation handling below specifically needs to reject an invalid type string outright.
static GS::UniString MorphHatchOrientationTypeToString (API_HatchOrientationTypeID orientationType)
{
    switch (orientationType) {
        case API_HatchRotated:   return "Rotated";
        case API_HatchDistorted: return "Distorted";
        case API_HatchCentered:  return "Centered";
        case API_HatchGlobal:
        default:                 return "Global";
    }
}

static bool MorphHatchOrientationTypeFromString (const GS::UniString& s, API_HatchOrientationTypeID& out)
{
    if (s == "Global")     { out = API_HatchGlobal; return true; }
    if (s == "Rotated")    { out = API_HatchRotated; return true; }
    if (s == "Distorted")  { out = API_HatchDistorted; return true; }
    if (s == "Centered")   { out = API_HatchCentered; return true; }
    return false;
}

// Reuses (rather than re-adds) the edge between two vertices - ACAPI_Body_AddEdge's own doc is
// explicit that "the edge can be used with at most 2 polygons, and in that case it has to be
// passed with opposite directions", so a shared edge between two adjacent faces must resolve to
// the SAME edge index (sign-flipped for whichever face walks it in the other direction), not two
// separate edges - confirmed against BuildCuboidMorphMemo's own hand-written edge reuse pattern
// above (e.g. `-edges[4]`, `-edges[8]`), just generalized to arbitrary polygon counts.
static Int32 GetOrAddEdge (void* bodyData, UInt32 a, UInt32 b, std::map<std::pair<UInt32, UInt32>, Int32>& edgeCache)
{
    const bool flipped = a > b;
    const auto key = flipped ? std::make_pair (b, a) : std::make_pair (a, b);
    auto it = edgeCache.find (key);
    if (it != edgeCache.end ()) {
        return flipped ? -it->second : it->second;
    }
    Int32 idx = 0;
    ACAPI_Body_AddEdge (bodyData, key.first, key.second, idx);
    edgeCache[key] = idx;
    return flipped ? -idx : idx;
}

// Builds an arbitrary Morph body (any number of faces, holes, per-face building materials) from
// the "body" JSON shape documented by the "MorphBody" schema definition (CommonSchemaDefinitions.json)
// - the general-purpose counterpart to BuildCuboidMorphMemo above, shared by CreateMorphs and
// ModifyMorphs (the latter via a "replace the whole body" flag, mirroring CreateProfiles'
// replaceSkins). Does NOT set element.morph.bodyType/edgeType - the caller does that from the
// same "body" object's bodyType/edgeDefault fields, since those live on API_Element, not the memo.
bool BuildMorphBodyFromGeometry (const GS::ObjectState& bodyOS, API_ElementMemo& memo, GS::UniString& errorOut)
{
    GS::Array<GS::ObjectState> verticesOS;
    bodyOS.Get ("vertices", verticesOS);
    GS::Array<GS::ObjectState> polygonsOS;
    bodyOS.Get ("polygons", polygonsOS);
    GS::Array<GS::ObjectState> wireEdgesOS;
    bodyOS.Get ("wireEdges", wireEdgesOS);

    // A Solid body needs at least a tetrahedron (4 vertices, 4 faces) to be a valid closed
    // volume. A Surface body is an open shell - it has no closedness requirement at all, so a
    // single face (3 vertices, 1 polygon), or even just a couple of standalone wireEdges with no
    // face at all, is already a legitimate Morph. ACAPI_Body_* itself never enforces closedness
    // (an edge is only ever required to have *at most* two side polygons, per its own doc -
    // having zero or one is a normal open/boundary/standalone edge); the stricter floor below
    // only applies when the caller actually asked for a Solid.
    GS::UniString bodyTypeStr;
    bodyOS.Get ("bodyType", bodyTypeStr);
    const bool isSurfaceBody = (bodyTypeStr == "Surface");
    if (isSurfaceBody) {
        // Confirmed live: a lone vertex with no edge at all is rejected by Archicad itself
        // (ACAPI_Element_Create fails outright) - a Morph needs at least one edge to exist as a
        // valid element, whether that's a real face loop or just a single standalone wireEdge.
        if (verticesOS.GetSize () < 2 || (polygonsOS.GetSize () < 1 && wireEdgesOS.GetSize () < 1)) {
            errorOut = "A Morph body needs at least 2 vertices and 1 face or wire edge.";
            return false;
        }
    } else if (verticesOS.GetSize () < 4 || polygonsOS.GetSize () < 4) {
        errorOut = "A Solid Morph body needs at least 4 vertices and 4 faces to form a closed volume.";
        return false;
    }

    void* bodyData = nullptr;
    if (ACAPI_Body_Create (nullptr, nullptr, &bodyData) != NoError || bodyData == nullptr) {
        errorOut = "Failed to start building the morph body.";
        return false;
    }
    const GS::OnExit disposeBody ([&] () {
        if (bodyData != nullptr) {
            ACAPI_Body_Dispose (&bodyData);
        }
    });

    // GS::Array's single-integer constructor reserves CAPACITY only (GetSize() stays 0 until
    // elements are actually added) - confirmed live: indexed-assigning into a capacity-only array
    // left vertexIndices permanently empty, making every subsequent bounds check against its size
    // fail for every real vertex index ("a face or hole references a vertex index out of range").
    GS::Array<UInt32> vertexIndices;
    vertexIndices.SetSize (verticesOS.GetSize ());
    for (UIndex i = 0; i < verticesOS.GetSize (); ++i) {
        const API_Coord3D coord = Get3DCoordinateFromObjectState (verticesOS[i]);
        UInt32 idx = 0;
        ACAPI_Body_AddVertex (bodyData, coord, idx);
        vertexIndices[i] = idx;
    }

    const auto resolveLoopEdges = [&] (const GS::Array<Int32>& loopVertexIds, std::map<std::pair<UInt32, UInt32>, Int32>& edgeCache,
                                        GS::Array<Int32>& outEdgeIndices, GS::UniString& loopError) -> bool {
        for (UIndex i = 0; i < loopVertexIds.GetSize (); ++i) {
            const Int32 vFrom = loopVertexIds[i];
            const Int32 vTo = loopVertexIds[(i + 1) % loopVertexIds.GetSize ()];
            if (vFrom < 0 || (GS::UIndex) vFrom >= vertexIndices.GetSize () || vTo < 0 || (GS::UIndex) vTo >= vertexIndices.GetSize ()) {
                loopError = "A face or hole references a vertex index that is out of range.";
                return false;
            }
            outEdgeIndices.Push (GetOrAddEdge (bodyData, vertexIndices[vFrom], vertexIndices[vTo], edgeCache));
        }
        return true;
    };

    std::map<std::pair<UInt32, UInt32>, Int32> edgeCache;

    for (const GS::ObjectState& polygonOS : polygonsOS) {
        GS::Array<Int32> outerVertexIds;
        polygonOS.Get ("vertexIds", outerVertexIds);
        if (outerVertexIds.GetSize () < 3) {
            errorOut = "Every face needs at least 3 vertices.";
            return false;
        }

        GS::Array<Int32> edgeIndices;
        GS::UniString loopError;
        if (!resolveLoopEdges (outerVertexIds, edgeCache, edgeIndices, loopError)) {
            errorOut = loopError;
            return false;
        }

        bool filled = true;
        polygonOS.Get ("filled", filled);
        if (!filled) {
            // Wire-only loop: the edges above still get created (so they're shared/reused
            // correctly with any other face that also touches them), but no ACAPI_Body_AddPolygon
            // call means no face fill - Modeler::MeshBody computes IsWireBody() from exactly this
            // (a body with edges but no adjacent polygon on either side). holes/surfaceId make no
            // sense without a fill, so they are not read for a wire loop.
            continue;
        }

        GS::Array<GS::ObjectState> holesOS;
        if (polygonOS.Get ("holes", holesOS)) {
            for (const GS::ObjectState& holeOS : holesOS) {
                GS::Array<Int32> holeVertexIds;
                holeOS.Get ("vertexIds", holeVertexIds);
                if (holeVertexIds.GetSize () < 3) {
                    errorOut = "Every hole needs at least 3 vertices.";
                    return false;
                }
                edgeIndices.Push (0);
                if (!resolveLoopEdges (holeVertexIds, edgeCache, edgeIndices, loopError)) {
                    errorOut = loopError;
                    return false;
                }
            }
        }

#ifdef ServerMainVers_2700
        // This per-polygon override is a SURFACE (API_MaterialID), not a building material -
        // confirmed live: a Morph's building material is always a single whole-volume property
        // (element.morph.buildingMaterial), never per-face. Leaving `material` unset (hasValue
        // false, the default) means "no override, inherit the element's default appearance" -
        // do NOT fall back to the building material's own index here, since treating a building
        // material index as if it were a surface index picks an unrelated, coincidental surface.
        API_OverriddenAttribute material = {};
        auto faceSurfaceId = GetOptionalObjectState (polygonOS, "surfaceId");
        if (faceSurfaceId.HasValue ()) {
            API_AttributeIndex faceSurfaceIndex = APIInvalidAttributeIndex;
            if (!ResolveAttributeIndex (faceSurfaceId.Get (), API_MaterialID, faceSurfaceIndex)) {
                errorOut = "Invalid per-face surface.";
                return false;
            }
            material = faceSurfaceIndex;
        }
#else
        API_OverriddenAttribute material = {};
#endif

        UInt32 polygonIndex = 0;
        if (ACAPI_Body_AddPolygon (bodyData, edgeIndices, 0, material, polygonIndex) != NoError) {
            errorOut = "Failed to build one of the morph's faces - check winding order and vertex indices.";
            return false;
        }
    }

    // Standalone edges with no face at all - the input-side counterpart of the "wireEdges" Get
    // reports (see AddMorphBodyFromMemo): unlike a "filled": false polygon loop above (which is
    // still a whole closed cycle of edges), these are individual segments, so they reuse
    // GetOrAddEdge directly instead of going through resolveLoopEdges' loop-with-wraparound logic.
    for (const GS::ObjectState& wireEdgeOS : wireEdgesOS) {
        GS::Array<Int32> edgeVertexIds;
        wireEdgeOS.Get ("vertexIds", edgeVertexIds);
        if (edgeVertexIds.GetSize () != 2) {
            errorOut = "Every wire edge needs exactly 2 vertex indices.";
            return false;
        }
        const Int32 vFrom = edgeVertexIds[0];
        const Int32 vTo = edgeVertexIds[1];
        if (vFrom < 0 || (GS::UIndex) vFrom >= vertexIndices.GetSize () || vTo < 0 || (GS::UIndex) vTo >= vertexIndices.GetSize ()) {
            errorOut = "A wire edge references a vertex index that is out of range.";
            return false;
        }
        GetOrAddEdge (bodyData, vertexIndices[vFrom], vertexIndices[vTo], edgeCache);
    }

    if (ACAPI_Body_Finish (bodyData, &memo.morphBody, &memo.morphMaterialMapTable) != NoError) {
        errorOut = "Failed to finalize the morph body.";
        return false;
    }

    return true;
}

// Applies every API_MorphType field beyond geometry/body itself - placement rotation axes,
// shadows, per-story visibility, floor plan display/pens/line types/cover fill, texture
// projection, level - from the same flat MorphDetails JSON shape AddMorphBodyFromMemo reports.
// Shared by CreateMorphs (mask == nullptr, a freshly-defaulted element needs no mask) and
// ModifyMorphs (mask != nullptr, every touched field also needs its ACAPI_ELEMENT_MASK_SET bit).
// Returns false only on a genuine validation error (bad attribute reference, partial axis triple,
// unrecognized enum string); increments appliedCount for every recognized field found, so
// ModifyMorphs can tell whether ANY field was actually given.
bool ApplyMorphCosmeticDetails (const GS::ObjectState& details, API_Element& element, API_Element* mask, int& appliedCount, GS::UniString& errorOut)
{
    auto xAxisOS = GetOptionalObjectState (details, "xAxis");
    auto yAxisOS = GetOptionalObjectState (details, "yAxis");
    auto zAxisOS = GetOptionalObjectState (details, "zAxis");
    const int axisCount = (int) xAxisOS.HasValue () + (int) yAxisOS.HasValue () + (int) zAxisOS.HasValue ();
    if (axisCount != 0 && axisCount != 3) {
        errorOut = "Give all three of 'xAxis', 'yAxis' and 'zAxis' together, or none at all.";
        return false;
    }
    if (axisCount == 3) {
        const API_Coord3D xAxis = Get3DCoordinateFromObjectState (xAxisOS.Get ());
        const API_Coord3D yAxis = Get3DCoordinateFromObjectState (yAxisOS.Get ());
        const API_Coord3D zAxis = Get3DCoordinateFromObjectState (zAxisOS.Get ());
        double* tmx = element.morph.tranmat.tmx;
        tmx[0] = xAxis.x; tmx[1] = xAxis.y; tmx[2] = xAxis.z;
        tmx[4] = yAxis.x; tmx[5] = yAxis.y; tmx[6] = yAxis.z;
        tmx[8] = zAxis.x; tmx[9] = zAxis.y; tmx[10] = zAxis.z;
        if (mask != nullptr) {
            ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, tranmat);
        }
        ++appliedCount;
    }

    auto surfaceId = GetOptionalObjectState (details, "surfaceId");
    if (surfaceId.HasValue ()) {
        API_AttributeIndex idx = APIInvalidAttributeIndex;
        if (!ResolveAttributeIndex (surfaceId.Get (), API_MaterialID, idx)) {
            errorOut = "Invalid morph default surface ('surfaceId').";
            return false;
        }
#ifdef ServerMainVers_2700
        element.morph.material.hasValue = true;
        element.morph.material.value = idx;
#else
        element.morph.material.overridden = true;
        element.morph.material.attributeIndex = idx;
#endif
        if (mask != nullptr) {
            ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, material);
        }
        ++appliedCount;
    }

    {
        bool v = false;
        if (details.Get ("castShadow", v)) {
            element.morph.castShadow = v;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, castShadow);
            ++appliedCount;
        }
    }
    {
        bool v = false;
        if (details.Get ("receiveShadow", v)) {
            element.morph.receiveShadow = v;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, receiveShadow);
            ++appliedCount;
        }
    }
    {
        bool v = false;
        if (details.Get ("isAutoOnStoryVisibility", v)) {
            element.morph.isAutoOnStoryVisibility = v;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, isAutoOnStoryVisibility);
            ++appliedCount;
        }
    }

    const auto applyStoryVisibility = [&] (const char* fieldName, API_StoryVisibility& target) {
        const GS::ObjectState* svOS = details.Get (fieldName);
        if (svOS == nullptr) {
            return;
        }
        API_StoryVisibility sv = target;
        svOS->Get ("showOnHome", sv.showOnHome);
        svOS->Get ("showAllAbove", sv.showAllAbove);
        svOS->Get ("showAllBelow", sv.showAllBelow);
        Int32 relAbove = sv.showRelAbove;
        Int32 relBelow = sv.showRelBelow;
        if (svOS->Get ("showRelAbove", relAbove)) {
            sv.showRelAbove = (short) relAbove;
        }
        if (svOS->Get ("showRelBelow", relBelow)) {
            sv.showRelBelow = (short) relBelow;
        }
        target = sv;
        ++appliedCount;
    };
    applyStoryVisibility ("showContour", element.morph.showContour);
    if (details.Get ("showContour") != nullptr && mask != nullptr) {
        // ACAPI_ELEMENT_MASK_SET would mark only the first member of the structure (showOnHome).
        std::memset (&reinterpret_cast<API_MorphType*> (mask)->showContour, 0xFF, sizeof (API_StoryVisibility));
    }
    applyStoryVisibility ("showFill", element.morph.showFill);
    if (details.Get ("showFill") != nullptr && mask != nullptr) {
        std::memset (&reinterpret_cast<API_MorphType*> (mask)->showFill, 0xFF, sizeof (API_StoryVisibility));
    }

    {
        const GS::ObjectState* linkOS = details.Get ("linkToSettings");
        if (linkOS != nullptr) {
            API_LinkToSettings link = element.morph.linkToSettings;
            Int32 homeDiff = link.homeStoryDifference;
            if (linkOS->Get ("homeStoryDifference", homeDiff)) {
                link.homeStoryDifference = (short) homeDiff;
            }
            linkOS->Get ("newCreationMode", link.newCreationMode);
            element.morph.linkToSettings = link;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, linkToSettings);
            ++appliedCount;
        }
    }

    {
        GS::UniString s;
        if (details.Get ("displayOption", s)) {
            API_ElemDisplayOptionsID v;
            if (!ElemDisplayOptionFromString (s, v)) {
                errorOut = "Invalid 'displayOption'.";
                return false;
            }
            element.morph.displayOption = v;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, displayOption);
            ++appliedCount;
        }
    }
    {
        GS::UniString s;
        if (details.Get ("viewDepthLimitation", s)) {
            API_ElemViewDepthLimitationsID v;
            if (!ViewDepthLimitationFromString (s, v)) {
                errorOut = "Invalid 'viewDepthLimitation'.";
                return false;
            }
            element.morph.viewDepthLimitation = v;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, viewDepthLimitation);
            ++appliedCount;
        }
    }

    {
        Int32 v = 0;
        if (details.Get ("cutFillPen", v)) {
#ifdef ServerMainVers_2700
            element.morph.cutFillPen.hasValue = true;
            element.morph.cutFillPen.value = (API_PenIndex) v;
#else
            element.morph.penOverride.cutFillPen = (short) v;
            element.morph.penOverride.overrideCutFillPen = true;
#endif
            if (mask != nullptr) {
#ifdef ServerMainVers_2700
                ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, cutFillPen);
#else
                ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, penOverride);
#endif
            }
            ++appliedCount;
        }
    }
    {
        Int32 v = 0;
        if (details.Get ("cutFillBackgroundPen", v)) {
#ifdef ServerMainVers_2700
            element.morph.cutFillBackgroundPen.hasValue = true;
            element.morph.cutFillBackgroundPen.value = (API_PenIndex) v;
#else
            element.morph.penOverride.cutFillBackgroundPen = (short) v;
            element.morph.penOverride.overrideCutFillBackgroundPen = true;
#endif
            if (mask != nullptr) {
#ifdef ServerMainVers_2700
                ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, cutFillBackgroundPen);
#else
                ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, penOverride);
#endif
            }
            ++appliedCount;
        }
    }

    const auto applyLineType = [&] (const char* fieldName, API_AttributeIndex API_MorphType::* member, const char* errorLabel) -> bool {
        auto lineTypeId = GetOptionalObjectState (details, fieldName);
        if (!lineTypeId.HasValue ()) {
            return true;
        }
        API_AttributeIndex idx = APIInvalidAttributeIndex;
        if (!ResolveAttributeIndex (lineTypeId.Get (), API_LinetypeID, idx)) {
            errorOut = GS::UniString::Printf ("Invalid '%s' line type reference.", errorLabel);
            return false;
        }
        element.morph.*member = idx;
        ++appliedCount;
        return true;
    };
    if (!applyLineType ("cutLineType", &API_MorphType::cutLineType, "cutLineType")) return false;
    if (details.Get ("cutLineType") != nullptr && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, cutLineType);
    if (!applyLineType ("uncutLineType", &API_MorphType::uncutLineType, "uncutLineType")) return false;
    if (details.Get ("uncutLineType") != nullptr && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, uncutLineType);
    if (!applyLineType ("overheadLineType", &API_MorphType::overheadLineType, "overheadLineType")) return false;
    if (details.Get ("overheadLineType") != nullptr && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, overheadLineType);

    const auto applyShortField = [&] (const char* fieldName, short API_MorphType::* member) {
        Int32 v = 0;
        if (details.Get (fieldName, v)) {
            element.morph.*member = (short) v;
            ++appliedCount;
            return true;
        }
        return false;
    };
    if (applyShortField ("cutLinePen", &API_MorphType::cutLinePen) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, cutLinePen);
    if (applyShortField ("uncutLinePen", &API_MorphType::uncutLinePen) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, uncutLinePen);
    if (applyShortField ("overheadLinePen", &API_MorphType::overheadLinePen) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, overheadLinePen);
    if (applyShortField ("coverFillPen", &API_MorphType::coverFillPen) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, coverFillPen);
    if (applyShortField ("coverFillBGPen", &API_MorphType::coverFillBGPen) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, coverFillBGPen);

    const auto applyBoolField = [&] (const char* fieldName, bool API_MorphType::* member) {
        bool v = false;
        if (details.Get (fieldName, v)) {
            element.morph.*member = v;
            ++appliedCount;
            return true;
        }
        return false;
    };
    if (applyBoolField ("useCoverFillType", &API_MorphType::useCoverFillType) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, useCoverFillType);
    if (applyBoolField ("outlineContourDisplay", &API_MorphType::outlineContourDisplay) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, outlineContourDisplay);
    if (applyBoolField ("use3DHatching", &API_MorphType::use3DHatching) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, use3DHatching);
    if (applyBoolField ("useDistortedCoverFill", &API_MorphType::useDistortedCoverFill) && mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, useDistortedCoverFill);

    {
        auto coverFillTypeId = GetOptionalObjectState (details, "coverFillType");
        if (coverFillTypeId.HasValue ()) {
            API_AttributeIndex idx = APIInvalidAttributeIndex;
            if (!ResolveAttributeIndex (coverFillTypeId.Get (), API_FilltypeID, idx)) {
                errorOut = "Invalid 'coverFillType' fill reference.";
                return false;
            }
            element.morph.coverFillType = idx;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, coverFillType);
            ++appliedCount;
        }
    }

    {
        const GS::ObjectState* orientOS = details.Get ("coverFillOrientation");
        if (orientOS != nullptr) {
            API_HatchOrientation orient = element.morph.coverFillOrientation;
            GS::UniString typeStr;
            if (orientOS->Get ("type", typeStr)) {
                API_HatchOrientationTypeID t;
                if (!MorphHatchOrientationTypeFromString (typeStr, t)) {
                    errorOut = "Invalid 'coverFillOrientation.type'.";
                    return false;
                }
                orient.type = t;
            }
            const GS::ObjectState* origoOS = orientOS->Get ("origo");
            if (origoOS != nullptr) {
                orient.origo = Get2DCoordinateFromObjectState (*origoOS);
            }
            orientOS->Get ("matrix00", orient.matrix00);
            orientOS->Get ("matrix10", orient.matrix10);
            orientOS->Get ("matrix01", orient.matrix01);
            orientOS->Get ("matrix11", orient.matrix11);
            orientOS->Get ("innerRadius", orient.innerRadius);
            element.morph.coverFillOrientation = orient;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, coverFillOrientation);
            ++appliedCount;
        }
    }

    {
        GS::UniString s;
        if (details.Get ("textureProjectionType", s)) {
            API_TextureProjectionTypeID v;
            if (!TextureProjectionTypeFromString (s, v)) {
                errorOut = "Invalid 'textureProjectionType'.";
                return false;
            }
            element.morph.textureProjectionType = v;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, textureProjectionType);
            ++appliedCount;
        }
    }
    {
        GS::Array<GS::ObjectState> coordsOS;
        if (details.Get ("textureProjectionCoords", coordsOS)) {
            if (coordsOS.GetSize () != 4) {
                errorOut = "'textureProjectionCoords' needs exactly 4 entries.";
                return false;
            }
            for (UIndex i = 0; i < 4; ++i) {
                element.morph.textureProjectionCoords[i] = Get3DCoordinateFromObjectState (coordsOS[i]);
            }
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, textureProjectionCoords);
            ++appliedCount;
        }
    }

    {
        double level = 0.0;
        if (details.Get ("level", level)) {
            element.morph.level = level;
            if (mask != nullptr) ACAPI_ELEMENT_MASK_SET (*mask, API_MorphType, level);
            ++appliedCount;
        }
    }

    return true;
}

// Per-edge display-status overrides (hidden/visible/smooth "aide a la courbe") were attempted
// here via a full MeshBody reconstruction (the only write path, since there is no ACAPI_Body_Set*
// for edge attributes - Modeler::MeshBody is read-only post-build; only the internal
// Cut::IMeshBody, never handed to add-ons, has mutators). The reconstruction itself worked
// without crashing, but the resulting edge attributes never survived ACAPI_Element_Create -
// confirmed against a GRAPHISOFT community thread (archicad-api forum, "Help with setting
// morph's hidden edges in the API", ManelCG/BerndSchwarzenbacher, 2023-2024): this is a CONFIRMED,
// still-unresolved Archicad SDK bug (reproduced independently by multiple developers across
// AC23-27) - element.morph.edgeType (and even bodyType, always coming back Solid) is silently
// discarded/reset by ACAPI_Element_Create/Change regardless of what's supplied, with no known
// workaround through Create/Change. The element-wide edgeType/bodyType fields are still
// set on the element (CreateMorphsCommand/ModifyMorphsCommand below) since doing so is harmless
// and forward-compatible if GRAPHISOFT ever fixes this. Archicad 29 added a separate way to set
// the element-wide edge type, ACAPI_Element_ChangeMorphEdgeType, used by ApplyMorphEdgeType above
// after the Create/Change - so edgeDefault does take effect on AC29+ - but per-edge overrides were removed
// entirely rather than ship a reconstruction step with real risk (raw MeshBody manipulation) for
// zero actual effect. Reading back whatever Archicad itself currently reports (AddMorphBodyFromMemo
// in ElementCommands.cpp) remains fully correct and unaffected - only writing is impossible.

bool ApplyWindowOrDoorDetails (API_Element& element, API_Element& mask, const GS::ObjectState& details)
{
    bool changed = false;
    auto width = GetOptionalDouble (details, "width");
    if (width.HasValue ()) {
        element.window.openingBase.width = width.Get ();
        SetOpeningSizeMask (mask);
        changed = true;
    }
    auto height = GetOptionalDouble (details, "height");
    if (height.HasValue ()) {
        element.window.openingBase.height = height.Get ();
        SetOpeningSizeMask (mask);
        changed = true;
    }
    auto sillHeight = GetOptionalDouble (details, "sillHeight");
    if (sillHeight.HasValue ()) {
        element.window.lower = sillHeight.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, lower);
        changed = true;
    }
    auto centerOffset = GetOptionalDouble (details, "centerOffset");
    if (centerOffset.HasValue ()) {
        element.window.objLoc = centerOffset.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, objLoc);
        changed = true;
    }
    bool reflected = false;
    if (details.Get ("reflected", reflected)) {
        element.window.openingBase.reflected = reflected;
        ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, openingBase.reflected);
        changed = true;
    }
    bool refSide = false;
    if (details.Get ("refSide", refSide)) {
        element.window.openingBase.refSide = refSide;
        ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, openingBase.refSide);
        changed = true;
    }
    bool oSide = false;
    if (details.Get ("oSide", oSide)) {
        element.window.openingBase.oSide = oSide;
        ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, openingBase.oSide);
        changed = true;
    }
    bool reveal = false;
    if (details.Get ("reveal", reveal)) {
        element.window.reveal = reveal;
        ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, reveal);
        changed = true;
    }
    auto revealDepthOffset = GetOptionalDouble (details, "revealDepthOffset");
    if (revealDepthOffset.HasValue ()) {
        element.window.revealDepthOffset = revealDepthOffset.Get ();
        ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, revealDepthOffset);
        changed = true;
    }
    // Side: the reveal depth is measured from the clicked side of the wall; Core: from the core skin
    // of a composite wall (API_WindowType::revealDepthLocation).
    GS::UniString revealDepthLocation;
    if (details.Get ("revealDepthLocation", revealDepthLocation) && (revealDepthLocation == "Side" || revealDepthLocation == "Core")) {
        element.window.revealDepthLocation = (revealDepthLocation == "Core") ? APIWDRevealDepth_Core : APIWDRevealDepth_Side;
        ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, revealDepthLocation);
        changed = true;
    }
    return changed;
}

}

// Reads a Morph's full body geometry (vertices/faces/holes/per-face material) plus its default
// edge display status and own building material, writing them into `typeSpecificDetails` in the
// shape the "MorphBody"/"MorphDetails" schema definitions (CommonSchemaDefinitions.json) expect -
// the same shape CreateMorphs/ModifyMorphs accept back via their "body" field. There is no
// ACAPI_Body_Get* family (confirmed live) - reading goes through ACAPI_Element_GetMemo's
// memo.morphBody (a Modeler::MeshBody), walked via its const read API. Declared in CommandBase.hpp
// and called from ElementCommands.cpp's GetDetailsOfElements switch, but defined HERE (not there) -
// Model3D/MeshBody.hpp cannot coexist with ElementCommands.cpp's existing ModelMeshBody.hpp
// include in the same translation unit (confirmed live: "'GS' n'est pas membre de 'GS'" GDL header
// conflict), so this stays a separate translation unit instead. Defined OUTSIDE the anonymous
// namespace above (unlike its GetOrAddEdge/BuildMorphBodyFromGeometry siblings) - it needs real
// external linkage to be callable from ElementCommands.cpp; confirmed live via LNK2019 that
// leaving it inside the anonymous namespace silently gives it internal linkage instead.
void AddMorphBodyFromMemo (const API_Element& elem, GS::ObjectState& typeSpecificDetails)
{
    typeSpecificDetails.Add ("origin", Create3DCoordinateObjectState (
        {elem.morph.tranmat.tmx[3], elem.morph.tranmat.tmx[7], elem.morph.tranmat.tmx[11]}));
    typeSpecificDetails.Add ("xAxis", Create3DCoordinateObjectState (
        {elem.morph.tranmat.tmx[0], elem.morph.tranmat.tmx[1], elem.morph.tranmat.tmx[2]}));
    typeSpecificDetails.Add ("yAxis", Create3DCoordinateObjectState (
        {elem.morph.tranmat.tmx[4], elem.morph.tranmat.tmx[5], elem.morph.tranmat.tmx[6]}));
    typeSpecificDetails.Add ("zAxis", Create3DCoordinateObjectState (
        {elem.morph.tranmat.tmx[8], elem.morph.tranmat.tmx[9], elem.morph.tranmat.tmx[10]}));
    if (elem.morph.buildingMaterial != APIInvalidAttributeIndex) {
        typeSpecificDetails.Add ("buildingMaterialId", CreateGuidObjectState (GetAttributeGuidFromIndex (API_BuildingMaterialID, elem.morph.buildingMaterial)));
    }
#ifdef ServerMainVers_2700
    if (elem.morph.material.hasValue) {
        typeSpecificDetails.Add ("surfaceId", CreateGuidObjectState (GetAttributeGuidFromIndex (API_MaterialID, elem.morph.material.value)));
    }
#else
    if (elem.morph.material.overridden) {
        typeSpecificDetails.Add ("surfaceId", CreateGuidObjectState (GetAttributeGuidFromIndex (API_MaterialID, elem.morph.material.attributeIndex)));
    }
#endif

    typeSpecificDetails.Add ("castShadow", elem.morph.castShadow);
    typeSpecificDetails.Add ("receiveShadow", elem.morph.receiveShadow);
    typeSpecificDetails.Add ("isAutoOnStoryVisibility", elem.morph.isAutoOnStoryVisibility);

    const auto addStoryVisibility = [&] (const char* fieldName, const API_StoryVisibility& sv) {
        GS::ObjectState svOS;
        svOS.Add ("showOnHome", sv.showOnHome);
        svOS.Add ("showAllAbove", sv.showAllAbove);
        svOS.Add ("showAllBelow", sv.showAllBelow);
        svOS.Add ("showRelAbove", (Int32) sv.showRelAbove);
        svOS.Add ("showRelBelow", (Int32) sv.showRelBelow);
        typeSpecificDetails.Add (fieldName, svOS);
    };
    addStoryVisibility ("showContour", elem.morph.showContour);
    addStoryVisibility ("showFill", elem.morph.showFill);

    {
        GS::ObjectState linkOS;
        linkOS.Add ("homeStoryDifference", (Int32) elem.morph.linkToSettings.homeStoryDifference);
        linkOS.Add ("newCreationMode", elem.morph.linkToSettings.newCreationMode);
        typeSpecificDetails.Add ("linkToSettings", linkOS);
    }

    typeSpecificDetails.Add ("displayOption", ElemDisplayOptionToString (elem.morph.displayOption));
    typeSpecificDetails.Add ("viewDepthLimitation", ViewDepthLimitationToString (elem.morph.viewDepthLimitation));

#ifdef ServerMainVers_2700
    if (elem.morph.cutFillPen.hasValue) {
        typeSpecificDetails.Add ("cutFillPen", (Int32) elem.morph.cutFillPen.value);
    }
    if (elem.morph.cutFillBackgroundPen.hasValue) {
        typeSpecificDetails.Add ("cutFillBackgroundPen", (Int32) elem.morph.cutFillBackgroundPen.value);
    }
#else
    if (elem.morph.penOverride.overrideCutFillPen) {
        typeSpecificDetails.Add ("cutFillPen", (Int32) elem.morph.penOverride.cutFillPen);
    }
    if (elem.morph.penOverride.overrideCutFillBackgroundPen) {
        typeSpecificDetails.Add ("cutFillBackgroundPen", (Int32) elem.morph.penOverride.cutFillBackgroundPen);
    }
#endif

    if (elem.morph.cutLineType != APIInvalidAttributeIndex) {
        typeSpecificDetails.Add ("cutLineType", CreateGuidObjectState (GetAttributeGuidFromIndex (API_LinetypeID, elem.morph.cutLineType)));
    }
    typeSpecificDetails.Add ("cutLinePen", (Int32) elem.morph.cutLinePen);
    if (elem.morph.uncutLineType != APIInvalidAttributeIndex) {
        typeSpecificDetails.Add ("uncutLineType", CreateGuidObjectState (GetAttributeGuidFromIndex (API_LinetypeID, elem.morph.uncutLineType)));
    }
    typeSpecificDetails.Add ("uncutLinePen", (Int32) elem.morph.uncutLinePen);
    if (elem.morph.overheadLineType != APIInvalidAttributeIndex) {
        typeSpecificDetails.Add ("overheadLineType", CreateGuidObjectState (GetAttributeGuidFromIndex (API_LinetypeID, elem.morph.overheadLineType)));
    }
    typeSpecificDetails.Add ("overheadLinePen", (Int32) elem.morph.overheadLinePen);

    typeSpecificDetails.Add ("useCoverFillType", elem.morph.useCoverFillType);
    typeSpecificDetails.Add ("outlineContourDisplay", elem.morph.outlineContourDisplay);
    if (elem.morph.coverFillType != APIInvalidAttributeIndex) {
        typeSpecificDetails.Add ("coverFillType", CreateGuidObjectState (GetAttributeGuidFromIndex (API_FilltypeID, elem.morph.coverFillType)));
    }
    typeSpecificDetails.Add ("coverFillPen", (Int32) elem.morph.coverFillPen);
    typeSpecificDetails.Add ("coverFillBGPen", (Int32) elem.morph.coverFillBGPen);
    typeSpecificDetails.Add ("use3DHatching", elem.morph.use3DHatching);

    {
        GS::ObjectState orientOS;
        orientOS.Add ("type", MorphHatchOrientationTypeToString (elem.morph.coverFillOrientation.type));
        orientOS.Add ("origo", Create2DCoordinateObjectState (elem.morph.coverFillOrientation.origo));
        orientOS.Add ("matrix00", elem.morph.coverFillOrientation.matrix00);
        orientOS.Add ("matrix10", elem.morph.coverFillOrientation.matrix10);
        orientOS.Add ("matrix01", elem.morph.coverFillOrientation.matrix01);
        orientOS.Add ("matrix11", elem.morph.coverFillOrientation.matrix11);
        orientOS.Add ("innerRadius", elem.morph.coverFillOrientation.innerRadius);
        typeSpecificDetails.Add ("coverFillOrientation", orientOS);
    }
    typeSpecificDetails.Add ("useDistortedCoverFill", elem.morph.useDistortedCoverFill);

    typeSpecificDetails.Add ("textureProjectionType", TextureProjectionTypeToString (elem.morph.textureProjectionType));
    {
        const auto& coords = typeSpecificDetails.AddList<GS::ObjectState> ("textureProjectionCoords");
        for (Int32 i = 0; i < 4; ++i) {
            coords (Create3DCoordinateObjectState (elem.morph.textureProjectionCoords[i]));
        }
    }

    typeSpecificDetails.Add ("level", elem.morph.level);

    GS::ObjectState body;
    body.Add ("bodyType", MorphBodyTypeToString (elem.morph.bodyType));
    body.Add ("edgeDefault", MorphEdgeTypeToString (elem.morph.edgeType));

    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    if (ACAPI_Element_GetMemo (elem.header.guid, &memo) != NoError || memo.morphBody == nullptr) {
        typeSpecificDetails.Add ("body", body);
        return;
    }
    const Modeler::MeshBody& meshBody = *memo.morphBody;
    body.Add ("isClosed", meshBody.IsClosedBody ());

    {
        const auto& vertices = body.AddList<GS::ObjectState> ("vertices");
        const ULong vertexCount = meshBody.GetVertexCount ();
        for (ULong i = 0; i < vertexCount; ++i) {
            const VERT& v = meshBody.GetConstVertex (i);
            vertices (Create3DCoordinateObjectState ({v.x, v.y, v.z}));
        }
    }

    {
        const auto& polygons = body.AddList<GS::ObjectState> ("polygons");
        const ULong polygonCount = meshBody.GetPolygonCount ();
        for (ULong i = 0; i < polygonCount; ++i) {
            GS::Array<ULong> vertIdxs;
            GS::Array<ULong> nextContourStartIdxs;
            meshBody.GetPolygonVertices (i, vertIdxs, &nextContourStartIdxs);

            GS::ObjectState polygon;
            const ULong outerEnd = nextContourStartIdxs.IsEmpty () ? vertIdxs.GetSize () : nextContourStartIdxs[0];
            {
                const auto& vertexIds = polygon.AddList<Int32> ("vertexIds");
                for (ULong k = 0; k < outerEnd; ++k) {
                    vertexIds (static_cast<Int32> (vertIdxs[k]));
                }
            }
            if (!nextContourStartIdxs.IsEmpty ()) {
                const auto& holes = polygon.AddList<GS::ObjectState> ("holes");
                for (UIndex h = 0; h < nextContourStartIdxs.GetSize (); ++h) {
                    const ULong start = nextContourStartIdxs[h];
                    const ULong end = (h + 1 < nextContourStartIdxs.GetSize ()) ? nextContourStartIdxs[h + 1] : vertIdxs.GetSize ();
                    GS::ObjectState hole;
                    const auto& holeVertexIds = hole.AddList<Int32> ("vertexIds");
                    for (ULong k = start; k < end; ++k) {
                        holeVertexIds (static_cast<Int32> (vertIdxs[k]));
                    }
                    holes (hole);
                }
            }

            // API_OverriddenAttribute's shape changed at AC27 (APIOptional<API_AttributeIndex>,
            // fields hasValue/value) vs before (a plain struct, fields overridden/attributeIndex) -
            // same version split BuildMorphBodyFromGeometry already handles on the write side.
            // This is a SURFACE override (API_MaterialID), not a building material - confirmed
            // live (see "surfaceId" field note on the MorphBody schema definition).
            if (memo.morphMaterialMapTable != nullptr) {
                const API_OverriddenAttribute& faceMaterial = memo.morphMaterialMapTable[i];
#ifdef ServerMainVers_2700
                if (faceMaterial.hasValue) {
                    polygon.Add ("surfaceId", CreateGuidObjectState (GetAttributeGuidFromIndex (API_MaterialID, faceMaterial.value)));
                }
#else
                if (faceMaterial.overridden) {
                    polygon.Add ("surfaceId", CreateGuidObjectState (GetAttributeGuidFromIndex (API_MaterialID, faceMaterial.attributeIndex)));
                }
#endif
            }

            polygons (polygon);
        }
    }

    {
        GS::Array<GS::ObjectState> overrides;
        GS::Array<GS::ObjectState> wireEdges;
        const ULong edgeCount = meshBody.GetEdgeCount ();
        for (ULong i = 0; i < edgeCount; ++i) {
            const EDGE& e = meshBody.GetConstEdge (i);
            const Modeler::EdgeAttributes& attrs = meshBody.GetConstEdgeAttributes (i);
            const bool hidden = attrs.IsInvisible ();
            const bool smooth = !attrs.IsSharp ();
            const bool silhouetteOnly = attrs.IsVisibleIfContour ();

            // An edge with no adjacent polygon at all belongs to a wire-only loop (a "filled":
            // false face in the input, or standalone edges some other tool created) - it never
            // shows up in the "polygons" list above (which only ever walks GetPolygonCount()
            // faces), so without this it would be entirely invisible to a caller: the vertices it
            // references still appear in "vertices" (Archicad keeps its own separate vertex
            // instances for wire geometry), but nothing would explain what they're for.
            if (e.GetPolygonCount () == 0) {
                GS::ObjectState wireEdge;
                const auto& vertexIds = wireEdge.AddList<Int32> ("vertexIds");
                vertexIds (static_cast<Int32> (e.vert1));
                vertexIds (static_cast<Int32> (e.vert2));
                wireEdges.Push (wireEdge);
            }

            // Only emit an entry when it differs from the element-wide default, keeping
            // edgeOverrides sparse as documented in the schema.
            const bool defaultHidden = elem.morph.edgeType != APIMorphEdgeType_HardVisibleEdge;
            const bool defaultSmooth = elem.morph.edgeType == APIMorphEdgeType_SoftHiddenEdge;
            if (hidden == defaultHidden && smooth == defaultSmooth && !silhouetteOnly) {
                continue;
            }
            GS::ObjectState override_;
            const auto& vertexIds = override_.AddList<Int32> ("vertexIds");
            vertexIds (static_cast<Int32> (e.vert1));
            vertexIds (static_cast<Int32> (e.vert2));
            override_.Add ("hidden", hidden);
            override_.Add ("smooth", smooth);
            override_.Add ("silhouetteOnly", silhouetteOnly);
            overrides.Push (override_);
        }
        if (!overrides.IsEmpty ()) {
            const auto& edgeOverrides = body.AddList<GS::ObjectState> ("edgeOverrides");
            for (const auto& o : overrides) {
                edgeOverrides (o);
            }
        }
        if (!wireEdges.IsEmpty ()) {
            const auto& wireEdgesList = body.AddList<GS::ObjectState> ("wireEdges");
            for (const auto& w : wireEdges) {
                wireEdgesList (w);
            }
        }
    }

    typeSpecificDetails.Add ("body", body);
}

CreateWallsCommand::CreateWallsCommand () :
    CreateElementsCommandBase ("CreateWalls", API_WallID, "wallsData")
{
}

GS::Optional<GS::UniString> CreateWallsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "wallsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "favoriteName": {
                            "type": "string",
                            "description": "Optional name of a Wall favorite to base the new element on. Its settings (structure, reference line location, top link, offsets, ...) are applied first, then the explicitly given fields override them. With a favorite only begCoordinate and endCoordinate are needed."
                        },
                        "begCoordinate": { "$ref": "#/Coordinate2D" },
                        "endCoordinate": { "$ref": "#/Coordinate2D" },
                        "floorIndex": { "type": "integer", "description": "Story index (as returned by GetStories). When provided, zCoordinate is interpreted as bottomOffset relative to the floor. Takes priority over zCoordinate for floor assignment." },
                        "zCoordinate": { "type": "number", "description": "Absolute Z when floorIndex is absent; bottomOffset relative to the floor when floorIndex is provided." },
                        "absoluteZCoordinate": { "type": "number", "description": "Optional absolute elevation of the wall base, as zCoordinate of the other Create commands: with floorIndex the base offset from that story is computed from it, without floorIndex the home story is derived from it. Excludes zCoordinate." },
                        "height": { "type": "number", "exclusiveMinimum": 0.0, "description": "Optional explicit height. Sets relativeTopStory to 0, so it replaces the top link of the favorite or the tool default. When omitted, the height and top link of the favorite (or of the Wall tool defaults) are kept." },
                        "thickness": {
                            "type": "number",
                            "exclusiveMinimum": 0.0,
                            "description": "Optional thickness. When omitted, the favorite's or the Wall tool default's thickness is kept. Only takes effect on a Basic (homogeneous) wall - a Composite or Profile wall takes its thickness from the composite or profile attribute. Without structureType the new wall keeps the structure of the favorite (or the wall tool default), which may be a composite; send structureType 'Basic' for the thickness to apply."
                        },
                        "offset": { "type": "number", "description": "Optional reference line offset. When omitted, the favorite's or the Wall tool default's offset is kept." },
                        "arcAngle": { "type": "number", "description": "Arc angle in radians; non-zero creates a curved wall (begCoordinate/endCoordinate are the chord endpoints)." },
                        "referenceLineLocation": {
                            "$ref": "#/WallReferenceLineLocation",
                            "description": "Optional. When omitted, the favorite's or the Wall tool default's reference line location is kept. The Core* values only have an effect on a Composite or Profile wall."
                        },
                        "structureType": {
                            "$ref": "#/WallStructureType",
                            "description": "Optional. When neither this nor one of the attribute ids below is given, the favorite's or the Wall tool default's structure is kept."
                        },
                        "buildingMaterialId": { "$ref": "#/AttributeId" },
                        "compositeId": { "$ref": "#/AttributeId" },
                        "profileId": { "$ref": "#/AttributeId" },
                        "contourPen": {
                            "type": "integer",
                            "minimum": 1,
                            "description": "Pen of the wall's own contour/reference outline (API_WallType::contPen) - distinct from cutFillPen, which is the cut fill pattern's pen."
                        },
                        "contourPen3D": {
                            "type": "integer",
                            "minimum": 1,
                            "description": "Pen of the wall's contour in 3D views (API_WallType::contPen3D)."
                        },
                        "contourLineTypeId": {
                            "$ref": "#/AttributeId",
                            "description": "Line type of the wall's own contour (API_WallType::contLtype) - pairs with contourPen, which only sets the pen, not the line type."
                        },
                        "belowViewLineTypeId": {
                            "$ref": "#/AttributeId",
                            "description": "Line type used when \"OutLines Only\" is selected from the \"Floor Plan Display\" popup (API_WallType::belowViewLineType)."
                        },
                        "aboveViewLinePen": {
                            "type": "integer",
                            "minimum": 1,
                            "description": "Pen used when \"Overhead All\" is selected from the \"Floor Plan Display\" popup."
                        },
                        "aboveViewLineTypeId": {
                            "$ref": "#/AttributeId",
                            "description": "Line type used when \"Overhead All\" is selected from the \"Floor Plan Display\" popup - pairs with aboveViewLinePen."
                        },
                        "displayOption": {
                            "$ref": "#/DisplayOption"
                        },
                        "viewDepthLimitation": {
                            "$ref": "#/ViewDepthLimitation",
                            "description": "Only has an effect on a multi-story wall (relativeTopStory/topOffset making it span more than one story)."
                        },
                        "useCompositePriority": {
                            "type": "boolean",
                            "description": "When true, the Composite's own priority is used at junctions instead of connectionPriority."
                        },
                        "linkToSettings": {
                            "$ref": "#/LinkToSettings",
                            "description": "When newCreationMode is true, homeStoryDifference overrides the home story selected by floorIndex or derived from zCoordinate."
                        },
                        "inheritEndSurface": {
                            "type": "boolean",
                            "description": "The end surface of the wall is inherited from the adjoining wall."
                        },
                        "alignTexture": {
                            "type": "boolean",
                            "description": "Align texture mapping to the wall's edges."
                        },
                        "polyCanChange": {
                            "type": "boolean",
                            "description": "The polygonal wall's corners can be changed in case of L and T connections. Only meaningful for a Polygonal wall (geometryType)."
                        },
                        "materialsChained": {
                            "type": "boolean",
                            "description": "Whether the surface materials are chained."
                        },
                        "logHeight": {
                            "type": "number",
                            "description": "Height of the log for log walls. 0 means a normal (non-log) wall."
                        }
                    },
                    "additionalProperties": false,
                    "required": ["begCoordinate", "endCoordinate"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["wallsData"]
    })";
}

GS::Optional<GS::ObjectState> CreateWallsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo&, const Stories& stories, const GS::ObjectState& parameters) const
{
    if (parameters.Get ("begCoordinate") == nullptr) {
        return CreateErrorResponse (APIERR_BADPARS, "Missing required 'begCoordinate' parameter.");
    }
    if (parameters.Get ("endCoordinate") == nullptr) {
        return CreateErrorResponse (APIERR_BADPARS, "Missing required 'endCoordinate' parameter.");
    }
    API_Coord begCoordinate = Get2DCoordinateFromObjectState (*parameters.Get ("begCoordinate"));
    API_Coord endCoordinate = Get2DCoordinateFromObjectState (*parameters.Get ("endCoordinate"));

    if (IsSame2DCoordinate (begCoordinate, endCoordinate)) {
        return CreateErrorResponse (APIERR_BADPARS, "Zero-length wall: 'begCoordinate' and 'endCoordinate' are identical.");
    }

    double zCoordinate = 0.0;
    const bool hasZCoordinate = parameters.Get ("zCoordinate", zCoordinate);
    double absoluteZCoordinate = 0.0;
    const bool hasAbsoluteZCoordinate = parameters.Get ("absoluteZCoordinate", absoluteZCoordinate);
    if (hasZCoordinate && hasAbsoluteZCoordinate) {
        return CreateErrorResponse (APIERR_BADPARS, "Give either 'zCoordinate' or 'absoluteZCoordinate', not both.");
    }

    // The element arrives filled from the Wall tool defaults, with the item's favorite
    // (favoriteName) already applied to them by CreateElementsCommandBase. Only the
    // fields the item actually names are written here, so a favorite's composite,
    // reference line location, top link and offsets survive into the new wall (#766):
    // forcing Basic / Center / relativeTopStory 0 here used to silently undo them.
    // The plan outline is the one exception: a Poly wall needs a polygon memo that
    // this command does not build, so the outline is always the plain Normal one.
    element.wall.type = APIWtyp_Normal;
    element.wall.begC = begCoordinate;
    element.wall.endC = endCoordinate;
    auto arcAngle = GetOptionalDouble (parameters, "arcAngle");
    if (arcAngle.HasValue ()) {
        element.wall.angle = arcAngle.Get ();
    }
    // An explicit height replaces a top link, as in CreateColumns: with a non-zero
    // relativeTopStory Archicad recomputes the height from the story elevations.
    auto height = GetOptionalDouble (parameters, "height");
    if (height.HasValue ()) {
        element.wall.height = height.Get ();
        element.wall.relativeTopStory = 0;
    }
    auto thickness = GetOptionalDouble (parameters, "thickness");
    if (thickness.HasValue ()) {
        element.wall.thickness = thickness.Get ();
    }
    GS::UniString referenceLineLocation;
    if (parameters.Get ("referenceLineLocation", referenceLineLocation)) {
        if (referenceLineLocation == "Outside") {
            element.wall.referenceLineLocation = APIWallRefLine_Outside;
        } else if (referenceLineLocation == "Center") {
            element.wall.referenceLineLocation = APIWallRefLine_Center;
        } else if (referenceLineLocation == "Inside") {
            element.wall.referenceLineLocation = APIWallRefLine_Inside;
        } else if (referenceLineLocation == "CoreOutside") {
            element.wall.referenceLineLocation = APIWallRefLine_CoreOutside;
        } else if (referenceLineLocation == "CoreCenter") {
            element.wall.referenceLineLocation = APIWallRefLine_CoreCenter;
        } else if (referenceLineLocation == "CoreInside") {
            element.wall.referenceLineLocation = APIWallRefLine_CoreInside;
        }
    }

    auto offset = GetOptionalDouble (parameters, "offset");
    if (offset.HasValue ()) {
        element.wall.offset = offset.Get ();
    }

    // The home story always comes from floorIndex/zCoordinate, never from the favorite.
    Int32 explicitFloorIndex = -1;
    if (hasAbsoluteZCoordinate) {
        const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", absoluteZCoordinate, stories);
        element.header.floorInd   = floorIndexAndOffset.first;
        element.wall.bottomOffset = floorIndexAndOffset.second;
    } else if (parameters.Get ("floorIndex", explicitFloorIndex)) {
        element.header.floorInd   = static_cast<short> (explicitFloorIndex);
        element.wall.bottomOffset = zCoordinate;
    } else {
        const auto floorIndexAndOffset = GetFloorIndexAndOffset (zCoordinate, stories);
        element.header.floorInd   = floorIndexAndOffset.first;
        element.wall.bottomOffset = floorIndexAndOffset.second;
    }

    bool structureChanged = false;
    auto error = ApplyWallStructure (element, nullptr, parameters, structureChanged);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    // Reuses ModifyWalls' field handler for the pen/line-type/display/junction/misc fields
    // this schema also declares above - the mask it fills is irrelevant for Create and just
    // discarded here. See the fields' own schema descriptions for which are version-gated or
    // only apply in certain configurations (e.g. viewDepthLimitation needs a multi-story wall,
    // polyCanChange a Polygonal one); connectionPriority/junctionSequence are confirmed
    // read-only in practice regardless of configuration.
    API_Element unusedMask = {};
    ApplyWallDetails (element, unusedMask, parameters);

    return {};
}

static const char* BeamSettingsSchemaProperties = R"(
                        "layerIndex": { "type": "integer", "description": "Layer attribute index. On Create it decides the layer instead of the Beam tool default. Do not combine with layerId." },
                        "layerId": { "$ref": "#/AttributeId", "description": "Layer attribute id, the alternative of layerIndex." },
                        "renovationStatus": { "$ref": "#/RenovationStatus" },
                        "showReferenceAxis": { "$ref": "#/BeamVisibleLines", "description": "API_BeamType::showReferenceAxis. Archicad keeps HideAlways and ByMVO; ShowAlways becomes ByMVO, with a warning." },
                        "showContourLines": { "$ref": "#/BeamVisibleLines", "description": "API_BeamType::showContourLines. Archicad keeps ShowAlways and ByMVO; HideAlways becomes ByMVO, with a warning." },
                        "referencePen": { "type": "integer", "description": "Pen of the reference line (refPen)." },
                        "referenceLineTypeIndex": { "type": "integer", "description": "Line type attribute index of the reference line (refLtype)." },
                        "cutContourPen": { "type": "integer", "description": "Pen of the cut lines (cutContourLinePen)." },
                        "cutContourLineTypeIndex": { "type": "integer", "description": "Line type attribute index of the cut lines (cutContourLineType)." },
                        "uncutLinePen": { "type": "integer", "description": "Pen of the uncut lines (belowViewLinePen)." },
                        "uncutLineTypeIndex": { "type": "integer", "description": "Line type attribute index of the uncut lines (belowViewLineType)." },
                        "overheadLinePen": { "type": "integer", "description": "Pen of the overhead lines (aboveViewLinePen)." },
                        "overheadLineTypeIndex": { "type": "integer", "description": "Line type attribute index of the overhead lines (aboveViewLineType)." },
                        "hiddenLinePen": { "type": "integer", "description": "Pen of the hidden lines (hiddenLinePen)." },
                        "hiddenLineTypeIndex": { "type": "integer", "description": "Line type attribute index of the hidden lines (hiddenLineType)." },
                        "displayOption": { "$ref": "#/DisplayOption" },
                        "viewDepthLimitation": { "$ref": "#/ViewDepthLimitation", "description": "Only the display options Standard and StandardWithAbstract keep another value than EntireElement." },
                        "uncutProjectionMode": { "$ref": "#/ElemProjectionMode" },
                        "overheadProjectionMode": { "$ref": "#/ElemProjectionMode" },
                        "visibility": { "$ref": "#/StoryVisibility", "description": "Stories the beam is shown on. Only the given members change. Sets isAutoOnStoryVisibility to false, unless that is given too." },
                        "isAutoOnStoryVisibility": { "type": "boolean", "description": "Recalculate the story visibility from the elevation of the beam; Archicad then overwrites an explicit visibility." },
                        "linkToSettings": { "$ref": "#/LinkToSettings" },
                        "sequence": { "type": "integer", "description": "API_BeamType::sequence. Measured: Archicad reports 5000 by default and replaces any value written, with a warning." },
                        "isFlipped": { "type": "boolean", "description": "Mirrors a profiled beam." },
                        "beamShape": { "type": "string", "enum": ["Straight", "HorizontallyCurved", "VerticallyCurved"] },
                        "holeDefaults": { "$ref": "#/BeamHoleDefaults", "description": "Measured: Archicad does not store these on a placed beam, with a warning. Use 'holes'." },
                        "cutFillPen": { "$ref": "#/OverriddenPen" },
                        "cutFillBackgroundPen": { "$ref": "#/OverriddenPen" },
                        "coverFill": { "$ref": "#/CoverFill", "description": "Cover fill of the floor plan. Only the given members change." },
                        "allSegments": { "$ref": "#/BeamSegment", "description": "Settings written to every segment, before 'segments'." },
                        "segments": { "type": "array", "items": { "$ref": "#/BeamSegment" }, "minItems": 1, "description": "Per segment settings, in order. A different number of items changes the number of segments: added segments copy the last one, and the lengths become equal proportions unless 'schemes' is given." },
                        "cuts": { "type": "array", "items": { "$ref": "#/AssemblySegmentCut" }, "minItems": 2, "description": "The cuts at the segment ends: exactly segment count + 1 items." },
                        "schemes": { "type": "array", "items": { "$ref": "#/AssemblySegmentScheme" }, "minItems": 1, "description": "The segment lengths: exactly segment count items." },
                        "gables": { "type": "array", "items": { "$ref": "#/BeamGable" }, "description": "The cut planes of the beam (API_Gable). CreateBeams only: ModifyBeams refuses them, because ACAPI_Element_Change fails on them and deletes the beam." })";

GS::Optional<GS::UniString> ApplyMeshSettings (API_Element& element, API_Element& mask, const GS::ObjectState& os, bool& changed)
{
    return ApplyMeshSettingsImpl (element, mask, os, changed);
}

template <typename OptionalType>
static bool IsSameOptional (const OptionalType& a, const OptionalType& b)
{
    return a.hasValue == b.hasValue && (!a.hasValue || std::memcmp (&a.value, &b.value, sizeof (a.value)) == 0);
}

// What Archicad did not keep of a request: the element as it is now, against the same element with
// the request written on it. Each setting is compared separately, so that a command can say which
// one was dropped instead of reporting a plain success. Limits measured on AC29, see
// docs/private/beam-mesh-field-map.md.
#define TAPIR_WARN_MEMBER(expectedElem, actualElem, jsonName, member, hint) \
    if (os.Contains (jsonName) && std::memcmp (&expectedElem.member, &actualElem.member, sizeof (actualElem.member)) != 0) { \
        warnings.Push (GS::UniString ("Archicad did not keep '" jsonName "'." hint)); \
    }
#define TAPIR_WARN_OPTIONAL(expectedElem, actualElem, jsonName, member) \
    if (os.Contains (jsonName) && !IsSameOptional (expectedElem.member, actualElem.member)) { \
        warnings.Push (GS::UniString ("Archicad did not keep '" jsonName "'.")); \
    }
#define TAPIR_WARN_HIDDEN_LAYER(actualElem) \
    if ((os.Contains ("layerIndex") || os.Contains ("layerId")) && IsHiddenLayer (actualElem.header.layer)) { \
        warnings.Push (GS::UniString ("The element is on a hidden layer: Archicad refuses every change of it, also moving it to another layer, until the layer is shown.")); \
    }

GS::Array<GS::UniString> GetBeamSettingsWarnings (const API_Guid& guid, const GS::ObjectState& os)
{
    GS::Array<GS::UniString> warnings;
    API_Element actual = {};
    actual.header.guid = guid;
    if (ACAPI_Element_Get (&actual) != NoError) {
        return warnings;
    }
    API_Element expected = actual;
    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    bool changed = false;
    if (ApplyBeamSettings (expected, mask, os, changed).HasValue ()) {
        return warnings;
    }

    TAPIR_WARN_MEMBER (expected, actual, "layerIndex", header.layer, "");
    TAPIR_WARN_MEMBER (expected, actual, "layerId", header.layer, "");
    TAPIR_WARN_MEMBER (expected, actual, "renovationStatus", header.renovationStatus, "");
    TAPIR_WARN_MEMBER (expected, actual, "showReferenceAxis", beam.showReferenceAxis, " The axis can only be HideAlways or ByMVO: ShowAlways becomes ByMVO.");
    TAPIR_WARN_MEMBER (expected, actual, "showContourLines", beam.showContourLines, " The contour can only be ShowAlways or ByMVO: HideAlways becomes ByMVO.");
    TAPIR_WARN_MEMBER (expected, actual, "referencePen", beam.refPen, "");
    TAPIR_WARN_MEMBER (expected, actual, "referenceLineTypeIndex", beam.refLtype, "");
    TAPIR_WARN_MEMBER (expected, actual, "cutContourPen", beam.cutContourLinePen, "");
    TAPIR_WARN_MEMBER (expected, actual, "cutContourLineTypeIndex", beam.cutContourLineType, "");
    TAPIR_WARN_MEMBER (expected, actual, "uncutLinePen", beam.belowViewLinePen, "");
    TAPIR_WARN_MEMBER (expected, actual, "uncutLineTypeIndex", beam.belowViewLineType, "");
    TAPIR_WARN_MEMBER (expected, actual, "overheadLinePen", beam.aboveViewLinePen, "");
    TAPIR_WARN_MEMBER (expected, actual, "overheadLineTypeIndex", beam.aboveViewLineType, "");
    TAPIR_WARN_MEMBER (expected, actual, "hiddenLinePen", beam.hiddenLinePen, "");
    TAPIR_WARN_MEMBER (expected, actual, "hiddenLineTypeIndex", beam.hiddenLineType, "");
    TAPIR_WARN_MEMBER (expected, actual, "displayOption", beam.displayOption, "");
    TAPIR_WARN_MEMBER (expected, actual, "viewDepthLimitation", beam.viewDepthLimitation, " Only the display options Standard and StandardWithAbstract allow another value than EntireElement.");
    TAPIR_WARN_MEMBER (expected, actual, "uncutProjectionMode", beam.uncutProjectionMode, " With the display option OutLinesOnly the uncut mode also decides the overhead mode.");
    TAPIR_WARN_MEMBER (expected, actual, "overheadProjectionMode", beam.overheadProjectionMode, " With the display option OutLinesOnly the uncut mode also decides the overhead mode.");
    TAPIR_WARN_MEMBER (expected, actual, "visibility", beam.visibility, " A beam keeps an explicit visibility only with isAutoOnStoryVisibility false.");
    TAPIR_WARN_MEMBER (expected, actual, "isAutoOnStoryVisibility", beam.isAutoOnStoryVisibility, "");
    TAPIR_WARN_MEMBER (expected, actual, "sequence", beam.sequence, " Archicad replaces the value with its own number; the order of beams cannot be set this way.");
    TAPIR_WARN_MEMBER (expected, actual, "isFlipped", beam.isFlipped, " It applies to profiled beams only.");
    TAPIR_WARN_MEMBER (expected, actual, "beamShape", beam.beamShape, "");
    TAPIR_WARN_MEMBER (expected, actual, "holeDefaults", beam.holeType, " Archicad does not store the hole settings on a placed beam, give 'holes' instead.");
    if (os.Contains ("holeDefaults") && (expected.beam.holeWidth != actual.beam.holeWidth || expected.beam.holeHeight != actual.beam.holeHeight || expected.beam.holeLevel != actual.beam.holeLevel || expected.beam.holeContureOn != actual.beam.holeContureOn)) {
        warnings.Push (GS::UniString ("Archicad did not keep 'holeDefaults'. Archicad does not store the hole settings on a placed beam, give 'holes' instead."));
    }
#ifdef ServerMainVers_2700
    TAPIR_WARN_OPTIONAL (expected, actual, "cutFillPen", beam.cutFillPen);
    TAPIR_WARN_OPTIONAL (expected, actual, "cutFillBackgroundPen", beam.cutFillBackgroundPen);
#endif
    if (os.Contains ("coverFill") && (
            expected.beam.useCoverFill != actual.beam.useCoverFill ||
            expected.beam.useCoverFillFromSurface != actual.beam.useCoverFillFromSurface ||
            expected.beam.coverFillOrientationComesFrom3D != actual.beam.coverFillOrientationComesFrom3D ||
            std::memcmp (&expected.beam.coverFillType, &actual.beam.coverFillType, sizeof (actual.beam.coverFillType)) != 0 ||
            expected.beam.coverFillForegroundPen != actual.beam.coverFillForegroundPen ||
            expected.beam.coverFillBackgroundPen != actual.beam.coverFillBackgroundPen ||
            expected.beam.coverFillTransformationType != actual.beam.coverFillTransformationType ||
            std::memcmp (&expected.beam.coverFillTransformation, &actual.beam.coverFillTransformation, sizeof (actual.beam.coverFillTransformation)) != 0)) {
        warnings.Push (GS::UniString ("Archicad did not keep every member of 'coverFill'."));
    }
    TAPIR_WARN_HIDDEN_LAYER (actual);
    return warnings;
}

GS::Array<GS::UniString> GetMeshSettingsWarnings (const API_Guid& guid, const GS::ObjectState& os)
{
    GS::Array<GS::UniString> warnings;
    API_Element actual = {};
    actual.header.guid = guid;
    if (ACAPI_Element_Get (&actual) != NoError) {
        return warnings;
    }
    API_Element expected = actual;
    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    bool changed = false;
    if (ApplyMeshSettings (expected, mask, os, changed).HasValue ()) {
        return warnings;
    }

    TAPIR_WARN_MEMBER (expected, actual, "layerIndex", header.layer, "");
    TAPIR_WARN_MEMBER (expected, actual, "layerId", header.layer, "");
    TAPIR_WARN_MEMBER (expected, actual, "renovationStatus", header.renovationStatus, "");
    TAPIR_WARN_MEMBER (expected, actual, "visibility", mesh.visibilityCont, " The contour of a mesh is always shown on its home story.");
    TAPIR_WARN_MEMBER (expected, actual, "visibility", mesh.visibilityFill, "");
    TAPIR_WARN_MEMBER (expected, actual, "contourVisibility", mesh.visibilityCont, " The contour of a mesh is always shown on its home story.");
    TAPIR_WARN_MEMBER (expected, actual, "fillVisibility", mesh.visibilityFill, "");
    TAPIR_WARN_MEMBER (expected, actual, "sectionContourPen", mesh.sectContPen, "");
    TAPIR_WARN_MEMBER (expected, actual, "materialsChained", mesh.materialsChained, "");
#ifdef ServerMainVers_2700
    TAPIR_WARN_OPTIONAL (expected, actual, "cutFillPen", mesh.cutFillPen);
    TAPIR_WARN_OPTIONAL (expected, actual, "cutFillBackgroundPen", mesh.cutFillBackgroundPen);
#endif
    TAPIR_WARN_OPTIONAL (expected, actual, "topMaterial", mesh.topMat);
    TAPIR_WARN_OPTIONAL (expected, actual, "sideMaterial", mesh.sideMat);
    TAPIR_WARN_OPTIONAL (expected, actual, "bottomMaterial", mesh.botMat);
    if (os.Contains ("coverFill") && (
            expected.mesh.useFloorFill != actual.mesh.useFloorFill ||
            expected.mesh.floorFillPen != actual.mesh.floorFillPen ||
            expected.mesh.floorFillBGPen != actual.mesh.floorFillBGPen ||
            std::memcmp (&expected.mesh.floorFillInd, &actual.mesh.floorFillInd, sizeof (actual.mesh.floorFillInd)) != 0 ||
            expected.mesh.useLocalOrigo != actual.mesh.useLocalOrigo ||
            expected.mesh.use3DHatching != actual.mesh.use3DHatching ||
            expected.mesh.locOrigo.x != actual.mesh.locOrigo.x ||
            expected.mesh.locOrigo.y != actual.mesh.locOrigo.y ||
            expected.mesh.fillAngle != actual.mesh.fillAngle)) {
        warnings.Push (GS::UniString ("Archicad did not keep every member of 'coverFill'."));
    }
    TAPIR_WARN_HIDDEN_LAYER (actual);
    return warnings;
}

bool IsHiddenLayer (const API_AttributeIndex& layerIndex)
{
    API_Attribute layer = {};
    layer.header.typeID = API_LayerID;
    layer.header.index = layerIndex;
    return ACAPI_Attribute_Get (&layer) == NoError && (layer.header.flags & APILay_Hidden) != 0;
}

// A failed ACAPI_Element_Change can leave the element deleted (measured: gables on a beam). The
// caller then undoes the whole command instead of losing the element.
bool IsElementLost (const API_Guid& guid)
{
    API_Elem_Head head = {};
    head.guid = guid;
    return ACAPI_Element_GetHeader (&head) != NoError;
}

const char* MeshSettingsSchemaProperties = R"(
                    "layerIndex": { "type": "integer", "description": "Layer attribute index. On Create it decides the layer instead of the Mesh tool default. Do not combine with layerId." },
                    "layerId": { "$ref": "#/AttributeId", "description": "Layer attribute id, the alternative of layerIndex." },
                    "renovationStatus": { "$ref": "#/RenovationStatus" },
                    "visibility": { "$ref": "#/StoryVisibility", "description": "Shorthand for contourVisibility and fillVisibility together. Only the given members change." },
                    "contourVisibility": { "$ref": "#/StoryVisibility", "description": "Stories showing the contour (visibilityCont). Only the given members change." },
                    "fillVisibility": { "$ref": "#/StoryVisibility", "description": "Stories showing the cover fill (visibilityFill). Only the given members change." },
                    "linkToSettings": { "$ref": "#/LinkToSettings" },
                    "sectionContourPen": { "type": "integer", "description": "Contour pen of the fill in sections (sectContPen)." },
                    "cutFillPen": { "$ref": "#/OverriddenPen" },
                    "cutFillBackgroundPen": { "$ref": "#/OverriddenPen" },
                    "topMaterial": { "$ref": "#/OverriddenMaterial" },
                    "sideMaterial": { "$ref": "#/OverriddenMaterial" },
                    "bottomMaterial": { "$ref": "#/OverriddenMaterial" },
                    "materialsChained": { "type": "boolean" },
                    "coverFill": { "$ref": "#/MeshCoverFill" })";

CreateBeamsCommand::CreateBeamsCommand () :
    CreateElementsCommandBase ("CreateBeams", API_BeamID, "beamsData")
{
}

GS::Optional<GS::UniString> CreateBeamsCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
        "type": "object",
        "properties": {
            "beamsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "favoriteName": {
                            "type": "string",
                            "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                        },
                        "begCoordinate": { "$ref": "#/Coordinate2D" },
                        "endCoordinate": { "$ref": "#/Coordinate2D" },
                        "floorIndex": { "type": "integer", "description": "Optional floor index. If omitted, derived from zCoordinate." },
                        "zCoordinate": { "type": "number" },
                        "offset": { "type": "number" },
                        "slantAngle": {
                            "type": "number",
                            "description": "Slant angle in radians. A non-zero value also switches the beam to slanted, unless isSlanted is given explicitly."
                        },
                        "isSlanted": {
                            "type": "boolean",
                            "description": "Optional explicit slanted state. By default it is derived from slantAngle."
                        },
                        "profileAngle": {
                            "type": "number",
                            "description": "Rotation angle of the profile around the beam's center line, in radians."
                        },
                        "arcAngle": { "type": "number", "description": "Optional arc angle in radians. A non-zero value makes a horizontally curved beam." },
                        "verticalCurveHeight": { "type": "number", "description": "Optional rise of a vertically curved beam. A non-zero value makes a vertically curved beam; it wins over arcAngle." },
                        "width": {
                            "type": "number",
                            "description": "Cross section width of the beam. Applied to all segments.",
                            "exclusiveMinimum": 0.0
                        },
                        "height": {
                            "type": "number",
                            "description": "Cross section height of the beam. Applied to all segments.",
                            "exclusiveMinimum": 0.0
                        },
                        "anchorPoint": {
                            "$ref": "#/BeamAnchorPoint"
                        },
                        "circleBased": {
                            "type": "boolean",
                            "description": "True for a round beam cross section, false for rectangular. Ignored if profileId is also given. Applied to all segments."
                        },
                        "isWidthAndHeightLinked": {
                            "type": "boolean",
                            "description": "When true (the default), Archicad keeps width and height equal and setting one changes the other - set to false to give width/height independent values. Applied to all segments."
                        },
                        "buildingMaterialId": {
                            "$ref": "#/AttributeId",
                            "description": "Cross section building material (round or rectangular, per circleBased). Applied to all segments."
                        },
                        "profileId": {
                            "$ref": "#/AttributeId",
                            "description": "Switches the cross section to this custom extruded profile (circleBased becomes false). Applied to all segments."
                        },
                        "holes": {
                            "type": "array",
                            "description": "The holes of the new beam.",
                            "items": { "$ref": "#/BeamHoleModification" }
                        },)") + GS::UniString (BeamSettingsSchemaProperties) + R"(
                    },
                    "additionalProperties": false,
                    "required": ["begCoordinate", "endCoordinate", "zCoordinate"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["beamsData"]
    })";
}

GS::Optional<GS::ObjectState> CreateBeamsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    if (parameters.Get ("begCoordinate") == nullptr) {
        return CreateErrorResponse (APIERR_BADPARS, "Missing required 'begCoordinate' parameter.");
    }
    if (parameters.Get ("endCoordinate") == nullptr) {
        return CreateErrorResponse (APIERR_BADPARS, "Missing required 'endCoordinate' parameter.");
    }
    element.beam.begC = Get2DCoordinateFromObjectState (*parameters.Get ("begCoordinate"));
    element.beam.endC = Get2DCoordinateFromObjectState (*parameters.Get ("endCoordinate"));

    double zCoordinate = 0.0;
    parameters.Get ("zCoordinate", zCoordinate);
    const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", zCoordinate, stories);
    element.header.floorInd = floorIndexAndOffset.first;
    element.beam.level = floorIndexAndOffset.second;

    auto offset = GetOptionalDouble (parameters, "offset");

    if (offset.HasValue ()) {
        element.beam.offset = offset.Get ();
    }
    auto slantAngle = GetOptionalDouble (parameters, "slantAngle");
    if (slantAngle.HasValue ()) {
        element.beam.slantAngle = slantAngle.Get ();
        // Without isSlanted the new beam is created horizontal and the angle is discarded,
        // see ApplyBeamDetails (#508).
        element.beam.isSlanted = (slantAngle.Get () != 0.0);
    }
    bool isSlanted = false;
    if (parameters.Get ("isSlanted", isSlanted)) {
        element.beam.isSlanted = isSlanted;
    }
    auto profileAngle = GetOptionalDouble (parameters, "profileAngle");
    if (profileAngle.HasValue ()) {
        element.beam.profileAngle = profileAngle.Get ();
    }
    // A curve only takes effect with the matching beamShape: with the default straight shape the
    // beam was created straight and arcAngle / verticalCurveHeight were ignored.
    auto arcAngle = GetOptionalDouble (parameters, "arcAngle");
    if (arcAngle.HasValue ()) {
        element.beam.curveAngle = arcAngle.Get ();
        if (arcAngle.Get () != 0.0) {
            element.beam.beamShape = API_HorizontallyCurvedBeam;
        }
    }
    auto curveHeight = GetOptionalDouble (parameters, "verticalCurveHeight");
    if (curveHeight.HasValue ()) {
        element.beam.verticalCurveHeight = curveHeight.Get ();
        if (curveHeight.Get () != 0.0) {
            element.beam.beamShape = API_VerticallyCurvedBeam;
        }
    }

    GS::UniString anchorPoint;
    if (parameters.Get ("anchorPoint", anchorPoint)) {
        element.beam.anchorPoint = ParseAnchorPointString (anchorPoint);
    }

    auto width = GetOptionalDouble (parameters, "width");
    auto height = GetOptionalDouble (parameters, "height");
    bool circleBased = false;
    const bool hasCircleBased = parameters.Get ("circleBased", circleBased);
    bool isWidthAndHeightLinked = false;
    const bool hasIsWidthAndHeightLinked = parameters.Get ("isWidthAndHeightLinked", isWidthAndHeightLinked);
    const GS::ObjectState* buildingMaterialIdOs = parameters.Get ("buildingMaterialId");
    const GS::ObjectState* profileIdOs = parameters.Get ("profileId");

    if ((width.HasValue () || height.HasValue () || hasCircleBased || hasIsWidthAndHeightLinked || buildingMaterialIdOs != nullptr || profileIdOs != nullptr) && memo.beamSegments != nullptr) {
        GSSize nSegments = BMGetPtrSize (reinterpret_cast<GSPtr>(memo.beamSegments)) / sizeof (API_BeamSegmentType);
        for (GSSize i = 0; i < nSegments; ++i) {
            API_AssemblySegmentData& segment = memo.beamSegments[i].assemblySegmentData;
            if (hasIsWidthAndHeightLinked) {
                segment.isWidthAndHeightLinked = isWidthAndHeightLinked;
            }
            if (width.HasValue ()) {
                segment.nominalWidth = width.Get ();
            }
            if (height.HasValue ()) {
                segment.nominalHeight = height.Get ();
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

    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    bool changed = false;
    GS::Optional<GS::UniString> settingsError = ApplyBeamSettings (element, mask, parameters, changed);
    if (!settingsError.HasValue () && HasBeamSegmentMemoFields (parameters)) {
        settingsError = ApplyBeamSegmentsToMemo (element, mask, memo, parameters);
    }
    GS::Array<GS::ObjectState> holes;
    if (!settingsError.HasValue () && parameters.Get ("holes", holes) && !holes.IsEmpty ()) {
        settingsError = BuildBeamHolesMemo (memo, holes);
    }
    GS::Array<GS::ObjectState> gables;
    if (!settingsError.HasValue () && parameters.Get ("gables", gables) && !gables.IsEmpty ()) {
        settingsError = BuildBeamGablesMemo (memo, gables);
    }
    if (settingsError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, settingsError.Get ());
    }

    return {};
}

// Archicad is not documented to keep every member given to ACAPI_Element_Create (the railing and
// the stair turned out not to), so what the new beam did not keep is written again with a masked
// change. Nothing happens for a request without these fields, nor when Archicad kept them.
GS::Optional<GS::ObjectState> CreateBeamsCommand::ChangeAfterCreation (API_Element& element, const Stories& /*stories*/, const GS::ObjectState& parameters) const
{
    GS::Array<GS::ObjectState> holes;
    const bool hasHoles = parameters.Get ("holes", holes) && !holes.IsEmpty ();
    GS::Array<GS::ObjectState> gables;
    const bool hasGables = parameters.Get ("gables", gables) && !gables.IsEmpty ();
    const bool hasSegmentFields = HasBeamSegmentMemoFields (parameters);

    API_Element mask = {};
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    bool hasSettings = false;
    {
        API_Element dryRun = element;
        ApplyBeamSettings (dryRun, mask, parameters, hasSettings);
        ACAPI_ELEMENT_MASK_CLEAR (mask);
    }
    if (!hasSettings && !hasHoles && !hasGables && !hasSegmentFields) {
        return {};
    }

    API_Element fresh = {};
    fresh.header.guid = element.header.guid;
    GSErrCode err = ACAPI_Element_Get (&fresh);
    if (err != NoError) {
        return CreateErrorResponse (err, "The beam was created, but it could not be read back to check its settings.");
    }

    // Archicad refuses every change of an element on a hidden layer.
    if (IsHiddenLayer (fresh.header.layer)) {
        return {};
    }

    const API_Element before = fresh;
    bool changed = false;
    GS::Optional<GS::UniString> applyError = ApplyBeamSettings (fresh, mask, parameters, changed);
    // A creation instruction, not a setting: writing it again could move the beam to another story.
    fresh.beam.linkToSettings = before.beam.linkToSettings;

    API_ElementMemo memo = {};
    const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    UInt64 memoMask = 0;
    const UInt64 segmentMasks = APIMemoMask_BeamSegment | APIMemoMask_AssemblySegmentCut | APIMemoMask_AssemblySegmentScheme;
    const UInt64 readMask = (hasSegmentFields ? segmentMasks : 0) | (hasHoles ? APIMemoMask_BeamHole : 0) | (hasGables ? APIMemoMask_Gables : 0);
    if (!applyError.HasValue () && readMask != 0) {
        err = ACAPI_Element_GetMemo (fresh.header.guid, &memo, readMask);
        if (err != NoError) {
            return CreateErrorResponse (err, "The beam was created, but its memo could not be read back.");
        }
        if (hasSegmentFields) {
            const auto bytesOf = [] (const void* items) {
                const char* begin = reinterpret_cast<const char*> (items);
                const GSSize size = items != nullptr ? BMGetPtrSize (reinterpret_cast<GSPtr> (const_cast<void*> (items))) : 0;
                return std::vector<char> (begin, begin + size);
            };
            const std::vector<char> segmentsBefore = bytesOf (memo.beamSegments);
            const std::vector<char> cutsBefore = bytesOf (memo.assemblySegmentCuts);
            const std::vector<char> schemesBefore = bytesOf (memo.assemblySegmentSchemes);
            applyError = ApplyBeamSegmentsToMemo (fresh, mask, memo, parameters);
            if (!applyError.HasValue () && (segmentsBefore != bytesOf (memo.beamSegments) || cutsBefore != bytesOf (memo.assemblySegmentCuts) || schemesBefore != bytesOf (memo.assemblySegmentSchemes))) {
                memoMask |= segmentMasks;
            }
        }
        const auto isSameCount = [] (GSHandle handle, GSSize itemSize, GS::USize expected) {
            return handle != nullptr && static_cast<GS::USize> (BMhGetSize (handle) / itemSize) == expected;
        };
        if (!applyError.HasValue () && hasHoles && !isSameCount (reinterpret_cast<GSHandle> (memo.beamHoles), sizeof (API_Beam_Hole), holes.GetSize ())) {
            applyError = BuildBeamHolesMemo (memo, holes);
            memoMask |= APIMemoMask_BeamHole;
        }
        if (!applyError.HasValue () && hasGables && !isSameCount (reinterpret_cast<GSHandle> (memo.gables), sizeof (API_Gable), gables.GetSize ())) {
            applyError = BuildBeamGablesMemo (memo, gables);
            memoMask |= APIMemoMask_Gables;
        }
    }
    if (applyError.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, GS::UniString ("The beam was created, but: ") + applyError.Get ());
    }

    if (memoMask == 0 && std::memcmp (static_cast<const void*> (&before), static_cast<const void*> (&fresh), sizeof (API_Element)) == 0) {
        return {};
    }
    err = ACAPI_Element_Change (&fresh, &mask, memoMask != 0 ? &memo : nullptr, memoMask, true);
    if (err != NoError) {
        return CreateErrorResponse (err, "The beam was created, but Archicad refused to apply its settings.");
    }
    element.header = fresh.header;
    return {};
}

GS::Array<GS::UniString> CreateBeamsCommand::GetCreationWarnings (const API_Element& element, const GS::ObjectState& parameters) const
{
    return GetBeamSettingsWarnings (element.header.guid, parameters);
}

// ============================================================================
// Stairs: baseline, landings, winders, riser/tread rules (ADR-002)
//
// What the AC29 DevKit gives (APIdefs_Elements.h):
//   * API_ElementMemo::stairBaseLine (API_StairPolylineData): polygon, coords, pends, parcs and
//     the per-edge API_StairPolylineEdgeData (segmentType: APIST_StepsSegment /
//     APIST_LandingSegment / APIST_DividedLandingSegment) and per-vertex
//     API_StairPolylineVertexData (turnType: APIST_NoTurn / APIST_LandingTurn / APIST_WinderTurn /
//     APIST_DividedLandingTurn, winderStepNumBackward/Forward, numOfWindersType, winderType,
//     landing edge offsets, divided landing winder mode).
//   * API_StairType: stepNum, riserHeight, treadDepth, treadDepthLocked, totalHeightLocked,
//     relativeTopStory / topOffset, walkingLinePosition / walkingLineOffset, baselinePosition /
//     baselineOffset and API_StairRulesData (riser height / going / 2R+G / landing / winder limits,
//     each with an "...Applied" switch).
//
// The array layout of edgeData / vertexData (0- or 1-based, sizes) is NOT documented. Filling them
// blindly made multi-segment stairs fail (#444), so the turns are applied after a plain create:
// the stair is created from the baseline alone (Archicad derives edgeData / vertexData), the
// derived data is read back, the requested turn / segment types are written into a copy of it
// and the stair is created again from that copy ("recreate", default) or changed in place
// ("change"). The result is read back and checked; nothing is left half-done on failure.
// ============================================================================

namespace {

constexpr double StairMinEdgeLength        = 0.05;     // m, shorter baseline edges are rejected
constexpr Int32  StairMaxBaseLinePoints    = 64;
constexpr double StairCoordMatchTolerance  = 0.005;    // m, matching a read-back vertex to an input point
constexpr UInt32 StairMaxStepNum           = 400;

struct StairTurnRequest {
    Int32                                       pointIndex = -1;    // 0-based index into baseLinePoints
    API_StairTurnTypeID                         turnType = APIST_NoTurn;
    GS::Optional<Int32>                         winderStepsBackward;
    GS::Optional<Int32>                         winderStepsForward;
    GS::Optional<API_StairWinderNumTypeID>      numOfWindersType;
    GS::Optional<API_StairWinderID>             winderType;
    GS::Optional<API_StairInnerWidthOffsetTypeID> riserOffsetType;
    GS::Optional<API_StairDLWinderNumTypeID>    dividedLandingWinderMode;
    GS::Optional<Int32>                         dividedLandingStepNum;
    GS::Optional<double>                        landingStartOffset;
    GS::Optional<double>                        landingEndOffset;
    GS::Optional<bool>                          symmetricalLandingOffset;
};

struct StairSegmentRequest {
    Int32                   edgeIndex = -1;     // 0-based: the edge from baseLinePoints[i] to baseLinePoints[i + 1]
    API_StairSegmentTypeID  segmentType = APIST_StepsSegment;
};

template <typename EnumT>
bool ParseStairEnum (const GS::UniString& value, const std::initializer_list<std::pair<const char*, EnumT>>& table, EnumT& result)
{
    for (const auto& entry : table) {
        if (value.Compare (entry.first, CaseInsensitive) == GS::UniString::Equal) {
            result = entry.second;
            return true;
        }
    }
    return false;
}

template <typename EnumT>
GS::Optional<GS::UniString> GetOptionalStairEnum (const GS::ObjectState& os, const char* field, const std::initializer_list<std::pair<const char*, EnumT>>& table, GS::Optional<EnumT>& result)
{
    GS::UniString value;
    if (!os.Get (field, value)) {
        return {};
    }
    EnumT parsed;
    if (!ParseStairEnum (value, table, parsed)) {
        return GS::UniString ("Unknown value '") + value + "' of " + field + ".";
    }
    result = parsed;
    return {};
}

const std::initializer_list<std::pair<const char*, API_StairTurnTypeID>> StairTurnTypeTable = {
    { "None", APIST_NoTurn }, { "Landing", APIST_LandingTurn }, { "Winder", APIST_WinderTurn }, { "DividedLanding", APIST_DividedLandingTurn }
};
const std::initializer_list<std::pair<const char*, API_StairSegmentTypeID>> StairSegmentTypeTable = {
    { "Steps", APIST_StepsSegment }, { "Landing", APIST_LandingSegment }, { "DividedLanding", APIST_DividedLandingSegment }
};
const std::initializer_list<std::pair<const char*, API_StairWinderNumTypeID>> StairWinderNumTypeTable = {
    { "Min", APIWN_Min }, { "Fix", APIWN_Fix }
};
const std::initializer_list<std::pair<const char*, API_StairWinderID>> StairWinderTypeTable = {
    { "AuxiliaryWalkingLine", APIWT_DINTurn }, { "DIN", APIWT_DINTurn },
    { "TwoPoints", APIWT_NZETurn }, { "NZE", APIWT_NZETurn },
    { "SinglePoint", APIWT_SIPTurn }, { "SIP", APIWT_SIPTurn },
    { "PrincipalLines", APIWT_AGNTurn }, { "AGN", APIWT_AGNTurn }
};
const std::initializer_list<std::pair<const char*, API_StairInnerWidthOffsetTypeID>> StairRiserOffsetTypeTable = {
    { "Min", APIIWO_Min }, { "Fix", APIIWO_Fix }
};
const std::initializer_list<std::pair<const char*, API_StairDLWinderNumTypeID>> StairDLWinderNumTypeTable = {
    { "Max", APIDWN_Max }, { "Optimal", APIDWN_Optimal }, { "Fix", APIDWN_Fix }, { "Uniform", APIDWN_Uniform }
};
const std::initializer_list<std::pair<const char*, API_LinePositionID>> StairBaseLinePositionTable = {
    { "Left", APILP_Left }, { "Right", APILP_Right }, { "Center", APILP_Center }
};
const std::initializer_list<std::pair<const char*, API_LinePositionID>> StairWalkingLinePositionTable = {
    { "Left", APILP_Left }, { "Right", APILP_Right }, { "Center", APILP_Center }, { "Auto", APILP_Auto }
};

const char* StairTurnTypeName (API_StairTurnTypeID t)
{
    switch (t) {
        case APIST_NoTurn:              return "None";
        case APIST_LandingTurn:         return "Landing";
        case APIST_WinderTurn:          return "Winder";
        case APIST_DividedLandingTurn:  return "DividedLanding";
        default:                        return "Unknown";
    }
}

const char* StairSegmentTypeName (API_StairSegmentTypeID t)
{
    switch (t) {
        case APIST_StepsSegment:            return "Steps";
        case APIST_LandingSegment:          return "Landing";
        case APIST_DividedLandingSegment:   return "DividedLanding";
        default:                            return "Unknown";
    }
}

const char* StairPolyTypeName (API_StairPolyTypeID t)
{
    switch (t) {
        case APISP_Undefined:           return "Undefined";
        case APISP_BaseLine:            return "BaseLine";
        case APISP_LeftBoundary:        return "LeftBoundary";
        case APISP_RightBoundary:       return "RightBoundary";
        case APISP_Tread:               return "Tread";
        case APISP_Riser:               return "Riser";
        case APISP_WalkingLine:         return "WalkingLine";
        case APISP_FloorPlanSymb:       return "FloorPlanSymb";
        case APISP_BreakMark:           return "BreakMark";
        case APISP_DummyTreadLeading:   return "DummyTreadLeading";
        case APISP_DummyTreadTrailing:  return "DummyTreadTrailing";
        default:                        return "Unknown";
    }
}

const char* LinePositionName (API_LinePositionID p)
{
    switch (p) {
        case APILP_Left:    return "Left";
        case APILP_Right:   return "Right";
        case APILP_Center:  return "Center";
        case APILP_Auto:    return "Auto";
        default:            return "Unknown";
    }
}

GS::Optional<GS::UniString> ParseStairTurns (const GS::ObjectState& parameters, Int32 nPoints, GS::Array<StairTurnRequest>& turns)
{
    GS::Array<GS::ObjectState> turnObjects;
    if (!parameters.Get ("turns", turnObjects)) {
        return {};
    }
    GS::Array<bool> used;
    for (Int32 i = 0; i < nPoints; ++i) {
        used.Push (false);
    }
    for (const GS::ObjectState& os : turnObjects) {
        StairTurnRequest turn;
        if (!os.Get ("pointIndex", turn.pointIndex)) {
            return GS::UniString ("Every turn needs a pointIndex.");
        }
        if (turn.pointIndex < 1 || turn.pointIndex > nPoints - 2) {
            return GS::UniString::Printf ("turns: pointIndex %d is not an inner point of the baseline (valid: 1..%d).", turn.pointIndex, nPoints - 2);
        }
        if (used[turn.pointIndex]) {
            return GS::UniString::Printf ("turns: pointIndex %d is given twice.", turn.pointIndex);
        }
        used[turn.pointIndex] = true;
        GS::UniString typeStr;
        if (!os.Get ("type", typeStr) || !ParseStairEnum (typeStr, StairTurnTypeTable, turn.turnType)) {
            return GS::UniString ("turns: type must be one of None, Landing, Winder, DividedLanding.");
        }
        Int32 intValue = 0;
        if (os.Get ("winderStepsBackward", intValue)) {
            if (intValue < 0 || intValue > static_cast<Int32> (StairMaxStepNum)) return GS::UniString ("turns: winderStepsBackward must be 0..400.");
            turn.winderStepsBackward = intValue;
        }
        if (os.Get ("winderStepsForward", intValue)) {
            if (intValue < 0 || intValue > static_cast<Int32> (StairMaxStepNum)) return GS::UniString ("turns: winderStepsForward must be 0..400.");
            turn.winderStepsForward = intValue;
        }
        if (os.Get ("dividedLandingStepNum", intValue)) {
            if (intValue < 1 || intValue > static_cast<Int32> (StairMaxStepNum)) return GS::UniString ("turns: dividedLandingStepNum must be 1..400.");
            turn.dividedLandingStepNum = intValue;
        }
        if (auto err = GetOptionalStairEnum (os, "numOfWindersType", StairWinderNumTypeTable, turn.numOfWindersType); err.HasValue ()) return err;
        if (auto err = GetOptionalStairEnum (os, "winderType", StairWinderTypeTable, turn.winderType); err.HasValue ()) return err;
        if (auto err = GetOptionalStairEnum (os, "riserOffsetType", StairRiserOffsetTypeTable, turn.riserOffsetType); err.HasValue ()) return err;
        if (auto err = GetOptionalStairEnum (os, "dividedLandingWinderMode", StairDLWinderNumTypeTable, turn.dividedLandingWinderMode); err.HasValue ()) return err;
        double d = 0.0;
        if (os.Get ("landingStartOffset", d)) {
            if (d < 0.0) return GS::UniString ("turns: landingStartOffset must be >= 0.");
            turn.landingStartOffset = d;
        }
        if (os.Get ("landingEndOffset", d)) {
            if (d < 0.0) return GS::UniString ("turns: landingEndOffset must be >= 0.");
            turn.landingEndOffset = d;
        }
        bool b = false;
        if (os.Get ("symmetricalLandingOffset", b)) {
            turn.symmetricalLandingOffset = b;
        }
        turns.Push (turn);
    }
    return {};
}

GS::Optional<GS::UniString> ParseStairSegments (const GS::ObjectState& parameters, Int32 nPoints, GS::Array<StairSegmentRequest>& segments)
{
    GS::Array<GS::ObjectState> segmentObjects;
    if (!parameters.Get ("segments", segmentObjects)) {
        return {};
    }
    for (const GS::ObjectState& os : segmentObjects) {
        StairSegmentRequest segment;
        if (!os.Get ("edgeIndex", segment.edgeIndex)) {
            return GS::UniString ("Every segment needs an edgeIndex.");
        }
        if (segment.edgeIndex < 0 || segment.edgeIndex > nPoints - 2) {
            return GS::UniString::Printf ("segments: edgeIndex %d is out of range (valid: 0..%d).", segment.edgeIndex, nPoints - 2);
        }
        for (const StairSegmentRequest& other : segments) {
            if (other.edgeIndex == segment.edgeIndex) {
                return GS::UniString::Printf ("segments: edgeIndex %d is given twice.", segment.edgeIndex);
            }
        }
        GS::UniString typeStr;
        if (!os.Get ("type", typeStr) || !ParseStairEnum (typeStr, StairSegmentTypeTable, segment.segmentType)) {
            return GS::UniString ("segments: type must be one of Steps, Landing, DividedLanding.");
        }
        segments.Push (segment);
    }
    return {};
}

template <typename T>
GSSize StairPtrCount (const T* ptr)
{
    if (ptr == nullptr) {
        return 0;
    }
    return BMGetPtrSize (reinterpret_cast<GSConstPtr> (ptr)) / static_cast<GSSize> (sizeof (T));
}

template <typename T>
T** CopyStairHandle (T** src)
{
    if (src == nullptr) {
        return nullptr;
    }
    const GSSize size = BMGetHandleSize (reinterpret_cast<GSConstHandle> (src));
    T** dst = reinterpret_cast<T**> (BMAllocateHandle (size, ALLOCATE_CLEAR, 0));
    if (dst != nullptr && size > 0) {
        memcpy (*dst, *src, size);
    }
    return dst;
}

template <typename T>
T* CopyStairPtr (const T* src)
{
    if (src == nullptr) {
        return nullptr;
    }
    const GSSize size = BMGetPtrSize (reinterpret_cast<GSConstPtr> (src));
    T* dst = reinterpret_cast<T*> (BMAllocatePtr (size, ALLOCATE_CLEAR, 0));
    if (dst != nullptr && size > 0) {
        memcpy (dst, src, size);
    }
    return dst;
}

// Where the data of baseline coord k (1-based) sits: array index k - 1 + offset.
// Decided from the content first (a derived entry has type APISP_BaseLine, an unused zeroed one
// APISP_Undefined), then from the array size. -1: undecidable.
template <typename T>
Int32 StairDataIndexOffset (const T* data, Int32 nItems)
{
    const GSSize count = StairPtrCount (data);
    if (data == nullptr || nItems <= 0) {
        return -1;
    }
    if (count >= nItems + 1 && data[0].type != APISP_BaseLine && data[1].type == APISP_BaseLine) {
        return 1;
    }
    if (count >= nItems && data[0].type == APISP_BaseLine) {
        return 0;
    }
    if (count == nItems + 1) {
        return 1;
    }
    if (count == nItems) {
        return 0;
    }
    return -1;
}

// Index of the read-back coord (1-based) that matches the point, or -1.
Int32 FindStairCoord (const API_StairPolylineData& line, const API_Coord& point)
{
    if (line.coords == nullptr) {
        return -1;
    }
    const Int32 nCoords = line.polygon.nCoords;
    const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (line.coords)) / static_cast<GSSize> (sizeof (API_Coord));
    Int32 best = -1;
    double bestDist = StairCoordMatchTolerance;
    for (Int32 k = 1; k <= nCoords && k < handleCount; ++k) {
        const API_Coord& c = (*line.coords)[k];
        const double dist = std::hypot (c.x - point.x, c.y - point.y);
        if (dist <= bestDist) {
            bestDist = dist;
            best = k;
        }
    }
    return best;
}

// Read-back coord (1-based) of input point i. Confirmed live (2026-10-22): the read-back
// coordinates do NOT equal the input points (with baseLinePosition Center they did not match
// within 5 mm), while nCoords stays the input count. So when the counts agree the points map by
// order (k = i + 1); only when Archicad added / merged points is the coordinate match tried.
Int32 MapStairPoint (const API_StairPolylineData& line, const GS::Array<API_Coord>& inputPoints, Int32 i)
{
    if (line.coords == nullptr || i < 0 || i >= static_cast<Int32> (inputPoints.GetSize ())) {
        return -1;
    }
    if (line.polygon.nCoords == static_cast<Int32> (inputPoints.GetSize ())) {
        return i + 1;
    }
    return FindStairCoord (line, inputPoints[i]);
}

GS::UniString DescribeStairPolyline (const API_StairPolylineData& line)
{
    GS::UniString text = GS::UniString::Printf ("nCoords=%d vertexData=%d edgeData=%d;",
        line.polygon.nCoords, (int) StairPtrCount (line.vertexData), (int) StairPtrCount (line.edgeData));
    if (line.coords != nullptr) {
        const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (line.coords)) / static_cast<GSSize> (sizeof (API_Coord));
        text += GS::UniString::Printf (" coordsHandle=%d:", (int) handleCount);
        for (GSSize k = 0; k < handleCount && k < 8; ++k) {
            text += GS::UniString::Printf (" c[%d]=(%.3f,%.3f)", (int) k, (*line.coords)[k].x, (*line.coords)[k].y);
        }
        text += ";";
    }
    const GSSize nv = StairPtrCount (line.vertexData);
    for (GSSize i = 0; i < nv; ++i) {
        text += GS::UniString::Printf (" v[%d]=%s/%s", (int) i, StairPolyTypeName (line.vertexData[i].type), StairTurnTypeName (line.vertexData[i].turnType));
    }
    const GSSize ne = StairPtrCount (line.edgeData);
    for (GSSize i = 0; i < ne; ++i) {
        text += GS::UniString::Printf (" e[%d]=%s/%s", (int) i, StairPolyTypeName (line.edgeData[i].type), StairSegmentTypeName (line.edgeData[i].segmentType));
    }
    return text;
}

// The read-back baseline coords are local to API_StairType::basePlane (confirmed live
// 2026-10-22: a recreate from them with the pre-create element put the first point at the
// project origin). Global = basePoint + x * axisX + y * axisY.
API_Coord StairLocalToGlobal (const API_Plane3D& plane, const API_Coord& c)
{
    API_Coord g;
    g.x = plane.basePoint.x + c.x * plane.axisX.x + c.y * plane.axisY.x;
    g.y = plane.basePoint.y + c.x * plane.axisX.y + c.y * plane.axisY.y;
    return g;
}

// The base plane of a PLACED stair is in project coordinates: basePoint.z is the absolute base
// elevation (live 2026-10-22: created with floorInd = story at 3.00 and basePoint.z = 1.25, it read
// back basePoint.z = 4.25; adding the story level again gave 7.25). Only the create input takes
// basePoint.z relative to the home story (header.floorInd).
double StairAbsoluteBaseZ (const API_Element& element)
{
    return element.stair.basePlane.basePoint.z;
}

bool GetStairFirstPointGlobal (const API_Guid& guid, API_Coord& result)
{
    API_Element stair = {};
    stair.header.guid = guid;
    if (ACAPI_Element_Get (&stair) != NoError) {
        return false;
    }
    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    if (ACAPI_Element_GetMemo (guid, &memo, APIMemoMask_All) != NoError || memo.stairBaseLine.coords == nullptr || memo.stairBaseLine.polygon.nCoords < 1) {
        return false;
    }
    result = StairLocalToGlobal (stair.stair.basePlane, (*memo.stairBaseLine.coords)[1]);
    return true;
}

void ApplyStairTurn (API_StairPolylineVertexData& v, const StairTurnRequest& turn)
{
    v.turnType = turn.turnType;
    if (turn.winderStepsBackward.HasValue ())      v.winderStepNumBackward = turn.winderStepsBackward.Get ();
    if (turn.winderStepsForward.HasValue ())       v.winderStepNumForward = turn.winderStepsForward.Get ();
    if (turn.numOfWindersType.HasValue ())         v.numOfWindersType = turn.numOfWindersType.Get ();
    if (turn.winderType.HasValue ())               v.winderType = turn.winderType.Get ();
    if (turn.riserOffsetType.HasValue ())          v.innerWidthOffsetType = turn.riserOffsetType.Get ();
    if (turn.dividedLandingWinderMode.HasValue ()) v.dividedLandingNumOfWindersType = turn.dividedLandingWinderMode.Get ();
    if (turn.dividedLandingStepNum.HasValue ())    v.dividedLandingFixedNumOfSteps = turn.dividedLandingStepNum.Get ();
    if (turn.symmetricalLandingOffset.HasValue ()) v.symmetricalLandingOffset = turn.symmetricalLandingOffset.Get ();
    if (turn.landingStartOffset.HasValue ()) {
        v.minLandingStartEdgeOffset = turn.landingStartOffset.Get ();
        v.currLandingStartEdgeOffset = turn.landingStartOffset.Get ();
    }
    if (turn.landingEndOffset.HasValue ()) {
        v.minLandingEndEdgeOffset = turn.landingEndOffset.Get ();
        v.currLandingEndEdgeOffset = turn.landingEndOffset.Get ();
    }
}

// Writes the requested turn / segment types into the baseline data (in place).
GS::Optional<GS::UniString> ApplyStairTurnsAndSegments (API_StairPolylineData& line,
                                                        const GS::Array<API_Coord>& inputPoints,
                                                        const GS::Array<StairTurnRequest>& turns,
                                                        const GS::Array<StairSegmentRequest>& segments)
{
    const Int32 nCoords = line.polygon.nCoords;
    if (line.coords == nullptr || nCoords < 2) {
        return GS::UniString ("Archicad returned no stair baseline coordinates.");
    }
    if (!turns.IsEmpty ()) {
        const Int32 vOffset = StairDataIndexOffset (line.vertexData, nCoords);
        if (vOffset < 0) {
            return GS::UniString ("The layout of the derived baseline vertex data could not be determined: ") + DescribeStairPolyline (line);
        }
        const GSSize nv = StairPtrCount (line.vertexData);
        for (const StairTurnRequest& turn : turns) {
            const Int32 k = MapStairPoint (line, inputPoints, turn.pointIndex);
            if (k < 0) {
                return GS::UniString::Printf ("Baseline point %d was not found in the stair Archicad created (it may have merged collinear points). ", turn.pointIndex) + DescribeStairPolyline (line);
            }
            const Int32 index = k - 1 + vOffset;
            if (index < 0 || index >= nv) {
                return GS::UniString::Printf ("Vertex data index %d of baseline point %d is out of range. ", index, turn.pointIndex) + DescribeStairPolyline (line);
            }
            ApplyStairTurn (line.vertexData[index], turn);
        }
    }
    if (!segments.IsEmpty ()) {
        const Int32 eOffset = StairDataIndexOffset (line.edgeData, nCoords - 1);
        if (eOffset < 0) {
            return GS::UniString ("The layout of the derived baseline edge data could not be determined: ") + DescribeStairPolyline (line);
        }
        const GSSize ne = StairPtrCount (line.edgeData);
        for (const StairSegmentRequest& segment : segments) {
            const Int32 kBeg = MapStairPoint (line, inputPoints, segment.edgeIndex);
            const Int32 kEnd = MapStairPoint (line, inputPoints, segment.edgeIndex + 1);
            if (kBeg < 0 || kEnd != kBeg + 1) {
                return GS::UniString::Printf ("Baseline edge %d was not found in the stair Archicad created. ", segment.edgeIndex) + DescribeStairPolyline (line);
            }
            const Int32 index = kBeg - 1 + eOffset;
            if (index < 0 || index >= ne) {
                return GS::UniString::Printf ("Edge data index %d of baseline edge %d is out of range. ", index, segment.edgeIndex) + DescribeStairPolyline (line);
            }
            line.edgeData[index].segmentType = segment.segmentType;
        }
    }
    return {};
}

// Reads the stair back and checks that the requested turn / segment types are there.
GS::Optional<GS::UniString> VerifyStairTurnsAndSegments (const API_Guid& guid,
                                                         const GS::Array<API_Coord>& inputPoints,
                                                         const GS::Array<StairTurnRequest>& turns,
                                                         const GS::Array<StairSegmentRequest>& segments)
{
    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    const GSErrCode err = ACAPI_Element_GetMemo (guid, &memo, APIMemoMask_All);
    if (err != NoError) {
        return GS::UniString::Printf ("Reading the stair back failed (error %d).", (int) err);
    }
    const API_StairPolylineData& line = memo.stairBaseLine;
    const Int32 nCoords = line.polygon.nCoords;
    GS::UniString mismatches;
    if (!turns.IsEmpty ()) {
        const Int32 vOffset = StairDataIndexOffset (line.vertexData, nCoords);
        const GSSize nv = StairPtrCount (line.vertexData);
        for (const StairTurnRequest& turn : turns) {
            const Int32 k = MapStairPoint (line, inputPoints, turn.pointIndex);
            const Int32 index = k - 1 + vOffset;
            if (vOffset < 0 || k < 0 || index < 0 || index >= nv) {
                mismatches += GS::UniString::Printf (" point %d: not found;", turn.pointIndex);
            } else if (line.vertexData[index].turnType != turn.turnType) {
                mismatches += GS::UniString::Printf (" point %d: %s instead of %s;", turn.pointIndex,
                    StairTurnTypeName (line.vertexData[index].turnType), StairTurnTypeName (turn.turnType));
            }
        }
    }
    if (!segments.IsEmpty ()) {
        const Int32 eOffset = StairDataIndexOffset (line.edgeData, nCoords - 1);
        const GSSize ne = StairPtrCount (line.edgeData);
        for (const StairSegmentRequest& segment : segments) {
            const Int32 k = MapStairPoint (line, inputPoints, segment.edgeIndex);
            const Int32 index = k - 1 + eOffset;
            if (eOffset < 0 || k < 0 || index < 0 || index >= ne) {
                mismatches += GS::UniString::Printf (" edge %d: not found;", segment.edgeIndex);
            } else if (line.edgeData[index].segmentType != segment.segmentType) {
                mismatches += GS::UniString::Printf (" edge %d: %s instead of %s;", segment.edgeIndex,
                    StairSegmentTypeName (line.edgeData[index].segmentType), StairSegmentTypeName (segment.segmentType));
            }
        }
    }
    if (mismatches.IsEmpty ()) {
        return {};
    }
    return GS::UniString ("Archicad did not keep the requested turns/segments:") + mismatches + " Read back: " + DescribeStairPolyline (line);
}

void SetStairRule (const GS::ObjectState& rules, const char* field, double& value, bool& applied)
{
    double d = 0.0;
    if (rules.Get (field, d)) {
        value = d;
        applied = true;
    }
}

const std::initializer_list<std::pair<const char*, API_StairStructureTypeID>> StairStructTypeTable = {
    { "Side", APIST_Side }, { "Monolith", APIST_Monolith }, { "BeamSupport", APIST_BeamSupport }, { "CantileveredSupport", APIST_CantileveredSupport }
};
const std::initializer_list<std::pair<const char*, API_StairStructBottomTypeID>> StairStructBottomTable = {
    { "Stepped", APISB_Stepped }, { "Flat", APISB_Flat }, { "Smooth", APISB_Smooth }
};

const char* StairStructTypeName (API_StairStructureTypeID t)
{
    switch (t) {
        case APIST_Side:                return "Side";
        case APIST_Monolith:            return "Monolith";
        case APIST_BeamSupport:         return "BeamSupport";
        case APIST_CantileveredSupport: return "CantileveredSupport";
        default:                        return "Unknown";
    }
}

const char* StairStructBottomName (API_StairStructBottomTypeID t)
{
    switch (t) {
        case APISB_Stepped: return "Stepped";
        case APISB_Flat:    return "Flat";
        case APISB_Smooth:  return "Smooth";
        default:            return "Unknown";
    }
}

// Writes only the given fields into API_StairType::structure[role][side]. The monolith fields live
// in a union with the side-stringer data, so they are written only where the (resulting)
// structType is Monolith - never into a side / beam structure.
GS::Optional<GS::UniString> ApplyStairStructureRequest (API_StairType& stair, const GS::ObjectState& os)
{
    bool roles[API_StairPartRoleNum] = { true, true };
    bool sides[API_StairStructureSideNum] = { true, true, true };
    GS::Array<GS::UniString> names;
    if (os.Get ("roles", names) && !names.IsEmpty ()) {
        roles[APISR_Run] = roles[APISR_Landing] = false;
        for (const GS::UniString& n : names) {
            if (n.IsEqual ("Run")) roles[APISR_Run] = true;
            else if (n.IsEqual ("Landing")) roles[APISR_Landing] = true;
            else return GS::UniString ("structure.roles: unknown role ") + n;
        }
    }
    names.Clear ();
    if (os.Get ("sides", names) && !names.IsEmpty ()) {
        sides[APISS_LeftSide] = sides[APISS_RightSide] = sides[APISS_UnderSide] = false;
        for (const GS::UniString& n : names) {
            if (n.IsEqual ("Left")) sides[APISS_LeftSide] = true;
            else if (n.IsEqual ("Right")) sides[APISS_RightSide] = true;
            else if (n.IsEqual ("Under")) sides[APISS_UnderSide] = true;
            else return GS::UniString ("structure.sides: unknown side ") + n;
        }
    }
    GS::Optional<API_StairStructureTypeID> structType;
    GS::Optional<API_StairStructBottomTypeID> bottomType;
    if (auto err = GetOptionalStairEnum (os, "structType", StairStructTypeTable, structType); err.HasValue ()) return err;
    if (auto err = GetOptionalStairEnum (os, "bottomType", StairStructBottomTable, bottomType); err.HasValue ()) return err;
    const auto thickness = GetOptionalDouble (os, "thickness");
    const auto horizontalThickness = GetOptionalDouble (os, "horizontalThickness");
    const auto monolithThickness = GetOptionalDouble (os, "monolithThickness");
    const auto bottomOversize = GetOptionalDouble (os, "bottomOversize");
    bool thinning = false;
    const bool hasThinning = os.Get ("thinning", thinning);
    const bool wantsMonolithFields = monolithThickness.HasValue () || bottomOversize.HasValue () || hasThinning;
    for (const GS::Optional<double>* v : { &thickness, &horizontalThickness, &monolithThickness, &bottomOversize }) {
        if (v->HasValue () && (!std::isfinite (v->Get ()) || v->Get () < 0.0 || v->Get () > 5.0)) {
            return GS::UniString ("structure: lengths must be 0..5 m.");
        }
    }
    bool monolithWritten = !wantsMonolithFields;
    for (int role = 0; role < API_StairPartRoleNum; ++role) {
        if (!roles[role]) continue;
        for (int side = 0; side < API_StairStructureSideNum; ++side) {
            if (!sides[side]) continue;
            API_StairStructureType& st = stair.structure[role][side];
            if (structType.HasValue ())          st.structType = structType.Get ();
            if (bottomType.HasValue ())          st.bottomType = bottomType.Get ();
            if (thickness.HasValue ())           st.thickness = thickness.Get ();
            if (horizontalThickness.HasValue ()) st.horizontalThickness = horizontalThickness.Get ();
            if (wantsMonolithFields && st.structType == APIST_Monolith) {
                if (monolithThickness.HasValue ()) st.data.monolith.monolithThickness = monolithThickness.Get ();
                if (bottomOversize.HasValue ())    st.data.monolith.bottomOversize = bottomOversize.Get ();
                if (hasThinning)                   st.data.monolith.thinning = thinning;
                monolithWritten = true;
            }
        }
    }
    if (!monolithWritten) {
        return GS::UniString ("structure: monolithThickness / bottomOversize / thinning need a Monolith structure (set structType: Monolith or use a monolith favorite).");
    }
    return {};
}

} // namespace

// Shared by CreateStairs and SetStairFloorPlanDisplay (API_StairLayoutData, APIdefs_Elements.h:14309).
static const char* StairFloorPlanDisplaySchema = R"({
    "type": "object",
    "description": "Floor plan display of the stair (API_StairLayoutData of fpdLayout, and of rcpdLayout with applyTo). Only the given fields are written.",
    "properties": {
        "applyTo": { "type": "array", "items": { "type": "string", "enum": ["FloorPlan", "CeilingPlan"] }, "description": "Default: FloorPlan only." },
        "storyVisibility": { "type": "string", "enum": ["HomeStoryOnly", "HomeAndOneStoryUp", "HomeAndOneStoryDown", "HomeAndOneStoryUpAndDown", "OneStoryUp", "OneStoryDown", "AllStories", "AllRelevantStories", "AllRelevantAndOneStoryUp", "AllRelevantAndOneStoryDown"], "description": "API_StairStoryVisibilityID - the 'Show on stories' setting." },
        "visibility": { "$ref": "#/StoryVisibility" },
        "isAutoOnStoryVisibility": { "type": "boolean" },
        "gridTypeAbove": { "$ref": "#/StairGridType" },
        "gridTypeTop": { "$ref": "#/StairGridType" },
        "gridTypeMiddle": { "$ref": "#/StairGridType" },
        "gridTypeBottom": { "$ref": "#/StairGridType" },
        "gridTypeBelow": { "$ref": "#/StairGridType" },
        "showWalkingLine": { "type": "boolean" },
        "showNumbering": { "type": "boolean" },
        "showUpDownText": { "type": "boolean" },
        "showDescription": { "type": "boolean" },
        "showStructure": { "type": "boolean" },
        "breakLinePositionType": { "type": "string", "enum": ["FloorPlanCutPlaneHeight", "CustomHeight", "AtNthRiser"] },
        "upperBreakLineCustomPosition": { "type": "number" },
        "lowerBreakLineCustomPosition": { "type": "number" },
        "upperBreakLineNthRiserPosition": { "type": "integer", "minimum": 0 },
        "lowerBreakLineNthRiserPosition": { "type": "integer", "minimum": 0 },
        "breakLineAngleType": { "type": "string", "enum": ["AngleToVertical", "AngleToHorizontal", "NumberOfGoings"] },
        "breakLineAngle": { "type": "number" },
        "breakLineAngleNumberOfGoings": { "type": "integer", "minimum": 0 },
        "breakLineDistance": { "type": "number", "minimum": 0.0 }
    },
    "additionalProperties": false
})";

CreateStairsCommand::CreateStairsCommand () :
    CreateElementsCommandBase ("CreateStairs", API_StairID, "stairsData")
{
}

GS::Optional<GS::UniString> CreateStairsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "stairsData": {
                "type": "array",
                "description": "Array of data to create Stair elements.",
                "items": {
                    "type": "object",
                    "description": "The parameters of the new Stair.",
                    "properties": {
                        "favoriteName": {
                            "type": "string",
                            "description": "Optional name of a favorite to base the new element on. Its settings are applied first, then the explicitly given fields override them."
                        },
                        "layerIndex": {
                            "type": "integer",
                            "description": "Optional layer of the new stair (attribute index). Without it (and layerId) the layer of the favorite / tool defaults."
                        },
                        "layerId": {
                            "$ref": "#/AttributeId",
                            "description": "Optional layer of the new stair (attribute guid), instead of layerIndex."
                        },
                        "renovationStatus": {
                            "type": "string",
                            "enum": ["Existing", "New", "Demolished"],
                            "description": "Optional renovation status of the new stair."
                        },
                        "id": {
                            "type": "string",
                            "description": "Optional element ID (the 'id' of GetDetailsOfElements), written after the create (ACAPI_Element_ChangeMemo)."
                        },
                        "baseLinePoints": {
                            "type": "array",
                            "description": "2D coordinates defining the stair baseline polyline. Minimum 2 points for a straight stair, 3+ for L-shaped or U-shaped stairs. Consecutive points must be at least 5 cm apart.",
                            "items": { "$ref": "#/Coordinate2D" },
                            "minItems": 2,
                            "maxItems": 64
                        },
                        "zCoordinate": {
                            "type": "number",
                            "description": "The Z coordinate (absolute elevation) of the stair base."
                        },
                        "floorIndex": {
                            "type": "integer",
                            "description": "Optional floor index. If omitted, derived from zCoordinate."
                        },
                        "totalHeight": {
                            "type": "number",
                            "description": "Total height of the stair.",
                            "exclusiveMinimum": 0.0
                        },
                        "flightWidth": {
                            "type": "number",
                            "description": "Width of the stair flight.",
                            "exclusiveMinimum": 0.0
                        },
                        "stepNum": {
                            "type": "integer",
                            "description": "Number of risers (steps).",
                            "minimum": 1,
                            "maximum": 400
                        },
                        "riserHeight": {
                            "type": "number",
                            "description": "Height of each riser.",
                            "exclusiveMinimum": 0.0
                        },
                        "treadDepth": {
                            "type": "number",
                            "description": "Depth (going) of each tread. Archicad adjusts it to the riser/tread rules of the stair unless lockTreadDepth is true and the rules allow it (see applyRules / rules).",
                            "exclusiveMinimum": 0.0
                        },
                        "lockTreadDepth": {
                            "type": "boolean",
                            "description": "Optional. Sets treadDepthLocked (going length locked)."
                        },
                        "lockTotalHeight": {
                            "type": "boolean",
                            "description": "Optional. Sets totalHeightLocked."
                        },
                        "topLinkStoryOffset": {
                            "type": "integer",
                            "description": "Optional. Links the top of the stair to the story this many stories above the home story (relativeTopStory, 0 = not linked). Use it with topOffset to fit the stair between two slabs."
                        },
                        "topOffset": {
                            "type": "number",
                            "description": "Optional. Offset of the stair top from the linked top story."
                        },
                        "baseLinePosition": {
                            "type": "string",
                            "enum": ["Left", "Right", "Center"],
                            "description": "Optional. Which side of the flight the baseline is (baselinePosition)."
                        },
                        "baseLineOffset": {
                            "type": "number",
                            "description": "Optional. Offset of the baseline from that side (baselineOffset)."
                        },
                        "walkingLinePosition": {
                            "type": "string",
                            "enum": ["Left", "Right", "Center", "Auto"],
                            "description": "Optional. Position of the walking line (walkingLinePosition)."
                        },
                        "walkingLineOffset": {
                            "type": "number",
                            "description": "Optional. Offset of the walking line if not centered (walkingLineOffset)."
                        },
                        "applyRules": {
                            "type": "boolean",
                            "description": "Optional. false switches off every riser/tread rule of the stair (all API_StairRulesData ...Applied flags) before the rules given in 'rules' are switched on. Use it when the stair must keep a given riser height and going that the default rules (e.g. 2R+G) would change."
                        },
                        "rules": {
                            "type": "object",
                            "description": "Optional. Riser/tread rules of the stair; each given value is set and switched on. Lengths in meters.",
                            "properties": {
                                "riserHeightMin": { "type": "number" },
                                "riserHeightMax": { "type": "number" },
                                "treadDepthMin": { "type": "number" },
                                "treadDepthMax": { "type": "number" },
                                "twoRiserPlusGoingMin": { "type": "number" },
                                "twoRiserPlusGoingMax": { "type": "number" },
                                "landingLengthMin": { "type": "number" },
                                "walkingLineOffsetMin": { "type": "number" },
                                "winderTurnOffsetMin": { "type": "number" },
                                "riserGoingRatioMin": { "type": "number" },
                                "riserGoingRatioMax": { "type": "number" },
                                "riserPlusGoingMin": { "type": "number" },
                                "riserPlusGoingMax": { "type": "number" },
                                "stairPitchMin": { "type": "number", "description": "Angle in degrees (Archicad read back 20; the header does not document the unit)." },
                                "stairPitchMax": { "type": "number", "description": "Angle in degrees (Archicad read back 20; the header does not document the unit)." }
                            },
                            "additionalProperties": false
                        },
                        "turns": {
                            "type": "array",
                            "description": "Optional. How the stair turns at inner baseline points: a landing (podest), winders (zabiehajuce stupne) or a divided landing. Applied after a plain create, read back and checked (see ADR-002); points without an entry keep what Archicad derived.",
                            "items": {
                                "type": "object",
                                "properties": {
                                    "pointIndex": { "type": "integer", "minimum": 1, "description": "0-based index into baseLinePoints of an inner point (1..n-2)." },
                                    "type": { "type": "string", "enum": ["None", "Landing", "Winder", "DividedLanding"] },
                                    "winderStepsBackward": { "type": "integer", "minimum": 0, "description": "Winder: number of winder steps before the corner." },
                                    "winderStepsForward": { "type": "integer", "minimum": 0, "description": "Winder: number of winder steps after the corner." },
                                    "numOfWindersType": { "type": "string", "enum": ["Min", "Fix"], "description": "Winder: minimum or fixed number of winders." },
                                    "winderType": { "type": "string", "enum": ["AuxiliaryWalkingLine", "TwoPoints", "SinglePoint", "PrincipalLines", "DIN", "NZE", "SIP", "AGN"], "description": "Winder construction method." },
                                    "riserOffsetType": { "type": "string", "enum": ["Min", "Fix"], "description": "Type of the riser offset from the corner (innerWidthOffsetType)." },
                                    "dividedLandingWinderMode": { "type": "string", "enum": ["Max", "Optimal", "Fix", "Uniform"] },
                                    "dividedLandingStepNum": { "type": "integer", "minimum": 1 },
                                    "landingStartOffset": { "type": "number", "minimum": 0.0, "description": "Landing: lead edge offset (min and current)." },
                                    "landingEndOffset": { "type": "number", "minimum": 0.0, "description": "Landing: trail edge offset (min and current)." },
                                    "symmetricalLandingOffset": { "type": "boolean" }
                                },
                                "additionalProperties": false,
                                "required": ["pointIndex", "type"]
                            }
                        },
                        "segments": {
                            "type": "array",
                            "description": "Optional. Segment type of baseline edges (e.g. a straight landing between two collinear flights).",
                            "items": {
                                "type": "object",
                                "properties": {
                                    "edgeIndex": { "type": "integer", "minimum": 0, "description": "0-based: the edge from baseLinePoints[i] to baseLinePoints[i+1]." },
                                    "type": { "type": "string", "enum": ["Steps", "Landing", "DividedLanding"] }
                                },
                                "additionalProperties": false,
                                "required": ["edgeIndex", "type"]
                            }
                        },
                        "turnApplyMode": {
                            "type": "string",
                            "enum": ["recreate", "change"],
                            "description": "Optional, default recreate: how turns/segments are applied after the plain create. recreate = create the stair again from the edited read-back baseline data and delete the first one; change = ACAPI_Element_Change with the edited memo (experimental)."
                        },
                        "keepOnTurnFailure": {
                            "type": "boolean",
                            "description": "Optional, default false. If the turns/segments cannot be applied, keep the plain stair (the item still reports the error) instead of deleting it."
                        },
                        "extraTopTread": {
                            "type": "boolean",
                            "description": "Optional. API_StairType::extraTopTread (header: 'Extra Top Tread is used to display the top tread'). Exact effect on the last step NOT verified - see ADR-002."
                        },
                        "extraBottomTread": {
                            "type": "boolean",
                            "description": "Optional. API_StairType::extraBottomTread. Exact effect on the first step NOT verified - see ADR-002."
                        },
                        "stair": {
                            "type": "object",
                            "description": "Optional. Any writable API_StairType member under its API name, nested as GetStairDetails returns it in 'stair' (rules, tread / riser / structure defaults per run / landing and side, fpdLayout / rcpdLayout, symbols, headroom, ...). Applied first; the other fields of this item override it. Unknown keys are an error; read-only keys (as GetStairDetails gives them) are skipped. Coverage table: docs/private/stair-field-map.md."
                        },
                        "floorPlanDisplay": )" + GS::UniString (StairFloorPlanDisplaySchema) + R"(,
                        "structureVisible": {
                            "type": "boolean",
                            "description": "Optional. API_StairType::structureVisibility - false hides the whole stair structure."
                        },
                        "structure": {
                            "type": "object",
                            "description": "Optional. Default parameters of the stair structure (API_StairType::structure[role][side]), applied to the roles / sides named here (default: all). Only the given fields are written.",
                            "properties": {
                                "roles": { "type": "array", "items": { "type": "string", "enum": ["Run", "Landing"] } },
                                "sides": { "type": "array", "items": { "type": "string", "enum": ["Left", "Right", "Under"] } },
                                "structType": { "type": "string", "enum": ["Side", "Monolith", "BeamSupport", "CantileveredSupport"] },
                                "bottomType": { "type": "string", "enum": ["Stepped", "Flat", "Smooth"] },
                                "thickness": { "type": "number", "minimum": 0.0 },
                                "horizontalThickness": { "type": "number", "minimum": 0.0 },
                                "monolithThickness": { "type": "number", "minimum": 0.0, "description": "Only for a Monolith structure." },
                                "bottomOversize": { "type": "number", "minimum": 0.0, "description": "Only for a Monolith structure: size of the horizontal bottom." },
                                "thinning": { "type": "boolean", "description": "Only for a Monolith structure." }
                            },
                            "additionalProperties": false
                        },
                        "finishVisible": {
                            "type": "boolean",
                            "description": "Optional. If false, the tread/riser finishes are hidden and only the stair structure (e.g. a monolith) is modeled."
                        }
                    },
                    "additionalProperties": false,
                    "required": ["baseLinePoints", "zCoordinate"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["stairsData"]
    })";
}

// ============================================================================
// Stair floor plan / reflected ceiling plan display (API_StairType::fpdLayout / rcpdLayout,
// API_StairLayoutData, APIdefs_Elements.h:14309).
// ============================================================================


namespace {

const std::initializer_list<std::pair<const char*, API_StairStoryVisibilityID>> StairStoryVisibilityTable = {
    { "HomeStoryOnly", APISSV_HomeStoryOnly }, { "HomeAndOneStoryUp", APISSV_HomeAndOneStoryUp },
    { "HomeAndOneStoryDown", APISSV_HomeAndOneStoryDown }, { "HomeAndOneStoryUpAndDown", APISSV_HomeAndOneStoryUpAndDown },
    { "OneStoryUp", APISSV_OneStoryUp }, { "OneStoryDown", APISSV_OneStoryDown }, { "AllStories", APISSV_AllStories },
    { "AllRelevantStories", APISSV_AllRelevantStories }, { "AllRelevantAndOneStoryUp", APISSV_AllRelevantAndOneStoryUp },
    { "AllRelevantAndOneStoryDown", APISSV_AllRelevantAndOneStoryDown }
};
const std::initializer_list<std::pair<const char*, API_StairGridTypeID>> StairGridTypeTable = {
    { "NotRelevant", APIStairGrid_NotRelevant },
    { "WithBreakMarkVisibleHidden", APIStairGrid_WithSingleBreaklineFull },
    { "NoBreakMarkVisible", APIStairGrid_NoBreaklineFull },
    { "BelowBreakMarkVisible", APIStairGrid_BelowBreakline },
    { "AboveBreakMarkVisible", APIStairGrid_AboveBreakline },
    { "Multistory2DVisibleInbetweenBreakMarks", APIStairGrid_MiddleBreakline },
    { "Multistory2DHiddenVisibleHidden", APIStairGrid_MiddleBreaklineFull },
    { "NoBreakMarkHidden", APIStairGrid_NoBreakMarkHidden },
    { "AboveBreakMarkHidden", APIStairGrid_AboveBreakMarkHidden },
    { "BelowBreakMarkHidden", APIStairGrid_BelowBreakMarkHidden },
    { "Multistory2DAllVisible", APIStairGrid_Multistory2DAllVisible },
    { "Multistory2DHiddenVisibleNone", APIStairGrid_Multistory2DHiddenVisible },
    { "Multistory2DNoneVisibleHidden", APIStairGrid_Multistory2DNoneVisibleHidden },
    { "WithBreakMarkAllVisible", APIStairGrid_WithBreakMarkAllVisible },
    { "WithBreakMarkHiddenVisible", APIStairGrid_WithBreakMarkHiddenVisible }
};
const std::initializer_list<std::pair<const char*, API_BreakLinePositionTypeID>> BreakLinePositionTable = {
    { "FloorPlanCutPlaneHeight", APIBreakLinePosition_FloorPlanCutPlaneHeight }, { "CustomHeight", APIBreakLinePosition_CustomHeight }, { "AtNthRiser", APIBreakLinePosition_AtNthRiser }
};
const std::initializer_list<std::pair<const char*, API_BreakLineAngleTypeID>> BreakLineAngleTable = {
    { "AngleToVertical", APIBreakLineAngle_AngleToVertical }, { "AngleToHorizontal", APIBreakLineAngle_AngleToHorizontal }, { "NumberOfGoings", APIBreakLineAngle_NumberOfGoings }
};

template <typename EnumT>
GS::UniString StairEnumName (const std::initializer_list<std::pair<const char*, EnumT>>& table, EnumT value)
{
    for (const auto& entry : table) {
        if (entry.second == value) {
            return GS::UniString (entry.first);
        }
    }
    return GS::UniString::Printf ("Unknown(%d)", static_cast<int> (value));
}

GS::Optional<GS::UniString> ApplyStairLayoutRequest (API_StairLayoutData& layout, const GS::ObjectState& os)
{
    GS::Optional<API_StairStoryVisibilityID> storyVisibility;
    if (auto err = GetOptionalStairEnum (os, "storyVisibility", StairStoryVisibilityTable, storyVisibility); err.HasValue ()) return err;
    if (storyVisibility.HasValue ()) layout.storyVisibility = storyVisibility.Get ();
    if (const GS::ObjectState* vis = os.Get ("visibility"); vis != nullptr) {
        API_StoryVisibility v = layout.visibility;
        vis->Get ("showOnHome", v.showOnHome);
        vis->Get ("showAllAbove", v.showAllAbove);
        vis->Get ("showAllBelow", v.showAllBelow);
        Int32 rel = 0;
        if (vis->Get ("showRelAbove", rel)) v.showRelAbove = static_cast<short> (rel);
        if (vis->Get ("showRelBelow", rel)) v.showRelBelow = static_cast<short> (rel);
        layout.visibility = v;
    }
    os.Get ("isAutoOnStoryVisibility", layout.isAutoOnStoryVisibility);
    const std::pair<const char*, API_StairGridTypeID*> grids[] = {
        { "gridTypeAbove", &layout.gridTypeAbove }, { "gridTypeTop", &layout.gridTypeTop }, { "gridTypeMiddle", &layout.gridTypeMiddle },
        { "gridTypeBottom", &layout.gridTypeBottom }, { "gridTypeBelow", &layout.gridTypeBelow }
    };
    for (const auto& grid : grids) {
        GS::Optional<API_StairGridTypeID> value;
        if (auto err = GetOptionalStairEnum (os, grid.first, StairGridTypeTable, value); err.HasValue ()) return err;
        if (value.HasValue ()) *grid.second = value.Get ();
    }
    os.Get ("showWalkingLine", layout.showWalkingLine);
    os.Get ("showNumbering", layout.showNumbering);
    os.Get ("showUpDownText", layout.showUpDownText);
    os.Get ("showDescription", layout.showDescription);
    os.Get ("showStructure", layout.showStructure);
    GS::Optional<API_BreakLinePositionTypeID> positionType;
    if (auto err = GetOptionalStairEnum (os, "breakLinePositionType", BreakLinePositionTable, positionType); err.HasValue ()) return err;
    if (positionType.HasValue ()) layout.breakLinePositionType = positionType.Get ();
    GS::Optional<API_BreakLineAngleTypeID> angleType;
    if (auto err = GetOptionalStairEnum (os, "breakLineAngleType", BreakLineAngleTable, angleType); err.HasValue ()) return err;
    if (angleType.HasValue ()) layout.breakLineAngleType = angleType.Get ();
    os.Get ("upperBreakLineCustomPosition", layout.upperBreakLineCustomPosition);
    os.Get ("lowerBreakLineCustomPosition", layout.lowerBreakLineCustomPosition);
    os.Get ("breakLineAngle", layout.breakLineAngle);
    os.Get ("breakLineDistance", layout.breakLineDistance);
    Int32 n = 0;
    if (os.Get ("upperBreakLineNthRiserPosition", n)) { if (n < 0) return GS::UniString ("upperBreakLineNthRiserPosition must be >= 0."); layout.upperBreakLineNthRiserPosition = static_cast<UInt32> (n); }
    if (os.Get ("lowerBreakLineNthRiserPosition", n)) { if (n < 0) return GS::UniString ("lowerBreakLineNthRiserPosition must be >= 0."); layout.lowerBreakLineNthRiserPosition = static_cast<UInt32> (n); }
    if (os.Get ("breakLineAngleNumberOfGoings", n)) layout.breakLineAngleNumberOfGoings = n;
    return {};
}

// Applies floorPlanDisplay to fpdLayout (and rcpdLayout when applyTo names CeilingPlan).
GS::Optional<GS::UniString> ApplyStairFloorPlanDisplay (API_StairType& stair, const GS::ObjectState& os, bool& changedFpd, bool& changedRcpd)
{
    bool toFloorPlan = true;
    bool toCeiling = false;
    GS::Array<GS::UniString> applyTo;
    if (os.Get ("applyTo", applyTo) && !applyTo.IsEmpty ()) {
        toFloorPlan = false;
        for (const GS::UniString& a : applyTo) {
            if (a.IsEqual ("FloorPlan")) toFloorPlan = true;
            else if (a.IsEqual ("CeilingPlan")) toCeiling = true;
            else return GS::UniString ("floorPlanDisplay.applyTo: unknown value ") + a;
        }
    }
    if (toFloorPlan) {
        if (auto err = ApplyStairLayoutRequest (stair.fpdLayout, os); err.HasValue ()) return err;
        changedFpd = true;
    }
    if (toCeiling) {
        if (auto err = ApplyStairLayoutRequest (stair.rcpdLayout, os); err.HasValue ()) return err;
        changedRcpd = true;
    }
    return {};
}

GS::ObjectState CreateStairLayoutObjectState (const API_StairLayoutData& layout)
{
    GS::ObjectState os;
    os.Add ("storyVisibility", StairEnumName (StairStoryVisibilityTable, layout.storyVisibility));
    os.Add ("visibility", CreateStoryVisibilityObjectState (layout.visibility));
    os.Add ("isAutoOnStoryVisibility", layout.isAutoOnStoryVisibility);
    os.Add ("gridTypeAbove", StairEnumName (StairGridTypeTable, layout.gridTypeAbove));
    os.Add ("gridTypeTop", StairEnumName (StairGridTypeTable, layout.gridTypeTop));
    os.Add ("gridTypeMiddle", StairEnumName (StairGridTypeTable, layout.gridTypeMiddle));
    os.Add ("gridTypeBottom", StairEnumName (StairGridTypeTable, layout.gridTypeBottom));
    os.Add ("gridTypeBelow", StairEnumName (StairGridTypeTable, layout.gridTypeBelow));
    os.Add ("showWalkingLine", layout.showWalkingLine);
    os.Add ("showNumbering", layout.showNumbering);
    os.Add ("showUpDownText", layout.showUpDownText);
    os.Add ("showDescription", layout.showDescription);
    os.Add ("showStructure", layout.showStructure);
    os.Add ("breakLinePositionType", StairEnumName (BreakLinePositionTable, layout.breakLinePositionType));
    os.Add ("upperBreakLineCustomPosition", layout.upperBreakLineCustomPosition);
    os.Add ("lowerBreakLineCustomPosition", layout.lowerBreakLineCustomPosition);
    os.Add ("upperBreakLineNthRiserPosition", static_cast<Int32> (layout.upperBreakLineNthRiserPosition));
    os.Add ("lowerBreakLineNthRiserPosition", static_cast<Int32> (layout.lowerBreakLineNthRiserPosition));
    os.Add ("breakLineAngleType", StairEnumName (BreakLineAngleTable, layout.breakLineAngleType));
    os.Add ("breakLineAngle", layout.breakLineAngle);
    os.Add ("breakLineAngleNumberOfGoings", layout.breakLineAngleNumberOfGoings);
    os.Add ("breakLineDistance", layout.breakLineDistance);
    return os;
}

} // namespace

// ============================================================================
// Full API_StairType mapping (ADR-002 kap. 12): one function per API struct maps every field in
// both directions - read (API -> JSON) and write (JSON -> API, only the fields present, unknown
// keys and read-only keys are errors). The JSON keys are the API member names, so the coverage
// table in ADR-002 is the header itself. Used by CreateStairs ("stair"), ModifyStairs and
// GetStairDetails.
// ============================================================================

namespace {

class StairFieldMapper {
public:
    // read mode
    StairFieldMapper (GS::ObjectState& outIn, bool includeReadOnlyIn, GS::Array<GS::UniString>& errorsIn) :
        writing (false), in (nullptr), out (&outIn), includeReadOnly (includeReadOnlyIn), errors (errorsIn) {}
    // write mode; `ignoredIn` collects the read-only keys of the request (GetStairDetails gives them,
    // so a request built from its output is accepted - they are skipped, not an error).
    StairFieldMapper (const GS::ObjectState& inIn, const GS::UniString& pathIn, GS::Array<GS::UniString>& errorsIn, GS::Array<GS::UniString>* ignoredIn = nullptr) :
        writing (true), in (&inIn), out (nullptr), includeReadOnly (false), path (pathIn), errors (errorsIn), ignored (ignoredIn) {}

    bool IsWriting () const { return writing; }
    bool IncludeReadOnly () const { return includeReadOnly; }
    const GS::HashSet<GS::String>& Consumed () const { return consumed; }

    // Write mode: true if the request names the field (and marks it consumed).
    bool Has (const char* name)
    {
        if (!writing || !in->Contains (name)) {
            return false;
        }
        consumed.Add (name);
        return true;
    }

    void Error (const char* name, const GS::UniString& message)
    {
        errors.Push (path + "." + name + ": " + message);
    }

    // A read-only key in a write request: skipped and reported (not an error).
    void Ignore (const char* name)
    {
        if (ignored != nullptr) ignored->Push (path + "." + name);
    }

    // The range is a sanity check for hand-written requests. A value equal to the current one is
    // always accepted: what Get read from Archicad must go back unchanged (ModifyStairs 2026-12-05:
    // stairPitchMinValue = 20 was refused by a -10..10 range and the recreate failed).
    void Num (const char* name, double& v, double minV = -1e6, double maxV = 1e6)
    {
        if (!writing) { out->Add (name, v); return; }
        if (!Has (name)) return;
        double d = 0.0;
        if (!in->Get (name, d) || !std::isfinite (d)) {
            Error (name, "must be a finite number");
            return;
        }
        if ((d < minV || d > maxV) && std::fabs (d - v) > 1e-9) {
            Error (name, GS::UniString::Printf ("must be a number in %g..%g", minV, maxV));
            return;
        }
        v = d;
    }

    void Bool (const char* name, bool& v)
    {
        if (!writing) { out->Add (name, v); return; }
        if (!Has (name)) return;
        bool b = false;
        if (!in->Get (name, b)) { Error (name, "must be a boolean"); return; }
        v = b;
    }

    template <typename T>
    void Int (const char* name, T& v, Int32 minV, Int32 maxV)
    {
        if (!writing) { out->Add (name, static_cast<Int32> (v)); return; }
        if (!Has (name)) return;
        Int32 i = 0;
        if (!in->Get (name, i)) {
            Error (name, "must be an integer");
            return;
        }
        if ((i < minV || i > maxV) && i != static_cast<Int32> (v)) {
            Error (name, GS::UniString::Printf ("must be an integer in %d..%d", minV, maxV));
            return;
        }
        v = static_cast<T> (i);
    }

    void Pen (const char* name, short& v) { Int (name, v, -1, 255); }

    template <typename EnumT>
    void Enum (const char* name, EnumT& v, const std::initializer_list<std::pair<const char*, EnumT>>& table)
    {
        if (!writing) { out->Add (name, StairEnumName (table, v)); return; }
        if (!Has (name)) return;
        GS::UniString s;
        EnumT parsed = v;
        // Get writes a value missing from the table as "Unknown(N)" - accepted back as N.
        Int32 rawValue = 0;
        if (in->Get (name, s) && s.BeginsWith ("Unknown(") && std::sscanf (s.ToCStr ().Get (), "Unknown(%d)", &rawValue) == 1) {
            v = static_cast<EnumT> (rawValue);
            return;
        }
        if (!in->Get (name, s) || !ParseStairEnum (s, table, parsed)) {
            GS::UniString allowed;
            for (const auto& e : table) { allowed += (allowed.IsEmpty () ? "" : ", "); allowed += e.first; }
            Error (name, "must be one of " + allowed);
            return;
        }
        v = parsed;
    }

    // Attribute: read {"attributeId": {"guid"}, "index"}; write either of them (checked to exist).
    void Attr (const char* name, API_AttrTypeID type, API_AttributeIndex& v)
    {
        if (!writing) {
            GS::ObjectState a;
            a.Add ("index", GetAttributeIndex (v));
            const API_Guid g = GetAttributeGuidFromIndex (type, v);
            if (g != APINULLGuid) {
                a.Add ("attributeId", CreateGuidObjectState (g));
            }
            out->Add (name, a);
            return;
        }
        if (!Has (name)) return;
        const GS::ObjectState* a = in->Get (name);
        if (a == nullptr) { Error (name, "must be an object {attributeId: {guid}} or {index}"); return; }
        API_AttributeIndex index = {};
        if (const GS::ObjectState* id = a->Get ("attributeId"); id != nullptr) {
            const API_Guid g = GetGuidFromObjectState (*id);
            index = GetAttributeIndexFromGuid (type, g);
            if (g == APINULLGuid || GetAttributeGuidFromIndex (type, index) != g) { Error (name, "no attribute of this type with this guid"); return; }
        } else {
            Int32 i = 0;
            if (!a->Get ("index", i)) { Error (name, "needs attributeId or index"); return; }
            index = ACAPI_CreateAttributeIndex (i);
            // Index 0 is how Archicad stores "no attribute / inherited" (live 2026-12-05: a monolith
            // structure surfaceMaterial read back as 0, and writing it back was refused); the
            // current index is what Get read. Both go back as they are.
            if (i != 0 && index != v) {
                API_Attribute attr = {};
                attr.header.typeID = type;
                attr.header.index = index;
                if (ACAPI_Attribute_Get (&attr) != NoError) { Error (name, GS::UniString::Printf ("no attribute of this type with index %d", i)); return; }
            }
        }
        v = index;
    }

    void OverMaterial (const char* name, API_OverriddenAttribute& v)
    {
        if (!writing) { out->Add (name, CreateOverriddenMaterialObjectState (v)); return; }
        if (!Has (name)) return;
        const GS::ObjectState* a = in->Get (name);
        if (a == nullptr) { Error (name, "must be an object {overridden, attributeId}"); return; }
        bool overridden = false;
        a->Get ("overridden", overridden);
        if (overridden) {
            const GS::ObjectState* id = a->Get ("attributeId");
            const API_Guid g = id != nullptr ? GetGuidFromObjectState (*id) : APINULLGuid;
            const API_AttributeIndex index = GetAttributeIndexFromGuid (API_MaterialID, g);
            if (g == APINULLGuid || GetAttributeGuidFromIndex (API_MaterialID, index) != g) { Error (name, "overridden needs the attributeId of an existing surface"); return; }
        }
        v = GetOverriddenMaterialFromObjectState (*a);
    }

    void OverPen (const char* name, API_OverriddenPen& v)
    {
        if (!writing) { out->Add (name, CreateOverriddenPenObjectState (v)); return; }
        if (!Has (name)) return;
        const GS::ObjectState* a = in->Get (name);
        if (a == nullptr) { Error (name, "must be an object {overridden, penIndex}"); return; }
        Int32 pen = 0;
        bool overridden = false;
        a->Get ("overridden", overridden);
        if (overridden && (!a->Get ("penIndex", pen) || pen < 0 || pen > 255)) { Error (name, "penIndex must be 0..255"); return; }
        v = GetOverriddenPenFromObjectState (*a);
    }

    void StoryVisibility (const char* name, API_StoryVisibility& v)
    {
        if (!writing) { out->Add (name, CreateStoryVisibilityObjectState (v)); return; }
        if (!Has (name)) return;
        const GS::ObjectState* a = in->Get (name);
        if (a == nullptr) { Error (name, "must be a StoryVisibility object"); return; }
        a->Get ("showOnHome", v.showOnHome);
        a->Get ("showAllAbove", v.showAllAbove);
        a->Get ("showAllBelow", v.showAllBelow);
        Int32 rel = 0;
        if (a->Get ("showRelAbove", rel)) v.showRelAbove = static_cast<short> (rel);
        if (a->Get ("showRelBelow", rel)) v.showRelBelow = static_cast<short> (rel);
    }

    // Read-only values: reported when includeReadOnly, an error when written.
    void ReadOnlyGuid (const char* name, const API_Guid& v)
    {
        if (!writing) { if (includeReadOnly) out->Add (name, APIGuidToString (v)); return; }
        if (Has (name)) Ignore (name);
    }
    template <typename T>
    void ReadOnlyInt (const char* name, const T& v)
    {
        if (!writing) { if (includeReadOnly) out->Add (name, static_cast<Int32> (v)); return; }
        if (Has (name)) Ignore (name);
    }
    void ReadOnlyBool (const char* name, bool v)
    {
        if (!writing) { if (includeReadOnly) out->Add (name, v); return; }
        if (Has (name)) Ignore (name);
    }
    void ReadOnlyCoord3D (const char* name, const API_Coord3D& c)
    {
        if (!writing) { if (includeReadOnly) out->Add (name, Create3DCoordinateObjectState (c)); return; }
        if (Has (name)) Ignore (name);
    }

    template <typename F>
    void Nested (const char* name, F&& f)
    {
        if (!writing) {
            GS::ObjectState sub;
            StairFieldMapper m (sub, includeReadOnly, errors);
            f (m);
            out->Add (name, sub);
            return;
        }
        if (!Has (name)) return;
        const GS::ObjectState* sub = in->Get (name);
        if (sub == nullptr) { Error (name, "must be an object"); return; }
        StairFieldMapper m (*sub, path + "." + name, errors, ignored);
        f (m);
        m.Finish ();
    }

    // Write mode: every key of the request must have been consumed.
    void Finish ()
    {
        if (!writing) return;
        in->EnumerateFields ([&] (const GS::String& key) {
            if (!consumed.Contains (key)) {
                errors.Push (path + "." + GS::UniString (key.ToCStr ()) + ": unknown field");
            }
        });
    }

private:
    bool writing;
    const GS::ObjectState* in;
    GS::ObjectState* out;
    bool includeReadOnly;
    GS::UniString path;
    GS::Array<GS::UniString>& errors;
    GS::Array<GS::UniString>* ignored = nullptr;
    GS::HashSet<GS::String> consumed;
};

const std::initializer_list<std::pair<const char*, API_StairTreadNosingTypeID>> NosingTypeTable = { { "ByValue", APITN_ByValue }, { "BySlanting", APITN_BySlanting } };
const std::initializer_list<std::pair<const char*, API_RiserPositionID>> RiserPositionTable = { { "OnTread", APIRP_OnTread }, { "BehindTread", APIRP_BehindTread } };
const std::initializer_list<std::pair<const char*, API_RiserCrossSectID>> RiserCrossSectTable = { { "Simple", APIRCS_Simple }, { "Slanted", APIRCS_Slanted } };
const std::initializer_list<std::pair<const char*, API_StairStructHeightMeasureID>> HeightMeasureTable = { { "Perpendicular", APIHM_Perpendicular }, { "Vertical", APIHM_Vertical } };
const std::initializer_list<std::pair<const char*, API_StairDrainSurfaceTypeID>> DrainSurfaceTable = { { "Stepped", APIST_Stepped }, { "Smooth", APIST_Smooth } };
const std::initializer_list<std::pair<const char*, API_HeadroomGenerationModeID>> HeadroomMethodTable = { { "RightAngleToSlope", APIHM_RightAngleToSlope }, { "VerticallyToSlope", APIHM_VerticallyToSlope } };
const std::initializer_list<std::pair<const char*, API_StairDisplayTypeID>> StairDisplayTypeTable = { { "Custom", APIStairDisplay_Custom }, { "ByModelViewOptions", APIStairDisplay_ByModelViewOptions } };
const std::initializer_list<std::pair<const char*, API_StairNumberingID>> NumberingTable = { { "Treads", APISN_Treads }, { "Risers", APISN_Risers } };
const std::initializer_list<std::pair<const char*, API_StairDirectionID>> DirectionTable = { { "Upward", APISD_Upward }, { "Inverse", APISD_Inverse } };
const std::initializer_list<std::pair<const char*, API_StairWalkLineSymbPosID>> WalkLineSymbPosTable = { { "Auto", APISP_Auto }, { "Center", APISP_Center }, { "Custom", APISP_Custom } };
const std::initializer_list<std::pair<const char*, API_StairPartRoleID>> PartRoleTable = { { "Run", APISR_Run }, { "Landing", APISR_Landing } };
const std::initializer_list<std::pair<const char*, API_StairStructureSideID>> StructureSideTable = { { "Left", APISS_LeftSide }, { "Right", APISS_RightSide }, { "Under", APISS_UnderSide } };

constexpr double StairLen = 100.0;  // m, upper bound of lengths

void MapStairRules (StairFieldMapper& m, API_StairRulesData& r)
{
    m.Num ("riserHeightMinValue", r.riserHeightMinValue, 0, StairLen);       m.Bool ("riserHeightMinApplied", r.riserHeightMinApplied);
    m.Num ("riserHeightMaxValue", r.riserHeightMaxValue, 0, StairLen);       m.Bool ("riserHeightMaxApplied", r.riserHeightMaxApplied);
    m.Num ("treadDepthMinValue", r.treadDepthMinValue, 0, StairLen);         m.Bool ("treadDepthMinApplied", r.treadDepthMinApplied);
    m.Num ("treadDepthMaxValue", r.treadDepthMaxValue, 0, StairLen);         m.Bool ("treadDepthMaxApplied", r.treadDepthMaxApplied);
    m.Num ("ruleMinValue", r.ruleMinValue, 0, StairLen);                     m.Bool ("ruleMinApplied", r.ruleMinApplied);
    m.Num ("ruleMaxValue", r.ruleMaxValue, 0, StairLen);                     m.Bool ("ruleMaxApplied", r.ruleMaxApplied);
    m.Num ("landingLengthMinValue", r.landingLengthMinValue, 0, StairLen);   m.Bool ("landingLengthMinApplied", r.landingLengthMinApplied);
    m.Num ("walkingLineOffsetMinValue", r.walkingLineOffsetMinValue, 0, StairLen); m.Bool ("walkingLineOffsetMinApplied", r.walkingLineOffsetMinApplied);
    m.Num ("winderTurnOffsetMinValue", r.winderTurnOffsetMinValue, 0, StairLen);   m.Bool ("winderTurnOffsetMinApplied", r.winderTurnOffsetMinApplied);
    m.Num ("riserGoingRatioMinValue", r.riserGoingRatioMinValue, 0, 1e6);   m.Bool ("riserGoingRatioMinApplied", r.riserGoingRatioMinApplied);
    m.Num ("riserGoingRatioMaxValue", r.riserGoingRatioMaxValue, 0, 1e6);   m.Bool ("riserGoingRatioMaxApplied", r.riserGoingRatioMaxApplied);
    m.Num ("riserPlusGoingMinValue", r.riserPlusGoingMinValue, 0, StairLen); m.Bool ("riserPlusGoingMinApplied", r.riserPlusGoingMinApplied);
    m.Num ("riserPlusGoingMaxValue", r.riserPlusGoingMaxValue, 0, StairLen); m.Bool ("riserPlusGoingMaxApplied", r.riserPlusGoingMaxApplied);
    // Degrees: GetStairBaseLineData read stairPitchMin = 20 from Archicad (Eden, 2026-10-22), the
    // header does not say the unit. The old -10..10 range refused it (ModifyStairs 2026-12-05).
    m.Num ("stairPitchMinValue", r.stairPitchMinValue, 0, 90);               m.Bool ("stairPitchMinApplied", r.stairPitchMinApplied);
    m.Num ("stairPitchMaxValue", r.stairPitchMaxValue, 0, 90);               m.Bool ("stairPitchMaxApplied", r.stairPitchMaxApplied);
}

void MapStairTread (StairFieldMapper& m, API_StairTreadType& t)
{
    m.Bool ("isCustom", t.isCustom);
    m.Bool ("visible", t.visible);
    m.Enum ("nosingType", t.nosingType, NosingTypeTable);
    m.Num ("nosingValue", t.nosingValue, -StairLen, StairLen);
    m.Num ("nosingSlant", t.nosingSlant, -360, 360);    // unit not documented (radians or degrees)
    m.Num ("offset", t.offset, -StairLen, StairLen);
    m.Num ("thickness", t.thickness, 0, StairLen);
    m.Num ("zOffset", t.zOffset, -StairLen, StairLen);
    m.ReadOnlyGuid ("owner", t.owner);
    m.ReadOnlyGuid ("libId", t.libId);
    m.ReadOnlyInt ("sequenceNumber", t.sequenceNumber);
    m.ReadOnlyInt ("subElemId", t.subElemId);
    if (!m.IsWriting ()) m.ReadOnlyGuid ("guid", t.head.guid);
    if (m.IsWriting () && m.Has ("role")) m.Ignore ("role");
    else if (!m.IsWriting () && m.IncludeReadOnly ()) { API_StairPartRoleID role = t.role; m.Enum ("role", role, PartRoleTable); }
}

void MapStairRiser (StairFieldMapper& m, API_StairRiserType& r)
{
    m.Enum ("riserPosition", r.riserPosition, RiserPositionTable);
    m.Enum ("crossSect", r.crossSect, RiserCrossSectTable);
    m.Num ("angle", r.angle, -360, 360);                // unit not documented (radians or degrees)
    m.Num ("offset", r.offset, -StairLen, StairLen);
    m.Num ("thickness", r.thickness, 0, StairLen);
    m.Bool ("visible", r.visible);
    m.ReadOnlyGuid ("owner", r.owner);
    m.ReadOnlyGuid ("libId", r.libId);
    m.ReadOnlyInt ("sequenceNumber", r.sequenceNumber);
    m.ReadOnlyInt ("subElemId", r.subElemId);
    if (!m.IsWriting ()) m.ReadOnlyGuid ("guid", r.head.guid);
    if (m.IsWriting () && m.Has ("role")) m.Ignore ("role");
    else if (!m.IsWriting () && m.IncludeReadOnly ()) { API_StairPartRoleID role = r.role; m.Enum ("role", role, PartRoleTable); }
}

void MapStairDraining (StairFieldMapper& m, API_StairStructureDrainingData& d)
{
    m.Bool ("enabled", d.enabled);
    m.Num ("width", d.width, 0, StairLen);
    m.Num ("offset", d.offset, -StairLen, StairLen);
    m.Num ("horizontalDepth", d.horizontalDepth, 0, StairLen);
    m.Num ("verticalDepth", d.verticalDepth, 0, StairLen);
    m.OverMaterial ("material", d.material);
    m.Enum ("surfaceType", d.surfaceType, DrainSurfaceTable);
}

void MapStairMonolith (StairFieldMapper& m, API_MonolithStairStructData& s)
{
    m.Bool ("thinning", s.thinning);
    m.Bool ("materialsChained", s.materialsChained);
    m.Attr ("sideFill", API_FilltypeID, s.sideFill);
    m.Attr ("buildingMaterial", API_BuildingMaterialID, s.buildingMaterial);
    m.Num ("monolithThickness", s.monolithThickness, 0, StairLen);
    m.Num ("bottomOversize", s.bottomOversize, 0, StairLen);
    m.OverMaterial ("topMaterial", s.topMaterial);
    m.OverMaterial ("leftMaterial", s.leftMaterial);
    m.OverMaterial ("rightMaterial", s.rightMaterial);
    m.OverMaterial ("bottomMaterial", s.bottomMaterial);
    m.Attr ("cutLineType", API_LinetypeID, s.cutLineType);
    m.Pen ("cutLinePen", s.cutLinePen);
    m.Pen ("pen", s.pen);
    m.Attr ("lineType", API_LinetypeID, s.lineType);
    m.OverPen ("cutFillPen", s.cutFillPen);
    m.OverPen ("cutFillBackgroundPen", s.cutFillBackgroundPen);
    m.Attr ("surfaceMaterial", API_MaterialID, s.surfaceMaterial);
    m.Bool ("uniformDrainings", s.uniformDrainings);
    m.Nested ("drainingLeft", [&] (StairFieldMapper& n) { MapStairDraining (n, s.draining[APIDS_Left]); });
    m.Nested ("drainingRight", [&] (StairFieldMapper& n) { MapStairDraining (n, s.draining[APIDS_Right]); });
}

void MapStairStructure (StairFieldMapper& m, API_StairStructureType& s)
{
    m.Bool ("visible", s.visible);
    m.ReadOnlyBool ("isLanding", s.isLanding);
    m.Enum ("structType", s.structType, StairStructTypeTable);
    m.Enum ("bottomType", s.bottomType, StairStructBottomTable);
    m.Num ("horizontalThickness", s.horizontalThickness, 0, StairLen);
    m.Num ("thickness", s.thickness, 0, StairLen);
    // data is a union: sideStair for a Side structure, monolith for a Monolith one.
    if (!m.IsWriting ()) {
        if (s.structType == APIST_Side) {
            m.Nested ("sideStair", [&] (StairFieldMapper& n) {
                n.Num ("width", s.data.sideStair.width, 0, StairLen);
                n.Num ("heightAboveTread", s.data.sideStair.heightAboveTread, -StairLen, StairLen);
                n.Enum ("heightMeasure", s.data.sideStair.heightMeasure, HeightMeasureTable);
            });
        } else if (s.structType == APIST_Monolith) {
            m.Nested ("monolith", [&] (StairFieldMapper& n) { MapStairMonolith (n, s.data.monolith); });
        }
    } else {
        if (m.Has ("sideStair") && s.structType != APIST_Side) {
            m.Error ("sideStair", "needs structType Side (union with monolith)");
        } else if (s.structType == APIST_Side) {
            m.Nested ("sideStair", [&] (StairFieldMapper& n) {
                n.Num ("width", s.data.sideStair.width, 0, StairLen);
                n.Num ("heightAboveTread", s.data.sideStair.heightAboveTread, -StairLen, StairLen);
                n.Enum ("heightMeasure", s.data.sideStair.heightMeasure, HeightMeasureTable);
            });
        }
        if (m.Has ("monolith") && s.structType != APIST_Monolith) {
            m.Error ("monolith", "needs structType Monolith (union with sideStair)");
        } else if (s.structType == APIST_Monolith) {
            m.Nested ("monolith", [&] (StairFieldMapper& n) { MapStairMonolith (n, s.data.monolith); });
        }
    }
    m.ReadOnlyGuid ("owner", s.owner);
    m.ReadOnlyGuid ("libId", s.libId);
    m.ReadOnlyInt ("sequenceNumber", s.sequenceNumber);
    m.ReadOnlyInt ("subElemId", s.subElemId);
    if (!m.IsWriting ()) {
        m.ReadOnlyGuid ("guid", s.head.guid);
        // role / side are read-only; reported for the placed subelements (GetStairDetails).
        if (m.IncludeReadOnly ()) {
            API_StairPartRoleID role = s.role;
            API_StairStructureSideID side = s.side;
            m.Enum ("role", role, PartRoleTable);
            m.Enum ("side", side, StructureSideTable);
        }
    } else {
        if (m.Has ("role")) m.Ignore ("role");
        if (m.Has ("side")) m.Ignore ("side");
    }
}

void MapStairLayout (StairFieldMapper& m, API_StairLayoutData& l)
{
    m.StoryVisibility ("visibility", l.visibility);
    m.Bool ("isAutoOnStoryVisibility", l.isAutoOnStoryVisibility);
    m.Enum ("gridTypeAbove", l.gridTypeAbove, StairGridTypeTable);
    m.Enum ("gridTypeTop", l.gridTypeTop, StairGridTypeTable);
    m.Enum ("gridTypeMiddle", l.gridTypeMiddle, StairGridTypeTable);
    m.Enum ("gridTypeBottom", l.gridTypeBottom, StairGridTypeTable);
    m.Enum ("gridTypeBelow", l.gridTypeBelow, StairGridTypeTable);
    m.Enum ("storyVisibility", l.storyVisibility, StairStoryVisibilityTable);
    m.Bool ("showWalkingLine", l.showWalkingLine);
    m.Bool ("showNumbering", l.showNumbering);
    m.Bool ("showUpDownText", l.showUpDownText);
    m.Bool ("showDescription", l.showDescription);
    m.Bool ("showStructure", l.showStructure);
    m.Num ("breakLineAngle", l.breakLineAngle, -360, 360);    // unit not documented
    m.Int ("breakLineAngleNumberOfGoings", l.breakLineAngleNumberOfGoings, -1, 100000);
    m.Enum ("breakLineAngleType", l.breakLineAngleType, BreakLineAngleTable);
    m.Num ("breakLineDistance", l.breakLineDistance, 0, StairLen);
    m.Enum ("breakLinePositionType", l.breakLinePositionType, BreakLinePositionTable);
    m.Num ("upperBreakLineCustomPosition", l.upperBreakLineCustomPosition, -StairLen, StairLen);
    m.Num ("lowerBreakLineCustomPosition", l.lowerBreakLineCustomPosition, -StairLen, StairLen);
    m.Int ("upperBreakLineNthRiserPosition", l.upperBreakLineNthRiserPosition, -1, 100000);
    m.Int ("lowerBreakLineNthRiserPosition", l.lowerBreakLineNthRiserPosition, -1, 100000);
    m.Bool ("overrideLineType", l.overrideLineType);
    m.Bool ("overridePen", l.overridePen);
    m.Pen ("pen", l.pen);
    m.Attr ("lineType", API_LinetypeID, l.lineType);
    m.Bool ("overrideSymbolFill", l.overrideSymbolFill);
    m.Attr ("symbolFill", API_FilltypeID, l.symbolFill);
    m.Pen ("symbolFillPen", l.symbolFillPen);
    m.Pen ("symbolFillBkgPen", l.symbolFillBkgPen);
}

void MapStructSymb (StairFieldMapper& m, API_StairStructureSymbolData& s)
{
    m.Attr ("visibleLineType", API_LinetypeID, s.visibleLineType);
    m.Pen ("visibleLinePen", s.visibleLinePen);
    m.Pen ("hiddenLinePen", s.hiddenLinePen);
    m.Attr ("hiddenLineType", API_LinetypeID, s.hiddenLineType);
    m.Attr ("visibleFillType", API_FilltypeID, s.visibleFillType);
    m.Pen ("visibleFillPen", s.visibleFillPen);
    m.Pen ("visibleFillBackgroundPen", s.visibleFillBackgroundPen);
    m.Attr ("hiddenFillType", API_FilltypeID, s.hiddenFillType);
    m.Pen ("hiddenFillPen", s.hiddenFillPen);
    m.Pen ("hiddenFillBackgroundPen", s.hiddenFillBackgroundPen);
}

void MapMonolithSymb (StairFieldMapper& m, API_StairMonolithStructureSymbolData& s)
{
    m.Attr ("goingLineType", API_LinetypeID, s.goingLineType);
    m.Pen ("goingLinePen", s.goingLinePen);
    m.Pen ("goingNosingLinePen", s.goingNosingLinePen);
    m.Attr ("goingNosingLineType", API_LinetypeID, s.goingNosingLineType);
    m.Attr ("connectionLineType", API_LinetypeID, s.connectionLineType);
    m.Pen ("connectionLinePen", s.connectionLinePen);
    m.Pen ("connectionDetailLinePen", s.connectionDetailLinePen);
    m.Attr ("connectionDetailLineType", API_LinetypeID, s.connectionDetailLineType);
    m.Attr ("drainingFillType", API_FilltypeID, s.drainingFillType);
    m.Pen ("drainingFillPen", s.drainingFillPen);
    m.Pen ("drainingFillBackGroundPen", s.drainingFillBackGroundPen);
    m.Attr ("contourLineType", API_LinetypeID, s.contourLineType);
    m.Pen ("contourLinePen", s.contourLinePen);
}

const char* const SymbPartNames[API_StairStructSymbPartNum] = { "visible", "hidden" };
const char* const SymbVisibilityNames[API_StairStructSymbVisibilityNum] = { "beam", "cantilevered", "stringer", "monolith" };
const char* const SymbTypeNames[API_StairStructSymbTypeNum] = { "underStructure", "stringer" };
const char* const SymbViewNames[API_StairStructSymbViewNum] = { "floorPlan", "ceilingPlan" };
const char* const RelevantStoriesNames[API_StairStructSymbRelevantStoriesNum] = { "allStories", "belowRelevant", "bottomRelevant", "midRelevant", "topRelevant", "aboveRelevant" };
const char* const RoleNames[API_StairPartRoleNum] = { "run", "landing" };
const char* const SideNames[API_StairStructureSideNum] = { "left", "right", "under" };

void MapComponentVisibility (StairFieldMapper& m, API_StairStructureComponentSettingsVisibility& v)
{
    m.Bool ("uniformSymbolRepresentationEnabled", v.uniformSymbolRepresentationEnabled);
    for (int st = 0; st < API_StairStructSymbRelevantStoriesNum; ++st) {
        m.Nested (RelevantStoriesNames[st], [&] (StairFieldMapper& s) {
            API_StairStructureComponentSettingsVisibilityOnStory& o = v.structureVisibilityOnStories[st];
            for (int part = 0; part < API_StairStructSymbPartNum; ++part) {
                s.Nested (SymbPartNames[part], [&] (StairFieldMapper& p) {
                    p.Nested ("structureVisibility", [&] (StairFieldMapper& q) {
                        for (int k = 0; k < API_StairStructSymbVisibilityNum; ++k) q.Bool (SymbVisibilityNames[k], o.structureVisibility[part][k]);
                    });
                    p.Nested ("fillVisibility", [&] (StairFieldMapper& q) {
                        for (int k = 0; k < API_StairStructSymbTypeNum; ++k) q.Bool (SymbTypeNames[k], o.fillVisibility[part][k]);
                    });
                    p.Nested ("monolithPartsVisibility", [&] (StairFieldMapper& q) {
                        API_MonolithPartsVisibilityData& mp = o.monolithPartsVisibility[part];
                        q.Bool ("connectionVisible", mp.connectionVisible);
                        q.Bool ("drainingVisible", mp.drainingVisible);
                        q.Bool ("landingLineVisible", mp.landingLineVisible);
                        q.Bool ("structureGoingVisible", mp.structureGoingVisible);
                        q.Bool ("structureGoingNosingVisible", mp.structureGoingNosingVisible);
                    });
                });
            }
        });
    }
}

// Every member of API_StairType (APIdefs_Elements.h:15644) except head.
void MapStairType (StairFieldMapper& m, API_StairType& s)
{
    m.Num ("totalHeight", s.totalHeight, 0.001, 1000);
    m.Num ("topOffset", s.topOffset, -1000, 1000);
    m.Nested ("linkToSettings", [&] (StairFieldMapper& n) {
        n.Int ("homeStoryDifference", s.linkToSettings.homeStoryDifference, -1000, 1000);
        n.Bool ("newCreationMode", s.linkToSettings.newCreationMode);
    });
    m.Int ("relativeTopStory", s.relativeTopStory, -100, 100);
    m.Num ("flightWidth", s.flightWidth, 0.01, StairLen);
    m.Int ("stepNum", s.stepNum, 1, static_cast<Int32> (StairMaxStepNum));
    m.ReadOnlyInt ("nFPDMarkers", s.nFPDMarkers);
    m.ReadOnlyInt ("nRCPDMarkers", s.nRCPDMarkers);
    m.ReadOnlyInt ("treadNum", s.treadNum);
    m.Num ("riserHeight", s.riserHeight, 0.001, StairLen);
    m.Num ("treadDepth", s.treadDepth, 0.001, StairLen);
    m.Bool ("treadDepthLocked", s.treadDepthLocked);
    m.Bool ("totalHeightLocked", s.totalHeightLocked);
    m.Num ("walkingLineOffset", s.walkingLineOffset, -StairLen, StairLen);
    m.Enum ("walkingLinePosition", s.walkingLinePosition, StairWalkingLinePositionTable);
    m.Bool ("extraTopTread", s.extraTopTread);
    m.Bool ("extraBottomTread", s.extraBottomTread);
    m.Bool ("finishVisible", s.finishVisible);
    m.Enum ("baselinePosition", s.baselinePosition, StairBaseLinePositionTable);
    m.Num ("baselineOffset", s.baselineOffset, -StairLen, StairLen);
    m.Nested ("rules", [&] (StairFieldMapper& n) { MapStairRules (n, s.rules); });
    m.Nested ("tread", [&] (StairFieldMapper& n) {
        for (int role = 0; role < API_StairPartRoleNum; ++role) n.Nested (RoleNames[role], [&] (StairFieldMapper& t) { MapStairTread (t, s.tread[role]); });
    });
    m.Nested ("riser", [&] (StairFieldMapper& n) {
        for (int role = 0; role < API_StairPartRoleNum; ++role) n.Nested (RoleNames[role], [&] (StairFieldMapper& t) { MapStairRiser (t, s.riser[role]); });
    });
    m.Nested ("structure", [&] (StairFieldMapper& n) {
        for (int role = 0; role < API_StairPartRoleNum; ++role) {
            n.Nested (RoleNames[role], [&] (StairFieldMapper& r) {
                for (int side = 0; side < API_StairStructureSideNum; ++side) r.Nested (SideNames[side], [&] (StairFieldMapper& t) { MapStairStructure (t, s.structure[role][side]); });
            });
        }
    });
    m.Enum ("stairDisplayType", s.stairDisplayType, StairDisplayTypeTable);
    m.Nested ("fpdLayout", [&] (StairFieldMapper& n) { MapStairLayout (n, s.fpdLayout); });
    m.Nested ("rcpdLayout", [&] (StairFieldMapper& n) { MapStairLayout (n, s.rcpdLayout); });
    m.Enum ("numberingType", s.numberingType, NumberingTable);
    m.Enum ("inputDirection", s.inputDirection, DirectionTable);
    if (!m.IsWriting ()) {
        if (m.IncludeReadOnly ()) m.Nested ("basePlane", [&] (StairFieldMapper& n) {
            n.ReadOnlyCoord3D ("basePoint", s.basePlane.basePoint);
            n.ReadOnlyCoord3D ("axisX", API_Coord3D { s.basePlane.axisX.x, s.basePlane.axisX.y, s.basePlane.axisX.z });
            n.ReadOnlyCoord3D ("axisY", API_Coord3D { s.basePlane.axisY.x, s.basePlane.axisY.y, s.basePlane.axisY.z });
            n.ReadOnlyCoord3D ("axisZ", API_Coord3D { s.basePlane.axisZ.x, s.basePlane.axisZ.y, s.basePlane.axisZ.z });
        });
    } else if (m.Has ("basePlane")) {
        m.Ignore ("basePlane");     // read-only: the position comes from baseLinePoints / zCoordinate
    }
    m.Bool ("uniformFinish", s.uniformFinish);
    m.Bool ("uniformMonolithAttributes", s.uniformMonolithAttributes);
    m.Nested ("uniformLeftRightSideSupports", [&] (StairFieldMapper& n) {
        for (int role = 0; role < API_StairPartRoleNum; ++role) n.Bool (RoleNames[role], s.uniformLeftRightSideSupports[role]);
    });
    m.Bool ("uniformDrainings", s.uniformDrainings);
    m.Bool ("structureVisibility", s.structureVisibility);
    m.Nested ("structSymbData", [&] (StairFieldMapper& n) {
        for (int t = 0; t < API_StairStructSymbTypeNum; ++t) {
            n.Nested (SymbTypeNames[t], [&] (StairFieldMapper& a) {
                for (int v = 0; v < API_StairStructSymbViewNum; ++v) a.Nested (SymbViewNames[v], [&] (StairFieldMapper& b) { MapStructSymb (b, s.structSymbData[t][v]); });
            });
        }
    });
    m.Nested ("monolithStructureSymbolData", [&] (StairFieldMapper& n) {
        for (int v = 0; v < API_StairStructSymbViewNum; ++v) {
            n.Nested (SymbViewNames[v], [&] (StairFieldMapper& a) {
                for (int p = 0; p < API_StairStructSymbPartNum; ++p) a.Nested (SymbPartNames[p], [&] (StairFieldMapper& b) { MapMonolithSymb (b, s.monolithStructureSymbolData[v][p]); });
            });
        }
    });
    m.Nested ("structureVisibilityOnStories", [&] (StairFieldMapper& n) {
        for (int v = 0; v < API_StairStructSymbViewNum; ++v) n.Nested (SymbViewNames[v], [&] (StairFieldMapper& a) { MapComponentVisibility (a, s.structureVisibilityOnStories[v]); });
    });
    m.Enum ("walkLineSymbPos", s.walkLineSymbPos, WalkLineSymbPosTable);
    m.Nested ("stairHeadroomData", [&] (StairFieldMapper& n) {
        n.Enum ("headroomMethod", s.stairHeadroomData.headroomMethod, HeadroomMethodTable);
        n.Num ("headroomHeight", s.stairHeadroomData.headroomHeight, 0, StairLen);
        n.Num ("headroomLeftOffset", s.stairHeadroomData.headroomLeftOffset, -StairLen, StairLen);
        n.Num ("headroomRightOffset", s.stairHeadroomData.headroomRightOffset, -StairLen, StairLen);
    });
}

// The element mask bits for the top-level members a write request touched.
void SetStairMaskForKeys (API_Element& mask, const GS::HashSet<GS::String>& keys)
{
#define STAIR_MASK(member) if (keys.Contains (#member)) { ACAPI_ELEMENT_MASK_SET (mask, API_StairType, member); }
    STAIR_MASK (totalHeight) STAIR_MASK (topOffset) STAIR_MASK (linkToSettings) STAIR_MASK (relativeTopStory)
    STAIR_MASK (flightWidth) STAIR_MASK (stepNum) STAIR_MASK (riserHeight) STAIR_MASK (treadDepth)
    STAIR_MASK (treadDepthLocked) STAIR_MASK (totalHeightLocked) STAIR_MASK (walkingLineOffset) STAIR_MASK (walkingLinePosition)
    STAIR_MASK (extraTopTread) STAIR_MASK (extraBottomTread) STAIR_MASK (finishVisible) STAIR_MASK (baselinePosition)
    STAIR_MASK (baselineOffset) STAIR_MASK (rules) STAIR_MASK (tread) STAIR_MASK (riser) STAIR_MASK (structure)
    STAIR_MASK (stairDisplayType) STAIR_MASK (fpdLayout) STAIR_MASK (rcpdLayout) STAIR_MASK (numberingType)
    STAIR_MASK (inputDirection) STAIR_MASK (uniformFinish) STAIR_MASK (uniformMonolithAttributes)
    STAIR_MASK (uniformLeftRightSideSupports) STAIR_MASK (uniformDrainings) STAIR_MASK (structureVisibility)
    STAIR_MASK (structSymbData) STAIR_MASK (monolithStructureSymbolData) STAIR_MASK (structureVisibilityOnStories)
    STAIR_MASK (walkLineSymbPos) STAIR_MASK (stairHeadroomData)
#undef STAIR_MASK
}

// Applies a "stair" request object; returns the errors (empty = OK) and the touched top-level keys.
GS::Array<GS::UniString> WriteStairTypeRequest (API_StairType& stair, const GS::ObjectState& request, GS::HashSet<GS::String>* touched,
                                                GS::Array<GS::UniString>* ignoredReadOnly = nullptr)
{
    GS::Array<GS::UniString> errors;
    StairFieldMapper m (request, "stair", errors, ignoredReadOnly);
    MapStairType (m, stair);
    m.Finish ();
    if (touched != nullptr) {
        *touched = m.Consumed ();
    }
    return errors;
}

GS::ObjectState ReadStairType (API_StairType& stair, bool includeReadOnly)
{
    GS::ObjectState os;
    GS::Array<GS::UniString> errors;
    StairFieldMapper m (os, includeReadOnly, errors);
    MapStairType (m, stair);
    return os;
}

GS::UniString JoinStairErrors (const GS::Array<GS::UniString>& errors)
{
    GS::UniString text;
    for (UIndex i = 0; i < errors.GetSize () && i < 30; ++i) {
        text += (i == 0 ? "" : "; ") + errors[i];
    }
    if (errors.GetSize () > 30) text += GS::UniString::Printf ("; ... (%d errors)", (int) errors.GetSize ());
    return text;
}

// The structure / tread / riser defaults of a placed stair read back as 0 (confirmed live
// 2026-10-22); before such a stair is changed or recreated, they are filled from the first
// placed subelement of the same role (and side).
void FillStairDefaultsFromSubelements (API_StairType& stair, const API_ElementMemo& memo)
{
    const GSSize nStructures = StairPtrCount (memo.stairStructures);
    for (int role = 0; role < API_StairPartRoleNum; ++role) {
        for (int side = 0; side < API_StairStructureSideNum; ++side) {
            API_StairStructureType& def = stair.structure[role][side];
            if (def.thickness != 0.0 || def.horizontalThickness != 0.0) continue;
            for (GSSize i = 0; i < nStructures; ++i) {
                const API_StairStructureType& placed = memo.stairStructures[i];
                if (placed.role == role && placed.side == side) {
                    def = placed;
                    break;
                }
            }
        }
    }
    const GSSize nTreads = StairPtrCount (memo.stairTreads);
    for (int role = 0; role < API_StairPartRoleNum; ++role) {
        if (stair.tread[role].thickness != 0.0) continue;
        for (GSSize i = 0; i < nTreads; ++i) {
            if (memo.stairTreads[i].role == role) { stair.tread[role] = memo.stairTreads[i]; break; }
        }
    }
    const GSSize nRisers = StairPtrCount (memo.stairRisers);
    for (int role = 0; role < API_StairPartRoleNum; ++role) {
        if (stair.riser[role].thickness != 0.0) continue;
        for (GSSize i = 0; i < nRisers; ++i) {
            if (memo.stairRisers[i].role == role) { stair.riser[role] = memo.stairRisers[i]; break; }
        }
    }
}

// Deep comparison of the request with the read-back: the leaves of `request` that differ in
// `actual` (numbers with a 1e-6 tolerance).
// The read-only members of the stair settings (StairFieldMapper Ignore): skipped by the write, so
// never "not kept".
bool IsStairReadOnlyKey (const GS::String& key)
{
    static const char* const names[] = { "owner", "libId", "sequenceNumber", "subElemId", "guid", "role", "side", "isLanding",
                                         "nFPDMarkers", "nRCPDMarkers", "treadNum", "basePlane" };
    for (const char* name : names) {
        if (key == name) return true;
    }
    return false;
}

void CollectNotKept (const GS::ObjectState& request, const GS::ObjectState& actual, const GS::UniString& path, GS::Array<GS::UniString>& notKept)
{
    request.EnumerateFields ([&] (const GS::String& key) {
        if (IsStairReadOnlyKey (key)) return;
        const GS::UniString p = path + "." + GS::UniString (key.ToCStr ());
        if (!actual.Contains (key)) { notKept.Push (p + " (not read back)"); return; }
        switch (request.GetType (key)) {
            case GS::ObjectState::Object: {
                const GS::ObjectState* r = request.Get (key);
                const GS::ObjectState* a = actual.Get (key);
                if (r != nullptr && a != nullptr) CollectNotKept (*r, *a, p, notKept);
                break;
            }
            case GS::ObjectState::Bool: {
                bool r = false, a = false;
                request.Get (key, r); actual.Get (key, a);
                if (r != a) notKept.Push (p + GS::UniString::Printf (" (asked %s, got %s)", r ? "true" : "false", a ? "true" : "false"));
                break;
            }
            case GS::ObjectState::Int:
            case GS::ObjectState::UInt:
            case GS::ObjectState::Real: {
                double r = 0.0, a = 0.0;
                request.Get (key, r); actual.Get (key, a);
                if (std::fabs (r - a) > 1e-6) notKept.Push (p + GS::UniString::Printf (" (asked %g, got %g)", r, a));
                break;
            }
            case GS::ObjectState::String: {
                GS::UniString r, a;
                request.Get (key, r); actual.Get (key, a);
                if (r != a) notKept.Push (p + " (asked " + r + ", got " + a + ")");
                break;
            }
            default:
                break;
        }
    });
}

} // namespace

// Writes every API_StairType field the request names (story / z, sizes, steps, rules, lines,
// structure). Used for the create and again for the template of the turn recreate, which must
// not inherit what Archicad wrote back into the placed stair (Eden 2026-10-22: walking line,
// going >= 0.25, z relative to the home story).
static GS::Optional<GS::ObjectState> ApplyStairElementParameters (API_Element& element, const Stories& stories, const GS::ObjectState& parameters)
{
    double zCoordinate = 0.0;
    parameters.Get ("zCoordinate", zCoordinate);
    const auto floorIndexAndOffset = ResolveFloorIndexAndOffset (parameters, "floorIndex", zCoordinate, stories);
    element.header.floorInd = floorIndexAndOffset.first;
    element.stair.basePlane.basePoint.z = floorIndexAndOffset.second;

    if (const GS::ObjectState* stairOs = parameters.Get ("stair"); stairOs != nullptr) {
        const GS::Array<GS::UniString> errors = WriteStairTypeRequest (element.stair, *stairOs, nullptr);
        if (!errors.IsEmpty ()) {
            return CreateErrorResponse (APIERR_BADPARS, JoinStairErrors (errors));
        }
    }
    {
        // Header settings: the stair is created on the asked layer with the asked status (the
        // ModifyStairs recreate passes the layer of the replaced stair here).
        API_Element unusedMask = {};
        bool unusedChanged = false;
        if (auto err = ApplyLayerFields (element, unusedMask, parameters, unusedChanged); err.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, err.Get ());
        }
        if (auto err = ApplyRenovationField (element, unusedMask, parameters, unusedChanged); err.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, err.Get ());
        }
    }

    bool finishVisible = true;
    if (parameters.Get ("finishVisible", finishVisible)) {
        element.stair.finishVisible = finishVisible;
        for (int role = 0; role < API_StairPartRoleNum; ++role) {
            element.stair.tread[role].visible = finishVisible;
            element.stair.riser[role].visible = finishVisible;
        }
    }

    auto totalHeight = GetOptionalDouble (parameters, "totalHeight");
    if (totalHeight.HasValue ()) {
        element.stair.totalHeight = totalHeight.Get ();
    }
    auto flightWidth = GetOptionalDouble (parameters, "flightWidth");
    if (flightWidth.HasValue ()) {
        element.stair.flightWidth = flightWidth.Get ();
    }

    Int32 stepNum = 0;
    if (parameters.Get ("stepNum", stepNum)) {
        if (stepNum < 1 || static_cast<UInt32> (stepNum) > StairMaxStepNum) {
            return CreateErrorResponse (APIERR_BADPARS, "stepNum must be 1..400.");
        }
        element.stair.stepNum = static_cast<UInt32> (stepNum);
    }

    auto riserHeight = GetOptionalDouble (parameters, "riserHeight");
    if (riserHeight.HasValue ()) {
        element.stair.riserHeight = riserHeight.Get ();
    }
    auto treadDepth = GetOptionalDouble (parameters, "treadDepth");
    if (treadDepth.HasValue ()) {
        element.stair.treadDepth = treadDepth.Get ();
    }
    bool flag = false;
    if (parameters.Get ("lockTreadDepth", flag)) {
        element.stair.treadDepthLocked = flag;
    }
    if (parameters.Get ("lockTotalHeight", flag)) {
        element.stair.totalHeightLocked = flag;
    }

    Int32 topLinkStoryOffset = 0;
    if (parameters.Get ("topLinkStoryOffset", topLinkStoryOffset)) {
        if (topLinkStoryOffset < 0 || topLinkStoryOffset > 100) {
            return CreateErrorResponse (APIERR_BADPARS, "topLinkStoryOffset must be 0..100.");
        }
        element.stair.relativeTopStory = static_cast<short> (topLinkStoryOffset);
    }
    auto topOffset = GetOptionalDouble (parameters, "topOffset");
    if (topOffset.HasValue ()) {
        element.stair.topOffset = topOffset.Get ();
    }

    GS::UniString positionStr;
    if (parameters.Get ("baseLinePosition", positionStr)) {
        API_LinePositionID position;
        if (!ParseStairEnum (positionStr, StairBaseLinePositionTable, position)) {
            return CreateErrorResponse (APIERR_BADPARS, "baseLinePosition must be Left, Right or Center.");
        }
        element.stair.baselinePosition = position;
    }
    auto baseLineOffset = GetOptionalDouble (parameters, "baseLineOffset");
    if (baseLineOffset.HasValue ()) {
        element.stair.baselineOffset = baseLineOffset.Get ();
    }
    if (parameters.Get ("walkingLinePosition", positionStr)) {
        API_LinePositionID position;
        if (!ParseStairEnum (positionStr, StairWalkingLinePositionTable, position)) {
            return CreateErrorResponse (APIERR_BADPARS, "walkingLinePosition must be Left, Right, Center or Auto.");
        }
        element.stair.walkingLinePosition = position;
    }
    auto walkingLineOffset = GetOptionalDouble (parameters, "walkingLineOffset");
    if (walkingLineOffset.HasValue ()) {
        element.stair.walkingLineOffset = walkingLineOffset.Get ();
    }

    if (parameters.Get ("extraTopTread", flag)) {
        element.stair.extraTopTread = flag;
    }
    if (parameters.Get ("extraBottomTread", flag)) {
        element.stair.extraBottomTread = flag;
    }
    if (parameters.Get ("structureVisible", flag)) {
        element.stair.structureVisibility = flag;
    }
    if (const GS::ObjectState* displayOs = parameters.Get ("floorPlanDisplay"); displayOs != nullptr) {
        bool changedFpd = false, changedRcpd = false;
        if (auto err = ApplyStairFloorPlanDisplay (element.stair, *displayOs, changedFpd, changedRcpd); err.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, err.Get ());
        }
    }
    if (const GS::ObjectState* structureOs = parameters.Get ("structure"); structureOs != nullptr) {
        if (auto err = ApplyStairStructureRequest (element.stair, *structureOs); err.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, err.Get ());
        }
    }

    API_StairRulesData& rules = element.stair.rules;
    bool applyRules = true;
    if (parameters.Get ("applyRules", applyRules) && !applyRules) {
        rules.riserHeightMinApplied = false;
        rules.riserHeightMaxApplied = false;
        rules.treadDepthMinApplied = false;
        rules.treadDepthMaxApplied = false;
        rules.ruleMinApplied = false;
        rules.ruleMaxApplied = false;
        rules.landingLengthMinApplied = false;
        rules.walkingLineOffsetMinApplied = false;
        rules.winderTurnOffsetMinApplied = false;
        rules.riserGoingRatioMinApplied = false;
        rules.riserGoingRatioMaxApplied = false;
        rules.riserPlusGoingMinApplied = false;
        rules.riserPlusGoingMaxApplied = false;
        rules.stairPitchMinApplied = false;
        rules.stairPitchMaxApplied = false;
    }
    if (const GS::ObjectState* rulesOs = parameters.Get ("rules"); rulesOs != nullptr) {
        SetStairRule (*rulesOs, "riserHeightMin", rules.riserHeightMinValue, rules.riserHeightMinApplied);
        SetStairRule (*rulesOs, "riserHeightMax", rules.riserHeightMaxValue, rules.riserHeightMaxApplied);
        SetStairRule (*rulesOs, "treadDepthMin", rules.treadDepthMinValue, rules.treadDepthMinApplied);
        SetStairRule (*rulesOs, "treadDepthMax", rules.treadDepthMaxValue, rules.treadDepthMaxApplied);
        SetStairRule (*rulesOs, "twoRiserPlusGoingMin", rules.ruleMinValue, rules.ruleMinApplied);
        SetStairRule (*rulesOs, "twoRiserPlusGoingMax", rules.ruleMaxValue, rules.ruleMaxApplied);
        SetStairRule (*rulesOs, "landingLengthMin", rules.landingLengthMinValue, rules.landingLengthMinApplied);
        SetStairRule (*rulesOs, "walkingLineOffsetMin", rules.walkingLineOffsetMinValue, rules.walkingLineOffsetMinApplied);
        SetStairRule (*rulesOs, "winderTurnOffsetMin", rules.winderTurnOffsetMinValue, rules.winderTurnOffsetMinApplied);
        SetStairRule (*rulesOs, "riserGoingRatioMin", rules.riserGoingRatioMinValue, rules.riserGoingRatioMinApplied);
        SetStairRule (*rulesOs, "riserGoingRatioMax", rules.riserGoingRatioMaxValue, rules.riserGoingRatioMaxApplied);
        SetStairRule (*rulesOs, "riserPlusGoingMin", rules.riserPlusGoingMinValue, rules.riserPlusGoingMinApplied);
        SetStairRule (*rulesOs, "riserPlusGoingMax", rules.riserPlusGoingMaxValue, rules.riserPlusGoingMaxApplied);
        SetStairRule (*rulesOs, "stairPitchMin", rules.stairPitchMinValue, rules.stairPitchMinApplied);
        SetStairRule (*rulesOs, "stairPitchMax", rules.stairPitchMaxValue, rules.stairPitchMaxApplied);
    }

    return {};
}

GS::Optional<GS::ObjectState> CreateStairsCommand::SetTypeSpecificParameters (API_Element& element, API_ElementMemo& memo, const Stories& stories, const GS::ObjectState& parameters) const
{
    GS::Array<GS::ObjectState> baseLinePoints;
    parameters.Get ("baseLinePoints", baseLinePoints);
    if (baseLinePoints.GetSize () < 2) {
        return CreateErrorResponse (APIERR_BADPARS, "baseLinePoints must have at least 2 points.");
    }
    if (baseLinePoints.GetSize () > static_cast<UIndex> (StairMaxBaseLinePoints)) {
        return CreateErrorResponse (APIERR_BADPARS, GS::UniString::Printf ("baseLinePoints must have at most %d points.", StairMaxBaseLinePoints));
    }
    const Int32 nCoords = static_cast<Int32> (baseLinePoints.GetSize ());
    GS::Array<API_Coord> points;
    for (const GS::ObjectState& p : baseLinePoints) {
        const API_Coord c = Get2DCoordinateFromObjectState (p);
        if (!std::isfinite (c.x) || !std::isfinite (c.y)) {
            return CreateErrorResponse (APIERR_BADPARS, "baseLinePoints contains a non-finite coordinate.");
        }
        points.Push (c);
    }
    for (Int32 i = 0; i + 1 < nCoords; ++i) {
        const double len = std::hypot (points[i + 1].x - points[i].x, points[i + 1].y - points[i].y);
        if (len < StairMinEdgeLength) {
            return CreateErrorResponse (APIERR_BADPARS, GS::UniString::Printf ("Baseline edge %d is %.4f m long; the minimum is %.2f m.", i, len, StairMinEdgeLength));
        }
    }
    for (Int32 i = 1; i + 1 < nCoords; ++i) {
        // A turn back on itself (180 degrees) gives a degenerate stair.
        const double ax = points[i].x - points[i - 1].x, ay = points[i].y - points[i - 1].y;
        const double bx = points[i + 1].x - points[i].x, by = points[i + 1].y - points[i].y;
        const double cross = ax * by - ay * bx;
        const double dot = ax * bx + ay * by;
        if (dot < 0.0 && std::fabs (cross) < 1e-9 * std::hypot (ax, ay) * std::hypot (bx, by) + 1e-12) {
            return CreateErrorResponse (APIERR_BADPARS, GS::UniString::Printf ("The baseline turns back on itself at point %d.", i));
        }
    }

    // Turns and segments are validated here so a bad request creates nothing.
    {
        GS::Array<StairTurnRequest> turns;
        GS::Array<StairSegmentRequest> segments;
        if (auto err = ParseStairTurns (parameters, nCoords, turns); err.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, err.Get ());
        }
        if (auto err = ParseStairSegments (parameters, nCoords, segments); err.HasValue ()) {
            return CreateErrorResponse (APIERR_BADPARS, err.Get ());
        }
        GS::UniString mode;
        if (parameters.Get ("turnApplyMode", mode) && !mode.IsEqual ("recreate") && !mode.IsEqual ("change")) {
            return CreateErrorResponse (APIERR_BADPARS, "turnApplyMode must be recreate or change.");
        }
    }

    // All API_StairType fields of the request; the same function re-applies them to the
    // template of the recreate in ChangeAfterCreation.
    if (auto err = ApplyStairElementParameters (element, stories, parameters); err.HasValue ()) {
        return err;
    }

    // Free existing baseline handles from defaults
    if (memo.stairBaseLine.coords != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*>(&memo.stairBaseLine.coords));
    }
    if (memo.stairBaseLine.pends != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*>(&memo.stairBaseLine.pends));
    }
    if (memo.stairBaseLine.parcs != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*>(&memo.stairBaseLine.parcs));
    }
    if (memo.stairBaseLine.edgeData != nullptr) {
        BMKillPtr (reinterpret_cast<GSPtr*>(&memo.stairBaseLine.edgeData));
    }
    if (memo.stairBaseLine.vertexData != nullptr) {
        BMKillPtr (reinterpret_cast<GSPtr*>(&memo.stairBaseLine.vertexData));
    }

    // Allocate new baseline: polyline (not polygon), so no closing vertex needed
    // Coords: index 1..nCoords (1-based), index 0 unused
    // edgeData/vertexData are intentionally left null: ACAPI_Element_Create derives them
    // from the baseline geometry (see the Element_Test example in the DevKit). Pre-filling
    // them marks every edge as a steps segment, which makes multi-segment (L/U-shaped)
    // baselines fail with -2130313215 (#444). Turns and segment types are applied in
    // ChangeAfterCreation on the data Archicad derived.
    memo.stairBaseLine.coords = reinterpret_cast<API_Coord**> (BMAllocateHandle ((nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0));
    memo.stairBaseLine.pends = reinterpret_cast<Int32**> (BMAllocateHandle (2 * sizeof (Int32), ALLOCATE_CLEAR, 0));
    memo.stairBaseLine.parcs = reinterpret_cast<API_PolyArc**> (BMAllocateHandle (0, ALLOCATE_CLEAR, 0));
    if (memo.stairBaseLine.coords == nullptr || memo.stairBaseLine.pends == nullptr) {
        return CreateErrorResponse (APIERR_MEMFULL, "Allocating the stair baseline failed.");
    }

    for (Int32 i = 0; i < nCoords; ++i) {
        (*memo.stairBaseLine.coords)[i + 1] = points[i];
    }

    (*memo.stairBaseLine.pends)[1] = nCoords;

    memo.stairBaseLine.polygon.nCoords = nCoords;
    memo.stairBaseLine.polygon.nSubPolys = 1;
    memo.stairBaseLine.polygon.nArcs = 0;

    return {};
}

static GS::Optional<GS::ObjectState> ApplyStairTurnsAfterCreation (API_Element& element, const Stories& stories, const GS::ObjectState& parameters);

GS::Optional<GS::ObjectState> CreateStairsCommand::ChangeAfterCreation (API_Element& element, const Stories& stories, const GS::ObjectState& parameters) const
{
    if (auto result = ApplyStairTurnsAfterCreation (element, stories, parameters); result.HasValue ()) {
        return result;
    }
    GS::UniString id;
    if (parameters.Get ("id", id)) {
        if (auto err = SetElementInfoString (element.header.guid, id); err.HasValue ()) {
            // The stair stays (it is complete); the caller sees the error of the ID only.
            return CreateErrorResponse (APIERR_GENERAL, "The Stair was created (" + APIGuidToString (element.header.guid) + "), but its ID was not written: " + err.Get ());
        }
    }
    return {};
}

// Turns and segments after the plain create (ADR-002): recreate from the edited read-back data.
static GS::Optional<GS::ObjectState> ApplyStairTurnsAfterCreation (API_Element& element, const Stories& stories, const GS::ObjectState& parameters)
{
    GS::Array<GS::ObjectState> baseLinePoints;
    parameters.Get ("baseLinePoints", baseLinePoints);
    const Int32 nPoints = static_cast<Int32> (baseLinePoints.GetSize ());
    GS::Array<StairTurnRequest> turns;
    GS::Array<StairSegmentRequest> segments;
    ParseStairTurns (parameters, nPoints, turns);           // validated in SetTypeSpecificParameters
    ParseStairSegments (parameters, nPoints, segments);
    if (turns.IsEmpty () && segments.IsEmpty ()) {
        return {};
    }
    GS::Array<API_Coord> points;
    for (const GS::ObjectState& p : baseLinePoints) {
        points.Push (Get2DCoordinateFromObjectState (p));
    }
    GS::UniString mode ("recreate");
    parameters.Get ("turnApplyMode", mode);
    bool keepOnFailure = false;
    parameters.Get ("keepOnTurnFailure", keepOnFailure);

    const API_Guid plainGuid = element.header.guid;
    const auto fail = [&] (GSErrCode code, const GS::UniString& message, const API_Guid& toDelete) -> GS::ObjectState {
        if (!keepOnFailure && toDelete != APINULLGuid) {
            ACAPI_Element_Delete ({ toDelete });
            return CreateErrorResponse (code, message + " The stair was deleted (keepOnTurnFailure=false).");
        }
        return CreateErrorResponse (code, message + GS::UniString (" The stair without the turns was kept: ") + APIGuidToString (toDelete));
    };

    API_ElementMemo readMemo = {};
    const GS::OnExit readGuard ([&readMemo] () { ACAPI_DisposeElemMemoHdls (&readMemo); });
    GSErrCode err = ACAPI_Element_GetMemo (plainGuid, &readMemo, APIMemoMask_All);
    if (err != NoError) {
        return fail (err, "The Stair was created, but reading its baseline back failed.", plainGuid);
    }

    if (mode.IsEqual ("change")) {
        if (auto applyErr = ApplyStairTurnsAndSegments (readMemo.stairBaseLine, points, turns, segments); applyErr.HasValue ()) {
            return fail (APIERR_BADPARS, applyErr.Get (), plainGuid);
        }
        API_Element changed = {};
        changed.header.guid = plainGuid;
        err = ACAPI_Element_Get (&changed);
        if (err != NoError) {
            return fail (err, "Reading the created Stair back failed.", plainGuid);
        }
        API_Element mask = {};
        ACAPI_ELEMENT_MASK_CLEAR (mask);
        err = ACAPI_Element_Change (&changed, &mask, &readMemo, APIMemoMask_All, true);
        if (err != NoError) {
            return fail (err, "ACAPI_Element_Change with the turns failed. Read back before: " + DescribeStairPolyline (readMemo.stairBaseLine), plainGuid);
        }
        element.header = changed.header;
    } else {
        // Copy only the baseline: the create memo is the same shape as the one the plain create
        // used (subelement arrays null), with the derived edge / vertex data added.
        API_ElementMemo newMemo = {};
        const GS::OnExit newGuard ([&newMemo] () { ACAPI_DisposeElemMemoHdls (&newMemo); });
        const API_StairPolylineData& src = readMemo.stairBaseLine;
        if (src.coords == nullptr || src.pends == nullptr || src.polygon.nCoords < 2) {
            return fail (APIERR_GENERAL, "Archicad returned no stair baseline to edit. " + DescribeStairPolyline (src), plainGuid);
        }
        newMemo.stairBaseLine.polygon = src.polygon;
        newMemo.stairBaseLine.coords = CopyStairHandle (src.coords);
        newMemo.stairBaseLine.pends = CopyStairHandle (src.pends);
        newMemo.stairBaseLine.parcs = src.parcs != nullptr ? CopyStairHandle (src.parcs)
                                                           : reinterpret_cast<API_PolyArc**> (BMAllocateHandle (0, ALLOCATE_CLEAR, 0));
        newMemo.stairBaseLine.edgeData = CopyStairPtr (src.edgeData);
        newMemo.stairBaseLine.vertexData = CopyStairPtr (src.vertexData);
        if (newMemo.stairBaseLine.coords == nullptr || newMemo.stairBaseLine.pends == nullptr) {
            return fail (APIERR_MEMFULL, "Copying the stair baseline failed.", plainGuid);
        }
        if (auto applyErr = ApplyStairTurnsAndSegments (newMemo.stairBaseLine, points, turns, segments); applyErr.HasValue ()) {
            return fail (APIERR_BADPARS, applyErr.Get (), plainGuid);
        }
        // The template is the placed plain stair as Archicad stores it: its basePlane carries the
        // origin the local read-back coords refer to (the pre-create struct does not).
        // Template: the element the plain create was made from, with every requested field written
        // again (Archicad may have written derived values back into it), and only the origin and
        // axes of the base plane taken from the placed stair - the local read-back coords refer to it.
        API_Element placed = {};
        placed.header.guid = plainGuid;
        err = ACAPI_Element_Get (&placed);
        if (err != NoError) {
            return fail (err, "Reading the created Stair back failed.", plainGuid);
        }
        API_Element newElement = element;
        if (auto paramErr = ApplyStairElementParameters (newElement, stories, parameters); paramErr.HasValue ()) {
            return fail (APIERR_BADPARS, "Re-applying the parameters for the recreate failed.", plainGuid);
        }
        newElement.stair.basePlane.basePoint.x = placed.stair.basePlane.basePoint.x;
        newElement.stair.basePlane.basePoint.y = placed.stair.basePlane.basePoint.y;
        newElement.stair.basePlane.axisX = placed.stair.basePlane.axisX;
        newElement.stair.basePlane.axisY = placed.stair.basePlane.axisY;
        newElement.stair.basePlane.axisZ = placed.stair.basePlane.axisZ;
        const double plainZ = StairAbsoluteBaseZ (placed);
        API_Coord plainFirst = {};
        const bool hasPlainFirst = GetStairFirstPointGlobal (plainGuid, plainFirst);
        newElement.header.guid = APINULLGuid;
        err = ACAPI_Element_Create (&newElement, &newMemo);
        if (err != NoError) {
            return fail (err, "Creating the Stair with the turns failed. Derived data: " + DescribeStairPolyline (src), plainGuid);
        }
        ACAPI_Element_Delete ({ plainGuid });
        element.header = newElement.header;

        // Position check against the plain stair (and the input point); a shift is corrected by a drag.
        API_Coord newFirst = {};
        if (hasPlainFirst && GetStairFirstPointGlobal (element.header.guid, newFirst)) {
            const double dx = plainFirst.x - newFirst.x;
            const double dy = plainFirst.y - newFirst.y;
            if (std::hypot (dx, dy) > 0.0005) {
                GS::Array<API_Neig> toEdit = { API_Neig (element.header.guid) };
                API_EditPars editPars = {};
                editPars.typeID = APIEdit_Drag;
                editPars.endC.x = dx;
                editPars.endC.y = dy;
                editPars.endC.z = 0.0;
                editPars.withDelete = true;
                err = ACAPI_Element_Edit (&toEdit, editPars);
                if (err != NoError) {
                    return fail (err, GS::UniString::Printf ("The Stair with the turns was created %.3f / %.3f m off and moving it back failed.", -dx, -dy), element.header.guid);
                }
                if (!toEdit.IsEmpty () && toEdit[0].guid != APINULLGuid) {
                    element.header.guid = toEdit[0].guid;
                }
                if (GetStairFirstPointGlobal (element.header.guid, newFirst) && std::hypot (plainFirst.x - newFirst.x, plainFirst.y - newFirst.y) > 0.0005) {
                    return fail (APIERR_GENERAL, GS::UniString::Printf ("The Stair with the turns is still %.3f / %.3f m off after moving it back.",
                        newFirst.x - plainFirst.x, newFirst.y - plainFirst.y), element.header.guid);
                }
            }
        }
        {
            API_Element created = {};
            created.header.guid = element.header.guid;
            if (ACAPI_Element_Get (&created) == NoError) {
                const double dz = plainZ - StairAbsoluteBaseZ (created);
                if (std::fabs (dz) > 0.0005) {
                    GS::Array<API_Neig> toEdit = { API_Neig (element.header.guid) };
                    API_EditPars editPars = {};
                    editPars.typeID = APIEdit_Drag;
                    editPars.endC.z = dz;
                    editPars.withDelete = true;
                    err = ACAPI_Element_Edit (&toEdit, editPars);
                    if (err != NoError) {
                        return fail (err, GS::UniString::Printf ("The Stair with the turns was created %.3f m off in z and moving it back failed.", -dz), element.header.guid);
                    }
                    if (!toEdit.IsEmpty () && toEdit[0].guid != APINULLGuid) {
                        element.header.guid = toEdit[0].guid;
                    }
                }
            }
        }
    }

    if (auto verifyErr = VerifyStairTurnsAndSegments (element.header.guid, points, turns, segments); verifyErr.HasValue ()) {
        return fail (APIERR_GENERAL, verifyErr.Get (), element.header.guid);
    }
    return {};
}

// ============================================================================
// GetStairBaseLineData (diagnostic): the baseline / walking line data of existing stairs exactly
// as ACAPI_Element_GetMemo gives them, raw array indices included - to learn how Archicad stores a
// stair drawn by hand (landings, winders) and to check what CreateStairs made.
// ============================================================================

GetStairBaseLineDataCommand::GetStairBaseLineDataCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String GetStairBaseLineDataCommand::GetName () const
{
    return "GetStairBaseLineData";
}

GS::Optional<GS::UniString> GetStairBaseLineDataCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "type": "array",
                "description": "The Stair elements.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::Optional<GS::UniString> GetStairBaseLineDataCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "stairs": {
                "type": "array",
                "description": "Per stair: the main settings, the baseline and walking line (coords and the raw edge / vertex data with their array indices) and the tread / riser counts; or an error.",
                "items": { "type": "object" }
            }
        },
        "additionalProperties": false,
        "required": ["stairs"]
    })";
}

static GS::ObjectState CreateStairPolylineObjectState (const API_StairPolylineData& line)
{
    GS::ObjectState os;
    os.Add ("nCoords", line.polygon.nCoords);
    const auto& coords = os.AddList<GS::ObjectState> ("coords");
    if (line.coords != nullptr) {
        const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (line.coords)) / static_cast<GSSize> (sizeof (API_Coord));
        for (Int32 k = 1; k <= line.polygon.nCoords && k < handleCount; ++k) {
            coords (Create2DCoordinateObjectState ((*line.coords)[k]));
        }
    }
    const GSSize nv = StairPtrCount (line.vertexData);
    os.Add ("vertexDataCount", static_cast<Int32> (nv));
    const auto& vertexData = os.AddList<GS::ObjectState> ("vertexData");
    for (GSSize i = 0; i < nv; ++i) {
        const API_StairPolylineVertexData& v = line.vertexData[i];
        GS::ObjectState vo;
        vo.Add ("index", static_cast<Int32> (i));
        vo.Add ("type", GS::UniString (StairPolyTypeName (v.type)));
        vo.Add ("geometryType", static_cast<Int32> (v.geometryType));
        vo.Add ("subElemId", static_cast<Int32> (v.subElemId));
        vo.Add ("turnType", GS::UniString (StairTurnTypeName (v.turnType)));
        vo.Add ("winderStepNumBackward", v.winderStepNumBackward);
        vo.Add ("winderStepNumForward", v.winderStepNumForward);
        vo.Add ("numOfWindersType", static_cast<Int32> (v.numOfWindersType));
        vo.Add ("winderType", static_cast<Int32> (v.winderType));
        vo.Add ("innerWidthOffsetType", static_cast<Int32> (v.innerWidthOffsetType));
        vo.Add ("dividedLandingNumOfWindersType", static_cast<Int32> (v.dividedLandingNumOfWindersType));
        vo.Add ("dividedLandingFixedNumOfSteps", v.dividedLandingFixedNumOfSteps);
        vo.Add ("symmetricalLandingOffset", v.symmetricalLandingOffset);
        vo.Add ("minLandingStartEdgeOffset", v.minLandingStartEdgeOffset);
        vo.Add ("minLandingEndEdgeOffset", v.minLandingEndEdgeOffset);
        vo.Add ("currLandingStartEdgeOffset", v.currLandingStartEdgeOffset);
        vo.Add ("currLandingEndEdgeOffset", v.currLandingEndEdgeOffset);
        vertexData (vo);
    }
    const GSSize ne = StairPtrCount (line.edgeData);
    os.Add ("edgeDataCount", static_cast<Int32> (ne));
    const auto& edgeData = os.AddList<GS::ObjectState> ("edgeData");
    for (GSSize i = 0; i < ne; ++i) {
        const API_StairPolylineEdgeData& e = line.edgeData[i];
        GS::ObjectState eo;
        eo.Add ("index", static_cast<Int32> (i));
        eo.Add ("type", GS::UniString (StairPolyTypeName (e.type)));
        eo.Add ("geometryType", static_cast<Int32> (e.geometryType));
        eo.Add ("subElemId", static_cast<Int32> (e.subElemId));
        eo.Add ("segmentType", GS::UniString (StairSegmentTypeName (e.segmentType)));
        eo.Add ("isLocked", e.isLocked);
        edgeData (eo);
    }
    return os;
}

GS::ObjectState GetStairBaseLineDataCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);

    GS::ObjectState response;
    const auto& stairs = response.AddList<GS::ObjectState> ("stairs");

    for (const GS::ObjectState& elementObj : elements) {
        const GS::ObjectState* elementId = elementObj.Get ("elementId");
        if (elementId == nullptr) {
            stairs (CreateErrorResponse (APIERR_BADPARS, "elementId is missing"));
            continue;
        }
        API_Element element = {};
        element.header.guid = GetGuidFromObjectState (*elementId);
        GSErrCode err = ACAPI_Element_Get (&element);
        if (err != NoError) {
            stairs (CreateErrorResponse (err, "Failed to get element"));
            continue;
        }
        if (GetElemTypeId (element.header) != API_StairID) {
            stairs (CreateErrorResponse (APIERR_BADID, "Element is not a Stair"));
            continue;
        }
        API_ElementMemo memo = {};
        const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
        err = ACAPI_Element_GetMemo (element.header.guid, &memo, APIMemoMask_All);
        if (err != NoError) {
            stairs (CreateErrorResponse (err, "Failed to get element memo"));
            continue;
        }

        const API_StairType& s = element.stair;
        GS::ObjectState os;
        os.Add ("elementId", CreateGuidObjectState (element.header.guid));
        os.Add ("floorIndex", static_cast<Int32> (element.header.floorInd));
        os.Add ("baseZ", s.basePlane.basePoint.z);
        os.Add ("totalHeight", s.totalHeight);
        os.Add ("topOffset", s.topOffset);
        os.Add ("topLinkStoryOffset", static_cast<Int32> (s.relativeTopStory));
        os.Add ("flightWidth", s.flightWidth);
        os.Add ("stepNum", static_cast<Int32> (s.stepNum));
        os.Add ("treadNum", static_cast<Int32> (s.treadNum));
        os.Add ("riserHeight", s.riserHeight);
        os.Add ("treadDepth", s.treadDepth);
        os.Add ("treadDepthLocked", s.treadDepthLocked);
        os.Add ("totalHeightLocked", s.totalHeightLocked);
        os.Add ("baseLinePosition", GS::UniString (LinePositionName (s.baselinePosition)));
        os.Add ("baseLineOffset", s.baselineOffset);
        os.Add ("walkingLinePosition", GS::UniString (LinePositionName (s.walkingLinePosition)));
        os.Add ("walkingLineOffset", s.walkingLineOffset);
        {
            const Stories stories = GetStories ();
            const double zBottom = StairAbsoluteBaseZ (element);
            os.Add ("zCoordinate", zBottom);
            os.Add ("zTop", zBottom + s.totalHeight);
            const auto homeStory = stories.find (element.header.floorInd);
            if (homeStory != stories.end ()) {
                os.Add ("homeStoryLevel", homeStory->second.level);
            }
            if (s.relativeTopStory != 0) {
                const auto topStory = stories.find (static_cast<short> (element.header.floorInd + s.relativeTopStory));
                if (topStory != stories.end ()) {
                    os.Add ("topLinkStoryLevel", topStory->second.level);
                }
            }
        }
        os.Add ("extraTopTread", s.extraTopTread);
        os.Add ("extraBottomTread", s.extraBottomTread);
        os.Add ("finishVisible", s.finishVisible);
        os.Add ("structureVisible", s.structureVisibility);
        os.Add ("floorPlanDisplay", CreateStairLayoutObjectState (s.fpdLayout));
        os.Add ("ceilingPlanDisplay", CreateStairLayoutObjectState (s.rcpdLayout));
        {
            const auto& structures = os.AddList<GS::ObjectState> ("structureDefaults");
            const char* roleNames[API_StairPartRoleNum] = { "Run", "Landing" };
            const char* sideNames[API_StairStructureSideNum] = { "Left", "Right", "Under" };
            for (int role = 0; role < API_StairPartRoleNum; ++role) {
                for (int side = 0; side < API_StairStructureSideNum; ++side) {
                    const API_StairStructureType& st = s.structure[role][side];
                    GS::ObjectState so;
                    so.Add ("role", GS::UniString (roleNames[role]));
                    so.Add ("side", GS::UniString (sideNames[side]));
                    so.Add ("structType", GS::UniString (StairStructTypeName (st.structType)));
                    so.Add ("bottomType", GS::UniString (StairStructBottomName (st.bottomType)));
                    so.Add ("thickness", st.thickness);
                    so.Add ("horizontalThickness", st.horizontalThickness);
                    if (st.structType == APIST_Monolith) {
                        so.Add ("monolithThickness", st.data.monolith.monolithThickness);
                        so.Add ("bottomOversize", st.data.monolith.bottomOversize);
                        so.Add ("thinning", st.data.monolith.thinning);
                    }
                    structures (so);
                }
            }
        }

        GS::ObjectState rules;
        rules.Add ("riserHeightMin", s.rules.riserHeightMinValue);   rules.Add ("riserHeightMinApplied", s.rules.riserHeightMinApplied);
        rules.Add ("riserHeightMax", s.rules.riserHeightMaxValue);   rules.Add ("riserHeightMaxApplied", s.rules.riserHeightMaxApplied);
        rules.Add ("treadDepthMin", s.rules.treadDepthMinValue);     rules.Add ("treadDepthMinApplied", s.rules.treadDepthMinApplied);
        rules.Add ("treadDepthMax", s.rules.treadDepthMaxValue);     rules.Add ("treadDepthMaxApplied", s.rules.treadDepthMaxApplied);
        rules.Add ("twoRiserPlusGoingMin", s.rules.ruleMinValue);    rules.Add ("twoRiserPlusGoingMinApplied", s.rules.ruleMinApplied);
        rules.Add ("twoRiserPlusGoingMax", s.rules.ruleMaxValue);    rules.Add ("twoRiserPlusGoingMaxApplied", s.rules.ruleMaxApplied);
        rules.Add ("landingLengthMin", s.rules.landingLengthMinValue); rules.Add ("landingLengthMinApplied", s.rules.landingLengthMinApplied);
        rules.Add ("walkingLineOffsetMin", s.rules.walkingLineOffsetMinValue); rules.Add ("walkingLineOffsetMinApplied", s.rules.walkingLineOffsetMinApplied);
        rules.Add ("winderTurnOffsetMin", s.rules.winderTurnOffsetMinValue); rules.Add ("winderTurnOffsetMinApplied", s.rules.winderTurnOffsetMinApplied);
        rules.Add ("riserGoingRatioMin", s.rules.riserGoingRatioMinValue); rules.Add ("riserGoingRatioMinApplied", s.rules.riserGoingRatioMinApplied);
        rules.Add ("riserGoingRatioMax", s.rules.riserGoingRatioMaxValue); rules.Add ("riserGoingRatioMaxApplied", s.rules.riserGoingRatioMaxApplied);
        rules.Add ("riserPlusGoingMin", s.rules.riserPlusGoingMinValue); rules.Add ("riserPlusGoingMinApplied", s.rules.riserPlusGoingMinApplied);
        rules.Add ("riserPlusGoingMax", s.rules.riserPlusGoingMaxValue); rules.Add ("riserPlusGoingMaxApplied", s.rules.riserPlusGoingMaxApplied);
        rules.Add ("stairPitchMin", s.rules.stairPitchMinValue); rules.Add ("stairPitchMinApplied", s.rules.stairPitchMinApplied);
        rules.Add ("stairPitchMax", s.rules.stairPitchMaxValue); rules.Add ("stairPitchMaxApplied", s.rules.stairPitchMaxApplied);
        os.Add ("rules", rules);

        os.Add ("baseLine", CreateStairPolylineObjectState (memo.stairBaseLine));
        {
            GS::ObjectState plane;
            plane.Add ("basePoint", Create3DCoordinateObjectState (s.basePlane.basePoint));
            plane.Add ("axisX", Create3DCoordinateObjectState (API_Coord3D { s.basePlane.axisX.x, s.basePlane.axisX.y, s.basePlane.axisX.z }));
            plane.Add ("axisY", Create3DCoordinateObjectState (API_Coord3D { s.basePlane.axisY.x, s.basePlane.axisY.y, s.basePlane.axisY.z }));
            os.Add ("basePlane", plane);
            const auto& globalCoords = os.AddList<GS::ObjectState> ("baseLineGlobalCoords");
            if (memo.stairBaseLine.coords != nullptr) {
                const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (memo.stairBaseLine.coords)) / static_cast<GSSize> (sizeof (API_Coord));
                for (Int32 k = 1; k <= memo.stairBaseLine.polygon.nCoords && k < handleCount; ++k) {
                    globalCoords (Create2DCoordinateObjectState (StairLocalToGlobal (s.basePlane, (*memo.stairBaseLine.coords)[k])));
                }
            }
        }
        os.Add ("walkingLine", CreateStairPolylineObjectState (memo.stairWalkingLine));

        const GSSize nTreads = StairPtrCount (memo.stairTreads);
        Int32 runTreads = 0, landingTreads = 0;
        for (GSSize i = 0; i < nTreads; ++i) {
            if (memo.stairTreads[i].role == APISR_Landing) {
                ++landingTreads;
            } else {
                ++runTreads;
            }
        }
        os.Add ("treadCount", static_cast<Int32> (nTreads));
        os.Add ("runTreadCount", runTreads);
        os.Add ("landingTreadCount", landingTreads);
        os.Add ("riserCount", static_cast<Int32> (StairPtrCount (memo.stairRisers)));
        os.Add ("structureCount", static_cast<Int32> (StairPtrCount (memo.stairStructures)));

        // The structure defaults in API_StairType read back as 0 (confirmed live 2026-10-22); the
        // placed structure subelements carry the real values - first one per role / side here.
        {
            const auto& placed = os.AddList<GS::ObjectState> ("structures");
            const char* roleNames[API_StairPartRoleNum] = { "Run", "Landing" };
            const char* sideNames[API_StairStructureSideNum] = { "Left", "Right", "Under" };
            bool seen[API_StairPartRoleNum][API_StairStructureSideNum] = {};
            Int32 counts[API_StairPartRoleNum][API_StairStructureSideNum] = {};
            const GSSize nStructures = StairPtrCount (memo.stairStructures);
            for (GSSize i = 0; i < nStructures; ++i) {
                const API_StairStructureType& st = memo.stairStructures[i];
                if (st.role < 0 || st.role >= API_StairPartRoleNum || st.side < 0 || st.side >= API_StairStructureSideNum) {
                    continue;
                }
                ++counts[st.role][st.side];
            }
            for (GSSize i = 0; i < nStructures; ++i) {
                const API_StairStructureType& st = memo.stairStructures[i];
                if (st.role < 0 || st.role >= API_StairPartRoleNum || st.side < 0 || st.side >= API_StairStructureSideNum || seen[st.role][st.side]) {
                    continue;
                }
                seen[st.role][st.side] = true;
                GS::ObjectState so;
                so.Add ("role", GS::UniString (roleNames[st.role]));
                so.Add ("side", GS::UniString (sideNames[st.side]));
                so.Add ("count", counts[st.role][st.side]);
                so.Add ("visible", st.visible);
                so.Add ("structType", GS::UniString (StairStructTypeName (st.structType)));
                so.Add ("bottomType", GS::UniString (StairStructBottomName (st.bottomType)));
                so.Add ("thickness", st.thickness);
                so.Add ("horizontalThickness", st.horizontalThickness);
                if (st.structType == APIST_Monolith) {
                    so.Add ("monolithThickness", st.data.monolith.monolithThickness);
                    so.Add ("bottomOversize", st.data.monolith.bottomOversize);
                    so.Add ("thinning", st.data.monolith.thinning);
                }
                placed (so);
            }
        }

        // treadDepth reads back as 1.0 whatever was asked (confirmed live 2026-10-22), so the going
        // is also measured: walking line length / run goings (exact for a straight stair; with
        // landings / winders it is an average along the walking line - NEOVERENE).
        {
            const auto PolylineLength = [] (const API_StairPolylineData& line) {
                double length = 0.0;
                if (line.coords == nullptr) {
                    return length;
                }
                const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (line.coords)) / static_cast<GSSize> (sizeof (API_Coord));
                for (Int32 k = 2; k <= line.polygon.nCoords && k < handleCount; ++k) {
                    length += std::hypot ((*line.coords)[k].x - (*line.coords)[k - 1].x, (*line.coords)[k].y - (*line.coords)[k - 1].y);
                }
                return length;
            };
            const double walkingLength = PolylineLength (memo.stairWalkingLine);
            os.Add ("baseLineLength", PolylineLength (memo.stairBaseLine));
            os.Add ("walkingLineLength", walkingLength);
            if (runTreads > 0 && walkingLength > 0.0) {
                os.Add ("averageGoingOnWalkingLine", walkingLength / runTreads);
            }
            if (s.stepNum > 1 && walkingLength > 0.0) {
                os.Add ("goingFromRisers", walkingLength / static_cast<double> (s.stepNum - 1));
            }
            // Confirmed live 2026-10-22 on a straight stair (baseline 17 x 0.34 = 5.78 m, 18 risers):
            // the walking line is 5.50 m long (0.3235 per going), the baseline gives the 0.34 asked.
            const double baseLength = PolylineLength (memo.stairBaseLine);
            if (s.stepNum > 1 && baseLength > 0.0) {
                os.Add ("goingFromBaseLine", baseLength / static_cast<double> (s.stepNum - 1));
            }
        }
        stairs (os);
    }
    return response;
}

CreateWindowsCommand::CreateWindowsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateWindowsCommand::GetName () const
{
    return "CreateWindows";
}

GS::Optional<GS::UniString> CreateWindowsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "windowsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "ownerWallId": { "$ref": "#/ElementId" },
                        "centerOffset": { "type": "number", "minimum": 0.0 },
                        "sillHeight": { "type": "number" },
                        "width": { "type": "number", "exclusiveMinimum": 0.0 },
                        "height": { "type": "number", "exclusiveMinimum": 0.0 },
                        "reflected": { "type": "boolean" },
                        "refSide": { "type": "boolean" },
                        "oSide": { "type": "boolean" },
                        "revealDepthOffset": { "type": "number", "description": "Optional. Inset of the frame from the line given by revealDepthLocation." },
                        "revealDepthLocation": { "type": "string", "enum": ["Side", "Core"], "description": "Optional. Where revealDepthOffset is measured from: Side = the clicked side of the wall, Core = the core skin of a composite wall on that side." },
                        "libraryPartName": {
                            "type": "string",
                            "description": "Optional. Localized library part name (docu_UName) to place instead of the tool default/favorite, e.g. a shutter part that has no favorite. It has to be a window library part. Applied to the tool defaults before cloning."
                        },
                        "favoriteName": {
                            "type": "string",
                            "description": "Optional. Name of an existing Window favorite (as returned by `GetFavoritesByType`). Applied to the Window tool defaults before the create."
                        }
                    },
                    "additionalProperties": false,
                    "required": ["ownerWallId", "centerOffset"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["windowsData"]
    })";
}

GS::Optional<GS::UniString> CreateWindowsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

// Reveal depth of a window/door: revealDepthLocation (Side = from the clicked side of the wall,
// Core = from the core skin of a composite wall on that side, API_WindowType::revealDepthLocation)
// and revealDepthOffset (the inset from that line). Shared by CreateWindows/CreateDoors; the
// Modify commands set the same fields through ApplyWindowOrDoorDetails, with a mask.
static bool GetRevealDepthLocation (const GS::ObjectState& data, API_WindowDoorRevealDepthLocationID& location)
{
    GS::UniString locationStr;
    if (!data.Get ("revealDepthLocation", locationStr)) {
        return false;
    }
    if (locationStr == "Core") {
        location = APIWDRevealDepth_Core;
        return true;
    }
    if (locationStr == "Side") {
        location = APIWDRevealDepth_Side;
        return true;
    }
    return false;
}

static void ApplyRevealDepthToOpening (const GS::ObjectState& data, API_Element& element)
{
    API_WindowDoorRevealDepthLocationID location = APIWDRevealDepth_Side;
    if (GetRevealDepthLocation (data, location)) {
        element.window.revealDepthLocation = location;
    }
    auto revealDepthOffset = GetOptionalDouble (data, "revealDepthOffset");
    if (revealDepthOffset.HasValue ()) {
        element.window.revealDepthOffset = revealDepthOffset.Get ();
    }
}

// The actual parameter list of a library part, as Archicad's own settings dialog builds it when the
// part is picked: ACAPI_LibraryPart_OpenParameters on the part + GetActParameters (the DevKit's
// LibPart_Test places windows and objects this way). ACAPI_LibraryPart_GetParams only returns the
// values stored in the part file; an opening created with that list could be placed but its
// parameters could not be opened again (APIERR_GENERAL in Get/SetGDLParametersOfElements, see
// ApplyLibPartParamsToOpening). GetParams stays as the fallback when the part cannot be opened.
// On success the caller owns outParams.
static GSErrCode GetActualLibPartParams (Int32 libInd, double& outA, double& outB, API_AddParType**& outParams)
{
    outParams = nullptr;
    API_ParamOwnerType paramOwner = {};
    paramOwner.libInd = libInd;
    GSErrCode err = ACAPI_LibraryPart_OpenParameters (&paramOwner);
    if (err == NoError) {
        API_GetParamsType getParams = {};
        err = ACAPI_LibraryPart_GetActParameters (&getParams);
        ACAPI_LibraryPart_CloseParameters ();
        if (err == NoError && getParams.params != nullptr) {
            outA = getParams.a;
            outB = getParams.b;
            outParams = getParams.params;
            return NoError;
        }
        if (getParams.params != nullptr) {
            ACAPI_DisposeAddParHdl (&getParams.params);
        }
    }

    Int32 addParNum = 0;
    return ACAPI_LibraryPart_GetParams (libInd, &outA, &outB, &addParNum, &outParams);
}

// Applies a library part, given by its localized name (docu_UName), to the Door/Window tool
// defaults BEFORE PrepareWindowOrDoorDefaults, so the cloned defaults and marker are consistent
// (same reason as for ApplyWindowOrDoorFavoriteToDefaults). Without libraryPartName the tool
// defaults are kept. This places parts that have no favorite, such as shutters or grilles.
// The type of a library part is its place in the subtype hierarchy: the typeID that a search or
// ACAPI_LibraryPart_Get returns does not tell a window from an object (Archicad 30 returns
// APILib_ObjectID for windows and doors). Given to the search together with the name, the
// window (or door) typeID limits it to that subtype, so a part of another type (an object, a
// lamp, a door for CreateWindows) is not found and the tool defaults are left unchanged.
// outLibInd receives the index of the part found (0 when libraryPartName was not given), so the
// caller can put the part's own parameters on the element it creates (ApplyLibPartParamsToOpening).
static GSErrCode ApplyWindowOrDoorLibraryPartToDefaults (const GS::ObjectState& data, API_ElemTypeID typeId, Int32& outLibInd)
{
    outLibInd = 0;
    GS::UniString libName;
    if (!data.Get ("libraryPartName", libName) || libName.IsEmpty ()) {
        return NoError;
    }
    API_LibPart libPart = {};
    libPart.typeID = (typeId == API_DoorID) ? APILib_DoorID : APILib_WindowID;
    GS::ucscpy (libPart.docu_UName, libName.ToUStr ());
    GSErrCode err = ACAPI_LibraryPart_Search (&libPart, false, true);
    delete libPart.location;
    if (err != NoError) {
        return err;
    }

    API_Element element = {};
    API_ElementMemo memo = {};
#ifdef ServerMainVers_2600
    element.header.type = typeId;
#else
    element.header.typeID = typeId;
#endif
    err = ACAPI_Element_GetDefaults (&element, &memo);
    if (err != NoError) {
        return err;
    }
    const GS::OnExit cleanup ([&]() { ACAPI_DisposeElemMemoHdls (&memo); });

    double a = 0.0, b = 0.0;
    API_AddParType** addPars = nullptr;
    err = GetActualLibPartParams (libPart.index, a, b, addPars);
    if (err != NoError) {
        return err;
    }
    if (memo.params != nullptr) {
        ACAPI_DisposeAddParHdl (&memo.params);
    }
    memo.params = addPars;
    element.window.openingBase.libInd = libPart.index;

    API_Element mask;
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    ACAPI_ELEMENT_MASK_SET (mask, API_WindowType, openingBase.libInd);
    err = ACAPI_Element_ChangeDefaults (&element, &memo, &mask);
    if (err == NoError) {
        outLibInd = libPart.index;
    }
    return err;
}

// Puts the library part's own actual parameters on the element about to be created, after
// PrepareWindowOrDoorDefaults cloned the tool defaults (T7 of ADR-001). The element used to get the
// new libInd from the defaults, but a parameter list that Archicad itself would not build for that
// part: ACAPI_LibraryPart_GetParams values, put into the defaults by ACAPI_Element_ChangeDefaults
// with only openingBase.libInd in its mask. Such an opening was placed and drawn, but
// ACAPI_LibraryPart_OpenParameters refused it with APIERR_GENERAL, so Get/SetGDLParametersOfElements
// failed on it, and a Favorite made from it inherited the same list. Setting the list built by
// GetActualLibPartParams directly on the element no longer depends on what the tool defaults kept.
// The size of the part (A/B) is taken over too, so the opening size and the A/B parameters agree;
// width/height given by the caller still override it afterwards.
static GSErrCode ApplyLibPartParamsToOpening (Int32 libInd, API_Element& element, API_ElementMemo& memo)
{
    if (libInd <= 0) {
        return NoError;
    }
    double a = 0.0, b = 0.0;
    API_AddParType** addPars = nullptr;
    GSErrCode err = GetActualLibPartParams (libInd, a, b, addPars);
    if (err != NoError) {
        return err;
    }
    if (memo.params != nullptr) {
        ACAPI_DisposeAddParHdl (&memo.params);
    }
    memo.params = addPars;
    element.window.openingBase.libInd = libInd;
    if (a > 0.0) {
        element.window.openingBase.width = a;
    }
    if (b > 0.0) {
        element.window.openingBase.height = b;
    }
    return NoError;
}

// Safety net after the create: when the created opening still cannot open its parameters (the
// T7 symptom), its parameter list is rebuilt from the library part through the documented edit
// path (OpenParameters on the part + GetActParameters + ACAPI_Element_Change with
// APIMemoMask_AddPars). Errors are not reported - the element exists either way.
static void FixLibPartParamsOfCreatedOpening (const API_Guid& elemGuid, API_ElemTypeID typeId, Int32 libInd)
{
    if (libInd <= 0) {
        return;
    }
    API_ParamOwnerType paramOwner = {};
    paramOwner.libInd = -1;
    paramOwner.guid = elemGuid;
#ifdef ServerMainVers_2600
    paramOwner.type = typeId;
#else
    paramOwner.typeID = typeId;
#endif
    if (ACAPI_LibraryPart_OpenParameters (&paramOwner) == NoError) {
        API_GetParamsType getParams = {};
        const GSErrCode err = ACAPI_LibraryPart_GetActParameters (&getParams);
        ACAPI_LibraryPart_CloseParameters ();
        if (getParams.params != nullptr) {
            ACAPI_DisposeAddParHdl (&getParams.params);
        }
        if (err == NoError) {
            return;
        }
    }

    API_Element element = {};
    element.header.guid = elemGuid;
    if (ACAPI_Element_Get (&element) != NoError) {
        return;
    }
    double a = 0.0, b = 0.0;
    API_ElementMemo memo = {};
    const GS::OnExit cleanup ([&]() { ACAPI_DisposeElemMemoHdls (&memo); });
    if (GetActualLibPartParams (libInd, a, b, memo.params) != NoError) {
        return;
    }
    API_Element mask;
    ACAPI_ELEMENT_MASK_CLEAR (mask);
    ACAPI_Element_Change (&element, &mask, &memo, APIMemoMask_AddPars, true);
}

GS::ObjectState CreateWindowsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> windowsData;
    auto error = GetElementArray (parameters, "windowsData", windowsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    // The create needs the floor plan as the current database - see
    // SwitchCurrentDatabaseToFloorPlan. The previous database is restored after the
    // undoable command has finished, on every exit path.
    API_DatabaseInfo previousDatabase = {};
    bool databaseSwitched = false;
    const GSErrCode databaseErr = SwitchCurrentDatabaseToFloorPlan (previousDatabase, databaseSwitched);
    const GS::OnExit restoreDatabase ([&]() {
        if (databaseSwitched) {
            ACAPI_Database_ChangeCurrentDatabase (&previousDatabase);
        }
    });
    if (databaseErr != NoError) {
        return CreateErrorResponse (databaseErr,
            "Failed to activate the floor plan database, which is needed to create a window. Activate the floor plan in Archicad and run the command again.");
    }

    return ExecuteCreateWithElements ("Create Windows", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : windowsData) {
            if (data.Get ("ownerWallId") == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Missing required 'ownerWallId' field."));
                continue;
            }
            const API_Guid wallGuid = GetGuidFromObjectState (*data.Get ("ownerWallId"));
            if (!DoesWallExist (wallGuid)) {
                elements.Push (CreateErrorResponse (APIERR_BADID, "Failed to load owner wall."));
                continue;
            }
            if (IsPolygonalWall (wallGuid)) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS,
                    "The owner wall is polygonal, and Archicad cannot place a window in one."));
                continue;
            }

            API_Element element = {};
            API_ElementMemo memo = {};
            API_SubElement marker = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
                ACAPI_DisposeElemMemoHdls (&marker.memo);
            });

            // Apply the favorite to the Window tool defaults FIRST so
            // that PrepareWindowOrDoorDefaults clones the favorite-applied
            // libpart and builds a matching marker. Calling
            // PrepareWindowOrDoorDefaults first and applying the favorite
            // after leaves the marker pointing at the previous libpart,
            // causing CreateExt to fail with -2130313110.
            Int32 libraryPartIndex = 0;
            GSErrCode err = ApplyWindowOrDoorFavoriteToDefaults (data, API_WindowID);
            if (err == NoError) {
                err = ApplyWindowOrDoorLibraryPartToDefaults (data, API_WindowID, libraryPartIndex);
                if (err != NoError) {
                    elements.Push (CreateErrorResponse (err, "Failed to resolve `libraryPartName`: no window library part with that name."));
                    continue;
                }
            }
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to resolve `favoriteName` for window."));
                continue;
            }

            err = PrepareWindowOrDoorDefaults (API_WindowID, element, memo, marker);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare window defaults."));
                continue;
            }
            err = ApplyLibPartParamsToOpening (libraryPartIndex, element, memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to read the parameters of the `libraryPartName` library part."));
                continue;
            }

            double centerOffset = 0.0;
            data.Get ("centerOffset", centerOffset);
            element.window.owner = wallGuid;
            element.window.objLoc = centerOffset;
            auto sillHeight = GetOptionalDouble (data, "sillHeight");
            if (sillHeight.HasValue ()) {
                element.window.lower = sillHeight.Get ();
            }
            auto width = GetOptionalDouble (data, "width");
            if (width.HasValue ()) {
                element.window.openingBase.width = width.Get ();
            }
            auto height = GetOptionalDouble (data, "height");
            if (height.HasValue ()) {
                element.window.openingBase.height = height.Get ();
            }
            bool reflected = false;
            if (data.Get ("reflected", reflected)) {
                element.window.openingBase.reflected = reflected;
            }
            bool refSide = false;
            if (data.Get ("refSide", refSide)) {
                element.window.openingBase.refSide = refSide;
            }
            bool oSide = false;
            if (data.Get ("oSide", oSide)) {
                element.window.openingBase.oSide = oSide;
            }
            ApplyRevealDepthToOpening (data, element);

            err = ACAPI_Element_CreateExt (&element, &memo, 1UL, &marker);
            if (err != NoError) {
                // The switch above should have ruled this one out, but say what it means
                // if Archicad still refuses the database - #532 was reported for a year as
                // a parameter problem because the message named none of this.
                GS::UniString errorMessage = "Failed to create window.";
                if (err == APIERR_BADDATABASE) {
                    errorMessage = "Failed to create window: Archicad refused the current database. A window can only be created while the floor plan is the current database.";
                }
                elements.Push (CreateErrorResponse (err, errorMessage));
                continue;
            }
            FixLibPartParamsOfCreatedOpening (element.header.guid, API_WindowID, libraryPartIndex);
            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

CreateDoorsCommand::CreateDoorsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateDoorsCommand::GetName () const
{
    return "CreateDoors";
}

GS::Optional<GS::UniString> CreateDoorsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "doorsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "ownerWallId": { "$ref": "#/ElementId" },
                        "centerOffset": { "type": "number", "minimum": 0.0 },
                        "sillHeight": { "type": "number" },
                        "width": { "type": "number", "exclusiveMinimum": 0.0 },
                        "height": { "type": "number", "exclusiveMinimum": 0.0 },
                        "reflected": { "type": "boolean" },
                        "refSide": { "type": "boolean" },
                        "oSide": { "type": "boolean" },
                        "revealDepthOffset": { "type": "number", "description": "Optional. Inset of the frame from the line given by revealDepthLocation." },
                        "revealDepthLocation": { "type": "string", "enum": ["Side", "Core"], "description": "Optional. Where revealDepthOffset is measured from: Side = the clicked side of the wall, Core = the core skin of a composite wall on that side." },
                        "libraryPartName": {
                            "type": "string",
                            "description": "Optional. Localized library part name (docu_UName) to place instead of the tool default/favorite, e.g. a shutter part that has no favorite. It has to be a door library part. Applied to the tool defaults before cloning."
                        },
                        "favoriteName": {
                            "type": "string",
                            "description": "Optional. Name of an existing Door favorite (as returned by `GetFavoritesByType`). Applied to the Door tool defaults before the create."
                        }
                    },
                    "additionalProperties": false,
                    "required": ["ownerWallId", "centerOffset"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["doorsData"]
    })";
}

GS::Optional<GS::UniString> CreateDoorsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::ObjectState CreateDoorsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> doorsData;
    auto error = GetElementArray (parameters, "doorsData", doorsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    // The create needs the floor plan as the current database - see
    // SwitchCurrentDatabaseToFloorPlan. The previous database is restored after the
    // undoable command has finished, on every exit path.
    API_DatabaseInfo previousDatabase = {};
    bool databaseSwitched = false;
    const GSErrCode databaseErr = SwitchCurrentDatabaseToFloorPlan (previousDatabase, databaseSwitched);
    const GS::OnExit restoreDatabase ([&]() {
        if (databaseSwitched) {
            ACAPI_Database_ChangeCurrentDatabase (&previousDatabase);
        }
    });
    if (databaseErr != NoError) {
        return CreateErrorResponse (databaseErr,
            "Failed to activate the floor plan database, which is needed to create a door. Activate the floor plan in Archicad and run the command again.");
    }

    return ExecuteCreateWithElements ("Create Doors", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : doorsData) {
            if (data.Get ("ownerWallId") == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Missing required 'ownerWallId' field."));
                continue;
            }
            const API_Guid wallGuid = GetGuidFromObjectState (*data.Get ("ownerWallId"));
            if (!DoesWallExist (wallGuid)) {
                elements.Push (CreateErrorResponse (APIERR_BADID, "Failed to load owner wall."));
                continue;
            }
            if (IsPolygonalWall (wallGuid)) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS,
                    "The owner wall is polygonal, and Archicad cannot place a door in one."));
                continue;
            }

            API_Element element = {};
            API_ElementMemo memo = {};
            API_SubElement marker = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
                ACAPI_DisposeElemMemoHdls (&marker.memo);
            });

            // Apply the favorite to the Door tool defaults FIRST so
            // that PrepareWindowOrDoorDefaults clones the favorite-applied
            // libpart and builds a matching marker. Calling
            // PrepareWindowOrDoorDefaults first and applying the favorite
            // after leaves the marker pointing at the previous libpart,
            // causing CreateExt to fail with -2130313110.
            Int32 libraryPartIndex = 0;
            GSErrCode err = ApplyWindowOrDoorFavoriteToDefaults (data, API_DoorID);
            if (err == NoError) {
                err = ApplyWindowOrDoorLibraryPartToDefaults (data, API_DoorID, libraryPartIndex);
                if (err != NoError) {
                    elements.Push (CreateErrorResponse (err, "Failed to resolve `libraryPartName`: no door library part with that name."));
                    continue;
                }
            }
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to resolve `favoriteName` for door."));
                continue;
            }

            err = PrepareWindowOrDoorDefaults (API_DoorID, element, memo, marker);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare door defaults."));
                continue;
            }
            err = ApplyLibPartParamsToOpening (libraryPartIndex, element, memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to read the parameters of the `libraryPartName` library part."));
                continue;
            }

            double centerOffset = 0.0;
            data.Get ("centerOffset", centerOffset);
            element.window.owner = wallGuid;
            element.window.objLoc = centerOffset;
            auto sillHeight = GetOptionalDouble (data, "sillHeight");
            if (sillHeight.HasValue ()) {
                element.window.lower = sillHeight.Get ();
            }
            auto width = GetOptionalDouble (data, "width");
            if (width.HasValue ()) {
                element.window.openingBase.width = width.Get ();
            }
            auto height = GetOptionalDouble (data, "height");
            if (height.HasValue ()) {
                element.window.openingBase.height = height.Get ();
            }
            bool reflected = false;
            if (data.Get ("reflected", reflected)) {
                element.window.openingBase.reflected = reflected;
            }
            bool refSide = false;
            if (data.Get ("refSide", refSide)) {
                element.window.openingBase.refSide = refSide;
            }
            bool oSide = false;
            if (data.Get ("oSide", oSide)) {
                element.window.openingBase.oSide = oSide;
            }
            ApplyRevealDepthToOpening (data, element);

            err = ACAPI_Element_CreateExt (&element, &memo, 1UL, &marker);
            if (err != NoError) {
                // See the same spot in CreateWindowsCommand::Execute.
                GS::UniString errorMessage = "Failed to create door.";
                if (err == APIERR_BADDATABASE) {
                    errorMessage = "Failed to create door: Archicad refused the current database. A door can only be created while the floor plan is the current database.";
                }
                elements.Push (CreateErrorResponse (err, errorMessage));
                continue;
            }
            FixLibPartParamsOfCreatedOpening (element.header.guid, API_DoorID, libraryPartIndex);
            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

CreateOpeningsCommand::CreateOpeningsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateOpeningsCommand::GetName () const
{
    return "CreateOpenings";
}

GS::Optional<GS::UniString> CreateOpeningsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "openingsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "ownerElementId": { "$ref": "#/ElementId" },
                        "basePoint": { "$ref": "#/Coordinate3D" },
                        "width": { "type": "number", "exclusiveMinimum": 0.0 },
                        "height": { "type": "number", "exclusiveMinimum": 0.0 }
                    },
                    "additionalProperties": false,
                    "required": ["ownerElementId", "basePoint"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["openingsData"]
    })";
}

GS::Optional<GS::UniString> CreateOpeningsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

#ifndef ServerMainVers_2900
// How far above the opening's bottom edge its anchor point sits. anchorAltitude is
// measured to the anchor, so placing the bottom at a requested altitude means adding
// this back - APIAnc_?T anchors sit a full height above the bottom, APIAnc_?M half of
// it, APIAnc_?B on it. The horizontal half of the anchor is irrelevant here and is
// deliberately left alone, so the existing horizontal placement is unchanged.
static double GetAnchorHeightOffset (API_AnchorID anchor, double height)
{
    switch (anchor) {
        case APIAnc_LT:
        case APIAnc_MT:
        case APIAnc_RT:
            return height;
        case APIAnc_LM:
        case APIAnc_MM:
        case APIAnc_RM:
            return height / 2.0;
        default:
            return 0.0;
    }
}
#endif

GS::ObjectState CreateOpeningsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> openingsData;
    auto error = GetElementArray (parameters, "openingsData", openingsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

#ifndef ServerMainVers_2900
    const Stories stories = GetStories ();
#endif

    return ExecuteCreateWithElements ("Create Openings", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : openingsData) {
            if (data.Get ("basePoint") == nullptr || data.Get ("ownerElementId") == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Missing required 'basePoint' or 'ownerElementId' field."));
                continue;
            }
            const auto sizeError = CheckOpeningSize (data);
            if (sizeError.HasValue ()) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, sizeError.Get ()));
                continue;
            }
            const API_Coord3D basePoint = Get3DCoordinateFromObjectState (*data.Get ("basePoint"));

#ifndef ServerMainVers_2900
            API_Element element = {};
#ifdef ServerMainVers_2600
            element.header.type   = API_OpeningID;
#else
            element.header.typeID = API_OpeningID;
#endif
            GSErrCode err = ACAPI_Element_GetDefaults (&element, nullptr);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare opening defaults."));
                continue;
            }

            element.opening.owner = GetGuidFromObjectState (*data.Get ("ownerElementId"));
            element.opening.extrusionGeometryData.frame.basePoint = basePoint;
            element.opening.extrusionGeometryData.frame.axisX = {-1.0, 0.0, 0.0};
            element.opening.extrusionGeometryData.frame.axisY = {0.0, 0.0, 1.0};
            element.opening.extrusionGeometryData.frame.axisZ = {0.0, 1.0, 0.0};

            API_OpeningExtrusionParameters& extrusionParameters = element.opening.extrusionGeometryData.parameters;
            data.Get ("width", extrusionParameters.width);
            data.Get ("height", extrusionParameters.height);

            // The extrusion frame's base point does NOT position the opening vertically:
            // with a horizontal or aligned constraint the vertical position comes from
            // anchorAltitude, measured from the home story up to the anchor point, and the
            // base point's Z is discarded. With the stock centre anchor that put every
            // opening's middle at the default altitude - the reporter of #533 measured
            // sill == storyLevel + 1.0 - height/2 on all 52 openings of a project, whatever
            // Z was sent. Convert the requested Z into the altitude the configured anchor
            // expects instead, so basePoint places the opening in all three axes, the way
            // the AC29 PlacePolygonal branch already treats it.
            if (extrusionParameters.constraint == API_OpeningForcedHorizontal ||
                extrusionParameters.constraint == API_OpeningAligned) {
                const double bottomAboveStory = basePoint.z - GetZPos (element.header.floorInd, 0.0, stories);
                extrusionParameters.anchorAltitude =
                    bottomAboveStory + GetAnchorHeightOffset (extrusionParameters.anchor, extrusionParameters.height);
            }

            err = ACAPI_Element_Create (&element, nullptr);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to create opening."));
                continue;
            }
            elements.Push (CreateElementIdObjectState (element.header.guid));
#else
            ACAPI::Result<ACAPI::Element::OpeningDefault> openingDefault = ACAPI::Element::CreateOpeningDefault ();
            if (openingDefault.IsErr ()) {
                elements.Push (CreateErrorResponse (openingDefault.UnwrapErr ().kind, GS::UniString (openingDefault.UnwrapErr ().text.c_str ())));
                continue;
            }

            double width = 0.0;
            double height = 0.0;
            data.Get ("width", width);
            data.Get ("height", height);
            GS::Array<Point2D> polygonCorners { {0, 0}, {width, 0}, {width, height}, {0, height} };
            Geometry::Polygon2D polygon = Geometry::Polygon2D::Create (polygonCorners, 0 /*Geometry::PolyCreateFlags*/).PopLargest ();

            // On AC29 PlacePolygonal hangs the base polygon BELOW the point it is given, so the
            // point ends up on the opening's top edge rather than its bottom one - measured on
            // AC29, the created opening's sill came back at exactly basePoint.z - height for
            // every height tried (0.5, 0.8, 1.0, 1.5, 2.0, 2.5). Raising the placement point by
            // the height puts the bottom edge on the requested Z, which is what basePoint means
            // in every other creation command and what the pre-AC29 branch now produces (#533).
            //
            // The correction is applied to the point rather than to the polygon because the
            // polygon's own offset is ignored: building the corners over -height..0 instead of
            // 0..height changed nothing at all, so PlacePolygonal evidently normalizes the
            // polygon and keeps only its extents.
            //
            // AC30 no longer needs it: there PlacePolygonal already puts the sill on the given
            // Z, so the raised point lifted every opening by its own height - measured on AC30
            // with collision probes, basePoint.z 2.0 / height 1.0 came back at 3.0..4.0 and
            // basePoint.z 1.0 / height 0.6 at 1.6..2.2 (#848). So the correction is AC29 only.
            API_Coord3D placementPoint = basePoint;
#ifndef ServerMainVers_3000
            placementPoint.z += height;
#endif

            ACAPI::UniqueID parentElemId (APIGuid2GSGuid (GetGuidFromObjectState (*data.Get ("ownerElementId"))), ACAPI_GetToken ());
            ACAPI::Result<ACAPI::UniqueID> resultId = openingDefault->PlacePolygonal (parentElemId, placementPoint, polygon);
            if (resultId.IsErr ()) {
                elements.Push (CreateErrorResponse (resultId.UnwrapErr ().kind, GS::UniString (resultId.UnwrapErr ().text.c_str())));
                continue;
            }
            elements.Push (CreateElementIdObjectState (GSGuid2APIGuid (resultId.Unwrap ().GetGuid ())));
#endif
        }
    });
}

CreateMorphsCommand::CreateMorphsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateMorphsCommand::GetName () const
{
    return "CreateMorphs";
}

GS::Optional<GS::UniString> CreateMorphsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "morphsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "basePoint": { "$ref": "#/Coordinate3D" },
                        "size": {
                            "$ref": "#/Dimensions3D",
                            "description": "Builds a simple axis-aligned box of this size. Mutually exclusive with `body` - give exactly one of the two."
                        },
                        "body": {
                            "$ref": "#/MorphBody",
                            "description": "Builds arbitrary geometry instead of a simple box. Mutually exclusive with `size` - give exactly one of the two."
                        },
                        "buildingMaterialId": { "$ref": "#/AttributeId" },
                        "xAxis": { "$ref": "#/Coordinate3D" },
                        "yAxis": { "$ref": "#/Coordinate3D" },
                        "zAxis": { "$ref": "#/Coordinate3D" },
                        "surfaceId": { "$ref": "#/AttributeId" },
                        "topExpansion": { "type": "number", "minimum": 0.0, "description": "Only used with `size` (box) morphs. Expands the top rectangle outwards on all four sides by this amount, creating a frustum (e.g. sloped excavation shape). 0 creates a cuboid." },
                        "castShadow": { "type": "boolean" },
                        "receiveShadow": { "type": "boolean" },
                        "isAutoOnStoryVisibility": { "type": "boolean" },
                        "showContour": { "$ref": "#/StoryVisibility" },
                        "showFill": { "$ref": "#/StoryVisibility" },
                        "linkToSettings": {
                            "$ref": "#/LinkToSettings"
                        },
                        "displayOption": {
                            "$ref": "#/DisplayOption"
                        },
                        "viewDepthLimitation": {
                            "$ref": "#/ViewDepthLimitation"
                        },
                        "cutFillPen": { "type": "integer" },
                        "cutFillBackgroundPen": { "type": "integer" },
                        "cutLineType": { "$ref": "#/AttributeId" },
                        "cutLinePen": { "type": "integer" },
                        "uncutLineType": { "$ref": "#/AttributeId" },
                        "uncutLinePen": { "type": "integer" },
                        "overheadLineType": { "$ref": "#/AttributeId" },
                        "overheadLinePen": { "type": "integer" },
                        "useCoverFillType": { "type": "boolean" },
                        "outlineContourDisplay": { "type": "boolean" },
                        "coverFillType": { "$ref": "#/AttributeId" },
                        "coverFillPen": { "type": "integer" },
                        "coverFillBGPen": { "type": "integer" },
                        "use3DHatching": { "type": "boolean" },
                        "coverFillOrientation": {
                            "$ref": "#/CoverFillOrientation"
                        },
                        "useDistortedCoverFill": { "type": "boolean" },
                        "textureProjectionType": {
                            "$ref": "#/TextureProjectionType"
                        },
                        "textureProjectionCoords": {
                            "type": "array",
                            "items": { "$ref": "#/Coordinate3D" },
                            "minItems": 4,
                            "maxItems": 4
                        },
                        "level": { "type": "number" },
                        "floorIndex": { "type": "integer", "description": "Optional floor index. If omitted, derived from the basePoint's z value." }
                    },
                    "additionalProperties": false,
                    "required": ["basePoint"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["morphsData"]
    })";
}

GS::Optional<GS::UniString> CreateMorphsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::ObjectState CreateMorphsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> morphsData;
    auto error = GetElementArray (parameters, "morphsData", morphsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    const Stories stories = GetStories ();

    return ExecuteCreateWithElements ("Create Morphs", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : morphsData) {
            API_Element element = {};
            #ifdef ServerMainVers_2600
            element.header.type = API_MorphID;
            #else
            element.header.typeID = API_MorphID;
            #endif
            GSErrCode err = ACAPI_Element_GetDefaults (&element, nullptr);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare morph defaults."));
                continue;
            }

            if (data.Get ("basePoint") == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Missing required 'basePoint' field."));
                continue;
            }
            const GS::ObjectState* sizeOS = data.Get ("size");
            const GS::ObjectState* bodyOS = data.Get ("body");
            if ((sizeOS == nullptr) == (bodyOS == nullptr)) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Give exactly one of 'size' (a simple box) or 'body' (arbitrary geometry)."));
                continue;
            }
            const API_Coord3D basePoint = Get3DCoordinateFromObjectState (*data.Get ("basePoint"));

            // GetDefaults leaves floorInd at whatever story is currently active in the UI,
            // regardless of basePoint's z - a morph built far above/below that story's own
            // elevation would get correctly placed in absolute 3D space (tmx below stays absolute)
            // but assigned to the wrong story for floor-plan/story-based queries. Only floorInd is
            // derived here; tmx[11] intentionally stays basePoint.z (absolute), matching how the
            // rest of this command already places the morph in world space.
            element.header.floorInd = ResolveFloorIndexAndOffset (data, "floorIndex", basePoint.z, stories).first;

            auto buildingMaterialId = GetOptionalObjectState (data, "buildingMaterialId");

            if (buildingMaterialId.HasValue ()) {
                API_AttributeIndex buildingMaterialIndex = APIInvalidAttributeIndex;
                if (!ResolveAttributeIndex (buildingMaterialId.Get (), API_BuildingMaterialID, buildingMaterialIndex)) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, "Invalid morph building material."));
                    continue;
                }
                element.morph.buildingMaterial = buildingMaterialIndex;
            }

            double* tmx = element.morph.tranmat.tmx;
            tmx[0] = 1.0;  tmx[4] = 0.0;  tmx[8] = 0.0;
            tmx[1] = 0.0;  tmx[5] = 1.0;  tmx[9] = 0.0;
            tmx[2] = 0.0;  tmx[6] = 0.0;  tmx[10] = 1.0;
            tmx[3] = basePoint.x;
            tmx[7] = basePoint.y;
            tmx[11] = basePoint.z;

            {
                int appliedCount = 0;
                GS::UniString cosmeticError;
                if (!ApplyMorphCosmeticDetails (data, element, nullptr, appliedCount, cosmeticError)) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, cosmeticError));
                    continue;
                }
            }

            // ApplyMorphCosmeticDetails has put surfaceId into element.morph.material; the faces
            // of a box morph get the same surface.
            API_AttributeIndex surfaceIndex = APIInvalidAttributeIndex;
#ifdef ServerMainVers_2700
            if (element.morph.material.hasValue) {
                surfaceIndex = element.morph.material.value;
            }
#else
            if (element.morph.material.overridden) {
                surfaceIndex = element.morph.material.attributeIndex;
            }
#endif

            // The schema keeps it non-negative.
            double topExpansion = 0.0;
            data.Get ("topExpansion", topExpansion);

            API_ElementMemo memo = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
            });
            GS::Optional<API_MorphEdgeTypeID> requestedEdgeType;

            if (sizeOS != nullptr) {
                const API_Coord3D size = Get3DCoordinateFromObjectState (*sizeOS);
                if (size.x <= 0.0 || size.y <= 0.0 || size.z <= 0.0) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, "Morph 'size' values must be positive."));
                    continue;
                }
                if (!BuildCuboidMorphMemo (size.x, size.y, size.z, element.morph.buildingMaterial, memo, topExpansion, surfaceIndex)) {
                    elements.Push (CreateErrorResponse (APIERR_GENERAL, "Failed to build morph body."));
                    continue;
                }
            } else {
                GS::UniString bodyError;
                if (!BuildMorphBodyFromGeometry (*bodyOS, memo, bodyError)) {
                    elements.Push (CreateErrorResponse (APIERR_GENERAL, bodyError));
                    continue;
                }
                GS::UniString bodyType;
                if (bodyOS->Get ("bodyType", bodyType) && bodyType == "Surface") {
                    element.morph.bodyType = APIMorphBodyType_SurfaceBody;
                } else {
                    element.morph.bodyType = APIMorphBodyType_SolidBody;
                }
                GS::UniString edgeDefault;
                if (bodyOS->Get ("edgeDefault", edgeDefault)) {
                    element.morph.edgeType = MorphEdgeTypeFromString (edgeDefault);
                    requestedEdgeType = element.morph.edgeType;
                }
            }

            err = ACAPI_Element_Create (&element, &memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to create morph."));
                continue;
            }

            // ACAPI_Element_Create discards element.morph.edgeType (see ApplyMorphEdgeType);
            // on AC29+ this applies the requested edgeDefault to the created element.
            if (requestedEdgeType.HasValue ()) {
                err = ApplyMorphEdgeType (element.header.guid, requestedEdgeType.Get ());
                if (err != NoError) {
                    elements.Push (CreateErrorResponse (err, "Morph created, but failed to set its edge type."));
                    continue;
                }
            }

            // element.morph.material (the default-surface override, "surfaceId" on this command)
            // is confirmed live to be silently ignored by ACAPI_Element_Create - the exact same
            // value only takes effect through a follow-up ACAPI_Element_Change. Not a version-
            // specific issue (reproduced identically on AC27 and AC29): unlike every other
            // ApplyMorphCosmeticDetails field (which DOES take effect via Create), this one field
            // needs this extra step, done transparently here so CreateMorphs' own "surfaceId"
            // input behaves as documented.
            if (GetOptionalObjectState (data, "surfaceId").HasValue ()) {
                API_Element materialMask = {};
                ACAPI_ELEMENT_MASK_CLEAR (materialMask);
                ACAPI_ELEMENT_MASK_SET (materialMask, API_MorphType, material);
                ACAPI_Element_Change (&element, &materialMask, nullptr, 0, true);
            }

            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

CreateRoofsCommand::CreateRoofsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateRoofsCommand::GetName () const
{
    return "CreateRoofs";
}

GS::Optional<GS::UniString> CreateRoofsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "roofsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "level": { "type": "number" },
                        "floorIndex": { "type": "integer", "description": "Optional floor index. If omitted, derived from level." },
                        "thickness": {
                            "type": "number",
                            "exclusiveMinimum": 0.0,
                            "description": "Only takes effect on a Basic (homogeneous) roof - a Composite roof takes its thickness from the composite attribute. Without structureType the new roof keeps the structure of the roof tool default (or the favorite), which may be a composite; send structureType 'Basic' for the thickness to apply."
                        },
                        "polygonCoordinates": {
                            "type": "array",
                            "items": { "$ref": "#/Coordinate2D" },
                            "minItems": 3
                        },
                        "polygonArcs": {
                            "type": "array",
                            "items": { "$ref": "#/PolyArc" }
                        },
                        "holes": { "$ref": "#/Holes2D" },
                        "pivotLine": {
                            "$ref": "#/RoofPivotLine",
                            "description": "If given, creates a single-plane roof instead of a multi-plane roof, tilted along this pivot line."
                        },
                        "angle": {
                            "type": "number",
                            "description": "Slope angle of the single-plane roof in radians. Only valid together with 'pivotLine'.",
                            "exclusiveMinimum": 0.0
                        },
                        "eavesOverhang": { "type": "number" },
                        "levels": {
                            "type": "array",
                            "minItems": 1,
                            "maxItems": 16,
                            "items": {
                                "$ref": "#/RoofLevel"
                            }
                        },
                        "structureType": {
                            "$ref": "#/RoofStructureType"
                        },
                        "buildingMaterialId": { "$ref": "#/AttributeId" },
                        "compositeId": { "$ref": "#/AttributeId" }
                    },
                    "additionalProperties": false,
                    "required": ["level", "polygonCoordinates"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["roofsData"]
    })";
}

GS::Optional<GS::UniString> CreateRoofsCommand::GetRawResponseSchema () const
{
    return CreateMorphsCommand ().GetRawResponseSchema ();
}

GS::ObjectState CreateRoofsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> roofsData;
    auto error = GetElementArray (parameters, "roofsData", roofsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    const Stories stories = GetStories ();

    return ExecuteCreateWithElements ("Create Roofs", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : roofsData) {
            API_Element element = {};
            #ifdef ServerMainVers_2600
            element.header.type = API_RoofID;
            #else
            element.header.typeID = API_RoofID;
            #endif
            GS::ObjectState pivotLine;
            const bool isSinglePlane = data.Get ("pivotLine", pivotLine);
            element.roof.roofClass = isSinglePlane ? API_PlaneRoofID : API_PolyRoofID;
            GSErrCode err = ACAPI_Element_GetDefaults (&element, nullptr);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare roof defaults."));
                continue;
            }

            GS::Array<GS::ObjectState> roofLevels;
            if (isSinglePlane && (data.Get ("levels", roofLevels) || GetOptionalDouble (data, "eavesOverhang").HasValue ())) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "'levels' and 'eavesOverhang' are only valid for multi-plane roofs (omit 'pivotLine' to create one)."));
                continue;
            }
            if (!isSinglePlane && GetOptionalDouble (data, "angle").HasValue ()) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "'angle' is only valid for single-plane roofs (add 'pivotLine' to create one)."));
                continue;
            }

            bool changed = false;
            {
                auto error = ApplyRoofStructure (element, nullptr, data, changed);
                if (error.HasValue ()) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, error.Get ()));
                    continue;
                }
            }
            {
                auto error = ApplyRoofDetails (element, nullptr, data, stories, changed);
                if (error.HasValue ()) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, error.Get ()));
                    continue;
                }
            }

            GS::Array<GS::ObjectState> polygonOutline;
            GS::Array<GS::ObjectState> polygonArcs;
            GS::Array<GS::ObjectState> holes;
            data.Get ("polygonCoordinates", polygonOutline);
            data.Get ("polygonArcs", polygonArcs);
            data.Get ("holes", holes);

            API_ElementMemo memo = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
            });
            {
                auto error = isSinglePlane
                    ? BuildPlaneRoofMemoFromGeometry (element, memo, polygonOutline, polygonArcs, holes)
                    : BuildRoofMemoFromGeometry (element, memo, polygonOutline, polygonArcs, holes);
                if (error.HasValue ()) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, error.Get ()));
                    continue;
                }
            }

            if (isSinglePlane) {
                GS::ObjectState begCoordinate;
                GS::ObjectState endCoordinate;
                if (!pivotLine.Get ("begCoordinate", begCoordinate) || !pivotLine.Get ("endCoordinate", endCoordinate)) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, "'pivotLine' must contain 'begCoordinate' and 'endCoordinate'."));
                    continue;
                }
                if (IsSame2DCoordinate (begCoordinate, endCoordinate)) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, "Zero-length pivot line: 'begCoordinate' and 'endCoordinate' are identical."));
                    continue;
                }
                element.roof.u.planeRoof.baseLine.c1 = Get2DCoordinateFromObjectState (begCoordinate);
                element.roof.u.planeRoof.baseLine.c2 = Get2DCoordinateFromObjectState (endCoordinate);
                element.roof.u.planeRoof.posSign = true;
                auto angle = GetOptionalDouble (data, "angle");
                if (angle.HasValue ()) {
                    element.roof.u.planeRoof.angle = angle.Get ();
                }
            }

            err = ACAPI_Element_Create (&element, &memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to create roof."));
                continue;
            }

            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

CreateAssociativeDimensionsCommand::CreateAssociativeDimensionsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateAssociativeDimensionsCommand::GetName () const
{
    return "CreateAssociativeDimensions";
}

GS::Optional<GS::UniString> CreateAssociativeDimensionsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "dimensionsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "referencePoint": { "$ref": "#/Coordinate2D" },
                        "direction": { "$ref": "#/Coordinate2D" },
                        "floorIndex": { "type": "number" },
                        "witnessPoints": {
                            "type": "array",
                            "items": {
                                "$ref": "#/AssociativeWitnessPoint"
                            },
                            "minItems": 2
                        }
                    },
                    "additionalProperties": false,
                    "required": ["referencePoint", "direction", "witnessPoints"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["dimensionsData"]
    })";
}

GS::Optional<GS::UniString> CreateAssociativeDimensionsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::ObjectState CreateAssociativeDimensionsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> dimensionsData;
    auto error = GetElementArray (parameters, "dimensionsData", dimensionsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteCreateWithElements ("Create Associative Dimensions", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : dimensionsData) {
            GS::Array<GS::ObjectState> witnessPointsData;
            {
                auto error = GetElementArray (data, "witnessPoints", witnessPointsData);
                if (error.HasValue ()) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, error.Get ()));
                    continue;
                }
            }

            if (data.Get ("direction") == nullptr || data.Get ("referencePoint") == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Missing required 'direction' or 'referencePoint' field."));
                continue;
            }
            const API_Coord directionCoord = Get2DCoordinateFromObjectState (*data.Get ("direction"));
            if (directionCoord.x == 0.0 && directionCoord.y == 0.0) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Dimension direction must be non-zero."));
                continue;
            }

            GS::Array<AssociativeDimensionPoint> witnessPoints;
            bool invalidWitnessPoint = false;
            for (const auto& witnessPointData : witnessPointsData) {
                AssociativeDimensionPoint witnessPoint;
                auto error = ParseAssociativeDimensionPoint (witnessPointData, witnessPoint);
                if (error.HasValue ()) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, error.Get ()));
                    invalidWitnessPoint = true;
                    break;
                }
                witnessPoints.Push (witnessPoint);
            }
            if (invalidWitnessPoint) {
                continue;
            }

            API_Element element = {};
            API_ElementMemo memo = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
            });

            #ifdef ServerMainVers_2600
            element.header.type = API_DimensionID;
            #else
            element.header.typeID = API_DimensionID;
            #endif
            GSErrCode err = ACAPI_Element_GetDefaults (&element, &memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare associative dimension defaults."));
                continue;
            }

            TryApplyDimensionFloorIndex (witnessPoints, GetOptionalDouble (data, "floorIndex"), element);
            FillDimensionDefaults (
                element,
                Get2DCoordinateFromObjectState (*data.Get ("referencePoint")),
                {directionCoord.x, directionCoord.y}
            );

            auto error = PopulateAssociativeDimensionMemo (witnessPoints, element, memo);
            if (error.HasValue ()) {
                elements.Push (CreateErrorResponse (APIERR_MEMFULL, error.Get ()));
                continue;
            }

            err = ACAPI_Element_Create (&element, &memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to create associative dimension."));
                continue;
            }

            // With a section/elevation window active, ACAPI_Element_Create can report success
            // and hand back a GUID although no dimension was created in any database (#510).
            // Verify the element really exists before reporting it to the caller.
            API_Element createdElement = {};
            createdElement.header.guid = element.header.guid;
            if (ACAPI_Element_Get (&createdElement) != NoError) {
                elements.Push (CreateErrorResponse (APIERR_GENERAL, "The dimension was not created (is a section or elevation window active? Activate a floor plan window and retry)."));
                continue;
            }

            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

CreateAssociativeDimensionsOnSectionCommand::CreateAssociativeDimensionsOnSectionCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateAssociativeDimensionsOnSectionCommand::GetName () const
{
    return "CreateAssociativeDimensionsOnSection";
}

GS::Optional<GS::UniString> CreateAssociativeDimensionsOnSectionCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "dimensionsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "sectionElementId": {
                            "$ref": "#/ElementId",
                            "description": "The identifier of a single section element. Only one of sectionElementId and sectionElementIds can be given."
                        },
                        "sectionElementIds": {
                            "type": "array",
                            "items": { "$ref": "#/ElementId" },
                            "minItems": 1,
                            "description": "A list of section elements whose preset points are merged into one continuous dimension chain. Only one of sectionElementId and sectionElementIds can be given."
                        },
                        "referencePoint": { "$ref": "#/Coordinate2D" },
                        "preset": {
                            "type": "string",
                            "enum": [
                                "WallCompositeFaces",
                                "WallSkinBorders",
                                "SlabCompositeFaces",
                                "SlabSkinBorders",
                                "BeamOrColumnRefLineEndPoints",
                                "BeamOrColumnBoundingBoxCorners",
                                "DoorWindowWallHoleCorners",
                                "DoorWindowModelHotspots"
                            ]
                        },
                        "direction": { "$ref": "#/Coordinate2D" },
                        "skinBorderIndices": {
                            "type": "array",
                            "items": { "type": "integer" },
                            "minItems": 1
                        },
                        "beginPlane": { "type": "boolean" },
                        "totalSizePlane": { "type": "boolean" },
                        "placeOnTop": { "type": "boolean" }
                    },
                    "additionalProperties": false,
                    "required": ["referencePoint", "preset"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["dimensionsData"]
    })";
}

GS::Optional<GS::UniString> CreateAssociativeDimensionsOnSectionCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::ObjectState CreateAssociativeDimensionsOnSectionCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> dimensionsData;
    auto error = GetElementArray (parameters, "dimensionsData", dimensionsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteCreateWithElements ("Create Associative Dimensions On Section", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : dimensionsData) {
            GS::Array<AssociativeDimensionPoint> witnessPoints;
            API_Vector defaultDirection = {1.0, 0.0};
            {
                auto error = BuildSectionAssociativeDimensionPoints (data, witnessPoints, defaultDirection);
                if (error.HasValue ()) {
                    elements.Push (CreateErrorResponse (APIERR_BADPARS, error.Get ()));
                    continue;
                }
            }

            API_Coord directionCoord = {defaultDirection.x, defaultDirection.y};
            auto overrideDirection = GetOptionalCoordinate2D (data, "direction");
            if (overrideDirection.HasValue ()) {
                directionCoord = overrideDirection.Get ();
            }
            if (directionCoord.x == 0.0 && directionCoord.y == 0.0) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Dimension direction must be non-zero."));
                continue;
            }

            API_Element element = {};
            API_ElementMemo memo = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
            });

            #ifdef ServerMainVers_2600
            element.header.type = API_DimensionID;
            #else
            element.header.typeID = API_DimensionID;
            #endif
            GSErrCode err = ACAPI_Element_GetDefaults (&element, &memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare section associative dimension defaults."));
                continue;
            }

            if (data.Get ("referencePoint") == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Missing required 'referencePoint' field."));
                continue;
            }
            FillDimensionDefaults (
                element,
                Get2DCoordinateFromObjectState (*data.Get ("referencePoint")),
                {directionCoord.x, directionCoord.y}
            );

            auto error = PopulateAssociativeDimensionMemo (witnessPoints, element, memo);

            if (error.HasValue ()) {
                elements.Push (CreateErrorResponse (APIERR_MEMFULL, error.Get ()));
                continue;
            }

            err = ACAPI_Element_Create (&element, &memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to create associative section dimension."));
                continue;
            }

            // Same ghost-guid failure mode as CreateAssociativeDimensions (#510), reported for
            // interior elevation sub-views in #567: the create reports success and hands back a
            // GUID although no dimension was created in any database. Verify before reporting
            // the id, so the caller gets an error instead of an id that resolves to nothing.
            API_Element createdElement = {};
            createdElement.header.guid = element.header.guid;
            if (ACAPI_Element_Get (&createdElement) != NoError) {
                elements.Push (CreateErrorResponse (APIERR_GENERAL, "The section associative dimension was not created: Archicad reported success but no such element exists."));
                continue;
            }

            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

CreateWallThicknessDimensionsCommand::CreateWallThicknessDimensionsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateWallThicknessDimensionsCommand::GetName () const
{
    return "CreateWallThicknessDimensions";
}

GS::Optional<GS::UniString> CreateWallThicknessDimensionsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "dimensionsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "wallId": { "$ref": "#/ElementId" },
                        "referencePoint": { "$ref": "#/Coordinate2D" },
                        "direction": { "$ref": "#/Coordinate2D" }
                    },
                    "additionalProperties": false,
                    "required": ["wallId", "referencePoint", "direction"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["dimensionsData"]
    })";
}

GS::Optional<GS::UniString> CreateWallThicknessDimensionsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::ObjectState CreateWallThicknessDimensionsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> dimensionsData;
    auto error = GetElementArray (parameters, "dimensionsData", dimensionsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteCreateWithElements ("Create Wall Thickness Dimensions", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : dimensionsData) {
            if (data.Get ("wallId") == nullptr || data.Get ("direction") == nullptr || data.Get ("referencePoint") == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Missing required 'wallId', 'direction', or 'referencePoint' field."));
                continue;
            }
            API_Element wall = {};
            wall.header.guid = GetGuidFromObjectState (*data.Get ("wallId"));
            GSErrCode err = ACAPI_Element_Get (&wall);
            if (err != NoError || GetElemTypeId (wall.header) != API_WallID) {
                elements.Push (CreateErrorResponse (APIERR_BADID, "Failed to load wall for associative dimension."));
                continue;
            }

            const API_Coord directionCoord = Get2DCoordinateFromObjectState (*data.Get ("direction"));
            if (directionCoord.x == 0.0 && directionCoord.y == 0.0) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Dimension direction must be non-zero."));
                continue;
            }

            API_Element element = {};
            API_ElementMemo memo = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
            });

            #ifdef ServerMainVers_2600
            element.header.type = API_DimensionID;
            #else
            element.header.typeID = API_DimensionID;
            #endif
            err = ACAPI_Element_GetDefaults (&element, &memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare dimension defaults."));
                continue;
            }

            element.header.floorInd = wall.header.floorInd;
            element.dimension.dimAppear = APIApp_Normal;
            element.dimension.textPos = APIPos_Above;
            element.dimension.textWay = APIDir_Parallel;
            element.dimension.defStaticDim = false;
            element.dimension.usedIn3D = false;
            element.dimension.horizontalText = false;
            element.dimension.refC = Get2DCoordinateFromObjectState (*data.Get ("referencePoint"));
            element.dimension.direction = {directionCoord.x, directionCoord.y};
            element.dimension.nDimElem = 2;

            memo.dimElems = reinterpret_cast<API_DimElem**> (BMhAllClear (element.dimension.nDimElem * sizeof (API_DimElem)));
            if (memo.dimElems == nullptr || *memo.dimElems == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_MEMFULL, "Failed to allocate dimension witness data."));
                continue;
            }

            const Int32 wallInIndices[2] = {11, 21};
            for (Int32 dimElemIndex = 0; dimElemIndex < element.dimension.nDimElem; ++dimElemIndex) {
                API_DimElem& dimElem = (*memo.dimElems)[dimElemIndex];
#ifdef ServerMainVers_2600
                dimElem.base.base.type = API_ElemType (API_WallID);
#else
                dimElem.base.base.typeID = API_WallID;
#endif
                dimElem.base.base.guid = wall.header.guid;
                dimElem.base.base.line = true;
                dimElem.base.base.inIndex = wallInIndices[dimElemIndex];
                dimElem.base.base.special = 0;
                dimElem.base.base.node_id = 0;
                dimElem.base.base.node_status = 0;
                dimElem.base.base.node_typ = 0;
                dimElem.note = element.dimension.defNote;
                dimElem.witnessVal = element.dimension.defWitnessVal;
                dimElem.witnessForm = element.dimension.defWitnessForm;
            }

            err = ACAPI_Element_Create (&element, &memo);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to create wall thickness dimension."));
                continue;
            }

            // Same ghost-guid failure mode as CreateAssociativeDimensions (#510): with a
            // section/elevation window active the create reports success although nothing
            // was created in any database. Verify before reporting the id.
            API_Element createdElement = {};
            createdElement.header.guid = element.header.guid;
            if (ACAPI_Element_Get (&createdElement) != NoError) {
                elements.Push (CreateErrorResponse (APIERR_GENERAL, "The dimension was not created (is a section or elevation window active? Activate a floor plan window and retry)."));
                continue;
            }

            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

ModifyWallsCommand::ModifyWallsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyWallsCommand::GetName () const
{
    return "ModifyWalls";
}

GS::Optional<GS::UniString> ModifyWallsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "wallsWithDetails": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "geometryType": { "$ref": "#/WallModificationGeometryType", "description": "Polygonal is not settable here; it is read-only via GetDetailsOfElements. This is unrelated to slantAlpha/slantBeta - see profileType for the cross section shape those depend on." },
                        "begCoordinate": { "$ref": "#/Coordinate2D" },
                        "endCoordinate": { "$ref": "#/Coordinate2D" },
                        "arcAngle": { "type": "number", "description": "Arc angle in radians; non-zero makes the wall curved (begCoordinate/endCoordinate are the chord endpoints)." },
                        "height": { "type": "number", "exclusiveMinimum": 0.0, "description": "Sets relativeTopStory to 0 (explicit height). Do not combine with relativeTopStory in the same call - whichever is applied last wins, and Archicad recomputes the actual height from the story elevations once relativeTopStory is non-zero." },
                        "thickness": {
                            "type": "number",
                            "exclusiveMinimum": 0.0,
                            "description": "Only takes effect on a Basic (homogeneous) wall - a Composite or Profile wall takes its thickness from the composite or profile attribute. Send structureType 'Basic' in the same call to switch such a wall first."
                        },
                        "bottomOffset": { "type": "number" },
                        "offset": { "type": "number" },
                        "structureType": {
                            "$ref": "#/WallStructureType"
                        },
                        "buildingMaterialId": { "$ref": "#/AttributeId" },
                        "compositeId": { "$ref": "#/AttributeId" },
                        "profileId": { "$ref": "#/AttributeId" },
                        "referenceLineLocation": {
                            "$ref": "#/WallReferenceLineLocation"
                        },
                        "profileType": { "$ref": "#/WallModificationProfileType", "description": "slantAlpha/slantBeta only have an effect once this is set to Slanted." },
                        "slantAlpha": { "type": "number", "description": "Only has an effect once profileType is set to Slanted or Trapez." },
                        "slantBeta": { "type": "number", "description": "Only has an effect once profileType is set to Slanted or Trapez." },
                        "topOffset": { "type": "number", "description": "Only has an effect when relativeTopStory is non-zero." },
                        "relativeTopStory": { "type": "number", "description": "Non-zero links the wall's top to another story instead of an explicit height - do not set together with 'height' in the same call, see the note on 'height' above." },
                        "zoneRel": {
                            "$ref": "#/WallZoneRelation"
                        },
                        "visibility": { "$ref": "#/StoryVisibility" },
                        "isAutoOnStoryVisibility": { "type": "boolean", "description": "When true (the default on a new wall), Archicad recomputes 'visibility' automatically from the wall's vertical extent and ignores any value set for it. Setting 'visibility' without also setting this field turns it off automatically." },
                        "referenceMaterial": { "$ref": "#/OverriddenMaterial" },
                        "oppositeMaterial": { "$ref": "#/OverriddenMaterial" },
                        "sideMaterial": { "$ref": "#/OverriddenMaterial" },
                        "cutFillPen": { "$ref": "#/OverriddenPen" },
                        "cutFillBackgroundPen": { "$ref": "#/OverriddenPen" },
                        "contourPen": {
                            "type": "integer",
                            "minimum": 1,
                            "description": "Pen of the wall's own contour/reference outline (API_WallType::contPen) - distinct from cutFillPen, which is the cut fill pattern's pen. Not inheritable/overridable like cutFillPen, it is the wall's own pen index directly, the same field regardless of structureType."
                        },
                        "contourPen3D": {
                            "type": "integer",
                            "minimum": 1,
                            "description": "Pen of the wall's contour in 3D views (API_WallType::contPen3D)."
                        },
                        "contourLineTypeId": {
                            "$ref": "#/AttributeId",
                            "description": "Line type of the wall's own contour (API_WallType::contLtype) - pairs with contourPen, which only sets the pen, not the line type."
                        },
                        "belowViewLineTypeId": {
                            "$ref": "#/AttributeId",
                            "description": "Line type used when \"OutLines Only\" is selected from the \"Floor Plan Display\" popup (API_WallType::belowViewLineType)."
                        },
                        "aboveViewLinePen": {
                            "type": "integer",
                            "minimum": 1,
                            "description": "Pen used when \"Overhead All\" is selected from the \"Floor Plan Display\" popup."
                        },
                        "aboveViewLineTypeId": {
                            "$ref": "#/AttributeId",
                            "description": "Line type used when \"Overhead All\" is selected from the \"Floor Plan Display\" popup - pairs with aboveViewLinePen."
                        },
                        "displayOption": {
                            "$ref": "#/DisplayOption"
                        },
                        "viewDepthLimitation": {
                            "$ref": "#/ViewDepthLimitation",
                            "description": "Only has an effect on a multi-story wall (relativeTopStory/topOffset making it span more than one story)."
                        },
                        "useCompositePriority": {
                            "type": "boolean",
                            "description": "When true, the Composite's own priority is used at junctions instead of connectionPriority."
                        },
                        "linkToSettings": {
                            "$ref": "#/LinkToSettings"
                        },
                        "inheritEndSurface": {
                            "type": "boolean",
                            "description": "The end surface of the wall is inherited from the adjoining wall."
                        },
                        "alignTexture": {
                            "type": "boolean",
                            "description": "Align texture mapping to the wall's edges."
                        },
                        "polyCanChange": {
                            "type": "boolean",
                            "description": "The polygonal wall's corners can be changed in case of L and T connections. Only meaningful for a Polygonal wall (geometryType)."
                        },
                        "materialsChained": {
                            "type": "boolean",
                            "description": "Whether the surface materials are chained."
                        },
                        "logHeight": {
                            "type": "number",
                            "description": "Height of the log for log walls. 0 means a normal (non-log) wall."
                        }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["wallsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyWallsCommand::GetRawResponseSchema () const
{
    return R"({"type":"object","properties":{"executionResults":{"$ref":"#/ExecutionResults"}},"additionalProperties":false,"required":["executionResults"]})";
}

GS::ObjectState ModifyWallsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    auto error = GetElementArray (parameters, "wallsWithDetails", items);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteModifyWithResults ("Modify Walls", [&](GS::Array<GS::ObjectState>& results) {
        for (const auto& item : items) {
            if (item.Get ("elementId") == nullptr) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Missing required 'elementId' field."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*item.Get ("elementId"));
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to load wall."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            bool changed = ApplyWallDetails (element, mask, item);
            auto error = ApplyWallStructure (element, &mask, item, changed);
            if (error.HasValue ()) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, error.Get ()));
                continue;
            }
            if (!changed) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "No wall fields to modify."));
                continue;
            }

            err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
            results.Push (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify wall."));
        }
    });
}

ModifyBeamsCommand::ModifyBeamsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyBeamsCommand::GetName () const
{
    return "ModifyBeams";
}

GS::Optional<GS::UniString> ModifyBeamsCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
        "type": "object",
        "properties": {
            "beamsWithDetails": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "floorIndex": { "type": "integer", "description": "Moves the beam to this home story; its level stays relative to the story." },
                        "begCoordinate": { "$ref": "#/Coordinate2D" },
                        "endCoordinate": { "$ref": "#/Coordinate2D" },
                        "level": { "type": "number" },
                        "offset": { "type": "number" },
                        "slantAngle": { "type": "number" },
                        "arcAngle": { "type": "number" },
                        "verticalCurveHeight": { "type": "number" },
                        "isSlanted": { "type": "boolean" },
                        "profileAngle": { "type": "number" },
                        "anchorPoint": { "$ref": "#/BeamAnchorPoint" },
                        "width": { "type": "number", "exclusiveMinimum": 0.0, "description": "Cross section width of the beam. Applied to all segments." },
                        "height": { "type": "number", "exclusiveMinimum": 0.0, "description": "Cross section height of the beam. Applied to all segments." },
                        "isWidthAndHeightLinked": { "type": "boolean", "description": "When true, Archicad keeps width and height equal and setting one changes the other - set to false first to give width/height independent values. Applied to all segments." },
                        "circleBased": { "type": "boolean", "description": "True for a round beam cross section, false for rectangular. Ignored once profileId switches the beam to a custom profile shape. Applied to all segments." },
                        "buildingMaterialId": { "$ref": "#/AttributeId", "description": "Cross section building material (round or rectangular, per circleBased). Applied to all segments." },
                        "profileId": { "$ref": "#/AttributeId", "description": "Switches the cross section to this custom extruded profile (circleBased becomes false). Applied to all segments." },
                        "holes": {
                            "type": "array",
                            "description": "Replaces all holes currently placed on the beam.",
                            "items": {
                                "$ref": "#/BeamHoleModification"
                            }
                        },)") + GS::UniString (BeamSettingsSchemaProperties) + R"(
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["beamsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyBeamsCommand::GetRawResponseSchema () const
{
    return ModifyWallsCommand ().GetRawResponseSchema ();
}

GS::ObjectState ModifyBeamsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    auto error = GetElementArray (parameters, "beamsWithDetails", items);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    bool elementLost = false;
    const GS::ObjectState response = ExecuteModifyWithResults ("Modify Beams", [&](GS::Array<GS::ObjectState>& results) {
        for (const auto& item : items) {
            if (item.Get ("elementId") == nullptr) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Missing required 'elementId' field."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*item.Get ("elementId"));
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to load beam."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            bool changed = ApplyBeamDetails (element, mask, item);
            GS::Optional<GS::UniString> settingsError = ApplyBeamSettings (element, mask, item, changed);
            if (settingsError.HasValue ()) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, settingsError.Get ()));
                continue;
            }
            Int32 floorIndex = 0;
            if (item.Get ("floorIndex", floorIndex)) {
                element.header.floorInd = static_cast<short> (floorIndex);
                ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, floorInd);
                changed = true;
            }
            const bool hasSectionFields = item.Contains ("width") || item.Contains ("height") || item.Contains ("isWidthAndHeightLinked") || item.Contains ("circleBased") || item.Contains ("buildingMaterialId") || item.Contains ("profileId");

            API_ElementMemo memo = {};
            const GS::OnExit cleanup ([&]() { ACAPI_DisposeElemMemoHdls (&memo); });
            UInt64 memoMask = 0;
            // Read first: ACAPI_Element_GetMemo resets the whole memo structure.
            if (HasBeamSegmentMemoFields (item)) {
                err = ACAPI_Element_GetMemo (element.header.guid, &memo, APIMemoMask_BeamSegment | APIMemoMask_AssemblySegmentCut | APIMemoMask_AssemblySegmentScheme);
                if (err != NoError) {
                    results.Push (CreateFailedExecutionResult (err, "Failed to read the beam segments."));
                    continue;
                }
                settingsError = ApplyBeamSegmentsToMemo (element, mask, memo, item);
                if (settingsError.HasValue ()) {
                    results.Push (CreateFailedExecutionResult (APIERR_BADPARS, settingsError.Get ()));
                    continue;
                }
                memoMask |= APIMemoMask_BeamSegment | APIMemoMask_AssemblySegmentCut | APIMemoMask_AssemblySegmentScheme;
            }
            if (item.Contains ("gables")) {
                // Measured on AC29: ACAPI_Element_Change fails with APIERR_GENERAL on gables that
                // ACAPI_Element_Create accepts, and the beam is gone afterwards.
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "ModifyBeams does not change 'gables': Archicad fails on it and deletes the beam. Give them to CreateBeams."));
                continue;
            }
            GS::Array<GS::ObjectState> holes;
            if (item.Get ("holes", holes)) {
                settingsError = BuildBeamHolesMemo (memo, holes);
                if (settingsError.HasValue ()) {
                    results.Push (CreateFailedExecutionResult (APIERR_MEMFULL, settingsError.Get ()));
                    continue;
                }
                memoMask |= APIMemoMask_BeamHole;
            }

            if (memoMask != 0) {
                err = ACAPI_Element_Change (&element, &mask, &memo, memoMask, true);
                if (err != NoError) {
                    if (IsElementLost (element.header.guid)) {
                        elementLost = true;
                        return;
                    }
                    results.Push (CreateFailedExecutionResult (err, "Failed to modify beam memo data (segments, cuts, schemes or holes)."));
                    continue;
                }
                if (hasSectionFields) {
                    bool sectionOk = ApplyBeamSectionToMemo (element.header.guid, item);
                    results.Push (sectionOk ? CreateSuccessfulExecutionResult (GetBeamSettingsWarnings (element.header.guid, item)) : CreateFailedExecutionResult (APIERR_GENERAL, "Failed to modify beam cross section."));
                    continue;
                }
                results.Push (CreateSuccessfulExecutionResult (GetBeamSettingsWarnings (element.header.guid, item)));
                continue;
            }

            if (!changed && !hasSectionFields) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "No beam fields to modify."));
                continue;
            }

            if (changed) {
                err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
                if (err != NoError) {
                    if (IsElementLost (element.header.guid)) {
                        elementLost = true;
                        return;
                    }
                    results.Push (CreateFailedExecutionResult (err, err == APIERR_HIDDENLAY ? "The beam is on a hidden layer: Archicad refuses every change of it until the layer is shown." : "Failed to modify beam."));
                    continue;
                }
            }

            if (hasSectionFields) {
                bool sectionOk = ApplyBeamSectionToMemo (element.header.guid, item);
                results.Push (sectionOk ? CreateSuccessfulExecutionResult (GetBeamSettingsWarnings (element.header.guid, item)) : CreateFailedExecutionResult (APIERR_GENERAL, "Failed to modify beam cross section."));
                continue;
            }

            results.Push (CreateSuccessfulExecutionResult (GetBeamSettingsWarnings (element.header.guid, item)));
        }
    }, &elementLost);
    if (elementLost) {
        return CreateErrorResponse (APIERR_GENERAL, "Archicad deleted a beam when its change failed, so the whole command was undone and nothing changed.");
    }
    return response;
}

ModifySlabsCommand::ModifySlabsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifySlabsCommand::GetName () const
{
    return "ModifySlabs";
}

GS::Optional<GS::UniString> ModifySlabsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "slabsWithDetails": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "zCoordinate": { "type": "number" },
                        "thickness": {
                            "type": "number",
                            "exclusiveMinimum": 0.0,
                            "description": "Only takes effect on a Basic (homogeneous) slab - a Composite slab takes its thickness from the composite attribute. Send structureType 'Basic' in the same call to switch a composite slab first."
                        },
                        "structureType": {
                            "$ref": "#/SlabStructureType"
                        },
                        "buildingMaterialId": { "$ref": "#/AttributeId" },
                        "compositeId": { "$ref": "#/AttributeId" },
                        "referencePlaneLocation": {
                            "$ref": "#/SlabReferencePlaneLocation"
                        },
                        "polygonOutline": {
                            "type": "array",
                            "items": { "$ref": "#/Coordinate2D" },
                            "minItems": 3,
                            "description": "Replaces the slab's entire polygon, including its holes - resend the holes field too to keep them, otherwise they are removed."
                        },
                        "polygonArcs": {
                            "type": "array",
                            "items": { "$ref": "#/PolyArc" }
                        },
                        "holes": {
                            "$ref": "#/Holes2D",
                            "description": "Can be given on its own, without polygonOutline, to add/remove/clear holes in place (an empty array clears all holes) - the slab's current outline is reused unchanged."
                        },
                        "topMaterial": { "$ref": "#/OverriddenMaterial" },
                        "sideMaterial": { "$ref": "#/OverriddenMaterial" },
                        "bottomMaterial": { "$ref": "#/OverriddenMaterial" },
                        "cutFillPen": { "$ref": "#/OverriddenPen" },
                        "cutFillBackgroundPen": { "$ref": "#/OverriddenPen" },
                        "floorFill": { "$ref": "#/FloorFill" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["slabsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifySlabsCommand::GetRawResponseSchema () const
{
    return ModifyWallsCommand ().GetRawResponseSchema ();
}

GS::ObjectState ModifySlabsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    auto error = GetElementArray (parameters, "slabsWithDetails", items);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    const Stories stories = GetStories ();

    return ExecuteModifyWithResults ("Modify Slabs", [&](GS::Array<GS::ObjectState>& results) {
        for (const auto& item : items) {
            if (item.Get ("elementId") == nullptr) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Missing required 'elementId' field."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*item.Get ("elementId"));
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to load slab."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            bool changed = ApplySlabDetails (element, mask, item, stories);
            auto error = ApplySlabStructure (element, &mask, item, changed);
            if (error.HasValue ()) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, error.Get ()));
                continue;
            }

            GS::Array<GS::ObjectState> polygonOutline;
            const bool hasNewOutline = item.Get ("polygonOutline", polygonOutline);
            GS::Array<GS::ObjectState> holes;
            const bool hasHolesField = item.Get ("holes", holes);
            if (hasNewOutline || hasHolesField) {
                // holes can be given on its own (no polygonOutline) to add/remove/clear holes
                // in place - including an explicit empty array to clear all holes - without
                // forcing the caller to resend the (possibly large) outline unchanged. Previously
                // this whole branch was gated on polygonOutline alone, so a holes-only request
                // fell through to "No slab fields to modify." below (issue #452).
                GS::Array<GS::ObjectState> polygonArcs;
                if (hasNewOutline) {
                    if (polygonOutline.GetSize () < 3) {
                        results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "'polygonOutline' must contain at least 3 coordinates."));
                        continue;
                    }
                    item.Get ("polygonArcs", polygonArcs);
                } else {
                    GS::ObjectState currentGeometry;
                    AddPolygonWithHolesFromMemoCoords (element.header.guid, currentGeometry, "polygonOutline", "polygonArcs", "holes", "polygonOutline", "polygonArcs");
                    currentGeometry.Get ("polygonOutline", polygonOutline);
                    currentGeometry.Get ("polygonArcs", polygonArcs);
                }

                API_ElementMemo memo = {};
                const GS::OnExit cleanup ([&]() {
                    ACAPI_DisposeElemMemoHdls (&memo);
                });
                ACAPI_Element_GetMemo (element.header.guid, &memo);

                auto error = ApplySlabPolygonChange (memo, element.slab.sideMat, polygonOutline, polygonArcs, holes);
                if (error.HasValue ()) {
                    results.Push (CreateFailedExecutionResult (APIERR_BADPARS, error.Get ()));
                    continue;
                }

                // Non-geometry field changes (thickness/level/etc, accumulated into mask above)
                // are applied first via ACAPI_Element_Change; the polygon itself goes through
                // ACAPI_Element_ChangeMemo, matching the DevKit's own reference example
                // (ApplySlabPolygonChange mutates the memo via Graphisoft's polygon-editing
                // primitives, not a from-scratch replacement, so element.slab.poly's counts are
                // deliberately not touched here).
                if (changed) {
                    err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
                    if (err != NoError) {
                        results.Push (CreateFailedExecutionResult (err, "Failed to modify slab."));
                        continue;
                    }
                }

                API_Guid slabGuid = element.header.guid;
                err = ACAPI_Element_ChangeMemo (slabGuid, APIMemoMask_Polygon | APIMemoMask_SideMaterials | APIMemoMask_EdgeTrims, &memo);
                results.Push (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify slab geometry."));
                continue;
            }

            if (!changed) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "No slab fields to modify."));
                continue;
            }

            err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
            results.Push (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify slab."));
        }
    });
}

ModifyRoofsCommand::ModifyRoofsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyRoofsCommand::GetName () const
{
    return "ModifyRoofs";
}

GS::Optional<GS::UniString> ModifyRoofsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "roofsWithDetails": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "level": { "type": "number" },
                        "thickness": {
                            "type": "number",
                            "exclusiveMinimum": 0.0,
                            "description": "Only takes effect on a Basic (homogeneous) roof - a Composite roof takes its thickness from the composite attribute. Send structureType 'Basic' in the same call to switch a composite roof first."
                        },
                        "eavesOverhang": { "type": "number" },
                        "levels": {
                            "type": "array",
                            "minItems": 1,
                            "maxItems": 16,
                            "items": {
                                "$ref": "#/RoofLevel"
                            }
                        },
                        "structureType": {
                            "$ref": "#/RoofStructureType"
                        },
                        "buildingMaterialId": { "$ref": "#/AttributeId" },
                        "compositeId": { "$ref": "#/AttributeId" },
                        "polygonOutline": {
                            "type": "array",
                            "items": { "$ref": "#/Coordinate2D" },
                            "minItems": 3
                        },
                        "polygonArcs": {
                            "type": "array",
                            "items": { "$ref": "#/PolyArc" }
                        },
                        "holes": { "$ref": "#/Holes2D" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["roofsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyRoofsCommand::GetRawResponseSchema () const
{
    return ModifyWallsCommand ().GetRawResponseSchema ();
}

GS::ObjectState ModifyRoofsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    auto error = GetElementArray (parameters, "roofsWithDetails", items);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    const Stories stories = GetStories ();

    return ExecuteModifyWithResults ("Modify Roofs", [&](GS::Array<GS::ObjectState>& results) {
        for (const auto& item : items) {
            if (item.Get ("elementId") == nullptr) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Missing required 'elementId' field."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*item.Get ("elementId"));
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to load roof."));
                continue;
            }
            if (element.roof.roofClass != API_PolyRoofID) {
                results.Push (CreateFailedExecutionResult (APIERR_NOTSUPPORTED, "Only multi-plane roofs are supported.")); 
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            bool changed = false;
            {
                auto error = ApplyRoofStructure (element, &mask, item, changed);
                if (error.HasValue ()) {
                    results.Push (CreateFailedExecutionResult (APIERR_BADPARS, error.Get ()));
                    continue;
                }
            }
            auto error = ApplyRoofDetails (element, &mask, item, stories, changed);
            if (error.HasValue ()) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, error.Get ()));
                continue;
            }
\
            GS::Array<GS::ObjectState> polygonOutline;
            if (item.Get ("polygonOutline", polygonOutline)) {
                if (polygonOutline.GetSize () < 3) {
                    results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "'polygonOutline' must contain at least 3 coordinates."));
                    continue;
                }

                API_ElementMemo memo = {};
                const GS::OnExit cleanup ([&]() {
                    ACAPI_DisposeElemMemoHdls (&memo);
                });
                ACAPI_Element_GetMemo (element.header.guid, &memo);

                GS::Array<GS::ObjectState> polygonArcs;
                GS::Array<GS::ObjectState> holes;
                item.Get ("polygonArcs", polygonArcs);
                item.Get ("holes", holes);
                auto error = BuildRoofMemoFromGeometry (element, memo, polygonOutline, polygonArcs, holes);
                if (error.HasValue ()) {
                    results.Push (CreateFailedExecutionResult (APIERR_BADPARS, error.Get ()));
                    continue;
                }

                err = ACAPI_Element_Change (&element, &mask, &memo, APIMemoMask_AdditionalPolygon, true);
                results.Push (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify roof geometry."));
                continue;
            }

            if (!changed) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "No roof fields to modify."));
                continue;
            }

            err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
            results.Push (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify roof."));
        }
    });
}

// ============================================================================
// GetDimensionData
// ============================================================================

GetDimensionDataCommand::GetDimensionDataCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String GetDimensionDataCommand::GetName () const
{
    return "GetDimensionData";
}

GS::Optional<GS::UniString> GetDimensionDataCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "type": "array",
                "description": "The identifier of the dimension elements.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::Optional<GS::UniString> GetDimensionDataCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "dimensionsData": {
                "type": "array",
                "items": {
                    "$ref": "#/DimensionDataOrError"
                }
            }
        },
        "additionalProperties": false,
        "required": ["dimensionsData"]
    })";
}

static GS::UniString WitnessFormToString (API_WitnessID witnessForm)
{
    switch (witnessForm) {
        case APIWtn_None:   return "None";
        case APIWtn_Small:  return "Small";
        case APIWtn_Large:  return "Large";
        case APIWtn_Fix:    return "Fix";
        default:            return "Unknown";
    }
}

GS::ObjectState GetDimensionDataCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);

    GS::ObjectState response;
    const auto& dimensionsData = response.AddList<GS::ObjectState> ("dimensionsData");

    for (const GS::ObjectState& elementObj : elements) {
        const GS::ObjectState* elementId = elementObj.Get ("elementId");
        if (elementId == nullptr) {
            dimensionsData (CreateErrorResponse (APIERR_BADPARS, "elementId is missing"));
            continue;
        }

        API_Element element = {};
        element.header.guid = GetGuidFromObjectState (*elementId);
        GSErrCode err = ACAPI_Element_Get (&element);
        if (err != NoError) {
            dimensionsData (CreateErrorResponse (err, "Failed to get element"));
            continue;
        }

        const API_ElemTypeID typeID = GetElemTypeId (element.header);
        if (typeID != API_DimensionID) {
            dimensionsData (CreateErrorResponse (APIERR_BADID, "Element is not a Dimension"));
            continue;
        }

        API_ElementMemo memo = {};
        const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
        err = ACAPI_Element_GetMemo (element.header.guid, &memo);
        if (err != NoError) {
            dimensionsData (CreateErrorResponse (err, "Failed to get element memo"));
            continue;
        }

        GS::ObjectState dimensionData;
        dimensionData.Add ("elementId", CreateGuidObjectState (element.header.guid));
        dimensionData.Add ("direction", Create2DCoordinateObjectState (element.dimension.direction));
        dimensionData.Add ("dimensionLinePosition", Create2DCoordinateObjectState (element.dimension.refC));

        const auto& witnessPoints = dimensionData.AddList<GS::ObjectState> ("witnessPoints");

        if (memo.dimElems != nullptr && *memo.dimElems != nullptr) {
            for (Int32 i = 0; i < element.dimension.nDimElem; ++i) {
                const API_DimElem& dimElem = (*memo.dimElems)[i];

                GS::ObjectState witnessPoint;

                witnessPoint.Add ("coordinate", Create2DCoordinateObjectState (dimElem.base.loc));
                witnessPoint.Add ("coordinate3D", Create3DCoordinateObjectState (dimElem.base.loc3D));
                witnessPoint.Add ("dimensionPosition", Create2DCoordinateObjectState (dimElem.pos));
                witnessPoint.Add ("dimensionValue", dimElem.dimVal);
                witnessPoint.Add ("witnessForm", WitnessFormToString (dimElem.witnessForm));
                witnessPoint.Add ("witnessVal", dimElem.witnessVal);

                // The witness parameters, as CreateAssociativeDimensions takes them, so a dimension
                // placed by hand can be read back to learn what an element type needs (#633).
                witnessPoint.Add ("line", dimElem.base.base.line);
                witnessPoint.Add ("inIndex", dimElem.base.base.inIndex);
                witnessPoint.Add ("special", static_cast<Int32> (dimElem.base.base.special));
                witnessPoint.Add ("nodeType", static_cast<Int32> (dimElem.base.base.node_typ));
                witnessPoint.Add ("nodeStatus", static_cast<Int32> (dimElem.base.base.node_status));
                witnessPoint.Add ("nodeId", static_cast<Int64> (dimElem.base.base.node_id));

                const API_Guid& baseGuid = dimElem.base.base.guid;
                if (baseGuid != APINULLGuid) {
                    witnessPoint.Add ("baseElementId", CreateGuidObjectState (baseGuid));
                }

                witnessPoints (witnessPoint);
            }
        }

        dimensionsData (dimensionData);
    }

    return response;
}

ModifyColumnsCommand::ModifyColumnsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyColumnsCommand::GetName () const
{
    return "ModifyColumns";
}

GS::Optional<GS::UniString> ModifyColumnsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "columnsWithDetails": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "origin": { "$ref": "#/Coordinate2D" },
                        "zCoordinate": { "type": "number" },
                        "height": { "type": "number", "exclusiveMinimum": 0.0, "description": "Sets relativeTopStory to 0 (explicit height). Do not combine with relativeTopStory in the same call - see the note on relativeTopStory below." },
                        "bottomOffset": { "type": "number" },
                        "axisRotationAngle": { "type": "number" },
                        "coreAnchor": { "$ref": "#/ColumnCoreAnchor" },
                        "isSlanted": { "type": "boolean" },
                        "slantAngle": { "type": "number" },
                        "slantDirectionAngle": { "type": "number" },
                        "isFlipped": { "type": "boolean", "description": "Has no visible effect on a circular column (circleBased cross section) - Archicad ignores it there." },
                        "wrapping": { "type": "boolean" },
                        "topOffset": { "type": "number" },
                        "relativeTopStory": { "type": "number", "description": "Non-zero links the column's top to another story instead of an explicit height - do not set together with 'height' in the same call, see the note on 'height' above." },
                        "width": { "type": "number", "exclusiveMinimum": 0.0, "description": "Cross section width of the column. Applied to all segments." },
                        "depth": { "type": "number", "exclusiveMinimum": 0.0, "description": "Cross section depth (height) of the column. Applied to all segments." },
                        "isWidthAndHeightLinked": { "type": "boolean", "description": "When true, Archicad keeps width and depth equal and setting one changes the other - set to false first to give width/depth independent values. Applied to all segments." },
                        "circleBased": { "type": "boolean", "description": "True for a round column cross section, false for rectangular. Ignored once profileId switches the column to a custom profile shape. Applied to all segments." },
                        "buildingMaterialId": { "$ref": "#/AttributeId", "description": "Cross section building material (round or rectangular, per circleBased). Applied to all segments." },
                        "profileId": { "$ref": "#/AttributeId", "description": "Switches the cross section to this custom extruded profile (circleBased becomes false). Applied to all segments." },
                        "cutFillPen": { "$ref": "#/OverriddenPen" },
                        "cutFillBackgroundPen": { "$ref": "#/OverriddenPen" },
                        "coverFill": { "$ref": "#/CoverFill" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["columnsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyColumnsCommand::GetRawResponseSchema () const
{
    return ModifyWallsCommand ().GetRawResponseSchema ();
}

GS::ObjectState ModifyColumnsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    auto error = GetElementArray (parameters, "columnsWithDetails", items);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    const Stories stories = GetStories ();

    return ExecuteModifyWithResults ("Modify Columns", [&](GS::Array<GS::ObjectState>& results) {
        for (const auto& item : items) {
            if (item.Get ("elementId") == nullptr) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Missing required 'elementId' field."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*item.Get ("elementId"));
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to load column."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            const bool changed = ApplyColumnDetails (element, mask, item, stories);
            const bool hasSectionFields = item.Contains ("width") || item.Contains ("depth") || item.Contains ("isWidthAndHeightLinked") || item.Contains ("circleBased") || item.Contains ("buildingMaterialId") || item.Contains ("profileId");
            if (!changed && !hasSectionFields) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "No column fields to modify."));
                continue;
            }

            if (changed) {
                err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
                if (err != NoError) {
                    results.Push (CreateFailedExecutionResult (err, "Failed to modify column."));
                    continue;
                }
            }

            if (hasSectionFields) {
                bool sectionOk = ApplyColumnSectionToMemo (element.header.guid, item);
                results.Push (sectionOk ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (APIERR_GENERAL, "Failed to modify column cross section."));
                continue;
            }

            results.Push (CreateSuccessfulExecutionResult ());
        }
    });
}

ModifyWindowsCommand::ModifyWindowsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyWindowsCommand::GetName () const
{
    return "ModifyWindows";
}

GS::Optional<GS::UniString> ModifyWindowsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "windowsWithDetails": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "width": { "type": "number", "exclusiveMinimum": 0.0 },
                        "height": { "type": "number", "exclusiveMinimum": 0.0 },
                        "sillHeight": { "type": "number" },
                        "centerOffset": { "type": "number", "minimum": 0.0 },
                        "reflected": { "type": "boolean" },
                        "refSide": { "type": "boolean" },
                        "oSide": { "type": "boolean" },
                        "reveal": { "type": "boolean", "description": "Turn the reveal on or off." },
                        "revealDepthOffset": { "type": "number", "description": "Distance the frame plane is moved across the wall thickness, along the wall normal." },
                        "revealDepthLocation": { "type": "string", "enum": ["Side", "Core"], "description": "Where revealDepthOffset is measured from: Side = the clicked side of the wall, Core = the core skin of a composite wall on that side." }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["windowsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyWindowsCommand::GetRawResponseSchema () const
{
    return ModifyWallsCommand ().GetRawResponseSchema ();
}

GS::ObjectState ModifyWindowsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    auto error = GetElementArray (parameters, "windowsWithDetails", items);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteModifyWithResults ("Modify Windows", [&](GS::Array<GS::ObjectState>& results) {
        for (const auto& item : items) {
            if (item.Get ("elementId") == nullptr) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Missing required 'elementId' field."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*item.Get ("elementId"));
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to load window."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            const bool changed = ApplyWindowOrDoorDetails (element, mask, item);
            if (!changed) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "No window fields to modify."));
                continue;
            }

            err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
            results.Push (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify window."));
        }
    });
}

ModifyDoorsCommand::ModifyDoorsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyDoorsCommand::GetName () const
{
    return "ModifyDoors";
}

GS::Optional<GS::UniString> ModifyDoorsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "doorsWithDetails": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "width": { "type": "number", "exclusiveMinimum": 0.0 },
                        "height": { "type": "number", "exclusiveMinimum": 0.0 },
                        "sillHeight": { "type": "number" },
                        "centerOffset": { "type": "number", "minimum": 0.0 },
                        "reflected": { "type": "boolean" },
                        "refSide": { "type": "boolean" },
                        "oSide": { "type": "boolean" },
                        "reveal": { "type": "boolean", "description": "Turn the reveal on or off." },
                        "revealDepthOffset": { "type": "number", "description": "Distance the frame plane is moved across the wall thickness, along the wall normal." },
                        "revealDepthLocation": { "type": "string", "enum": ["Side", "Core"], "description": "Where revealDepthOffset is measured from: Side = the clicked side of the wall, Core = the core skin of a composite wall on that side." }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["doorsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyDoorsCommand::GetRawResponseSchema () const
{
    return ModifyWallsCommand ().GetRawResponseSchema ();
}

GS::ObjectState ModifyDoorsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    auto error = GetElementArray (parameters, "doorsWithDetails", items);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteModifyWithResults ("Modify Doors", [&](GS::Array<GS::ObjectState>& results) {
        for (const auto& item : items) {
            if (item.Get ("elementId") == nullptr) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Missing required 'elementId' field."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*item.Get ("elementId"));
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to load door."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            const bool changed = ApplyWindowOrDoorDetails (element, mask, item);
            if (!changed) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "No door fields to modify."));
                continue;
            }

            err = ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
            results.Push (err == NoError ? CreateSuccessfulExecutionResult () : CreateFailedExecutionResult (err, "Failed to modify door."));
        }
    });
}

ModifyMorphsCommand::ModifyMorphsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyMorphsCommand::GetName () const
{
    return "ModifyMorphs";
}

GS::Optional<GS::UniString> ModifyMorphsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "morphsWithDetails": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "translation": { "$ref": "#/Coordinate3D" },
                        "rotationDegreesZ": { "type": "number" },
                        "buildingMaterialId": { "$ref": "#/AttributeId" },
                        "body": {
                            "$ref": "#/MorphBody",
                            "description": "When given, discards the Morph's ENTIRE existing geometry and rebuilds it from this (mirrors CreateProfiles' replaceSkins) - not a partial edit."
                        },
                        "xAxis": { "$ref": "#/Coordinate3D", "description": "Replaces the rotation part of the placement transform outright. Give all three of xAxis/yAxis/zAxis together. If rotationDegreesZ is also given in the same call, it is applied first and this then overwrites its result." },
                        "yAxis": { "$ref": "#/Coordinate3D" },
                        "zAxis": { "$ref": "#/Coordinate3D" },
                        "surfaceId": { "$ref": "#/AttributeId" },
                        "castShadow": { "type": "boolean" },
                        "receiveShadow": { "type": "boolean" },
                        "isAutoOnStoryVisibility": { "type": "boolean" },
                        "showContour": { "$ref": "#/StoryVisibility" },
                        "showFill": { "$ref": "#/StoryVisibility" },
                        "linkToSettings": {
                            "$ref": "#/LinkToSettings"
                        },
                        "displayOption": {
                            "$ref": "#/DisplayOption"
                        },
                        "viewDepthLimitation": {
                            "$ref": "#/ViewDepthLimitation"
                        },
                        "cutFillPen": { "type": "integer" },
                        "cutFillBackgroundPen": { "type": "integer" },
                        "cutLineType": { "$ref": "#/AttributeId" },
                        "cutLinePen": { "type": "integer" },
                        "uncutLineType": { "$ref": "#/AttributeId" },
                        "uncutLinePen": { "type": "integer" },
                        "overheadLineType": { "$ref": "#/AttributeId" },
                        "overheadLinePen": { "type": "integer" },
                        "useCoverFillType": { "type": "boolean" },
                        "outlineContourDisplay": { "type": "boolean" },
                        "coverFillType": { "$ref": "#/AttributeId" },
                        "coverFillPen": { "type": "integer" },
                        "coverFillBGPen": { "type": "integer" },
                        "use3DHatching": { "type": "boolean" },
                        "coverFillOrientation": {
                            "$ref": "#/CoverFillOrientation"
                        },
                        "useDistortedCoverFill": { "type": "boolean" },
                        "textureProjectionType": {
                            "$ref": "#/TextureProjectionType"
                        },
                        "textureProjectionCoords": {
                            "type": "array",
                            "items": { "$ref": "#/Coordinate3D" },
                            "minItems": 4,
                            "maxItems": 4
                        },
                        "level": { "type": "number" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["morphsWithDetails"]
    })";
}

GS::Optional<GS::UniString> ModifyMorphsCommand::GetRawResponseSchema () const
{
    return ModifyWallsCommand ().GetRawResponseSchema ();
}

GS::ObjectState ModifyMorphsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> items;
    auto error = GetElementArray (parameters, "morphsWithDetails", items);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteModifyWithResults ("Modify Morphs", [&](GS::Array<GS::ObjectState>& results) {
        for (const auto& item : items) {
            if (item.Get ("elementId") == nullptr) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Missing required 'elementId' field."));
                continue;
            }
            API_Element element = {};
            element.header.guid = GetGuidFromObjectState (*item.Get ("elementId"));
            GSErrCode err = ACAPI_Element_Get (&element);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to load morph."));
                continue;
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            bool changed = false;

            auto translation = GetOptionalCoordinate3D (item, "translation");

            if (translation.HasValue ()) {
                element.morph.tranmat.tmx[3] += translation->x;
                element.morph.tranmat.tmx[7] += translation->y;
                element.morph.tranmat.tmx[11] += translation->z;
                ACAPI_ELEMENT_MASK_SET (mask, API_MorphType, tranmat);
                changed = true;
            }

            auto rotationDegrees = GetOptionalDouble (item, "rotationDegreesZ");

            if (rotationDegrees.HasValue ()) {
                const double radians = rotationDegrees.Get () * DegreesToRadians;
                const double cosAngle = std::cos (radians);
                const double sinAngle = std::sin (radians);
                const API_Tranmat originalTransform = element.morph.tranmat;
                for (Int32 column = 0; column < 4; ++column) {
                    element.morph.tranmat.tmx[column] = cosAngle * originalTransform.tmx[column] + sinAngle * originalTransform.tmx[8 + column];
                    element.morph.tranmat.tmx[8 + column] = -sinAngle * originalTransform.tmx[column] + cosAngle * originalTransform.tmx[8 + column];
                }
                ACAPI_ELEMENT_MASK_SET (mask, API_MorphType, tranmat);
                changed = true;
            }

            auto buildingMaterialId = GetOptionalObjectState (item, "buildingMaterialId");

            if (buildingMaterialId.HasValue ()) {
                API_AttributeIndex buildingMaterialIndex = APIInvalidAttributeIndex;
                if (!ResolveAttributeIndex (buildingMaterialId.Get (), API_BuildingMaterialID, buildingMaterialIndex)) {
                    results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "Invalid morph building material."));
                    continue;
                }
                element.morph.buildingMaterial = buildingMaterialIndex;
                ACAPI_ELEMENT_MASK_SET (mask, API_MorphType, buildingMaterial);
                changed = true;
            }

            API_ElementMemo bodyMemo = {};
            const GS::OnExit bodyMemoGuard ([&bodyMemo] () { ACAPI_DisposeElemMemoHdls (&bodyMemo); });
            bool replacingBody = false;
            GS::Optional<API_MorphEdgeTypeID> requestedEdgeType;

            const GS::ObjectState* bodyOS = item.Get ("body");
            if (bodyOS != nullptr) {
                GS::UniString bodyError;
                if (!BuildMorphBodyFromGeometry (*bodyOS, bodyMemo, bodyError)) {
                    results.Push (CreateFailedExecutionResult (APIERR_GENERAL, bodyError));
                    continue;
                }
                GS::UniString bodyType;
                if (bodyOS->Get ("bodyType", bodyType) && bodyType == "Surface") {
                    element.morph.bodyType = APIMorphBodyType_SurfaceBody;
                } else {
                    element.morph.bodyType = APIMorphBodyType_SolidBody;
                }
                ACAPI_ELEMENT_MASK_SET (mask, API_MorphType, bodyType);
                GS::UniString edgeDefault;
                if (bodyOS->Get ("edgeDefault", edgeDefault)) {
                    element.morph.edgeType = MorphEdgeTypeFromString (edgeDefault);
                    requestedEdgeType = element.morph.edgeType;
                    ACAPI_ELEMENT_MASK_SET (mask, API_MorphType, edgeType);
                }
                replacingBody = true;
                changed = true;
            }

            {
                int appliedCount = 0;
                GS::UniString cosmeticError;
                if (!ApplyMorphCosmeticDetails (item, element, &mask, appliedCount, cosmeticError)) {
                    results.Push (CreateFailedExecutionResult (APIERR_BADPARS, cosmeticError));
                    continue;
                }
                if (appliedCount > 0) {
                    changed = true;
                }
            }

            if (!changed) {
                results.Push (CreateFailedExecutionResult (APIERR_BADPARS, "No morph fields to modify."));
                continue;
            }

            err = replacingBody
                ? ACAPI_Element_Change (&element, &mask, &bodyMemo, APIMemoMask_All, true)
                : ACAPI_Element_Change (&element, &mask, nullptr, 0, true);
            if (err != NoError) {
                results.Push (CreateFailedExecutionResult (err, "Failed to modify morph."));
                continue;
            }

            // ACAPI_Element_Change discards element.morph.edgeType (see ApplyMorphEdgeType);
            // on AC29+ this applies the requested edgeDefault to the modified element.
            if (requestedEdgeType.HasValue ()) {
                err = ApplyMorphEdgeType (element.header.guid, requestedEdgeType.Get ());
                if (err != NoError) {
                    results.Push (CreateFailedExecutionResult (err, "Morph modified, but failed to set its edge type."));
                    continue;
                }
            }

            results.Push (CreateSuccessfulExecutionResult ());
        }
    });
}

CreateSectionsCommand::CreateSectionsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateSectionsCommand::GetName () const
{
    return "CreateSections";
}

GS::Optional<GS::UniString> CreateSectionsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "sectionsData": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "startCoordinate": { "$ref": "#/Coordinate2D" },
                        "endCoordinate": { "$ref": "#/Coordinate2D" },
                        "depth": { "type": "number" },
                        "name": { "type": "string" },
                        "referenceId": { "type": "string", "description": "Reference ID of the section (marker text, navigator ID). Archicad 29 keeps the ID of an existing section, so give it here. Default: the tool default." },
                        "floorIndex": { "type": "integer" }
                    },
                    "additionalProperties": false,
                    "required": ["startCoordinate", "endCoordinate"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["sectionsData"]
    })";
}

GS::Optional<GS::UniString> CreateSectionsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::ObjectState CreateSectionsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> sectionsData;
    auto error = GetElementArray (parameters, "sectionsData", sectionsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteCreateWithElements ("Create Sections", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : sectionsData) {
            API_Element element = {};
            API_ElementMemo memo = {};
            API_SubElement marker = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
                ACAPI_DisposeElemMemoHdls (&marker.memo);
            });

#ifdef ServerMainVers_2600
            element.header.type = API_CutPlaneID;
#else
            element.header.typeID = API_CutPlaneID;
#endif
            marker.subType = static_cast<API_SubElementType> (APISubElement_MainMarker);

            GSErrCode err = ACAPI_Element_GetDefaultsExt (&element, &memo, 1UL, &marker);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare section defaults."));
                continue;
            }

            if (data.Get ("startCoordinate") == nullptr || data.Get ("endCoordinate") == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Missing required 'startCoordinate' or 'endCoordinate' field."));
                continue;
            }
            const API_Coord startCoord = Get2DCoordinateFromObjectState (*data.Get ("startCoordinate"));
            const API_Coord endCoord = Get2DCoordinateFromObjectState (*data.Get ("endCoordinate"));

            short floorIndex = 0;
            if (data.Get ("floorIndex", floorIndex)) {
                element.header.floorInd = floorIndex;
            }

            GS::UniString name;
            if (data.Get ("name", name)) {
                GS::ucscpy (element.cutPlane.segment.cutPlName, name.ToUStr ().Get ());
            }
            GS::UniString referenceId;
            if (data.Get ("referenceId", referenceId)) {
                GS::ucsncpy (element.cutPlane.segment.cutPlIdStr, referenceId.ToUStr ().Get (), API_UniLongNameLen);
                element.cutPlane.segment.cutPlIdStr[API_UniLongNameLen - 1] = 0;
            }

            const double dx = endCoord.x - startCoord.x;
            const double dy = endCoord.y - startCoord.y;
            const double lineLength = sqrt (dx * dx + dy * dy);
            if (lineLength < 1e-6) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Start and end coordinates are too close."));
                continue;
            }

            double depth = 1.0;
            data.Get ("depth", depth);

            const double nx = -dy / lineLength;
            const double ny = dx / lineLength;

            element.cutPlane.segment.nMainCoord = 2;
            element.cutPlane.segment.nDepthCoord = 2;
            element.cutPlane.linkData.sourceMarker = true;
            marker.subType = APISubElement_MainMarker;

            if (memo.sectionSegmentMainCoords != nullptr) {
                BMpFree (reinterpret_cast<GSPtr> (memo.sectionSegmentMainCoords));
            }
            memo.sectionSegmentMainCoords = reinterpret_cast<API_Coord*> (BMpAll (2 * sizeof (API_Coord)));
            memo.sectionSegmentMainCoords[0] = startCoord;
            memo.sectionSegmentMainCoords[1] = endCoord;

            if (memo.sectionSegmentDepthCoords != nullptr) {
                BMpFree (reinterpret_cast<GSPtr> (memo.sectionSegmentDepthCoords));
            }
            memo.sectionSegmentDepthCoords = reinterpret_cast<API_Coord*> (BMpAll (2 * sizeof (API_Coord)));
            memo.sectionSegmentDepthCoords[0].x = startCoord.x + nx * depth;
            memo.sectionSegmentDepthCoords[0].y = startCoord.y + ny * depth;
            memo.sectionSegmentDepthCoords[1].x = endCoord.x + nx * depth;
            memo.sectionSegmentDepthCoords[1].y = endCoord.y + ny * depth;

            err = ACAPI_Element_CreateExt (&element, &memo, 1UL, &marker);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to create section."));
                continue;
            }
            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

CreateInteriorElevationsCommand::CreateInteriorElevationsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String CreateInteriorElevationsCommand::GetName () const
{
    return "CreateInteriorElevations";
}

GS::Optional<GS::UniString> CreateInteriorElevationsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "interiorElevationsData": {
                "type": "array",
                "description": "Array of data to create Interior Elevation elements.",
                "items": {
                    "$ref": "#/InteriorElevationData"
                }
            }
        },
        "additionalProperties": false,
        "required": ["interiorElevationsData"]
    })";
}

GS::Optional<GS::UniString> CreateInteriorElevationsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "$ref": "#/ElementIdsOrErrors"
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::ObjectState CreateInteriorElevationsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl&) const
{
    GS::Array<GS::ObjectState> interiorElevationsData;
    auto error = GetElementArray (parameters, "interiorElevationsData", interiorElevationsData);
    if (error.HasValue ()) {
        return CreateErrorResponse (APIERR_BADPARS, error.Get ());
    }

    return ExecuteCreateWithElements ("Create Interior Elevations", [&](GS::Array<GS::ObjectState>& elements) {
        for (const auto& data : interiorElevationsData) {
            GS::Array<GS::ObjectState> nodeCoordinates;
            data.Get ("nodeCoordinates", nodeCoordinates);
            if (nodeCoordinates.GetSize () < 2) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "'nodeCoordinates' must contain at least 2 coordinates."));
                continue;
            }

            API_Element element = {};
            API_ElementMemo memo = {};
            API_SubElement marker = {};
            const GS::OnExit cleanup ([&]() {
                ACAPI_DisposeElemMemoHdls (&memo);
                ACAPI_DisposeElemMemoHdls (&marker.memo);
            });

#ifdef ServerMainVers_2600
            element.header.type = API_InteriorElevationID;
#else
            element.header.typeID = API_InteriorElevationID;
#endif
            // The marker's parameters are fetched separately below, so they are not asked
            // for here - this mirrors the DevKit's own Do_CreateInteriorElevation.
            marker.subType = static_cast<API_SubElementType> (APISubElement_MainMarker | APISubElement_NoParams);

            GSErrCode err = ACAPI_Element_GetDefaultsExt (&element, &memo, 1UL, &marker);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to prepare interior elevation defaults."));
                continue;
            }

            // The marker's parameters come from the marker's OWN library part, not from a
            // separately resolved marker parent: taking them from anywhere else pairs a
            // parameter list with a library part it does not belong to, which is what
            // ACAPI_Element_CreateExt rejects with APIERR_REFUSEDPAR (see #413).
            double a = 0.0;
            double b = 0.0;
            Int32 addParNum = 0;
            API_AddParType** markAddPars = nullptr;
#ifdef ServerMainVers_2700
            err = ACAPI_LibraryPart_GetParams (marker.subElem.object.libInd, &a, &b, &addParNum, &markAddPars);
#else
            err = ACAPI_LibPart_GetParams (marker.subElem.object.libInd, &a, &b, &addParNum, &markAddPars);
#endif
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to read the interior elevation marker parameters."));
                continue;
            }
            marker.memo.params = markAddPars;
            marker.subElem.object.useObjPens = true;

            short floorIndex = 0;
            if (data.Get ("floorIndex", floorIndex)) {
                element.header.floorInd = floorIndex;
            }

            GS::UniString name;
            if (data.Get ("name", name)) {
                GS::ucscpy (element.interiorElevation.segment.cutPlName, name.ToUStr ().Get ());
            }
            GS::UniString idStr;
            if (data.Get ("id", idStr)) {
                GS::ucscpy (element.interiorElevation.segment.cutPlIdStr, idStr.ToUStr ().Get ());
            }

            double depth = 1.0;
            data.Get ("depth", depth);
            element.interiorElevation.segment.ieCreationSegmentDepth = depth;

            // The nodes form ONE polyline shared by every segment: nMainCoord counts the
            // nodes, sectionSegmentMainCoords holds them, and intElevSegments carries one
            // entry per gap between them. nSegments, nLineCoords and poly are filled in by
            // Archicad from these, and must not be set here.
            const USize nodeCount = nodeCoordinates.GetSize ();
            const USize segmentCount = nodeCount - 1;

            GS::Array<API_Coord> nodes;
            for (const GS::ObjectState& node : nodeCoordinates) {
                nodes.Push (Get2DCoordinateFromObjectState (node));
            }
            for (USize i = 0; i + 1 < nodeCount; ++i) {
                const double dx = nodes[i + 1].x - nodes[i].x;
                const double dy = nodes[i + 1].y - nodes[i].y;
                if (sqrt (dx * dx + dy * dy) < EPS) {
                    err = APIERR_BADPARS;
                    break;
                }
            }
            if (err != NoError) {
                elements.Push (CreateErrorResponse (APIERR_BADPARS, "Two consecutive coordinates of 'nodeCoordinates' are too close."));
                continue;
            }

            element.interiorElevation.segment.nMainCoord = static_cast<UInt32> (nodeCount);

            if (memo.sectionSegmentMainCoords != nullptr) {
                BMpFree (reinterpret_cast<GSPtr> (memo.sectionSegmentMainCoords));
            }
            memo.sectionSegmentMainCoords = reinterpret_cast<API_Coord*> (
                BMAllocatePtr (nodeCount * sizeof (API_Coord), ALLOCATE_CLEAR, 0));

            if (memo.intElevSegments != nullptr) {
                BMpFree (reinterpret_cast<GSPtr> (memo.intElevSegments));
            }
            memo.intElevSegments = reinterpret_cast<API_SectionSegment*> (
                BMAllocatePtr (segmentCount * sizeof (API_SectionSegment), ALLOCATE_CLEAR, 0));

            if (memo.sectionSegmentMainCoords == nullptr || memo.intElevSegments == nullptr) {
                elements.Push (CreateErrorResponse (APIERR_MEMFULL, "Failed to allocate the interior elevation segments."));
                continue;
            }

            for (USize i = 0; i < nodeCount; ++i) {
                memo.sectionSegmentMainCoords[i] = nodes[i];
            }

            marker.subType = APISubElement_MainMarker;
            err = ACAPI_Element_CreateExt (&element, &memo, 1UL, &marker);
            if (err != NoError) {
                elements.Push (CreateErrorResponse (err, "Failed to create interior elevation."));
                continue;
            }
            elements.Push (CreateElementIdObjectState (element.header.guid));
        }
    });
}

GS::Optional<GS::UniString> BuildMeshPolyMemoFromGeometry (
    API_Element&                       elem,
    API_ElementMemo&                   memo,
    GS::Array<GS::ObjectState>&        polygonCoordinates,
    const GS::Array<GS::ObjectState>&  polygonArcs,
    const GS::Array<GS::ObjectState>&  holes)
{
    if (polygonCoordinates.GetSize () < 3) {
        return "'polygonCoordinates' must contain at least 3 coordinates.";
    }
    if (IsSame2DCoordinate (polygonCoordinates.GetFirst (), polygonCoordinates.GetLast ())) {
        polygonCoordinates.Pop ();
    }

    auto holesError = ValidateHoles (holes);
    if (holesError.HasValue ()) {
        return holesError;
    }

    elem.mesh.poly.nCoords   = polygonCoordinates.GetSize () + 1;
    elem.mesh.poly.nSubPolys = 1;
    elem.mesh.poly.nArcs     = polygonArcs.GetSize ();

    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holeCoords;
        GS::Array<GS::ObjectState> holeArcs;
        if (GetHoleGeometry (hole, holeCoords, holeArcs)) {
            elem.mesh.poly.nCoords += holeCoords.GetSize () + 1;
            ++elem.mesh.poly.nSubPolys;
            elem.mesh.poly.nArcs += holeArcs.GetSize ();
        }
    }

    const Int32 nCoords   = elem.mesh.poly.nCoords;
    const Int32 nSubPolys = elem.mesh.poly.nSubPolys;
    const Int32 nArcs     = elem.mesh.poly.nArcs;

    memo.coords = reinterpret_cast<API_Coord**> (
        memo.coords == nullptr
            ? BMAllocateHandle ((nCoords + 1) * sizeof (API_Coord), ALLOCATE_CLEAR, 0)
            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.coords), (nCoords + 1) * sizeof (API_Coord), REALLOC_CLEAR, 0));

    memo.meshPolyZ = reinterpret_cast<double**> (
        memo.meshPolyZ == nullptr
            ? BMAllocateHandle ((nCoords + 1) * sizeof (double), ALLOCATE_CLEAR, 0)
            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.meshPolyZ), (nCoords + 1) * sizeof (double), REALLOC_CLEAR, 0));

    memo.pends = reinterpret_cast<Int32**> (
        memo.pends == nullptr
            ? BMAllocateHandle ((nSubPolys + 1) * sizeof (Int32), ALLOCATE_CLEAR, 0)
            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.pends), (nSubPolys + 1) * sizeof (Int32), REALLOC_CLEAR, 0));

    if (nArcs > 0) {
        memo.parcs = reinterpret_cast<API_PolyArc**> (
            memo.parcs == nullptr
                ? BMAllocateHandle (nArcs * sizeof (API_PolyArc), ALLOCATE_CLEAR, 0)
                : BMReallocHandle (reinterpret_cast<GSHandle> (memo.parcs), nArcs * sizeof (API_PolyArc), REALLOC_CLEAR, 0));
    } else if (memo.parcs != nullptr) {
        BMKillHandle (reinterpret_cast<GSHandle*> (&memo.parcs));
        memo.parcs = nullptr;
    }

    if (memo.vertexIDs != nullptr) {
        memo.vertexIDs = reinterpret_cast<UInt32**> (
            BMReallocHandle (reinterpret_cast<GSHandle> (memo.vertexIDs), (nCoords + 1) * sizeof (UInt32), REALLOC_CLEAR, 0));
    }

    Int32 iCoord = 1;
    Int32 iArc   = 0;
    Int32 iPends = 1;
    AddPolyToMemo (polygonCoordinates, polygonArcs, iCoord, iArc, iPends, memo);

    for (const GS::ObjectState& hole : holes) {
        GS::Array<GS::ObjectState> holeCoords;
        GS::Array<GS::ObjectState> holeArcs;
        if (GetHoleGeometry (hole, holeCoords, holeArcs)) {
            AddPolyToMemo (holeCoords, holeArcs, iCoord, iArc, iPends, memo);
        }
    }

    return {};
}

void BuildMeshSublinesMemoFromGeometry (
    API_Element&                      elem,
    API_ElementMemo&                  memo,
    const GS::Array<GS::ObjectState>& sublines)
{
    Int32 nTotalCoords = 0;
    Int32 nSubLines    = 0;
    for (const GS::ObjectState& subline : sublines) {
        GS::Array<GS::ObjectState> coords;
        if (subline.Get ("coordinates", coords) && !coords.IsEmpty ()) {
            nTotalCoords += (Int32) coords.GetSize ();
            ++nSubLines;
        }
    }

    elem.mesh.levelLines.nCoords   = nTotalCoords;
    elem.mesh.levelLines.nSubLines = nSubLines;

    memo.meshLevelCoords = reinterpret_cast<API_MeshLevelCoord**> (
        memo.meshLevelCoords == nullptr
            ? BMAllocateHandle (nTotalCoords * sizeof (API_MeshLevelCoord), ALLOCATE_CLEAR, 0)
            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.meshLevelCoords), nTotalCoords * sizeof (API_MeshLevelCoord), REALLOC_CLEAR, 0));
    memo.meshLevelEnds = reinterpret_cast<Int32**> (
        memo.meshLevelEnds == nullptr
            ? BMAllocateHandle (nSubLines * sizeof (Int32), ALLOCATE_CLEAR, 0)
            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.meshLevelEnds), nSubLines * sizeof (Int32), REALLOC_CLEAR, 0));

    Int32 iCoord = 0;
    Int32 iLine  = 0;
    for (const GS::ObjectState& subline : sublines) {
        GS::Array<GS::ObjectState> coords;
        if (!subline.Get ("coordinates", coords) || coords.IsEmpty ())
            continue;
        for (const GS::ObjectState& c : coords) {
            (*memo.meshLevelCoords)[iCoord].c = Get3DCoordinateFromObjectState (c);
            ++iCoord;
        }
        (*memo.meshLevelEnds)[iLine++] = iCoord;
    }
}

ModifyMeshesCommand::ModifyMeshesCommand () :
    CommandBase (CommonSchema::Used)
{}

GS::String ModifyMeshesCommand::GetName () const
{
    return "ModifyMeshes";
}

GS::Optional<GS::UniString> ModifyMeshesCommand::GetInputParametersSchema () const
{
    return R"({
    "type": "object",
    "properties": {
        "meshesData": {
            "type": "array",
            "description": "Array of meshes to modify.",
            "items": {
                "type": "object",
                "properties": {
                    "elementId": {
                        "$ref": "#/ElementId"
                    },
                    "meshData": {
                        "$ref": "#/MeshModificationData"
                    }
                },
                "additionalProperties": false,
                "required": [
                    "elementId",
                    "meshData"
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

GS::Optional<GS::UniString> ModifyMeshesCommand::GetRawResponseSchema () const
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

GS::ObjectState ModifyMeshesCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> meshesData;
    parameters.Get ("meshesData", meshesData);

    GS::ObjectState response;
    const auto& executionResults = response.AddList<GS::ObjectState> ("executionResults");

    bool elementLost = false;
    ACAPI_CallUndoableCommand ("ModifyMeshes", [&] () -> GSErrCode {
        for (const GS::ObjectState& meshEntry : meshesData) {
            const GS::ObjectState* elementId = meshEntry.Get ("elementId");
            if (elementId == nullptr) {
                executionResults (CreateFailedExecutionResult (APIERR_BADPARS, "elementId is missing"));
                continue;
            }

            API_Element elem = {};
            elem.header.guid = GetGuidFromObjectState (*elementId);
            GSErrCode err = ACAPI_Element_Get (&elem);
            if (err != NoError) {
                executionResults (CreateFailedExecutionResult (err, "Failed to find the element"));
                continue;
            }

#ifdef ServerMainVers_2600
            if (elem.header.type.typeID != API_MeshID) {
#else
            if (elem.header.typeID != API_MeshID) {
#endif
                executionResults (CreateFailedExecutionResult (APIERR_BADID, "Element is not a Mesh."));
                continue;
            }

            const GS::ObjectState* meshData = meshEntry.Get ("meshData");
            if (meshData == nullptr) {
                executionResults (CreateFailedExecutionResult (APIERR_BADPARS, "meshData is missing"));
                continue;
            }

            GS::Array<GS::ObjectState> polygonCoordinates;
            GS::Array<GS::ObjectState> polygonArcs;
            GS::Array<GS::ObjectState> holes;
            GS::Array<GS::ObjectState> sublines;
            const bool hasPolyGeom        = meshData->Get ("polygonCoordinates", polygonCoordinates);
            const bool hasSublines        = meshData->Get ("sublines", sublines);
            const bool isClearingSublines = hasSublines && sublines.IsEmpty ();
            if (hasPolyGeom) {
                meshData->Get ("polygonArcs", polygonArcs);
                meshData->Get ("holes", holes);
            }

            API_ElementMemo memo = {};
            const GS::OnExit memoGuard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });

            {
                // When clearing sublines without a polygon change, also load the current polygon
                // to compute the bounding box for the out-of-bounds dummy sublines (see below).
                const UInt64 loadMask =
                    ((hasPolyGeom || isClearingSublines) ? (APIMemoMask_Polygon | APIMemoMask_MeshPolyZ) : 0) |
                    ((hasSublines && !isClearingSublines) ? APIMemoMask_MeshLevel : 0);
                if (loadMask != 0) {
                    err = ACAPI_Element_GetMemo (elem.header.guid, &memo, loadMask);
                    if (err != NoError) {
                        executionResults (CreateFailedExecutionResult (err, "Failed to get mesh memo"));
                        continue;
                    }
                }
            }

            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);

            if (meshData->Get ("floorIndex", elem.header.floorInd)) {
                ACAPI_ELEMENT_MASK_SET (mask, API_Elem_Head, floorInd);
            }
            if (meshData->Get ("level", elem.mesh.level)) {
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, level);
            }
            if (meshData->Get ("skirtLevel", elem.mesh.skirtLevel)) {
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, skirtLevel);
            }
            GS::UniString skirtType;
            if (meshData->Get ("skirtType", skirtType)) {
                if (skirtType == "SurfaceOnlyWithoutSkirt") {
                    elem.mesh.skirt = 3;
                } else if (skirtType == "WithSkirt") {
                    elem.mesh.skirt = 2;
                } else if (skirtType == "SolidBodyWithSkirt") {
                    elem.mesh.skirt = 1;
                }
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, skirt);
            }
            GS::UniString ridges;
            if (meshData->Get ("ridges", ridges)) {
                if (ridges == "AllSharp") {
                    elem.mesh.smoothRidges = APIRidge_AllSharp;
                } else if (ridges == "AllSmooth") {
                    elem.mesh.smoothRidges = APIRidge_AllSmooth;
                } else if (ridges == "UserDefined") {
                    elem.mesh.smoothRidges = APIRidge_UserSharp;
                }
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, smoothRidges);
            }
            bool showLines = false;
            if (meshData->Get ("showLines", showLines)) {
                elem.mesh.showLines = showLines ? 1 : 0;
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, showLines);
            }
            short contourPen = 0;
            if (meshData->Get ("contourPen", contourPen) && contourPen > 0) {
                elem.mesh.contPen = contourPen;
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, contPen);
            }
            short levelPen = 0;
            if (meshData->Get ("levelPen", levelPen) && levelPen > 0) {
                elem.mesh.levelPen = levelPen;
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, levelPen);
            }
            Int32 lineTypeIndex = 0;
            if (meshData->Get ("lineTypeIndex", lineTypeIndex) && lineTypeIndex > 0) {
                elem.mesh.ltypeInd = ACAPI_CreateAttributeIndex (lineTypeIndex);
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, ltypeInd);
            }

            bool settingsChanged = false;
            const GS::Optional<GS::UniString> settingsError = ApplyMeshSettings (elem, mask, *meshData, settingsChanged);
            if (settingsError.HasValue ()) {
                executionResults (CreateFailedExecutionResult (APIERR_BADPARS, settingsError.Get ()));
                continue;
            }
            // Unlike CreateMeshes this keeps the surface overrides, they are separate fields here.
            const GS::ObjectState* buildingMaterialIdOs = meshData->Get ("buildingMaterialId");
            if (buildingMaterialIdOs != nullptr) {
                if (!ResolveAttributeIndex (*buildingMaterialIdOs, API_BuildingMaterialID, elem.mesh.buildingMaterial)) {
                    executionResults (CreateFailedExecutionResult (APIERR_BADPARS, "Invalid mesh building material."));
                    continue;
                }
                ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, buildingMaterial);
            }

            UInt64 memoChangeMask = 0;

            if (hasPolyGeom) {
                auto geoErr = BuildMeshPolyMemoFromGeometry (elem, memo, polygonCoordinates, polygonArcs, holes);
                if (geoErr.HasValue ()) {
                    executionResults (CreateFailedExecutionResult (APIERR_BADPARS, geoErr.Get ()));
                    continue;
                }
                memoChangeMask |= APIMemoMask_Polygon | APIMemoMask_MeshPolyZ;
            }

            if (hasSublines) {
                if (isClearingSublines) {
                    // Clearing level lines: ACAPI_Element_Change ignores null/empty handles for
                    // APIMemoMask_MeshLevel. Workaround: send two valid sublines placed just
                    // outside the polygon bounding box; ArchiCAD clips them out automatically,
                    // resulting in nSubLines == 0 stored in the element.
                    // memo.coords is guaranteed valid here (loaded above for this case).
                    const Int32 nPolyCoords = elem.mesh.poly.nCoords;
                    double xMin = (*memo.coords)[1].x;
                    double yMin = (*memo.coords)[1].y;
                    for (Int32 j = 2; j < nPolyCoords; ++j) {
                        if ((*memo.coords)[j].x < xMin) xMin = (*memo.coords)[j].x;
                        if ((*memo.coords)[j].y < yMin) yMin = (*memo.coords)[j].y;
                    }

                    const double kOffset = 1.0;
                    const double kStep   = 0.5;
                    const double ox = xMin - kOffset;
                    const double oy = yMin - kOffset;

                    memo.meshLevelCoords = reinterpret_cast<API_MeshLevelCoord**> (
                        memo.meshLevelCoords == nullptr
                            ? BMAllocateHandle (4 * sizeof (API_MeshLevelCoord), ALLOCATE_CLEAR, 0)
                            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.meshLevelCoords), 4 * sizeof (API_MeshLevelCoord), REALLOC_CLEAR, 0));
                    memo.meshLevelEnds = reinterpret_cast<Int32**> (
                        memo.meshLevelEnds == nullptr
                            ? BMAllocateHandle (2 * sizeof (Int32), ALLOCATE_CLEAR, 0)
                            : BMReallocHandle (reinterpret_cast<GSHandle> (memo.meshLevelEnds), 2 * sizeof (Int32), REALLOC_CLEAR, 0));

                    (*memo.meshLevelCoords)[0].c.x = ox;          (*memo.meshLevelCoords)[0].c.y = oy;          (*memo.meshLevelCoords)[0].c.z = 0.0;
                    (*memo.meshLevelCoords)[1].c.x = ox + kStep;  (*memo.meshLevelCoords)[1].c.y = oy;          (*memo.meshLevelCoords)[1].c.z = 0.0;
                    (*memo.meshLevelCoords)[2].c.x = ox;          (*memo.meshLevelCoords)[2].c.y = oy + kStep;  (*memo.meshLevelCoords)[2].c.z = 0.0;
                    (*memo.meshLevelCoords)[3].c.x = ox + kStep;  (*memo.meshLevelCoords)[3].c.y = oy + kStep;  (*memo.meshLevelCoords)[3].c.z = 0.0;
                    (*memo.meshLevelEnds)[0] = 2;
                    (*memo.meshLevelEnds)[1] = 4;

                    elem.mesh.levelLines.nCoords   = 4;
                    elem.mesh.levelLines.nSubLines = 2;
                    ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, levelLines);
                    memoChangeMask |= APIMemoMask_MeshLevel;
                } else {
                    BuildMeshSublinesMemoFromGeometry (elem, memo, sublines);
                    ACAPI_ELEMENT_MASK_SET (mask, API_MeshType, levelLines);
                    memoChangeMask |= APIMemoMask_MeshLevel;
                }
            }

            err = ACAPI_Element_Change (&elem, &mask, memoChangeMask != 0 ? &memo : nullptr, memoChangeMask, true);
            if (err != NoError) {
                if (IsElementLost (elem.header.guid)) {
                    elementLost = true;
                    return APIERR_CANCEL;
                }
                executionResults (CreateFailedExecutionResult (err, err == APIERR_HIDDENLAY ? "The mesh is on a hidden layer: Archicad refuses every change of it until the layer is shown." : "Failed to modify mesh"));
                continue;
            }

            executionResults (CreateSuccessfulExecutionResult (GetMeshSettingsWarnings (elem.header.guid, *meshData)));
        }

        return NoError;
    });
    if (elementLost) {
        return CreateErrorResponse (APIERR_GENERAL, "Archicad deleted a mesh when its change failed, so the whole command was undone and nothing changed.");
    }

    return response;
}

// The element-type agnostic counterpart of ApplyWindowOrDoorFavoriteToDefaults, used by
// the per-item "favoriteName" support of CreateElementsCommandBase. Windows and Doors keep
// their own variant above: they are markered types that need ChangeDefaultsExt with the
// favorite's marker sub-element, and their create path clones the tool defaults itself.
GSErrCode ApplyFavoriteToElementDefaults (const GS::UniString& favoriteName, API_ElemTypeID expectedTypeId, bool useExt)
{
    if (favoriteName.IsEmpty ()) {
        return NoError;
    }

    API_Favorite favorite;
    favorite.name = favoriteName;
    favorite.memo.New ();
    favorite.properties.New ();
    favorite.classifications.New ();
    favorite.elemCategoryValues.New ();
    // A Curtain Wall or Railing favorite keeps a part of its settings in subelement defaults
    // (the rails, panels, balusters... of a Railing), which only ChangeDefaultsExt applies.
    const bool extTool = useExt && HasExtToolDefaults (expectedTypeId);
    if (extTool) {
        favorite.subElements.New ();
    }

    GSErrCode err = ACAPI_Favorite_Get (&favorite);
    const auto disposeFavoriteMemos = [&] () {
        ACAPI_DisposeElemMemoHdls (&favorite.memo.Get ());
        if (favorite.subElements.HasValue ()) {
            DisposeSubElements (favorite.subElements.Get ());
        }
    };
    if (err != NoError) {
        disposeFavoriteMemos ();
        return err;
    }

#ifdef ServerMainVers_2600
    const API_ElemTypeID favoriteTypeId = favorite.element.header.type.typeID;
#else
    const API_ElemTypeID favoriteTypeId = favorite.element.header.typeID;
#endif
    if (favoriteTypeId != expectedTypeId) {
        disposeFavoriteMemos ();
        return APIERR_REFUSEDPAR;
    }

    if (extTool) {
        GS::UniString path;
        err = ChangeToolDefaultsWithSubElements (favorite.element, favorite.memo.Get (), favorite.subElements.Get (), true, path);
    } else {
        API_Element mask;
        ACAPI_ELEMENT_MASK_SETFULL (mask);
        err = ACAPI_Element_ChangeDefaults (&favorite.element, favorite.memo.GetPtr (), &mask);
    }
    disposeFavoriteMemos ();
    if (err != NoError) {
        return err;
    }

    for (const GS::Pair<API_Guid, API_Guid>& pair : *favorite.classifications) {
        TAPIR_Element_AddClassificationItemDefault (favorite.element.header, pair.second);
    }
    for (const API_ElemCategoryValue& categoryValue : *favorite.elemCategoryValues) {
        TAPIR_Element_SetCategoryValueDefault (favorite.element.header, categoryValue);
    }
    TAPIR_Element_SetPropertiesOfDefaultElem (favorite.element.header, *favorite.properties);

    return NoError;
}

// ============================================================================
// ProbeElementAccess (diagnostic, read-only): whether elements can be found outside and inside an
// undoable command, with the current database / window. Written for the Eden report of
// 2026-10-22 (SetDetailsOfElements / MoveElements / ModifyWalls answer APIERR_BADID for every
// existing element while GetDetailsOfElements finds them - all three look the element up inside
// ACAPI_CallUndoableCommand). The undoable scope changes nothing and returns APIERR_CANCEL.
// ============================================================================

ProbeElementAccessCommand::ProbeElementAccessCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ProbeElementAccessCommand::GetName () const
{
    return "ProbeElementAccess";
}

GS::Optional<GS::UniString> ProbeElementAccessCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "type": "array",
                "description": "The elements to look up.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::Optional<GS::UniString> ProbeElementAccessCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "outside": { "type": "object", "description": "Current database / window and per-element lookup results outside an undoable command." },
            "inside": { "type": "object", "description": "The same inside ACAPI_CallUndoableCommand (rolled back)." },
            "undoableCommandResult": { "type": "integer" }
        },
        "additionalProperties": false,
        "required": ["outside", "inside"]
    })";
}

static GS::ObjectState ProbeElementAccessSnapshot (const GS::Array<API_Guid>& guids)
{
    GS::ObjectState os;
    API_DatabaseInfo db = {};
    const GSErrCode dbErr = ACAPI_Database_GetCurrentDatabase (&db);
    os.Add ("databaseErr", static_cast<Int32> (dbErr));
    os.Add ("databaseTypeId", static_cast<Int32> (db.typeID));
    os.Add ("databaseIndex", static_cast<Int32> (db.index));
    os.Add ("databaseUnId", APIGuidToString (db.databaseUnId.elemSetId));
    API_WindowInfo win = {};
    const GSErrCode winErr = ACAPI_Window_GetCurrentWindow (&win);
    os.Add ("windowErr", static_cast<Int32> (winErr));
    os.Add ("windowTypeId", static_cast<Int32> (win.typeID));
    const auto& results = os.AddList<GS::ObjectState> ("elements");
    for (const API_Guid& guid : guids) {
        GS::ObjectState r;
        r.Add ("guid", APIGuidToString (guid));
        API_Elem_Head head = {};
        head.guid = guid;
        r.Add ("getHeaderErr", static_cast<Int32> (ACAPI_Element_GetHeader (&head)));
        API_Element element = {};
        element.header.guid = guid;
        const GSErrCode getErr = ACAPI_Element_Get (&element);
        r.Add ("getErr", static_cast<Int32> (getErr));
        if (getErr == NoError) {
            r.Add ("type", GetElementTypeNonLocalizedName (GetElemTypeId (element.header)));
            r.Add ("floorIndex", static_cast<Int32> (element.header.floorInd));
            r.Add ("layerIndex", static_cast<Int32> (GetAttributeIndex (element.header.layer)));
        }
        results (r);
    }
    return os;
}

GS::ObjectState ProbeElementAccessCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);
    GS::Array<API_Guid> guids;
    for (const GS::ObjectState& e : elements) {
        const GS::ObjectState* elementId = e.Get ("elementId");
        if (elementId != nullptr) {
            guids.Push (GetGuidFromObjectState (*elementId));
        }
    }
    GS::ObjectState response;
    response.Add ("outside", ProbeElementAccessSnapshot (guids));
    GS::ObjectState inside;
    const GSErrCode undoErr = ACAPI_CallUndoableCommand ("Probe Element Access", [&] () -> GSErrCode {
        inside = ProbeElementAccessSnapshot (guids);
        return APIERR_CANCEL;
    });
    response.Add ("inside", inside);
    response.Add ("undoableCommandResult", static_cast<Int32> (undoErr));
    return response;
}

// ============================================================================
// SetStairFloorPlanDisplay: changes fpdLayout / rcpdLayout of existing stairs with
// ACAPI_Element_Change (mask on fpdLayout / rcpdLayout only, no memo) and reads them back.
// ============================================================================

SetStairFloorPlanDisplayCommand::SetStairFloorPlanDisplayCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String SetStairFloorPlanDisplayCommand::GetName () const
{
    return "SetStairFloorPlanDisplay";
}

GS::Optional<GS::UniString> SetStairFloorPlanDisplayCommand::GetInputParametersSchema () const
{
    return GS::UniString (R"({
        "type": "object",
        "properties": {
            "elements": {
                "type": "array",
                "description": "The Stair elements.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            },
            "floorPlanDisplay": )") + GS::UniString (StairFloorPlanDisplaySchema) + R"(
        },
        "additionalProperties": false,
        "required": ["elements", "floorPlanDisplay"]
    })";
}

GS::Optional<GS::UniString> SetStairFloorPlanDisplayCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "stairs": {
                "type": "array",
                "description": "Per stair: the ModifyStairs result (elementId - new after a recreate -, method changeParameters | change | recreate, notKept) and the read-back floor plan / ceiling plan display; or an error.",
                "items": { "type": "object" }
            }
        },
        "additionalProperties": false,
        "required": ["stairs"]
    })";
}

// Copies one field of any type (used to forward floorPlanDisplay without applyTo).
static void CopyObjectStateField (const GS::ObjectState& from, const GS::String& key, GS::ObjectState& to)
{
    switch (from.GetType (key)) {
        case GS::ObjectState::Bool:   { bool v = false; from.Get (key, v); to.Add (key, v); break; }
        case GS::ObjectState::Int:
        case GS::ObjectState::UInt:   { Int32 v = 0; from.Get (key, v); to.Add (key, v); break; }
        case GS::ObjectState::Real:   { double v = 0.0; from.Get (key, v); to.Add (key, v); break; }
        case GS::ObjectState::String: { GS::UniString v; from.Get (key, v); to.Add (key, v); break; }
        case GS::ObjectState::Object: { const GS::ObjectState* v = from.Get (key); if (v != nullptr) to.Add (key, *v); break; }
        default: break;
    }
}

// Live 2026-10-22: ACAPI_Element_Change masked to fpdLayout answered NoError and changed nothing.
// The command now goes through ModifyStairs (ChangeParameters -> Change -> recreate, with read-back).
GS::ObjectState SetStairFloorPlanDisplayCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& processControl) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);
    const GS::ObjectState* displayOs = parameters.Get ("floorPlanDisplay");
    GS::ObjectState response;
    const auto& stairs = response.AddList<GS::ObjectState> ("stairs");
    if (displayOs == nullptr) {
        stairs (CreateErrorResponse (APIERR_BADPARS, "floorPlanDisplay is missing"));
        return response;
    }
    bool toFloorPlan = true, toCeiling = false;
    GS::Array<GS::UniString> applyTo;
    if (displayOs->Get ("applyTo", applyTo) && !applyTo.IsEmpty ()) {
        toFloorPlan = false;
        for (const GS::UniString& a : applyTo) {
            if (a.IsEqual ("FloorPlan")) toFloorPlan = true;
            else if (a.IsEqual ("CeilingPlan")) toCeiling = true;
        }
    }
    GS::ObjectState layout;
    displayOs->EnumerateFields ([&] (const GS::String& key) {
        if (key != "applyTo") CopyObjectStateField (*displayOs, key, layout);
    });
    GS::ObjectState stair;
    if (toFloorPlan) stair.Add ("fpdLayout", layout);
    if (toCeiling) stair.Add ("rcpdLayout", layout);

    GS::ObjectState modify;
    const auto& items = modify.AddList<GS::ObjectState> ("stairs");
    for (const GS::ObjectState& e : elements) {
        GS::ObjectState item;
        if (const GS::ObjectState* id = e.Get ("elementId"); id != nullptr) item.Add ("elementId", *id);
        item.Add ("stair", stair);
        items (item);
    }
    const GS::ObjectState modified = ModifyStairsCommand ().Execute (modify, processControl);
    GS::Array<GS::ObjectState> results;
    modified.Get ("stairs", results);
    for (const GS::ObjectState& r : results) {
        GS::ObjectState out = r;
        if (const GS::ObjectState* id = r.Get ("elementId"); id != nullptr) {
            API_Element readBack = {};
            readBack.header.guid = GetGuidFromObjectState (*id);
            if (ACAPI_Element_Get (&readBack) == NoError) {
                out.Add ("floorPlanDisplay", CreateStairLayoutObjectState (readBack.stair.fpdLayout));
                out.Add ("ceilingPlanDisplay", CreateStairLayoutObjectState (readBack.stair.rcpdLayout));
            }
        }
        stairs (out);
    }
    return response;
}

// ============================================================================
// GetStairDetails / ModifyStairs (ADR-002 kap. 12): every API_StairType field, the placed
// subelements, the stair polylines and a "createRequest" that CreateStairs turns back into the
// same stair (used by the ModifyStairs recreate).
// ============================================================================

static GS::ObjectState CreateStairBoundaryObjectState (const API_StairBoundaryData& b, const API_Plane3D& plane)
{
    GS::ObjectState os;
    os.Add ("isCustom", b.isCustom);
    os.Add ("nCoords", b.polygon.nCoords);
    const auto& coords = os.AddList<GS::ObjectState> ("globalCoords");
    if (b.coords != nullptr) {
        const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (b.coords)) / static_cast<GSSize> (sizeof (API_Coord));
        for (Int32 k = 1; k <= b.polygon.nCoords && k < handleCount; ++k) {
            coords (Create2DCoordinateObjectState (StairLocalToGlobal (plane, (*b.coords)[k])));
        }
    }
    const GSSize nv = StairPtrCount (b.vertexData);
    const auto& vertices = os.AddList<GS::ObjectState> ("vertexData");
    for (GSSize i = 0; i < nv; ++i) {
        GS::ObjectState v;
        v.Add ("index", static_cast<Int32> (i));
        v.Add ("type", GS::UniString (StairPolyTypeName (b.vertexData[i].type)));
        v.Add ("zValue", b.vertexData[i].zValue);
        vertices (v);
    }
    const GSSize ne = StairPtrCount (b.edgeData);
    const auto& edges = os.AddList<GS::ObjectState> ("edgeData");
    for (GSSize i = 0; i < ne; ++i) {
        GS::ObjectState e;
        e.Add ("index", static_cast<Int32> (i));
        e.Add ("type", GS::UniString (StairPolyTypeName (b.edgeData[i].type)));
        e.Add ("visible", b.edgeData[i].visible);
        edges (e);
    }
    return os;
}

static double StairGlobalPolylineLength (const API_StairPolylineData& line)
{
    double length = 0.0;
    if (line.coords == nullptr) return length;
    const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (line.coords)) / static_cast<GSSize> (sizeof (API_Coord));
    for (Int32 k = 2; k <= line.polygon.nCoords && k < handleCount; ++k) {
        length += std::hypot ((*line.coords)[k].x - (*line.coords)[k - 1].x, (*line.coords)[k].y - (*line.coords)[k - 1].y);
    }
    return length;
}

// The treads (and landing finishes) of a placed stair as its 3D model has them; runOnly: only the
// treads of the flights (API_StairTreadType::role Run).
static std::vector<StairRailingGeometry::Tread> GetStairTreads3D (const API_ElementMemo& memo, bool runOnly)
{
    std::vector<StairRailingGeometry::Tread> treads;
    const GSSize n = StairPtrCount (memo.stairTreads);
    for (GSSize i = 0; i < n; ++i) {
        if (runOnly && memo.stairTreads[i].role != APISR_Run) continue;
        GS::Array<API_Coord3D> vertices;
        if (GetElementVertices3D (memo.stairTreads[i].head, vertices) != NoError || vertices.IsEmpty ()) continue;
        std::vector<StairRailingGeometry::P3> v;
        for (const API_Coord3D& c : vertices) v.push_back ({ c.x, c.y, c.z });
        StairRailingGeometry::Tread t = StairRailingGeometry::MakeTread (v);
        if (StairRailingGeometry::PolygonArea (t.hull) > 0.05) treads.push_back (t);
    }
    return treads;
}

// The real going of a placed stair (API_StairType::treadDepth reads back 1.0 - live AC29, all 46
// stairs of the user's project on 2026-12-05): measured on the run treads of its 3D model
// (StairRailingGeometry::GoingFromTreads). 0 when the stair has no tread finish in 3D.
static double MeasureStairGoing (const API_Element& element, const API_ElementMemo& memo)
{
    double spread = 0.0;
    return StairRailingGeometry::GoingFromTreads (GetStairTreads3D (memo, true), element.stair.riserHeight, spread);
}

// The stair settings as GetStairDetails reports them: treadDepth = the measured going.
static GS::ObjectState ReadStairTypeMeasured (const API_Element& element, const API_ElementMemo& memo, API_StairType settings, bool includeReadOnly)
{
    const double going = MeasureStairGoing (element, memo);
    if (going > 0.0) settings.treadDepth = going;
    return ReadStairType (settings, includeReadOnly);
}

// A CreateStairs item that rebuilds the stair: global baseline, absolute z + home story, the
// turns / segments of every inner point / edge and the full writable "stair" settings (defaults
// filled from the placed subelements; treadDepth from the baseline because it reads back as 1.0).
static GS::ObjectState BuildStairCreateRequest (const API_Element& element, const API_ElementMemo& memo, API_StairType settings, const Stories& /*stories*/, bool treadDepthRequested)
{
    GS::ObjectState req;
    const API_StairPolylineData& line = memo.stairBaseLine;
    const Int32 nCoords = line.polygon.nCoords;
    const auto& points = req.AddList<GS::ObjectState> ("baseLinePoints");
    if (line.coords != nullptr) {
        for (Int32 k = 1; k <= nCoords; ++k) {
            points (Create2DCoordinateObjectState (StairLocalToGlobal (element.stair.basePlane, (*line.coords)[k])));
        }
    }
    req.Add ("zCoordinate", StairAbsoluteBaseZ (element));
    req.Add ("floorIndex", static_cast<Int32> (element.header.floorInd));
    const Int32 vOffset = StairDataIndexOffset (line.vertexData, nCoords);
    const auto& turns = req.AddList<GS::ObjectState> ("turns");
    if (vOffset >= 0) {
        const GSSize nv = StairPtrCount (line.vertexData);
        for (Int32 k = 2; k <= nCoords - 1; ++k) {
            const Int32 index = k - 1 + vOffset;
            if (index < 0 || index >= nv) continue;
            const API_StairPolylineVertexData& v = line.vertexData[index];
            GS::ObjectState t;
            t.Add ("pointIndex", k - 1);
            t.Add ("type", GS::UniString (StairTurnTypeName (v.turnType)));
            t.Add ("winderStepsBackward", v.winderStepNumBackward);
            t.Add ("winderStepsForward", v.winderStepNumForward);
            t.Add ("numOfWindersType", StairEnumName (StairWinderNumTypeTable, v.numOfWindersType));
            t.Add ("winderType", StairEnumName (StairWinderTypeTable, v.winderType));
            t.Add ("riserOffsetType", StairEnumName (StairRiserOffsetTypeTable, v.innerWidthOffsetType));
            t.Add ("dividedLandingWinderMode", StairEnumName (StairDLWinderNumTypeTable, v.dividedLandingNumOfWindersType));
            if (v.dividedLandingFixedNumOfSteps >= 1) t.Add ("dividedLandingStepNum", v.dividedLandingFixedNumOfSteps);
            t.Add ("landingStartOffset", std::max (0.0, v.minLandingStartEdgeOffset));
            t.Add ("landingEndOffset", std::max (0.0, v.minLandingEndEdgeOffset));
            t.Add ("symmetricalLandingOffset", v.symmetricalLandingOffset);
            turns (t);
        }
    }
    const Int32 eOffset = StairDataIndexOffset (line.edgeData, nCoords - 1);
    const auto& segments = req.AddList<GS::ObjectState> ("segments");
    if (eOffset >= 0) {
        const GSSize ne = StairPtrCount (line.edgeData);
        for (Int32 k = 1; k <= nCoords - 1; ++k) {
            const Int32 index = k - 1 + eOffset;
            if (index < 0 || index >= ne) continue;
            GS::ObjectState sgm;
            sgm.Add ("edgeIndex", k - 1);
            sgm.Add ("type", GS::UniString (StairSegmentTypeName (line.edgeData[index].segmentType)));
            segments (sgm);
        }
    }
    FillStairDefaultsFromSubelements (settings, memo);
    if (!treadDepthRequested) {
        // The going measured on the treads (with treadDepthLocked it is what keeps every flight and
        // landing as long as it was - live 2026-12-05: 6.52 / 19 = 0.343 from the baseline made the
        // recreate shorten the last flight 2.61 -> 2.54). The baseline estimate only without treads.
        const double going = MeasureStairGoing (element, memo);
        if (going > 0.0) {
            settings.treadDepth = going;
        } else if (settings.stepNum > 1) {
            const double baseLength = StairGlobalPolylineLength (line);
            if (baseLength > 0.0) settings.treadDepth = baseLength / static_cast<double> (settings.stepNum - 1);
        }
    }
    req.Add ("stair", ReadStairType (settings, false));
    return req;
}

static GS::ObjectState BuildStairDetails (const API_Element& element, const API_ElementMemo& memo, const Stories& stories)
{
    API_StairType stair = element.stair;
    GS::ObjectState os;
    os.Add ("elementId", CreateGuidObjectState (element.header.guid));
    os.Add ("floorIndex", static_cast<Int32> (element.header.floorInd));
    const double zBottom = StairAbsoluteBaseZ (element);
    os.Add ("zCoordinate", zBottom);
    os.Add ("zTop", zBottom + stair.totalHeight);
    {
        const double going = MeasureStairGoing (element, memo);
        API_StairType reported = stair;
        if (going > 0.0) reported.treadDepth = going;
        os.Add ("stair", ReadStairType (reported, true));
        os.Add ("treadDepthApi", stair.treadDepth);
        os.Add ("treadDepthSource", GS::UniString (going > 0.0 ? "treads3D" : "api (no treads in 3D)"));
    }
    {
        GS::ObjectState sub;
        GS::Array<GS::UniString> errors;
        const auto& treads = sub.AddList<GS::ObjectState> ("treads");
        for (GSSize i = 0; i < StairPtrCount (memo.stairTreads); ++i) {
            GS::ObjectState t;
            t.Add ("index", static_cast<Int32> (i));
            StairFieldMapper m (t, true, errors);
            MapStairTread (m, memo.stairTreads[i]);
            treads (t);
        }
        const auto& risers = sub.AddList<GS::ObjectState> ("risers");
        for (GSSize i = 0; i < StairPtrCount (memo.stairRisers); ++i) {
            GS::ObjectState r;
            r.Add ("index", static_cast<Int32> (i));
            StairFieldMapper m (r, true, errors);
            MapStairRiser (m, memo.stairRisers[i]);
            risers (r);
        }
        const auto& structures = sub.AddList<GS::ObjectState> ("structures");
        for (GSSize i = 0; i < StairPtrCount (memo.stairStructures); ++i) {
            GS::ObjectState s;
            s.Add ("index", static_cast<Int32> (i));
            StairFieldMapper m (s, true, errors);
            MapStairStructure (m, memo.stairStructures[i]);
            structures (s);
        }
        os.Add ("subelements", sub);
    }
    os.Add ("baseLine", CreateStairPolylineObjectState (memo.stairBaseLine));
    os.Add ("walkingLine", CreateStairPolylineObjectState (memo.stairWalkingLine));
    os.Add ("customWalkingLine", CreateStairPolylineObjectState (memo.stairCustomWalkLine));
    os.Add ("centerWalkingLine", CreateStairPolylineObjectState (memo.stairCenterWalkLine));
    os.Add ("leftBoundary", CreateStairBoundaryObjectState (memo.stairBoundary[0], stair.basePlane));
    os.Add ("rightBoundary", CreateStairBoundaryObjectState (memo.stairBoundary[1], stair.basePlane));
    os.Add ("baseLineLength", StairGlobalPolylineLength (memo.stairBaseLine));
    if (stair.stepNum > 1) {
        os.Add ("goingFromBaseLine", StairGlobalPolylineLength (memo.stairBaseLine) / static_cast<double> (stair.stepNum - 1));
    }
    os.Add ("createRequest", BuildStairCreateRequest (element, memo, element.stair, stories, false));
    return os;
}

GetStairDetailsCommand::GetStairDetailsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String GetStairDetailsCommand::GetName () const
{
    return "GetStairDetails";
}

GS::Optional<GS::UniString> GetStairDetailsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "elements": {
                "type": "array",
                "description": "The Stair elements.",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["elements"]
    })";
}

GS::Optional<GS::UniString> GetStairDetailsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "stairs": {
                "type": "array",
                "description": "Per stair: 'stair' = every API_StairType member under its API name (read-only ones included), 'subelements' (treads / risers / structures as placed), baseLine / walkingLine / customWalkingLine / centerWalkingLine / left and right boundary, and 'createRequest' - a CreateStairs item that rebuilds the stair; or an error.",
                "items": { "type": "object" }
            }
        },
        "additionalProperties": false,
        "required": ["stairs"]
    })";
}

GS::ObjectState GetStairDetailsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& /*processControl*/) const
{
    GS::Array<GS::ObjectState> elements;
    parameters.Get ("elements", elements);
    GS::ObjectState response;
    const auto& stairs = response.AddList<GS::ObjectState> ("stairs");
    const Stories stories = GetStories ();
    for (const GS::ObjectState& elementObj : elements) {
        const GS::ObjectState* elementId = elementObj.Get ("elementId");
        if (elementId == nullptr) { stairs (CreateErrorResponse (APIERR_BADPARS, "elementId is missing")); continue; }
        API_Element element = {};
        element.header.guid = GetGuidFromObjectState (*elementId);
        GSErrCode err = ACAPI_Element_Get (&element);
        if (err != NoError) { stairs (CreateErrorResponse (err, "Failed to get element")); continue; }
        if (GetElemTypeId (element.header) != API_StairID) { stairs (CreateErrorResponse (APIERR_BADID, "Element is not a Stair")); continue; }
        API_ElementMemo memo = {};
        const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
        err = ACAPI_Element_GetMemo (element.header.guid, &memo, APIMemoMask_All);
        if (err != NoError) { stairs (CreateErrorResponse (err, "Failed to get element memo")); continue; }
        stairs (BuildStairDetails (element, memo, stories));
    }
    return response;
}

// ----------------------------------------------------------------------------

ModifyStairsCommand::ModifyStairsCommand () :
    CommandBase (CommonSchema::Used)
{
}

GS::String ModifyStairsCommand::GetName () const
{
    return "ModifyStairs";
}

GS::Optional<GS::UniString> ModifyStairsCommand::GetInputParametersSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "stairs": {
                "type": "array",
                "items": {
                    "type": "object",
                    "properties": {
                        "elementId": { "$ref": "#/ElementId" },
                        "stair": { "type": "object", "description": "Any writable API_StairType member under its API name, nested as GetStairDetails returns it (coverage: docs/private/stair-field-map.md). Only the given fields change. Read-only keys (as GetStairDetails gives them) are skipped and listed in ignoredReadOnly." },
                        "baseLinePoints": { "type": "array", "items": { "$ref": "#/Coordinate2D" }, "minItems": 2, "description": "New baseline (global). A pure translation of the current baseline (same count, same offset of every point) moves the stair in place; any other change recreates it. With the same number of points the current turns / segments are kept unless turns / segments are given." },
                        "extendBaseLine": {
                            "type": "object",
                            "description": "Lengthens (positive) or shortens (negative) the first and / or last baseline edge along its direction, in meters. Applied to baseLinePoints when given, otherwise to the current baseline. Recreates the stair (turns, segments and the locked going kept). With treadDepthLocked Archicad fills a flight with whole goings, so the recreate is checked (checkShape) and fails with the original kept when a flight or landing would change; use moveBy to move the stair, or adjustTreadDepth on a single flight.",
                            "properties": {
                                "start": { "type": "number", "description": "Moves the first point backwards along the first edge." },
                                "end": { "type": "number", "description": "Moves the last point forwards along the last edge." }
                            },
                            "additionalProperties": false
                        },
                        "moveBy": { "$ref": "#/Coordinate3D", "description": "Moves the stair by this vector (x, y, z in meters) in place (APIEdit_Drag, the settings stay). Combined with baseLinePoints / extendBaseLine it shifts the new baseline." },
                        "zCoordinate": { "type": "number", "description": "New absolute base z. Alone (with or without moveBy / a translated baseline) the stair is moved in place; with floorIndex or a changed shape it is recreated." },
                        "floorIndex": { "type": "integer", "description": "New home story (with zCoordinate). Recreates the stair." },
                        "turns": { "type": "array", "items": { "type": "object" }, "description": "As in CreateStairs (all inner points; missing ones keep what Archicad derives). Recreates the stair." },
                        "segments": { "type": "array", "items": { "type": "object" }, "description": "As in CreateStairs. Recreates the stair." },
                        "subelements": {
                            "type": "object",
                            "description": "Experimental (NOT verified live): fields of single placed subelements, by their index in GetStairDetails.subelements, changed through the stair memo (APIMemoMask_StairTread / Riser / Structure). Only when the stair is not recreated.",
                            "properties": {
                                "treads": { "type": "array", "items": { "type": "object" } },
                                "risers": { "type": "array", "items": { "type": "object" } },
                                "structures": { "type": "array", "items": { "type": "object" } }
                            },
                            "additionalProperties": false
                        },
                        "adjustTreadDepth": { "type": "boolean", "description": "With extendBaseLine on a single straight flight: the going grows so that the same number of steps fills the longer flight (new going = going + extension / run treads). Refused on a stair with more flights (one going serves all of them)." },
                        "checkShape": { "type": "boolean", "description": "Default true unless the request changes the shape (baseLinePoints, turns, segments, adjustTreadDepth, heights / going / width / tread / riser / line settings): after a recreate the treads of the 3D model must keep their size, height and spacing (every flight and landing its length, 1 mm; the tread at an extended end may change), otherwise the new stair is deleted and the item fails with the original kept." },
                        "forceRecreate": { "type": "boolean", "description": "Recreate instead of changing the stair in place." },
                        "recreateIfChangeFails": { "type": "boolean", "description": "Default true: when the in-place change is refused or not kept, the stair is recreated (new GUID, same position, the identity carried over)." }
                    },
                    "additionalProperties": false,
                    "required": ["elementId"]
                }
            }
        },
        "additionalProperties": false,
        "required": ["stairs"]
    })";
}

GS::Optional<GS::UniString> ModifyStairsCommand::GetRawResponseSchema () const
{
    return R"({
        "type": "object",
        "properties": {
            "stairs": {
                "type": "array",
                "description": "Per stair: status 'modifiedInPlace' (guidChanged tells whether Archicad gave it a new GUID), 'recreated' (new elementId, the replaced one in previousElementId), 'unchanged' (nothing asked) or 'failed' (then 'error' {code, message} at the item level, originalExists / originalUnchanged / differencesFromBefore from a read-back of the stair); method ('changeParameters' | 'change' | 'move' | 'changeParameters+move' | 'recreate' | 'none'), changeError (why the in-place change was not used), notKept (requested settings Archicad did not keep), ignoredReadOnly (read-only keys of the request), verification (position and height read back), identityWarnings (layer, ID, classification, properties not carried over), railings (railings next to a recreated stair with status kept / deleted; the API has no railing-to-stair association, so whether a kept railing still follows the stair is unknown), warnings.",
                "items": { "type": "object" }
            }
        },
        "additionalProperties": false,
        "required": ["stairs"]
    })";
}

static void AddObjectList (GS::ObjectState& os, const char* name, const GS::Array<GS::ObjectState>& items)
{
    const auto& list = os.AddList<GS::ObjectState> (name);
    for (const GS::ObjectState& i : items) list (i);
}

static void AddStringList (GS::ObjectState& os, const char* name, const GS::Array<GS::UniString>& items)
{
    if (items.IsEmpty ()) return;
    const auto& list = os.AddList<GS::UniString> (name);
    for (const GS::UniString& i : items) list (i);
}

template <typename T, typename F>
static GS::Optional<GS::UniString> ApplyStairSubelementRequests (T* items, GSSize count, const GS::Array<GS::ObjectState>& requests, const char* what, F&& map)
{
    for (const GS::ObjectState& r : requests) {
        Int32 index = -1;
        if (!r.Get ("index", index) || index < 0 || index >= count) {
            return GS::UniString::Printf ("subelements.%s: index missing or out of range (0..%d)", what, (int) count - 1);
        }
        GS::Array<GS::UniString> errors;
        GS::Array<GS::UniString> ignored;
        StairFieldMapper m (r, GS::UniString::Printf ("subelements.%s[%d]", what, index), errors, &ignored);
        m.Has ("index");
        map (m, items[index]);
        m.Finish ();
        if (!errors.IsEmpty ()) {
            return JoinStairErrors (errors);
        }
    }
    return {};
}

// The baseline of a placed stair in project coordinates (1-based memo coords -> 0-based list).
static GS::Array<API_Coord> GetStairGlobalBaseLine (const API_Element& element, const API_ElementMemo& memo)
{
    GS::Array<API_Coord> points;
    const API_StairPolylineData& line = memo.stairBaseLine;
    if (line.coords == nullptr) return points;
    const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (line.coords)) / static_cast<GSSize> (sizeof (API_Coord));
    for (Int32 k = 1; k <= line.polygon.nCoords && k < handleCount; ++k) {
        points.Push (StairLocalToGlobal (element.stair.basePlane, (*line.coords)[k]));
    }
    return points;
}

// The 2D box of a stair (baseline and both boundaries, project coordinates).
static void GetStairBox2D (const API_Element& element, const API_ElementMemo& memo, API_Box& box)
{
    box.xMin = box.yMin = 1e30;
    box.xMax = box.yMax = -1e30;
    const auto add = [&] (const API_Coord& c) {
        box.xMin = std::min (box.xMin, c.x); box.xMax = std::max (box.xMax, c.x);
        box.yMin = std::min (box.yMin, c.y); box.yMax = std::max (box.yMax, c.y);
    };
    for (const API_Coord& c : GetStairGlobalBaseLine (element, memo)) add (c);
    for (int side = 0; side < 2; ++side) {
        const API_StairBoundaryData& b = memo.stairBoundary[side];
        if (b.coords == nullptr) continue;
        const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (b.coords)) / static_cast<GSSize> (sizeof (API_Coord));
        for (Int32 k = 1; k <= b.polygon.nCoords && k < handleCount; ++k) {
            add (StairLocalToGlobal (element.stair.basePlane, (*b.coords)[k]));
        }
    }
}

// Railings whose reference line runs within 0.5 m of the stair's 2D box on its home story, and the
// railings ACAPI_Grouping_GetConnectedElements gives for the stair (not documented for a stair -
// tried, its error ignored). The API has no railing-to-stair association field; these are the
// railings a recreate may affect.
static GS::Array<API_Guid> CollectRailingsNearStair (const API_Element& element, const API_ElementMemo& memo)
{
    GS::Array<API_Guid> result;
    API_Box box = {};
    GetStairBox2D (element, memo, box);
    if (box.xMin > box.xMax) return result;
    constexpr double Margin = 0.5;
    GS::Array<API_Guid> railings;
    if (ACAPI_Element_GetElemList (API_RailingID, &railings) != NoError) return result;
    for (const API_Guid& guid : railings) {
        API_Element railing = {};
        railing.header.guid = guid;
        if (ACAPI_Element_Get (&railing) != NoError || railing.header.floorInd != element.header.floorInd) continue;
        API_ElementMemo railingMemo = {};
        const GS::OnExit railingGuard ([&railingMemo] () { ACAPI_DisposeElemMemoHdls (&railingMemo); });
        if (ACAPI_Element_GetMemo (guid, &railingMemo, APIMemoMask_Polygon) != NoError || railingMemo.coords == nullptr) continue;
        const GSSize n = BMGetHandleSize (reinterpret_cast<GSConstHandle> (railingMemo.coords)) / static_cast<GSSize> (sizeof (API_Coord));
        bool isNear = false;
        for (GSSize k = 1; k < n && !isNear; ++k) {
            const API_Coord& c = (*railingMemo.coords)[k];
            isNear = c.x >= box.xMin - Margin && c.x <= box.xMax + Margin && c.y >= box.yMin - Margin && c.y <= box.yMax + Margin;
        }
        if (isNear) result.Push (guid);
    }
    GS::Array<API_Guid> connected;
    if (ACAPI_Grouping_GetConnectedElements (element.header.guid, API_RailingID, &connected) == NoError) {
        for (const API_Guid& guid : connected) {
            if (!result.Contains (guid)) result.Push (guid);
        }
    }
    return result;
}

// Moves the stair in place (APIEdit_Drag); `guid` gets the GUID Archicad answers with.
static GSErrCode DragStair (API_Guid& guid, double dx, double dy, double dz)
{
    GS::Array<API_Neig> toEdit = { API_Neig (guid) };
    API_EditPars editPars = {};
    editPars.typeID = APIEdit_Drag;
    editPars.endC.x = dx;
    editPars.endC.y = dy;
    editPars.endC.z = dz;
    editPars.withDelete = true;
    const GSErrCode err = ACAPI_Element_Edit (&toEdit, editPars);
    if (err == NoError && !toEdit.IsEmpty () && toEdit[0].guid != APINULLGuid) {
        guid = toEdit[0].guid;
    }
    return err;
}

// Position of a placed stair against the asked one: first baseline point and absolute base z.
static GS::ObjectState VerifyStairPosition (const API_Guid& guid, const API_Coord& askedFirst, double askedZ, double& offXY, double& offZ)
{
    GS::ObjectState v;
    offXY = 0.0;
    offZ = 0.0;
    API_Element placed = {};
    placed.header.guid = guid;
    API_Coord first = {};
    if (ACAPI_Element_Get (&placed) != NoError || !GetStairFirstPointGlobal (guid, first)) {
        v.Add ("readBack", false);
        offXY = 1e9;
        return v;
    }
    offXY = std::hypot (first.x - askedFirst.x, first.y - askedFirst.y);
    offZ = StairAbsoluteBaseZ (placed) - askedZ;
    v.Add ("firstPoint", Create2DCoordinateObjectState (first));
    v.Add ("firstPointOffset", offXY);
    v.Add ("zCoordinate", StairAbsoluteBaseZ (placed));
    v.Add ("zOffset", offZ);
    v.Add ("totalHeight", placed.stair.totalHeight);
    v.Add ("stepNum", static_cast<Int32> (placed.stair.stepNum));
    v.Add ("riserHeight", placed.stair.riserHeight);
    return v;
}

// The settings and position of the stair as they are now (defaults filled from the subelements),
// to tell whether a failed attempt left the stair as it was.
static GS::Optional<GS::ObjectState> ReadStairSettingsNow (const API_Guid& guid)
{
    API_Element now = {};
    now.header.guid = guid;
    API_ElementMemo nowMemo = {};
    const GS::OnExit nowGuard ([&nowMemo] () { ACAPI_DisposeElemMemoHdls (&nowMemo); });
    if (ACAPI_Element_Get (&now) != NoError || ACAPI_Element_GetMemo (guid, &nowMemo, APIMemoMask_All) != NoError) {
        return {};
    }
    FillStairDefaultsFromSubelements (now.stair, nowMemo);
    GS::ObjectState os = ReadStairTypeMeasured (now, nowMemo, now.stair, false);
    os.Add ("zCoordinate", StairAbsoluteBaseZ (now));
    os.Add ("layerIndex", GetAttributeIndex (now.header.layer));
    GS::ObjectState points;
    Int32 k = 0;
    for (const API_Coord& c : GetStairGlobalBaseLine (now, nowMemo)) {
        const std::string key = "p" + std::to_string (k++);
        points.Add (GS::String (key.c_str ()), Create2DCoordinateObjectState (c));
    }
    os.Add ("baseLinePoints", points);
    return os;
}

static GS::ObjectState CreateStairFailure (GSErrCode code, const GS::UniString& message, const API_Guid& originalGuid, const GS::Optional<GS::ObjectState>& settingsBefore)
{
    GS::ObjectState failure = CreateErrorResponse (code, message);
    failure.Add ("status", GS::UniString ("failed"));
    failure.Add ("previousElementId", CreateGuidObjectState (originalGuid));
    // Whether the stair is as it was: its settings and position read again and compared.
    bool unchanged = false;
    const GS::Optional<GS::ObjectState> now = ReadStairSettingsNow (originalGuid);
    if (now.HasValue () && settingsBefore.HasValue ()) {
        GS::Array<GS::UniString> differences;
        CollectNotKept (settingsBefore.Get (), now.Get (), "stair", differences);
        unchanged = differences.IsEmpty ();
        AddStringList (failure, "differencesFromBefore", differences);
    }
    failure.Add ("originalExists", now.HasValue ());
    failure.Add ("originalUnchanged", unchanged);
    return failure;
}

GS::ObjectState ModifyStairsCommand::Execute (const GS::ObjectState& parameters, GS::ProcessControl& processControl) const
{
    GS::Array<GS::ObjectState> items;
    parameters.Get ("stairs", items);
    GS::ObjectState response;
    const auto& results = response.AddList<GS::ObjectState> ("stairs");
    const Stories stories = GetStories ();

    for (const GS::ObjectState& item : items) {
        const GS::ObjectState* elementId = item.Get ("elementId");
        if (elementId == nullptr) { results (CreateErrorResponse (APIERR_BADPARS, "elementId is missing")); continue; }
        API_Element element = {};
        element.header.guid = GetGuidFromObjectState (*elementId);
        GSErrCode err = ACAPI_Element_Get (&element);
        if (err != NoError) { results (CreateErrorResponse (err, "Failed to get element")); continue; }
        if (GetElemTypeId (element.header) != API_StairID) { results (CreateErrorResponse (APIERR_BADID, "Element is not a Stair")); continue; }
        API_ElementMemo memo = {};
        const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
        err = ACAPI_Element_GetMemo (element.header.guid, &memo, APIMemoMask_All);
        if (err != NoError) { results (CreateErrorResponse (err, "Failed to get element memo")); continue; }
        const API_Guid originalGuid = element.header.guid;
        const GS::Optional<GS::ObjectState> settingsBefore = ReadStairSettingsNow (originalGuid);

        // The settings to write: placed values (defaults filled from the subelements) + the request.
        API_Element work = element;
        FillStairDefaultsFromSubelements (work.stair, memo);
        // treadDepth reads back 1.0; the going measured on the treads is the current value (what
        // GetStairDetails reports, so the same value sent back is no change).
        const double measuredGoing = MeasureStairGoing (element, memo);
        if (measuredGoing > 0.0) work.stair.treadDepth = measuredGoing;
        const std::vector<StairRailingGeometry::Tread> treadsBefore = GetStairTreads3D (memo, false);
        const GS::ObjectState* stairRequest = item.Get ("stair");
        GS::HashSet<GS::String> touched;
        GS::Array<GS::UniString> ignoredReadOnly;
        if (stairRequest != nullptr) {
            const GS::Array<GS::UniString> errors = WriteStairTypeRequest (work.stair, *stairRequest, &touched, &ignoredReadOnly);
            if (!errors.IsEmpty ()) { results (CreateStairFailure (APIERR_BADPARS, JoinStairErrors (errors), originalGuid, settingsBefore)); continue; }
        }

        bool forceRecreate = false;
        item.Get ("forceRecreate", forceRecreate);
        bool recreateIfChangeFails = true;
        item.Get ("recreateIfChangeFails", recreateIfChangeFails);

        // ---- The asked position and shape --------------------------------------------------------
        const GS::Array<API_Coord> currentPoints = GetStairGlobalBaseLine (element, memo);
        const double currentZ = StairAbsoluteBaseZ (element);
        GS::Array<API_Coord> askedPoints = currentPoints;
        {
            GS::Array<GS::ObjectState> list;
            if (item.Get ("baseLinePoints", list)) {
                askedPoints.Clear ();
                for (const GS::ObjectState& p : list) askedPoints.Push (Get2DCoordinateFromObjectState (p));
            }
        }
        double askedZ = currentZ;
        item.Get ("zCoordinate", askedZ);
        GS::UniString inputError;
        if (askedPoints.GetSize () < 2) inputError = "The stair has no baseline to change.";
        if (const GS::ObjectState* ext = item.Get ("extendBaseLine"); ext != nullptr && inputError.IsEmpty ()) {
            double start = 0.0, end = 0.0;
            ext->Get ("start", start);
            ext->Get ("end", end);
            std::vector<StairRailingGeometry::P2> pts;
            for (const API_Coord& c : askedPoints) pts.push_back ({ c.x, c.y });
            std::string extendError;
            if (!std::isfinite (start) || !std::isfinite (end)) {
                inputError = "extendBaseLine values must be finite.";
            } else if (!StairRailingGeometry::ExtendPolyline (pts, start, end, StairMinEdgeLength, extendError)) {
                inputError = GS::UniString (extendError.c_str ());
            } else {
                for (UIndex i = 0; i < askedPoints.GetSize (); ++i) askedPoints[i] = API_Coord { pts[i].x, pts[i].y };
            }
        }
        if (const GS::ObjectState* move = item.Get ("moveBy"); move != nullptr && inputError.IsEmpty ()) {
            const API_Coord3D d = Get3DCoordinateFromObjectState (*move);
            if (!std::isfinite (d.x) || !std::isfinite (d.y) || !std::isfinite (d.z)) {
                inputError = "moveBy must be finite.";
            } else {
                for (API_Coord& c : askedPoints) { c.x += d.x; c.y += d.y; }
                askedZ += d.z;
            }
        }
        // treadDepthLocked false on a stair whose baseline has collinear inner points (a straight
        // stair with a landing): Archicad merges the collinear points of the unlocked stair and the
        // landings cannot be put back (live 2026-12-05: "Baseline point 1 was not found ...").
        if (inputError.IsEmpty () && element.stair.treadDepthLocked && !work.stair.treadDepthLocked) {
            for (UIndex i = 1; i + 1 < currentPoints.GetSize (); ++i) {
                const double ax = currentPoints[i].x - currentPoints[i - 1].x, ay = currentPoints[i].y - currentPoints[i - 1].y;
                const double bx = currentPoints[i + 1].x - currentPoints[i].x, by = currentPoints[i + 1].y - currentPoints[i].y;
                if (std::fabs (ax * by - ay * bx) <= 1e-6 * std::hypot (ax, ay) * std::hypot (bx, by) && ax * bx + ay * by > 0.0) {
                    inputError = GS::UniString::Printf ("treadDepthLocked false is refused: baseline point %u lies on a straight line (a landing between collinear flights); "
                        "Archicad merges such points when the going is not locked and the landing is lost. Keep treadDepthLocked true and give stair.treadDepth.", i);
                    break;
                }
            }
        }
        // adjustTreadDepth (with extendBaseLine): the going grows so that the same steps fill the
        // longer flight - only for a stair with a single flight (one going serves all flights).
        double adjustedGoing = 0.0;
        bool adjustTreadDepth = false;
        item.Get ("adjustTreadDepth", adjustTreadDepth);
        if (inputError.IsEmpty () && adjustTreadDepth) {
            const GS::ObjectState* ext = item.Get ("extendBaseLine");
            double start = 0.0, end = 0.0;
            if (ext != nullptr) { ext->Get ("start", start); ext->Get ("end", end); }
            const GSSize runTreads = [&] () { GSSize c = 0; for (GSSize i = 0; i < StairPtrCount (memo.stairTreads); ++i) if (memo.stairTreads[i].role == APISR_Run) ++c; return c; } ();
            const GSSize landingTreads = StairPtrCount (memo.stairTreads) - runTreads;
            if (ext == nullptr || (start == 0.0 && end == 0.0)) {
                inputError = "adjustTreadDepth needs extendBaseLine.";
            } else if (measuredGoing <= 0.0 || runTreads == 0) {
                inputError = "adjustTreadDepth: the going of the stair cannot be measured (no treads in its 3D model).";
            } else if (landingTreads > 0 || currentPoints.GetSize () != 2) {
                inputError = "adjustTreadDepth works only on a single straight flight: one going serves every flight, so a longer going would lengthen the other flights too. "
                             "Use moveBy to move the stair, or give baseLinePoints for the whole stair.";
            } else {
                adjustedGoing = measuredGoing + (start + end) / static_cast<double> (runTreads);
                work.stair.treadDepth = adjustedGoing;
                work.stair.treadDepthLocked = true;
            }
        }
        if (!inputError.IsEmpty ()) { results (CreateStairFailure (APIERR_BADPARS, inputError, originalGuid, settingsBefore)); continue; }

        // A translation of the current baseline (every point by the same vector) moves in place.
        constexpr double PosTol = 0.0005;
        double dx = 0.0, dy = 0.0;
        bool sameShape = false;
        {
            std::vector<StairRailingGeometry::P2> cur, ask;
            for (const API_Coord& c : currentPoints) cur.push_back ({ c.x, c.y });
            for (const API_Coord& c : askedPoints) ask.push_back ({ c.x, c.y });
            sameShape = StairRailingGeometry::IsTranslation (cur, ask, PosTol, dx, dy);
        }
        const double dz = askedZ - currentZ;
        const bool moves = sameShape && (std::hypot (dx, dy) > PosTol || std::fabs (dz) > PosTol);
        const bool shapeChange = !sameShape || item.Contains ("floorIndex") || item.Contains ("turns") || item.Contains ("segments");

        GS::ObjectState result;
        result.Add ("previousElementId", CreateGuidObjectState (originalGuid));
        API_Guid finalGuid = originalGuid;
        GS::UniString changeError;
        GS::Array<GS::UniString> warnings;
        bool needRecreate = shapeChange || forceRecreate;
        bool done = !needRecreate;
        GS::UniString method ("none");

        // ---- In place: the settings, then the move -------------------------------------------------
        if (!needRecreate && !touched.IsEmpty ()) {
            API_Element mask = {};
            ACAPI_ELEMENT_MASK_CLEAR (mask);
            SetStairMaskForKeys (mask, touched);
            const auto notKeptOf = [&] (const API_Guid& guid) {
                GS::Array<GS::UniString> notKeptList;
                API_Element rb = {};
                rb.header.guid = guid;
                API_ElementMemo rbMemo = {};
                const GS::OnExit rbGuard ([&rbMemo] () { ACAPI_DisposeElemMemoHdls (&rbMemo); });
                if (ACAPI_Element_Get (&rb) != NoError || ACAPI_Element_GetMemo (guid, &rbMemo, APIMemoMask_All) != NoError) {
                    notKeptList.Push ("stair (read-back failed)");
                    return notKeptList;
                }
                FillStairDefaultsFromSubelements (rb.stair, rbMemo);
                CollectNotKept (*stairRequest, ReadStairTypeMeasured (rb, rbMemo, rb.stair, false), "stair", notKeptList);
                return notKeptList;
            };
            // Live 2026-10-22: ACAPI_Element_Change with a fpdLayout mask answered NoError and
            // changed nothing. So ChangeParameters first (keeps the GUID), read back inside the same
            // undo step; when not kept the step returns APIERR_CANCEL so that Archicad drops it
            // (NOT verified live - the failure report reads the stair again and says whether it is
            // unchanged), then ACAPI_Element_Change the same way, then the recreate.
            GS::Array<GS::UniString> notKeptNow;
            GSErrCode paramErr = NoError;
            ACAPI_CallUndoableCommand ("Modify Stair", [&] () -> GSErrCode {
                GS::Array<API_Guid> guids;
                guids.Push (originalGuid);
                paramErr = ACAPI_Element_ChangeParameters (guids, &work, nullptr, &mask);
                if (paramErr != NoError) return paramErr;
                notKeptNow = notKeptOf (originalGuid);
                return notKeptNow.IsEmpty () ? NoError : APIERR_CANCEL;
            });
            if (paramErr == NoError && notKeptNow.IsEmpty ()) {
                done = true;
                method = "changeParameters";
            } else {
                changeError = paramErr != NoError
                    ? GS::UniString::Printf ("ACAPI_Element_ChangeParameters failed (%d)", (int) paramErr)
                    : "ACAPI_Element_ChangeParameters did not keep: " + JoinStairErrors (notKeptNow);
                API_Element changed = work;
                GSErrCode changeErr = NoError;
                notKeptNow.Clear ();
                ACAPI_CallUndoableCommand ("Modify Stair", [&] () -> GSErrCode {
                    changeErr = ACAPI_Element_Change (&changed, &mask, nullptr, 0, true);
                    if (changeErr != NoError) return changeErr;
                    notKeptNow = notKeptOf (changed.header.guid);
                    return notKeptNow.IsEmpty () ? NoError : APIERR_CANCEL;
                });
                if (changeErr == NoError && notKeptNow.IsEmpty ()) {
                    finalGuid = changed.header.guid;
                    done = true;
                    method = "change";
                } else {
                    changeError += changeErr != NoError
                        ? GS::UniString::Printf ("; ACAPI_Element_Change failed (%d)", (int) changeErr)
                        : "; ACAPI_Element_Change did not keep: " + JoinStairErrors (notKeptNow);
                    done = false;
                    needRecreate = true;
                }
            }
        }

        if (!needRecreate && moves) {
            GSErrCode moveErr = NoError;
            double offXY = 0.0, offZ = 0.0;
            API_Guid movedGuid = finalGuid;
            GS::ObjectState verification;
            ACAPI_CallUndoableCommand ("Move Stair", [&] () -> GSErrCode {
                moveErr = DragStair (movedGuid, dx, dy, dz);
                if (moveErr != NoError) return moveErr;
                verification = VerifyStairPosition (movedGuid, askedPoints[0], askedZ, offXY, offZ);
                return offXY <= PosTol && std::fabs (offZ) <= PosTol ? NoError : APIERR_CANCEL;
            });
            if (moveErr == NoError && offXY <= PosTol && std::fabs (offZ) <= PosTol) {
                finalGuid = movedGuid;
                method = method == "none" ? GS::UniString ("move") : method + "+move";
                result.Add ("verification", verification);
            } else {
                changeError += (changeError.IsEmpty () ? GS::UniString () : GS::UniString ("; ")) + (moveErr != NoError
                    ? GS::UniString::Printf ("moving the stair (APIEdit_Drag) failed (%d)", (int) moveErr)
                    : GS::UniString::Printf ("the moved stair was %.4f m / %.4f m (z) off", offXY, offZ));
                done = false;
                needRecreate = true;
            }
        }

        // Single subelements (experimental): through the stair memo, only without a recreate.
        if (done && item.Contains ("subelements")) {
            const GS::ObjectState* sub = item.Get ("subelements");
            API_ElementMemo subMemo = {};
            const GS::OnExit subGuard ([&subMemo] () { ACAPI_DisposeElemMemoHdls (&subMemo); });
            const UInt64 subMask = APIMemoMask_StairTread | APIMemoMask_StairRiser | APIMemoMask_StairStructure;
            err = ACAPI_Element_GetMemo (finalGuid, &subMemo, subMask);
            GS::Optional<GS::UniString> subErr;
            GS::Array<GS::ObjectState> list;
            if (err != NoError) subErr = GS::UniString::Printf ("reading the subelements failed (%d)", (int) err);
            if (!subErr.HasValue () && sub->Get ("treads", list)) subErr = ApplyStairSubelementRequests (subMemo.stairTreads, StairPtrCount (subMemo.stairTreads), list, "treads", [] (StairFieldMapper& m, API_StairTreadType& t) { MapStairTread (m, t); });
            list.Clear ();
            if (!subErr.HasValue () && sub->Get ("risers", list)) subErr = ApplyStairSubelementRequests (subMemo.stairRisers, StairPtrCount (subMemo.stairRisers), list, "risers", [] (StairFieldMapper& m, API_StairRiserType& r) { MapStairRiser (m, r); });
            list.Clear ();
            if (!subErr.HasValue () && sub->Get ("structures", list)) subErr = ApplyStairSubelementRequests (subMemo.stairStructures, StairPtrCount (subMemo.stairStructures), list, "structures", [] (StairFieldMapper& m, API_StairStructureType& s) { MapStairStructure (m, s); });
            if (subErr.HasValue ()) {
                result.Add ("subelementsError", subErr.Get ());
            } else {
                API_Element current = {};
                current.header.guid = finalGuid;
                API_Element mask = {};
                ACAPI_ELEMENT_MASK_CLEAR (mask);
                GSErrCode subChangeErr = ACAPI_Element_Get (&current);
                if (subChangeErr == NoError) {
                    ACAPI_CallUndoableCommand ("Modify Stair Subelements", [&] () -> GSErrCode {
                        subChangeErr = ACAPI_Element_Change (&current, &mask, &subMemo, subMask, true);
                        return subChangeErr;
                    });
                }
                if (subChangeErr != NoError) {
                    result.Add ("subelementsError", GS::UniString::Printf ("ACAPI_Element_Change with the subelement memo failed (%d)", (int) subChangeErr));
                } else {
                    finalGuid = current.header.guid;
                }
            }
        } else if (needRecreate && item.Contains ("subelements")) {
            warnings.Push ("subelements were not applied: the stair is recreated (change them on the new stair)");
        }

        // ---- Recreate --------------------------------------------------------------------------
        bool recreated = false;
        GS::Array<GS::ObjectState> railingReport;
        // The shape check of the recreate: on unless the request changes the shape on purpose.
        double extendStart = 0.0, extendEnd = 0.0;
        if (const GS::ObjectState* ext = item.Get ("extendBaseLine"); ext != nullptr) { ext->Get ("start", extendStart); ext->Get ("end", extendEnd); }
        bool checkShape = !item.Contains ("baseLinePoints") && !item.Contains ("turns") && !item.Contains ("segments") && adjustedGoing <= 0.0;
        if (stairRequest != nullptr) {
            static const char* const shapeKeys[] = { "totalHeight", "stepNum", "riserHeight", "flightWidth", "treadDepthLocked", "extraTopTread", "extraBottomTread",
                                                     "tread", "riser", "baselinePosition", "baselineOffset", "walkingLinePosition", "walkingLineOffset", "rules" };
            for (const char* key : shapeKeys) if (touched.Contains (key)) checkShape = false;
            double asked = 0.0;
            if (stairRequest->Get ("treadDepth", asked) && std::fabs (asked - (measuredGoing > 0.0 ? measuredGoing : element.stair.treadDepth)) > 1e-6) checkShape = false;
        }
        item.Get ("checkShape", checkShape);
        GS::UniString shapeCheck ("not checked");
        if (needRecreate && !done) {
            if (!shapeChange && !forceRecreate && !recreateIfChangeFails) {
                results (CreateStairFailure (APIERR_GENERAL, changeError + " (recreateIfChangeFails is false).", originalGuid, settingsBefore));
                continue;
            }
            ElementIdentity identity;
            const API_Guid replacedGuid = finalGuid;   // the stair as it is now (an in-place step may have renewed the GUID)
            const GS::Array<GS::UniString> captureErrors = CaptureElementIdentity (replacedGuid, identity);
            const GS::Array<API_Guid> nearRailings = CollectRailingsNearStair (element, memo);

            // The measured going (what Get gives) sent back unchanged is not a request - the
            // recreate takes the measured one again; adjustTreadDepth asks for a new one.
            bool treadDepthRequested = adjustedGoing > 0.0;
            double askedTreadDepth = 0.0;
            if (stairRequest != nullptr && stairRequest->Get ("treadDepth", askedTreadDepth)) {
                treadDepthRequested = treadDepthRequested || std::fabs (askedTreadDepth - (measuredGoing > 0.0 ? measuredGoing : element.stair.treadDepth)) > 1e-6;
            }
            GS::ObjectState createItem = BuildStairCreateRequest (element, memo, work.stair, stories, treadDepthRequested);
            GS::ObjectState request;
            {
                GS::ObjectState merged;
                const auto& points = merged.AddList<GS::ObjectState> ("baseLinePoints");
                for (const API_Coord& c : askedPoints) points (Create2DCoordinateObjectState (c));
                merged.Add ("zCoordinate", askedZ);
                Int32 floor = 0;
                if (item.Get ("floorIndex", floor)) merged.Add ("floorIndex", floor);
                else if (!item.Contains ("zCoordinate") && !item.Contains ("moveBy")) merged.Add ("floorIndex", static_cast<Int32> (element.header.floorInd));
                // Turns / segments: the asked ones; otherwise the current ones while the baseline
                // keeps its number of points (an extended end flight keeps its landings / winders).
                const bool samePointCount = askedPoints.GetSize () == currentPoints.GetSize ();
                GS::Array<GS::ObjectState> list;
                if (item.Get ("turns", list)) AddObjectList (merged, "turns", list);
                else if (samePointCount) { createItem.Get ("turns", list); if (!list.IsEmpty ()) AddObjectList (merged, "turns", list); }
                else if (currentPoints.GetSize () > 2) warnings.Push ("The number of baseline points changed: the turns of the old stair were not carried over (Archicad derives them; give 'turns' to set them).");
                list.Clear ();
                if (item.Get ("segments", list)) AddObjectList (merged, "segments", list);
                else if (samePointCount) { createItem.Get ("segments", list); if (!list.IsEmpty ()) AddObjectList (merged, "segments", list); }
                const GS::ObjectState* settings = createItem.Get ("stair");
                if (settings != nullptr) merged.Add ("stair", *settings);
                merged.Add ("layerIndex", GetAttributeIndex (element.header.layer));
                GS::Array<GS::ObjectState> one;
                one.Push (merged);
                AddObjectList (request, "stairsData", one);
            }
            const GS::ObjectState created = CreateStairsCommand ().Execute (request, processControl);
            GS::Array<GS::ObjectState> createdElements;
            created.Get ("elements", createdElements);
            const GS::ObjectState* newId = createdElements.IsEmpty () ? nullptr : createdElements[0].Get ("elementId");
            if (newId == nullptr) {
                GS::UniString message ("Recreating the stair failed");
                if (!changeError.IsEmpty ()) message += " (after: " + changeError + ")";
                const GS::ObjectState* errorOs = createdElements.IsEmpty () ? nullptr : createdElements[0].Get ("error");
                GS::UniString createMessage;
                if (errorOs != nullptr && errorOs->Get ("message", createMessage)) message += ": " + createMessage;
                results (CreateStairFailure (APIERR_GENERAL, message + ".", originalGuid, settingsBefore));
                continue;
            }
            API_Guid newGuid = GetGuidFromObjectState (*newId);

            // Position check (a shift is dragged back), identity, then the old stair is deleted -
            // one undo step; any failure deletes the new stair and leaves the old one.
            GS::UniString recreateError;
            GS::Array<GS::UniString> identityWarnings;
            GS::ObjectState verification;
            ACAPI_CallUndoableCommand ("Modify Stair (replace)", [&] () -> GSErrCode {
                double offXY = 0.0, offZ = 0.0;
                VerifyStairPosition (newGuid, askedPoints[0], askedZ, offXY, offZ);
                if (offXY > PosTol || std::fabs (offZ) > PosTol) {
                    API_Coord first = {};
                    API_Element placed = {};
                    placed.header.guid = newGuid;
                    if (GetStairFirstPointGlobal (newGuid, first) && ACAPI_Element_Get (&placed) == NoError) {
                        const GSErrCode dragErr = DragStair (newGuid, askedPoints[0].x - first.x, askedPoints[0].y - first.y, askedZ - StairAbsoluteBaseZ (placed));
                        if (dragErr != NoError) {
                            recreateError = GS::UniString::Printf ("the new stair was %.4f m / %.4f m (z) off and moving it back failed (%d)", offXY, offZ, (int) dragErr);
                        }
                    }
                }
                verification = VerifyStairPosition (newGuid, askedPoints[0], askedZ, offXY, offZ);
                if (recreateError.IsEmpty () && (offXY > PosTol || std::fabs (offZ) > PosTol)) {
                    recreateError = GS::UniString::Printf ("the new stair is %.4f m / %.4f m (z) off the asked position", offXY, offZ);
                }
                // The flights and landings must keep their lengths (and the treads their size and
                // height) unless the request changes the shape: compared on the 3D treads, 1 mm.
                if (recreateError.IsEmpty () && checkShape) {
                    API_ElementMemo newMemo = {};
                    const GS::OnExit newMemoGuard ([&newMemo] () { ACAPI_DisposeElemMemoHdls (&newMemo); });
                    if (treadsBefore.empty ()) {
                        shapeCheck = "unavailable (no treads in the 3D model of the old stair)";
                    } else if (ACAPI_Element_GetMemo (newGuid, &newMemo, APIMemoMask_All) == NoError) {
                        std::string why;
                        const double extStart = extendStart, extEnd = extendEnd;
                        if (StairRailingGeometry::CompareTreadShape (treadsBefore, GetStairTreads3D (newMemo, false), 0.001, extStart != 0.0, extEnd != 0.0, why)) {
                            shapeCheck = "kept";
                        } else {
                            shapeCheck = GS::UniString ("changed: ") + why.c_str ();
                            recreateError = GS::UniString ("the recreated stair has another shape - ") + why.c_str ()
                                + ". With treadDepthLocked Archicad lays whole goings along each flight, so a longer / shorter flight changes the steps; "
                                  "move the stair with moveBy instead, or allow a new going with adjustTreadDepth (single flight), or give checkShape false";
                        }
                    } else {
                        shapeCheck = "unavailable (reading the new stair failed)";
                    }
                }
                if (recreateError.IsEmpty ()) {
                    identityWarnings = ApplyElementIdentity (newGuid, identity);
                    const GSErrCode delErr = ACAPI_Element_Delete ({ replacedGuid });
                    if (delErr != NoError) {
                        recreateError = GS::UniString::Printf ("deleting the replaced stair failed (%d)", (int) delErr);
                    }
                }
                if (!recreateError.IsEmpty ()) {
                    ACAPI_Element_Delete ({ newGuid });
                }
                return NoError;
            });
            if (!recreateError.IsEmpty ()) {
                GS::ObjectState failure = CreateStairFailure (APIERR_GENERAL, "Recreating the stair failed: " + recreateError + ". The new stair was deleted, the original is kept.", originalGuid, settingsBefore);
                failure.Add ("verification", verification);
                failure.Add ("shapeCheck", shapeCheck);
                results (failure);
                continue;
            }
            for (const GS::UniString& e : captureErrors) identityWarnings.Push ("capture: " + e);
            for (const API_Guid& railingGuid : nearRailings) {
                GS::ObjectState r;
                r.Add ("elementId", CreateGuidObjectState (railingGuid));
                API_Elem_Head head = {};
                head.guid = railingGuid;
                r.Add ("status", GS::UniString (ACAPI_Element_GetHeader (&head) == NoError ? "kept" : "deleted"));
                r.Add ("association", GS::UniString ("unknown"));
                railingReport.Push (r);
            }
            finalGuid = newGuid;
            method = "recreate";
            recreated = true;
            done = true;
            result.Add ("verification", verification);
            result.Add ("shapeCheck", shapeCheck);
            AddStringList (result, "identityWarnings", identityWarnings);
        }

        if (!done) {
            results (CreateStairFailure (APIERR_GENERAL, changeError.IsEmpty () ? GS::UniString ("Nothing was changed.") : changeError, originalGuid, settingsBefore));
            continue;
        }

        const bool asked = !touched.IsEmpty () || moves || recreated;
        result.Add ("status", GS::UniString (recreated ? "recreated" : (asked ? "modifiedInPlace" : "unchanged")));
        result.Add ("method", method);
        result.Add ("guidChanged", finalGuid != originalGuid);
        if (!changeError.IsEmpty ()) result.Add ("changeError", changeError);
        result.Add ("elementId", CreateGuidObjectState (finalGuid));
        AddStringList (result, "ignoredReadOnly", ignoredReadOnly);
        AddStringList (result, "warnings", warnings);
        if (recreated) {
            AddObjectList (result, "railings", railingReport);
        }

        // Read back and report what Archicad did not keep.
        if (stairRequest != nullptr) {
            API_Element readBack = {};
            readBack.header.guid = finalGuid;
            API_ElementMemo readMemo = {};
            const GS::OnExit readGuard ([&readMemo] () { ACAPI_DisposeElemMemoHdls (&readMemo); });
            if (ACAPI_Element_Get (&readBack) == NoError && ACAPI_Element_GetMemo (finalGuid, &readMemo, APIMemoMask_All) == NoError) {
                FillStairDefaultsFromSubelements (readBack.stair, readMemo);
                const GS::ObjectState actual = ReadStairTypeMeasured (readBack, readMemo, readBack.stair, false);
                GS::Array<GS::UniString> notKept;
                CollectNotKept (*stairRequest, actual, "stair", notKept);
                const auto& list = result.AddList<GS::UniString> ("notKept");
                for (const GS::UniString& n : notKept) list (n);
            }
        }
        results (result);
    }
    return response;
}

// ============================================================================
// The line of a railing along one side of a stair (CreateRailings / ModifyRailings followStair).
// The C API has no railing-to-stair association (API_RailingType and the railing memo have no host
// member; ACAPI_Element_Create of a Railing takes only the reference line and its z values), so the
// railing is placed on the plan line of the stair boundary of that side with the height of the
// nosing line under every node. The heights come from the 3D model of the treads: the boundary
// (memo.stairBoundary vertexData.zValue) carries no heights - 0 on all 46 stairs of the user's
// project (live 2026-12-05), which made 1.7.3 refuse followStair.
// ============================================================================

// The plan boundary of one side, project coordinates, memo order.
static std::vector<StairRailingGeometry::P3> StairBoundaryPlan (const API_Element& stair, const API_StairBoundaryData& b)
{
    std::vector<StairRailingGeometry::P3> out;
    if (b.coords == nullptr) return out;
    const GSSize handleCount = BMGetHandleSize (reinterpret_cast<GSConstHandle> (b.coords)) / static_cast<GSSize> (sizeof (API_Coord));
    for (Int32 k = 1; k <= b.polygon.nCoords && k < handleCount; ++k) {
        const API_Coord g = StairLocalToGlobal (stair.stair.basePlane, (*b.coords)[k]);
        out.push_back ({ g.x, g.y, 0.0 });
    }
    return out;
}

GS::Optional<GS::UniString> ComputeStairSideRailingLine (const API_Guid& stairGuid, bool rightSide, double inset,
                                                        GS::Array<API_Coord3D>& points, GS::ObjectState& diagnostics)
{
    namespace G = StairRailingGeometry;
    API_Element stair = {};
    stair.header.guid = stairGuid;
    if (ACAPI_Element_Get (&stair) != NoError || GetElemTypeId (stair.header) != API_StairID) {
        return GS::UniString ("followStair.stairId is not a Stair");
    }
    API_ElementMemo memo = {};
    const GS::OnExit guard ([&memo] () { ACAPI_DisposeElemMemoHdls (&memo); });
    if (ACAPI_Element_GetMemo (stairGuid, &memo, APIMemoMask_All) != NoError) {
        return GS::UniString ("reading the stair memo failed");
    }
    const std::vector<G::P3> side = StairBoundaryPlan (stair, memo.stairBoundary[rightSide ? 1 : 0]);
    const std::vector<G::P3> other = StairBoundaryPlan (stair, memo.stairBoundary[rightSide ? 0 : 1]);
    if (side.size () < 2) {
        return GS::UniString ("the stair has no boundary on that side");
    }
    const double sign = G::InwardSign (side, other, rightSide ? 1.0 : -1.0);
    std::vector<G::P2> line;
    for (const G::P3& p : G::Inset (side, inset, sign)) line.push_back ({ p.x, p.y });

    const std::vector<G::Tread> treads = GetStairTreads3D (memo, false);
    diagnostics.Add ("treads3D", static_cast<Int32> (treads.size ()));
    diagnostics.Add ("heightSource", GS::UniString ("3D model of the treads (nosing line)"));
    if (treads.size () < 2) {
        return GS::UniString ("the 3D model of the stair has no treads (finish not visible, or no 3D model) - give coordinates with nodeZCoordinates instead");
    }
    const G::SlopedLine sloped = G::SlopedNodesAlong (line, treads);
    diagnostics.Add ("riser", sloped.riser);
    diagnostics.Add ("going", sloped.going);
    diagnostics.Add ("profileIntervals", static_cast<Int32> (sloped.profileIntervals));
    if (!sloped.error.empty ()) {
        return GS::UniString (sloped.error.c_str ());
    }
    points.Clear ();
    for (const G::P3& p : sloped.nodes) points.Push (API_Coord3D { p.x, p.y, p.z });
    diagnostics.Add ("nodes", static_cast<Int32> (points.GetSize ()));
    return {};
}
