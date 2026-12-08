#pragma once

// Field tables of the Archicad API structures behind the documentation settings commands
// (DocumentationSettingsCommands): sections/elevations/interior elevations and their markers,
// dimension preferences and dimensions, model view options, drawings, 3D window and 3D styles.
// Every member of each structure is listed (fillers and pointers excepted); members Archicad
// documents as output only are read only.

#include "StructFields.hpp"
#include "APIdefs_ViewSettings.hpp"

namespace DocFields {

using namespace StructFields;

// ---------------------------------------------------------------- enums

inline const EnumValues& CutPlaneShowValues ()
{
    static const EnumValues v = { { APICutPl_ShowAll, "ShowAll" }, { APICutPl_ShowOnOneStory, "ShowOnOneStory" }, { APICutPl_ShowInRange, "ShowInRange" }, { APICutPl_ShowPartRange, "ShowPartRange" } };
    return v;
}

inline const EnumValues& HorizontalRangeValues ()
{
    static const EnumValues v = { { APIHorRange_Infinite, "Infinite" }, { APIHorRange_Limited, "Limited" }, { APIHorRange_ZeroDepth, "ZeroDepth" } };
    return v;
}

inline const EnumValues& VerticalRangeValues ()
{
    static const EnumValues v = { { APIVerRange_Infinite, "Infinite" }, { APIVerRange_Limited, "Limited" }, { APIVerRange_FitToZoneRange, "FitToZoneRange" } };
    return v;
}

inline const EnumValues& UncutSurfaceFillValues ()
{
    static const EnumValues v = { { APICutPl_PenColor, "PenColor" }, { APICutPl_MaterialColorShaded, "MaterialColorShaded" }, { APICutPl_MaterialColorNonShaded, "MaterialColorNonShaded" } };
    return v;
}

inline const EnumValues& PlanConnValues ()
{
    static const EnumValues v = { { APICutPl_Online, "Online" }, { APICutPl_Offline, "Offline" }, { APICutPl_Drawing, "Drawing" } };
    return v;
}

inline const EnumValues& StoryHandleAppearanceValues ()
{
    static const EnumValues v = { { APICutPl_SHANone, "None" }, { APICutPl_SHADisplayOnly, "DisplayOnly" }, { APICutPl_SHAAll, "All" } };
    return v;
}

inline const EnumValues& BoundaryDisplayValues ()
{
    static const EnumValues v = { { APIBound_UncutContours, "UncutContours" }, { APIBound_NoContours, "NoContours" }, { APIBound_OverrideContours, "OverrideContours" } };
    return v;
}

inline const EnumValues& MarkerShowValues ()
{
    static const EnumValues v = { { APICutPl_ShowMiddleMarker, "MiddleMarker" }, { APICutPl_ShowWingMarkers, "WingMarkers" } };
    return v;
}

inline const EnumValues& ReferringLevelValues ()
{
    static const EnumValues v = { { NotReferred, "NotReferred" }, { ReferredToViewPoint, "ReferredToViewPoint" }, { ReferredToView, "ReferredToView" }, { ReferredToDrawing, "ReferredToDrawing" } };
    return v;
}

inline const EnumValues& LengthUnitValues ()
{
    static const EnumValues v = {
        { (Int32) API_LengthTypeID::Meter, "Meter" }, { (Int32) API_LengthTypeID::Decimeter, "Decimeter" }, { (Int32) API_LengthTypeID::Centimeter, "Centimeter" },
        { (Int32) API_LengthTypeID::Millimeter, "Millimeter" }, { (Int32) API_LengthTypeID::FootFracInch, "FootFracInch" }, { (Int32) API_LengthTypeID::FootDecInch, "FootDecInch" },
        { (Int32) API_LengthTypeID::DecFoot, "DecFoot" }, { (Int32) API_LengthTypeID::FracInch, "FracInch" }, { (Int32) API_LengthTypeID::DecInch, "DecInch" },
        { (Int32) API_LengthTypeID::KiloMeter, "KiloMeter" }, { (Int32) API_LengthTypeID::Yard, "Yard" } };
    return v;
}

inline const EnumValues& AreaUnitValues ()
{
    static const EnumValues v = {
        { (Int32) API_AreaTypeID::SquareMeter, "SquareMeter" }, { (Int32) API_AreaTypeID::SquareKiloMeter, "SquareKiloMeter" }, { (Int32) API_AreaTypeID::SquareDeciMeter, "SquareDeciMeter" },
        { (Int32) API_AreaTypeID::SquareCentimeter, "SquareCentimeter" }, { (Int32) API_AreaTypeID::SquareMillimeter, "SquareMillimeter" }, { (Int32) API_AreaTypeID::SquareFoot, "SquareFoot" },
        { (Int32) API_AreaTypeID::SquareInch, "SquareInch" }, { (Int32) API_AreaTypeID::SquareYard, "SquareYard" } };
    return v;
}

inline const EnumValues& AngleUnitValues ()
{
    static const EnumValues v = {
        { (Int32) API_AngleTypeID::DecimalDegree, "DecimalDegree" }, { (Int32) API_AngleTypeID::DegreeMinSec, "DegreeMinSec" }, { (Int32) API_AngleTypeID::Grad, "Grad" },
        { (Int32) API_AngleTypeID::Radian, "Radian" }, { (Int32) API_AngleTypeID::Surveyors, "Surveyors" } };
    return v;
}

inline const EnumValues& ExtraAccuracyValues ()
{
    static const EnumValues v = { { APIExtAc_Off, "Off" }, { APIExtAc_Small5, "Small5" }, { APIExtAc_Small25, "Small25" }, { APIExtAc_Small1, "Small1" }, { APIExtAc_Small01, "Small01" }, { APIExtAc_Fractions, "Fractions" } };
    return v;
}

inline const EnumValues& WitnessValues ()
{
    static const EnumValues v = { { APIWtn_None, "None" }, { APIWtn_Small, "Small" }, { APIWtn_Large, "Large" }, { APIWtn_Fix, "Fix" } };
    return v;
}

inline const EnumValues& TextPosValues ()
{
    static const EnumValues v = { { APIPos_Above, "Above" }, { APIPos_In, "In" }, { APIPos_Below, "Below" } };
    return v;
}

inline const EnumValues& DirValues ()
{
    static const EnumValues v = { { APIDir_Parallel, "Parallel" }, { APIDir_Horizontal, "Horizontal" }, { APIDir_Vertical, "Vertical" }, { APIDir_General, "General" }, { APIDir_Radial, "Radial" }, { APIDir_ArcDim, "ArcDim" }, { APIDir_Perpendicular, "Perpendicular" } };
    return v;
}

inline const EnumValues& AppearValues ()
{
    static const EnumValues v = { { APIApp_Normal, "Normal" }, { APIApp_Cumu, "Cumulative" }, { APIApp_CumuSv, "CumulativeSingleValue" }, { APIApp_Elev, "Elevation" } };
    return v;
}

inline const EnumValues& MarkerTypeValues ()
{
    static const EnumValues v = {
        { APIMark_CrossLine, "CrossLine" }, { APIMark_EmptyCirc, "EmptyCirc" }, { APIMark_SlashLine, "SlashLine" }, { APIMark_OpenArrow30, "OpenArrow30" },
        { APIMark_ClosArrow30, "ClosArrow30" }, { APIMark_FullArrow30, "FullArrow30" }, { APIMark_SlashLine45, "SlashLine45" }, { APIMark_CrossCirc, "CrossCirc" },
        { APIMark_OpenArrow90, "OpenArrow90" }, { APIMark_ClosArrow90, "ClosArrow90" }, { APIMark_FullArrow90, "FullArrow90" }, { APIMark_FullCirc, "FullCirc" },
        { APIMark_PepitaCirc, "PepitaCirc" }, { APIMark_BandArrow, "BandArrow" }, { APIMark_OpenArrow60, "OpenArrow60" }, { APIMark_ClosArrow60, "ClosArrow60" },
        { APIMark_FullArrow60, "FullArrow60" }, { APIMark_SlashLine75, "SlashLine75" } };
    return v;
}

inline const EnumValues& DimOriginValues ()
{
    static const EnumValues v = { { APIDimOrigin_ProjectZero, "ProjectZero" }, { APIDimOrigin_RefLevel1, "RefLevel1" }, { APIDimOrigin_RefLevel2, "RefLevel2" }, { APIDimOrigin_StoredOrigin, "StoredOrigin" }, { APIDimOrigin_Altitude, "Altitude" } };
    return v;
}

inline const EnumValues& CircleLevelFillValues ()
{
    static const EnumValues v = { { API_EmptyFill, "EmptyFill" }, { API_NorthwestBlack, "NorthwestBlack" }, { API_NortheastBlack, "NortheastBlack" } };
    return v;
}

inline const EnumValues& DimLayoutValues ()
{
    static const EnumValues v = { { API_Legacy, "Legacy" }, { API_Flexible, "Flexible" }, { API_Centered, "Centered" }, { API_LayoutOff, "LayoutOff" } };
    return v;
}

inline const EnumValues& TextFillOrderValues ()
{
    static const EnumValues v = { { (Int32) API_DimTextFillOrderID::FillAndContourUnderDimLine, "FillAndContourUnderDimLine" }, { (Int32) API_DimTextFillOrderID::FillAndContourAboveDimLine, "FillAndContourAboveDimLine" } };
    return v;
}

inline const EnumValues& NoteContentValues ()
{
    static const EnumValues v = { { API_NoteContent_Measured, "Measured" }, { API_NoteContent_Custom, "Custom" } };
    return v;
}

inline const EnumValues& HoleModeValues ()
{
    static const EnumValues v = { { API_Hole_ShowWithDim, "ShowWithDim" }, { API_Hole_ShowOnPlan, "ShowOnPlan" }, { API_Hole_HideOnPlan, "HideOnPlan" }, { API_Hole_ReflCeiling, "ReflectedCeiling" }, { API_Hole_HideHole, "HideHole" } };
    return v;
}

inline const EnumValues& SectionMarkerModeValues ()
{
    static const EnumValues v = { { API_Section_Marker_Normal, "Normal" }, { API_Section_Marker_KeyPlan, "KeyPlan" }, { API_Section_Marker_AsInSettings, "AsInSettings" } };
    return v;
}

inline const EnumValues& BeamMethodValues ()
{
    static const EnumValues v = { { API_Beam_Drawing_Full, "Full" }, { API_Beam_Drawing_RefLine, "RefLine" }, { API_Beam_Drawing_Contour, "Contour" } };
    return v;
}

inline const EnumValues& RoofShellModeValues ()
{
    static const EnumValues v = { { API_RoofShellShow_AllDetails, "AllDetails" }, { API_RoofShellShow_TopSurface, "TopSurface" }, { API_RoofShellShow_ContourDrawing, "ContourDrawing" } };
    return v;
}

inline const EnumValues& ColumnSymbolValues ()
{
    static const EnumValues v = { { API_Column_Symbol_Hide, "Hide" }, { API_Column_Symbol_Show, "Show" } };
    return v;
}

inline const EnumValues& SlabMethodValues ()
{
    static const EnumValues v = { { API_Slab_ShowCommonEdges, "ShowCommonEdges" }, { API_Slab_EliminateCommonEdges, "EliminateCommonEdges" }, { API_Slab_HiddenCommonEdges, "HiddenCommonEdges" } };
    return v;
}

inline const EnumValues& CWCompShowValues ()
{
    static const EnumValues v = { { API_CurtainWallCompShow_None, "None" }, { API_CurtainWallCompShow_Linear, "Linear" }, { API_CurtainWallCompShow_Schematic, "Schematic" }, { API_CurtainWallCompShow_Simplified, "Simplified" }, { API_CurtainWallCompShow_Full, "Full" } };
    return v;
}

inline const EnumValues& Stair3DDetailValues ()
{
    static const EnumValues v = { { API_Stair3DDetail_Full, "Full" }, { API_Stair3DDetail_Schematic, "Schematic" } };
    return v;
}

inline const EnumValues& StairFloorPlanVisualValues ()
{
    static const EnumValues v = { { API_StairFloorPlanVisual_FloorPlan, "FloorPlan" }, { API_StairFloorPlanVisual_Reflected, "Reflected" } };
    return v;
}

inline const EnumValues& Railing3DDetailValues ()
{
    static const EnumValues v = { { API_Railing3DDetail_Full, "Full" }, { API_Railing3DDetail_Simplified, "Simplified" }, { API_Railing3DDetail_Schematic, "Schematic" } };
    return v;
}

inline const EnumValues& WallIntersectionValues ()
{
    static const EnumValues v = { { API_Drawing_Clean, "Clean" }, { API_Drawing_Constr, "Construction" } };
    return v;
}

inline const EnumValues& LineWeightValues ()
{
    static const EnumValues v = { { API_LWeight_On, "TrueWeight" }, { API_LWeight_Hairline, "Hairline" } };
    return v;
}

inline const EnumValues& TextSetValues ()
{
    static const EnumValues v = { { API_TextSet_Normal, "Normal" }, { API_TextSet_Handles, "Handles" } };
    return v;
}

inline const EnumValues& FigureModeValues ()
{
    static const EnumValues v = { { API_Figure_WithHandles, "WithHandles" }, { API_Figure_WithoutHandles, "WithoutHandles" } };
    return v;
}

inline const EnumValues& CamPathValues ()
{
    static const EnumValues v = { { API_CamPath_None, "None" }, { API_CamPath_CamerasOnly, "CamerasOnly" }, { API_CamPath_CamerasAndPath, "CamerasAndPath" }, { API_CamPath_Everything, "Everything" } };
    return v;
}

inline const EnumValues& WallMethodValues ()
{
    static const EnumValues v = { { API_Wall_Drawing_Contour, "Contour" }, { API_Wall_Drawing_RefLine, "RefLine" } };
    return v;
}

inline const EnumValues& FillDrawingValues ()
{
    static const EnumValues v = { { API_Fill_Bitmap, "Bitmap" }, { API_Fill_Vector, "Vector" } };
    return v;
}

inline const EnumValues& DrawingNameTypeValues ()
{
    static const EnumValues v = { { APIName_ViewOrSrcFileName, "ViewOrSrcFileName" }, { APIName_ViewIdAndName, "ViewIdAndName" }, { APIName_CustomName, "CustomName" } };
    return v;
}

inline const EnumValues& DrawingNumberingValues ()
{
    static const EnumValues v = { { APINumbering_ByLayout, "ByLayout" }, { APINumbering_ByViewId, "ByViewId" }, { APINumbering_CustomNum, "CustomNum" } };
    return v;
}

inline const EnumValues& DrawingColorModeValues ()
{
    static const EnumValues v = { { APIColorMode_OriginalColors, "OriginalColors" }, { APIColorMode_BlackAndWhite, "BlackAndWhite" }, { APIColorMode_GrayScale, "GrayScale" } };
    return v;
}

inline const EnumValues& PenTableUsageValues ()
{
    static const EnumValues v = { { APIPenTableUsageMode_UseOwnPenTable, "UseOwnPenTable" }, { APIPenTableUsageMode_UseModelPenTable, "UseModelPenTable" }, { APIPenTableUsageMode_UsePenTableIndex, "UsePenTableIndex" } };
    return v;
}

inline const EnumValues& AnchorValues ()
{
    static const EnumValues v = { { APIAnc_LT, "LeftTop" }, { APIAnc_MT, "MiddleTop" }, { APIAnc_RT, "RightTop" }, { APIAnc_LM, "LeftMiddle" }, { APIAnc_MM, "MiddleMiddle" }, { APIAnc_RM, "RightMiddle" }, { APIAnc_LB, "LeftBottom" }, { APIAnc_MB, "MiddleBottom" }, { APIAnc_RB, "RightBottom" } };
    return v;
}

inline const EnumValues& TitlePreviewValues ()
{
    static const EnumValues v = { { APITitlePreviewMode_DrawingWithTitle, "DrawingWithTitle" }, { APITitlePreviewMode_TitleOnly, "TitleOnly" } };
    return v;
}

inline const EnumValues& Model3DValues ()
{
    static const EnumValues v = { { API3DModel_Block, "Block" }, { API3DModel_WireFrame, "WireFrame" }, { API3DModel_Hiddenline, "HiddenLine" }, { API3DModel_Shading, "Shading" } };
    return v;
}

inline const EnumValues& ShadingContoursValues ()
{
    static const EnumValues v = { { APIShadContours_Draft, "Draft" }, { APIShadContours_Off, "Off" }, { APIShadContours_Best, "Best" } };
    return v;
}

inline const EnumValues& VectorShadowValues ()
{
    static const EnumValues v = { { APIVectShad_Off, "Off" }, { APIVectShad_ContOff_AllSurf, "ContoursOffAllSurfaces" }, { APIVectShad_ContOn_AllSurf, "ContoursOnAllSurfaces" }, { APIVectShad_ContOff_OneLevel, "ContoursOffOneLevel" }, { APIVectShad_ContOn_OneLevel, "ContoursOnOneLevel" } };
    return v;
}

// ---------------------------------------------------------------- sections, elevations, interior elevations

inline const Fields<API_MarkerLinkDataType>& MarkerLinkFields ()
{
    using T = API_MarkerLinkDataType;
    static const Fields<T> f = {
        Enum ("referringLevel", &T::referringLevel, ReferringLevelValues (), "What the marker refers to: the view point, the view or the drawing. Decides which of the referred guids is meaningful."),
        Num ("sourceMarker", &T::sourceMarker, "The marker is a source marker (it creates the view)."),
        Num ("customMarker", &T::customMarker, "The marker is unlinked (custom text); the referred guids are then meaningless. sourceMarker and customMarker both false = linked marker."),
        Num ("referToDrawing", &T::referToDrawing, "For source and linked markers: the marker shows the reference of the placed drawing (layout number / drawing ID) instead of the view."),
        Guid ("referredView", &T::referredView, "Guid of the referred view (navigator item) when referringLevel is ReferredToView."),
        Guid ("referredDrawing", &T::referredDrawing, "Guid of the referred drawing when referringLevel is ReferredToDrawing: the drawingGuid of the Drawing element (GetDrawingSettings settings.drawingGuid), not its element guid."),
        Guid ("referredPMViewPoint", &T::referredPMViewPoint, "Guid of the referred Project Map view point when referringLevel is ReferredToViewPoint."),
    };
    return f;
}

inline const Fields<API_SectionSegment>& SectionSegmentFields ()
{
    using T = API_SectionSegment;
    static const Fields<T> f = {
        UStr ("name", &T::cutPlName, "Name of the section/elevation."),
        UStr ("referenceId", &T::cutPlIdStr, "Reference ID shown in the marker and in the navigator. A '/' splits it between the begin and end markers."),
        Num ("linePen", &T::linePen, "Pen of the section line."),
        Num ("textPen", &T::textPen, "Pen of the marker text."),
        AttrIndex ("lineTypeIndex", &T::ltypeInd, "Line type of the section line."),
        Num ("sectionPen", &T::sectPen, "Pen of the cut element contours in the view (when useElemPens is false)."),
        Num ("sectionFillPen", &T::sectFillPen, "Foreground pen of the cut fills in the view (when useElemPens is false)."),
        Num ("sectionFillBackgroundPen", &T::sectFillBGPen, "Background pen of the cut fills in the view (when useElemPens is false)."),
        Num ("useElemPens", &T::useElemPens, "Cut elements use their own pens; false = sectionPen/sectionFillPen/sectionFillBackgroundPen for all cut elements."),
        Enum ("horizontalRange", &T::horizRange, HorizontalRangeValues (), "Horizontal range of the view."),
        Enum ("verticalRange", &T::vertRange, VerticalRangeValues (), "Vertical range of the view."),
        Num ("verticalRangeStoryBaseNumber", &T::verticalRangeStoryBaseNumber, "Story the limited vertical range is relative to, when relativeToStory is true."),
        Num ("relativeToStory", &T::relativeToStory, "The limited vertical range is relative to a story (else to project zero)."),
        Num ("verticalMin", &T::vertMin, "Bottom of the limited vertical range [m]."),
        Num ("verticalMax", &T::vertMax, "Top of the limited vertical range [m]."),
        Num ("markerSize", &T::markerSize, "Marker size [mm]."),
        Num ("beginMarker", &T::begMark, "Marker at the begin point."),
        Num ("endMarker", &T::endMark, "Marker at the end point."),
        Num ("beginLine", &T::begLine, "Line segment at the begin point."),
        Num ("middleLine", &T::middleLine, "Line in the middle."),
        Num ("endLine", &T::endLine, "Line segment at the end point."),
        Num ("lineLength", &T::lineLength, "Length of the end line segments [mm]."),
        Num ("continuous", &T::continuous, "Continuous section line (else segmented)."),
        Num ("textSize", &T::textSize, "Marker text size [mm]."),
        Num ("font", &T::font, "Font index of the marker text."),
        Num ("effectBits", &T::effectBits, "3D effect bits: 1 vectorial hatching, 2 vectorial sun shadows, 4 sun as in the 3D window (APICutPl_VectorHatch/VectorShadow/SunFrom3D)."),
        AttrIndex ("shadowFillIndex", &T::shadFill, "Fill of the sun shadows."),
        Num ("shadowFillPen", &T::shadFillPen, "Pen of the shadow fill."),
        Num ("shadowFillBackgroundPen", &T::shadFillBGPen, "Background pen of the shadow fill."),
        AttrIndex ("limitLineTypeIndex", &T::limitLtypeInd, "Line type of the horizontal limit line."),
        Num ("limitLinePen", &T::limitLinePen, "Pen of the horizontal limit line."),
        Num ("sunAzimuth", &T::sunAngXY, "Custom sun azimuth relative to the cut plane."),
        Num ("sunAltitude", &T::sunAngZ, "Custom sun altitude."),
        Num ("modelUseElemPen", &T::modelUseElemPen, "Uncut elements use one pen (modelElemPen)."),
        Num ("modelElemPen", &T::modelElemPen, "The one pen of the uncut elements."),
        Num ("modelUseUncutSurfFill", &T::modelUseUncutSurfFill, "Fill the uncut surfaces (Model Effects)."),
        Enum ("modelUncutSurfFillType", &T::modelUncutSurfFillType, UncutSurfaceFillValues (), "How uncut surfaces are filled."),
        Num ("modelUncutSurfBackgroundPen", &T::modelUncutSurfBGPen, "Pen of the uncut surface fill when modelUncutSurfFillType is PenColor."),
        Num ("transparency", &T::transparency, "Transparency in the view."),
        Num ("markedDistantArea", &T::markedDistArea, "Mark a distant area."),
        Num ("distantAreaUseElemPen", &T::distAreaUseElemPen, "Elements in the distant area use one pen (distantAreaElemPen)."),
        Num ("distantAreaElemPen", &T::distAreaElemPen, "The one pen of the distant area."),
        AttrIndex ("distantAreaShadowFillIndex", &T::distAreaShadFill, "Shadow fill of the distant area."),
        Num ("distantAreaShadowFillPen", &T::distAreaShadFillPen, "Shadow fill pen of the distant area."),
        Num ("distantAreaShadowFillBackgroundPen", &T::distAreaShadFillBGPen, "Shadow fill background pen of the distant area."),
        Num ("distantAreaUseUncutSurfFill", &T::distAreaUseUncutSurfFill, "Fill the uncut surfaces of the distant area."),
        Enum ("distantAreaUncutSurfFillType", &T::distAreaUncutSurfFillType, UncutSurfaceFillValues (), "How the uncut surfaces of the distant area are filled."),
        Num ("distantAreaUncutSurfBackgroundPen", &T::distAreaUncutSurfBGPen, "Pen of the distant area uncut surface fill when PenColor."),
        Enum ("boundaryDisplay", &T::boundaryDisplay, BoundaryDisplayValues (), "Boundary contours of the uncut elements."),
        Num ("boundaryPen", &T::boundaryPen, "Pen of overridden boundary contours."),
        AttrIndex ("boundaryLineTypeIndex", &T::boundaryLineType, "Line type of overridden boundary contours."),
        Enum ("storyLevelAppearance", &T::shAppearance, StoryHandleAppearanceValues (), "Story level lines: not shown, on screen only, or on screen and output."),
        Num ("storyLevelLineOn", &T::shLineOn, "Story level line is on."),
        AttrIndex ("storyLevelLineTypeIndex", &T::shLineType, "Line type of the story level lines."),
        Num ("storyLevelLinePen", &T::shLinePen, "Pen of the story level lines."),
        Num ("storyLevelMarkerPen", &T::shMarkerPen, "Pen of the story level markers (when not storyLevelUseSymbolPens)."),
        Num ("storyLevelUseSymbolPens", &T::shUseSymbolPens, "Story level markers use their own pens."),
        Num ("storyLevelLeftMarkerOn", &T::shLeftMarkerOn, "Story level marker on the left."),
        Num ("storyLevelRightMarkerOn", &T::shRightMarkerOn, "Story level marker on the right."),
        Num ("storyLevelLeftMarkerOffset", &T::shLeftMarkerOffset, "Left extension of the story level line."),
        Num ("storyLevelRightMarkerOffset", &T::shRightMarkerOffset, "Right extension of the story level line."),
        Num ("storyLevelMarkerFont", &T::shMarkerFont, "Font index of the story level marker."),
        Num ("storyLevelMarkerFaceBits", &T::shMarkerFaceBits, "Text style bits of the story level marker."),
        Num ("storyLevelMarkerTextSize", &T::shMarkerTextSize, "Text size of the story level marker [mm]."),
        Num ("storyLevelMarkerSize", &T::shMarkerSize, "Size of the story level marker [mm]."),
        Enum ("intendedPlanConnection", &T::intPlanConn, PlanConnValues (), "Status of the view: Online (auto rebuild), Offline, or Drawing (exploded 2D)."),
        Enum ("currentPlanConnection", &T::currPlanConn, PlanConnValues (), "Status of the opened view window.", true),
        Num ("drawingModeOn", &T::drawingModeON, "The view is in drawing mode."),
        Num ("active", &T::active, "The segment is active (not turned off)."),
        Num ("solidOperationsOnZones", &T::solidOperationsOnZones, "Interior elevations: solid operations on zones."),
        Num ("excludeBlockingWalls", &T::exclBlockWalls, "Interior elevations: exclude view blocking walls."),
        Num ("showCutElements", &T::showCutElements, "Interior elevations: show cut elements."),
        Num ("byLimitLines", &T::byLimitLines, "Interior elevations: relevant elements only by limit lines."),
        Num ("interiorElevationCreationHorizontalOffset", &T::ieCreationSegmentHorizontalOffset, "Interior elevations: creation only."),
        Num ("interiorElevationCreationDepth", &T::ieCreationSegmentDepth, "Interior elevations: creation only."),
        Guid ("beginMarkerId", &T::begMarkerId, "Element guid of the marker object at the begin point.", true),
        Guid ("middleMarkerId", &T::midMarkerId, "Element guid of the marker object in the middle.", true),
        Guid ("endMarkerId", &T::endMarkerId, "Element guid of the marker object at the end point.", true),
        Guid ("storyLevelMarkerId", &T::shSymbolId, "Element guid of the story level marker object.", true),
        Num ("sourceMarker", &T::sourceMarker, "The segment is a source marker.", true),
        Num ("windowOpened", &T::windOpened, "The view window is open.", true),
        Num ("mainCoordCount", &T::nMainCoord, "Number of main line coordinates.", true),
        Num ("distantCoordCount", &T::nDistCoord, "Number of distant area line coordinates.", true),
        Num ("depthCoordCount", &T::nDepthCoord, "Number of depth line coordinates.", true),
        Custom<T> ("databaseUnId", "Guid (elemSetId) of the view database of this segment.", true,
            [] (const T& s, GS::ObjectState& os, const GS::String& key) { os.Add (key, APIGuidToString (s.databaseID.elemSetId)); },
            nullptr, "\"type\":\"string\""),
    };
    return f;
}

template <class T>
inline void AddHeadFields (Fields<T>& f)
{
    f.push_back (Custom<T> ("layerIndex", "Layer attribute index.", false,
        [] (const T& s, GS::ObjectState& os, const GS::String& key) { os.Add (key, s.head.layer.ToInt32_Deprecated ()); },
        [] (T& s, const GS::ObjectState& os, const GS::String& key, GS::UniString& err) -> bool {
            double v = 0.0;
            if (!GetNumber (os, key, v)) {
                err = "layerIndex must be an integer.";
                return false;
            }
            s.head.layer = ACAPI_CreateAttributeIndex (static_cast<Int32> (v));
            return true;
        }, "\"type\":\"integer\""));
    f.push_back (Custom<T> ("floorIndex", "Home story index.", true,
        [] (const T& s, GS::ObjectState& os, const GS::String& key) { os.Add (key, static_cast<Int32> (s.head.floorInd)); },
        nullptr, "\"type\":\"integer\""));
}

inline const Fields<API_CutPlaneType>& CutPlaneFields ()
{
    using T = API_CutPlaneType;
    static const Fields<T> f = [] {
        Fields<T> r = {
            Enum ("showOnStories", &T::cutPlShow, CutPlaneShowValues (), "Stories the marker is shown on."),
            Num ("storyToShowOn", &T::storyToShowOn, "Story index when showOnStories is ShowOnOneStory."),
            Enum ("markerShow", &T::markerShow, MarkerShowValues (), "Middle marker only or side (wing) markers."),
            Nested ("segment", &T::segment, &SectionSegmentFields, "Line, marker, view and story level settings."),
            Nested ("linkData", &T::linkData, &MarkerLinkFields, "What the marker refers to (marker content)."),
        };
        AddHeadFields (r);
        return r;
    } ();
    return f;
}

inline const Fields<API_InteriorElevationType>& InteriorElevationFields ()
{
    using T = API_InteriorElevationType;
    static const Fields<T> f = [] {
        Fields<T> r = {
            Enum ("showOnStories", &T::cutPlShow, CutPlaneShowValues (), "Stories the marker is shown on."),
            Num ("storyToShowOn", &T::storyToShowOn, "Story index when showOnStories is ShowOnOneStory."),
            Nested ("segment", &T::segment, &SectionSegmentFields, "Settings applied to the segments (see segmentIndex of ModifyCutPlanes)."),
            Num ("useCommonMarker", &T::useCommonMarker, "Show the common marker."),
            Guid ("commonMarkerId", &T::markerGuid, "Element guid of the common marker object.", true),
            Num ("commonMarkerPen", &T::markerPen, "Pen of the common marker."),
            Num ("commonMarkerFont", &T::markerFont, "Font index of the common marker."),
            Num ("commonMarkerSize", &T::markerSize, "Size of the common marker [mm]."),
            Num ("commonMarkerTextSize", &T::markerTextSize, "Text size of the common marker [mm]."),
            Num ("segmentCount", &T::nSegments, "Number of segments.", true),
        };
        AddHeadFields (r);
        return r;
    } ();
    return f;
}

// ---------------------------------------------------------------- dimension preferences

inline const Fields<API_LengthDimFormat>& LengthDimFormatFields ()
{
    using T = API_LengthDimFormat;
    static const Fields<T> f = {
        Enum ("unit", &T::unit, LengthUnitValues (), "Length unit."),
        Num ("decimals", &T::lenDecimals, "Number of decimals (0..4): the rounding of metric values."),
        Enum ("extraAccuracy", &T::showSmall5, ExtraAccuracyValues (), "Extra accuracy shown as small digits after the decimals (Small5 = small 5 for half units)."),
        Num ("hideZeroDecimals", &T::hide0Dec, "Hide zero decimals."),
        Num ("roundInch", &T::roundInch, "Fractional inch rounding (1, 2, 4, 8, 16, 32, 64); imperial units only."),
        Num ("showZeroWhole", &T::show0Whole, "Show the zero whole value (imperial)."),
        Num ("showZeroInch", &T::show0Inch, "Show zero inches (imperial)."),
    };
    return f;
}

inline const Fields<API_AngleDimFormat>& AngleDimFormatFields ()
{
    using T = API_AngleDimFormat;
    static const Fields<T> f = {
        Enum ("unit", &T::unit, AngleUnitValues (), "Angle unit."),
        Num ("decimals", &T::angleDecimals, "Number of decimals (0..4)."),
        Num ("accuracy", &T::angleAccuracy, "Precision of degree/minute/second units."),
        Num ("hideZeroDecimals", &T::hide0Dec, "Hide zero decimals."),
    };
    return f;
}

inline const Fields<API_AreaDimFormat>& AreaDimFormatFields ()
{
    using T = API_AreaDimFormat;
    static const Fields<T> f = {
        Enum ("unit", &T::unit, AreaUnitValues (), "Area unit."),
        Num ("decimals", &T::lenDecimals, "Number of decimals (0..4)."),
        Num ("hideZeroDecimals", &T::hide0Dec, "Hide zero decimals."),
    };
    return f;
}

inline const Fields<API_DimensionPrefs>& DimensionPrefsFields ()
{
    using T = API_DimensionPrefs;
    static const Fields<T> f = {
        Num ("standardIndex", &T::index, "Index of the dimension standard the settings belong to (see standards)."),
        Nested ("linear", &T::linear, &LengthDimFormatFields, "Linear dimensions."),
        Nested ("angle", &T::angle, &AngleDimFormatFields, "Angle dimensions."),
        Nested ("radial", &T::radial, &LengthDimFormatFields, "Radial dimensions."),
        Nested ("level", &T::level, &LengthDimFormatFields, "Level dimensions."),
        Nested ("elevation", &T::elevation, &LengthDimFormatFields, "Elevation dimensions."),
        Nested ("doorWindow", &T::doorwindow, &LengthDimFormatFields, "Door/window dimensions."),
        Nested ("sillHeight", &T::parapet, &LengthDimFormatFields, "Sill (parapet) height dimensions."),
        Nested ("area", &T::area, &AreaDimFormatFields, "Area calculation."),
    };
    return f;
}

// ---------------------------------------------------------------- dimension elements

inline const Fields<API_NoteType>& NoteFields ()
{
    using T = API_NoteType;
    static const Fields<T> f = {
        Num ("pen", &T::notePen, "Text pen."),
        Num ("font", &T::noteFont, "Font index."),
        AttrIndex ("layerIndex", &T::noteLayer, "Layer of the text."),
        Num ("size", &T::noteSize, "Text size [mm]."),
        Num ("angle", &T::noteAngle, "Text angle."),
        Coord ("position", &T::pos, "Text position."),
        CStr ("content", &T::content, "Text content (when contentType is Custom)."),
        Enum ("contentType", &T::contentType, NoteContentValues (), "Measured value or custom text."),
        Num ("fixedPosition", &T::fixPos, "The text has a fixed position."),
        Num ("faceBits", &T::faceBits, "Text style bits (bold 1, italic 2, underline 4)."),
        Num ("opaque", &T::opaque, "Opaque background."),
        Num ("frame", &T::frame, "Frame around the text."),
        Num ("backgroundPen", &T::backgroundPen, "Background pen."),
        Num ("framePen", &T::framePen, "Frame pen."),
        Num ("useLeaderLine", &T::useLeaderLine, "Use a leader line."),
        Num ("anchorAtTextEnd", &T::anchorAtTextEnd, "Leader line anchored at the text end."),
        Coord ("leaderBegin", &T::begC, "Leader line begin."),
        Coord ("leaderMiddle", &T::midC, "Leader line middle."),
        Coord ("leaderEnd", &T::endC, "Leader line end."),
    };
    return f;
}

inline const Fields<API_MarkerData>& DimMarkerFields ()
{
    using T = API_MarkerData;
    static const Fields<T> f = {
        Enum ("type", &T::markerType, MarkerTypeValues (), "Dimension marker type."),
        Num ("pen", &T::markerPen, "Marker pen."),
        Num ("size", &T::markerSize, "Marker size [mm]."),
    };
    return f;
}

inline const Fields<API_DimensionType>& DimensionFields ()
{
    using T = API_DimensionType;
    static const Fields<T> f = [] {
        Fields<T> r = {
            Num ("linePen", &T::linPen, "Pen of the dimension line."),
            Enum ("textPosition", &T::textPos, TextPosValues (), "Text above, in, or below the dimension line."),
            Enum ("textDirection", &T::textWay, DirValues (), "Text orientation."),
            Enum ("appearance", &T::dimAppear, AppearValues (), "Linear, cumulative or elevation dimension."),
            Num ("detailedHoleDimension", &T::detailedHoleDim, "Detailed opening dimension."),
            Num ("nominalHoleDimension", &T::nominalHoleDim, "Nominal height for door/window dimension."),
            Num ("compositeWallDimensionBits", &T::compAutoThick, "Composite wall dimension bits (total 1, core 2, reference line 4, manual 16)."),
            Num ("defaultStatic", &T::defStaticDim, "Static dimension (default)."),
            Enum ("defaultWitnessForm", &T::defWitnessForm, WitnessValues (), "Default witness line: None, Small (short tick), Large (witness line of fixed length = defaultWitnessValue), Fix (dynamic length with gap = defaultWitnessValue)."),
            Num ("defaultWitnessValue", &T::defWitnessVal, "Default witness length (Large) or gap (Fix) [mm]."),
            Nested ("defaultNote", &T::defNote, &NoteFields, "Default text settings."),
            Nested ("marker", &T::markerData, &DimMarkerFields, "Dimension marker."),
            Num ("elevationMarkerForm", &T::ed_dimForm, "Elevation dimension marker type."),
            Num ("elevationArrowAngle", &T::ed_arrowAng, "Elevation dimension arrow angle."),
            Num ("elevationArrowFill", &T::ed_arrowFill, "Elevation dimension arrow filled."),
            Num ("elevationArrowUp", &T::ed_arrowUp, "Elevation dimension arrow up."),
            Num ("elevationNeedPlus", &T::ed_needPlus, "Elevation dimension shows the + sign."),
            Enum ("elevationOrigin", &T::ed_origin, DimOriginValues (), "Origin of elevation dimensions."),
            Enum ("circleLevelDimensionFill", &T::ed_circleLevelDimensionFill, CircleLevelFillValues (), "Fill of circle level dimension markers."),
            Num ("horizontalText", &T::horizontalText, "Horizontal text."),
            Num ("onlyDimensionText", &T::onlyDimensionText, "Show only the dimension text."),
            Enum ("layout", &T::dimLayout, DimLayoutValues (), "Text layout of crowded dimensions."),
            Num ("pushNeighborEnabled", &T::pushNeighborEnabled, "Push neighbouring texts."),
            Num ("placeUnderEnabled", &T::placeUnderEnabled, "Place texts under."),
            Num ("advanced", &T::advanced, "Advanced layout."),
            Num ("clipOtherSide", &T::clipOtherSide, "Clip the other side."),
            Enum ("textFillOrder", &T::textFillOrder, TextFillOrderValues (), "Text fill and contour under or above the dimension line."),
            Num ("usedIn3D", &T::usedIn3D, "Dimension of 3D points.", true),
            Num ("dimElemCount", &T::nDimElem, "Number of witness points.", true),
            Coord ("referencePoint", &T::refC, "Reference point of the dimension line.", true),
        };
        AddHeadFields (r);
        return r;
    } ();
    return f;
}

inline const Fields<API_DimElem>& DimElemFields ()
{
    using T = API_DimElem;
    static const Fields<T> f = {
        Enum ("witnessForm", &T::witnessForm, WitnessValues (), "Witness line of this point: None, Small, Large (fixed length = witnessValue), Fix (dynamic, gap = witnessValue)."),
        Num ("witnessValue", &T::witnessVal, "Witness length (Large) or gap (Fix) [mm]."),
        Num ("fixedPosition", &T::fixedPos, "Text has a fixed position."),
        Nested ("note", &T::note, &NoteFields, "Text of this dimension value."),
        Coord ("position", &T::pos, "Text position.", true),
        Num ("measuredValue", &T::dimVal, "Measured value.", true),
        Custom<T> ("location", "Witness point.", true,
            [] (const T& s, GS::ObjectState& os, const GS::String& key) { os.Add (key, GS::ObjectState ("x", s.base.loc.x, "y", s.base.loc.y)); },
            nullptr, "\"type\":\"object\""),
    };
    return f;
}

// ---------------------------------------------------------------- model view options

inline const Fields<API_CurtainWallModelViewOptions>& CWMvoFields ()
{
    using T = API_CurtainWallModelViewOptions;
    static const Fields<T> f = {
        Enum ("frameDetailLevel", &T::cwFrameDetailLevel, CWCompShowValues (), "Curtain wall frames."),
        Enum ("panelDetailLevel", &T::cwPanelDetailLevel, CWCompShowValues (), "Curtain wall panels."),
        Enum ("junctionDetailLevel", &T::cwJunctionDetailLevel, CWCompShowValues (), "Curtain wall junctions."),
        Enum ("accessoryDetailLevel", &T::cwAccessoryDetailLevel, CWCompShowValues (), "Curtain wall accessories."),
    };
    return f;
}

inline const Fields<API_StairModelViewOptions>& StairMvoFields ()
{
    using T = API_StairModelViewOptions;
    static const Fields<T> f = {
        Enum ("detailLevel3D", &T::stair3DDetailLevel, Stair3DDetailValues (), "3D detail level of stairs."),
        Enum ("floorPlanVisualization", &T::stairFloorPlanVisualization, StairFloorPlanVisualValues (), "Floor plan or reflected ceiling plan display."),
        Num ("showHeadroom", &T::showStairHeadroom, "Show the stair headroom."),
        Num ("floorPlanWalkingLine", &T::stairFloorPlanCompWalkingLine, "Floor plan: walking line."),
        Num ("floorPlanNumbering", &T::stairFloorPlanCompNumbering, "Floor plan: numbering."),
        Num ("floorPlanUpDownText", &T::stairFloorPlanCompUPDOWNText, "Floor plan: UP-DOWN text."),
        Num ("floorPlanDescription", &T::stairFloorPlanCompDescription, "Floor plan: description."),
        Num ("floorPlanTreadAccessories", &T::stairFloorPlanCompTreadAccessories, "Floor plan: tread accessories."),
        Num ("floorPlanBeamSupport", &T::stairFloorPlanCompStructureBeamSupport, "Floor plan: beam support."),
        Num ("floorPlanStringers", &T::stairFloorPlanCompStructureStringers, "Floor plan: stringers."),
        Num ("floorPlanCantilevered", &T::stairFloorPlanCompStructureCantilevered, "Floor plan: cantilevered structure."),
        Num ("reflectedWalkingLine", &T::stairReflectedCompWalkingLine, "Reflected ceiling plan: walking line."),
        Num ("reflectedDescription", &T::stairReflectedCompDescription, "Reflected ceiling plan: description."),
        Num ("reflectedBeamSupport", &T::stairReflectedCompStructureBeamSupport, "Reflected ceiling plan: beam support."),
        Num ("reflectedStringers", &T::stairReflectedCompStructureStringers, "Reflected ceiling plan: stringers."),
        Num ("reflectedCantilevered", &T::stairReflectedCompStructureCantilevered, "Reflected ceiling plan: cantilevered structure."),
        AttrIndex ("schemeSurfaceIndex", &T::stairSchemeSurfaceIndex, "Surface of the schematic 3D display."),
        AttrIndex ("schemeCutLineTypeIndex", &T::stairSchemeCutLineIndex, "Cut line type of the schematic display."),
        Num ("schemeCutLinePen", &T::stairSchemeCutLinePenIndex, "Cut line pen of the schematic display."),
        AttrIndex ("schemeUncutLineTypeIndex", &T::stairSchemeUncutLineIndex, "Uncut line type of the schematic display."),
        Num ("schemeUncutLinePen", &T::stairSchemeUncutLinePenIndex, "Uncut line pen of the schematic display."),
    };
    return f;
}

inline const Fields<API_RailingModelViewOptions>& RailingMvoFields ()
{
    using T = API_RailingModelViewOptions;
    static const Fields<T> f = {
        Enum ("detailLevel3D", &T::railing3DDetailLevel, Railing3DDetailValues (), "3D detail level of railings."),
        Num ("floorPlanPosts", &T::railing2DDisplayCompPosts, "Floor plan: posts."),
        Num ("floorPlanTopRail", &T::railing2DDisplayCompTopRail, "Floor plan: top rail."),
        Num ("floorPlanHandrails", &T::railing2DDisplayCompHandrails, "Floor plan: handrails."),
        Num ("floorPlanRails", &T::railing2DDisplayCompRails, "Floor plan: rails."),
        Num ("floorPlanInnerPosts", &T::railing2DDisplayCompInnerPosts, "Floor plan: inner posts."),
        Num ("floorPlanBalusters", &T::railing2DDisplayCompBalusters, "Floor plan: balusters."),
        Num ("floorPlanPanels", &T::railing2DDisplayCompPanels, "Floor plan: panels."),
        AttrIndex ("schemeSurfaceIndex", &T::railingSchemeSurfaceIndex, "Surface of the schematic 3D display."),
        AttrIndex ("schemeCutLineTypeIndex", &T::railingSchemeCutLineIndex, "Cut line type of the schematic display."),
        Num ("schemeCutLinePen", &T::railingSchemeCutLinePenIndex, "Cut line pen of the schematic display."),
        AttrIndex ("schemeUncutLineTypeIndex", &T::railingSchemeUncutLineIndex, "Uncut line type of the schematic display."),
        Num ("schemeUncutLinePen", &T::railingSchemeUncutLinePenIndex, "Uncut line pen of the schematic display."),
    };
    return f;
}

inline const Fields<API_ModelViewOptions>& ModelViewOptionsFields ()
{
    using T = API_ModelViewOptions;
    static const Fields<T> f = {
        Enum ("doorMode", &T::doorMode, HoleModeValues (), "Doors on the floor plan."),
        Enum ("windowMode", &T::windowMode, HoleModeValues (), "Windows on the floor plan."),
        Enum ("skylightMode", &T::skylightMode, HoleModeValues (), "Skylights on the floor plan."),
        Enum ("sectionMarker", &T::sectionMarker, SectionMarkerModeValues (), "Section markers on the floor plan: Normal, KeyPlan (one midpoint marker) or AsInSettings."),
        Enum ("beamMethod", &T::beamMethod, BeamMethodValues (), "Beam display."),
        Enum ("roofShellMode", &T::roofShellMode, RoofShellModeValues (), "Roof and shell display."),
        Enum ("columnSymbol", &T::showColumnSymbol, ColumnSymbolValues (), "Column symbols."),
        Enum ("slabMethod", &T::slabMethod, SlabMethodValues (), "Common edges of adjoining slabs."),
        Num ("columnHiddenLineUnderSlabs", &T::coluHiddenlineUnderSlabs, "Hidden line of columns under slabs."),
        Num ("beamHiddenLineUnderSlabs", &T::beamHiddenlineUnderSlabs, "Hidden line of beams under slabs."),
        Num ("hideZoneStamp", &T::zoneHideZoneStamp, "Hide zone stamps."),
        Nested ("curtainWall", &T::curtainWallModelViewOptions, &CWMvoFields, "Curtain wall options."),
        Nested ("stair", &T::stairModelViewOptions, &StairMvoFields, "Stair options."),
        Nested ("railing", &T::railingModelViewOptions, &RailingMvoFields, "Railing options."),
    };
    return f;
}

inline const Fields<API_OnScreenViewOptions>& OnScreenViewOptionsFields ()
{
    using T = API_OnScreenViewOptions;
    static const Fields<T> f = {
        Enum ("wallIntersections", &T::wallMode, WallIntersectionValues (), "Wall and beam intersections."),
        Num ("showRoofPivotLines", &T::showRoofPivLine, "Roof pivot lines."),
        Num ("showFillHandles", &T::showFillHandles, "Fill handles."),
        Enum ("lineWeight", &T::lineWeight, LineWeightValues (), "True line weight or hairline."),
        Enum ("textHandles", &T::textMode, TextSetValues (), "Text block handles."),
        Enum ("figureHandles", &T::figureMode, FigureModeValues (), "Figure handles."),
        Num ("showExtrudedBodies", &T::showExtrudedBodies, "Cut bodies of shells and roofs in 3D."),
        Enum ("cameraPath", &T::camPathViewMode, CamPathValues (), "Camera path display."),
        Enum ("wallMethod", &T::wallMethod, WallMethodValues (), "Wall display."),
        Num ("showMarkerRange", &T::showMarkerRange, "Marker ranges."),
        Enum ("fillDrawing", &T::filldrawingMode, FillDrawingValues (), "Vector or bitmap fills."),
        Num ("splineHandles", &T::splineMode, "Spline handles."),
        Num ("showDrawingFrames", &T::showDrawingFrames, "Drawing frames."),
        Num ("showMasterItems", &T::showMasterItems, "Master layout items on layouts."),
        Num ("boldCutLines", &T::boldCutLines, "Bold cut lines."),
        Num ("showSourceMarkerBounds", &T::showSourceMarkerBound, "Bounds of source markers."),
        Num ("showDimensionAllLines", &T::showDimensionAllLines, "Dimension reference lines."),
        Num ("showOpeningCuttingBodies", &T::showOpeningCuttingBodies, "Cutting bodies of openings."),
        Num ("showOpeningReferences", &T::showOpeningReferences, "Reference lines of openings."),
    };
    return f;
}

// ---------------------------------------------------------------- drawings

inline const Fields<API_DrawingTitle>& DrawingTitleFields ()
{
    using T = API_DrawingTitle;
    static const Fields<T> f = {
        Num ("libraryPartIndex", &T::libInd, "Library part index of the title object."),
        Enum ("previewMode", &T::previewMode, TitlePreviewValues (), "Drawing with title or title only."),
        Num ("useUniformTextFormat", &T::useUniformTextFormat, "Uniform text format."),
        Num ("font", &T::font, "Font index."),
        Num ("faceBits", &T::faceBits, "Text style bits."),
        Num ("textPen", &T::textPen, "Text pen."),
        Num ("textSize", &T::textSize, "Text size [mm]."),
        Num ("flipped", &T::flipped, "Title flipped."),
        Num ("useUniformSymbolPens", &T::useUniformSymbolPens, "Uniform symbol pens."),
        Num ("pen", &T::pen, "Symbol pen."),
        Guid ("titleElementId", &T::guid, "Element guid of the title object (its GDL parameters: GetGDLParametersOfElements).", true),
    };
    return f;
}

inline const Fields<API_DrawingType>& DrawingFields ()
{
    using T = API_DrawingType;
    static const Fields<T> f = [] {
        Fields<T> r = {
            CStr ("name", &T::name, "Custom drawing name (when nameType is CustomName)."),
            Enum ("nameType", &T::nameType, DrawingNameTypeValues (), "How the drawing is named."),
            Enum ("numberingType", &T::numberingType, DrawingNumberingValues (), "How the drawing is numbered."),
            CStr ("customNumber", &T::customNumber, "Custom drawing number (when numberingType is CustomNum)."),
            Num ("isInNumbering", &T::isInNumbering, "Included in the numbering."),
            Num ("manualUpdate", &T::manualUpdate, "Manual (true) or automatic update."),
            Num ("includeInAutoTextsAndIES", &T::includeInAutoTextsAndIES, "Included in autotexts and the interactive element schedule."),
            Num ("angle", &T::angle, "Rotation angle [rad]."),
            Num ("ratio", &T::ratio, "Magnification: drawing size / original size. The drawing scale is viewScale x ratio (see scale)."),
            Num ("rasterizeDPI", &T::rasterizeDPI, "Rasterize PDF at this DPI."),
            Enum ("anchorPoint", &T::anchorPoint, AnchorValues (), "Anchor point (when not useOwnOriginAsAnchor)."),
            Enum ("colorMode", &T::colorMode, DrawingColorModeValues (), "Original colors, black and white, or grayscale."),
            Enum ("penTableUsage", &T::penTableUsageMode, PenTableUsageValues (), "Pen table used."),
            AttrIndex ("penTableIndex", &T::penTableIndex, "Pen table when penTableUsage is UsePenTableIndex."),
            Num ("useOwnOriginAsAnchor", &T::useOwnOrigoAsAnchor, "The drawing's own origin is the anchor."),
            Num ("transparentBackground", &T::isTransparentBk, "Transparent background."),
            Num ("cutWithFrame", &T::isCutWithFrame, "Clipped by its frame."),
            Num ("hasBorder", &T::hasBorderLine, "Frame line shown."),
            AttrIndex ("borderLineTypeIndex", &T::borderLineType, "Frame line type."),
            Num ("borderPen", &T::borderPen, "Frame pen."),
            Num ("borderSize", &T::borderSize, "Frame offset."),
            Coord ("position", &T::pos, "Origin of the drawing on the layout."),
            Nested ("title", &T::title, &DrawingTitleFields, "Drawing title."),
            Num ("viewScale", &T::drawingScale, "Scale of the source view (e.g. 0.01 for 1:100).", true),
            Num ("parentOriginalScale", &T::parentOriginalScale, "Parent scale at creation (image and PDF drawings).", true),
            Num ("storedInProject", &T::storedInProject, "Stored in the project.", true),
            Num ("isScheduleAdjusted", &T::isScheduleAdjusted, "Interactive schedule adjusted.", true),
            Num ("isMultiPageDrawing", &T::isMultiPageDrawing, "Split to more layouts.", true),
            Num ("sortIndex", &T::sortIndex, "Sort index.", true),
            Guid ("drawingGuid", &T::drawingGuid, "Drawing guid for autotexts; this is what a marker's linkData.referredDrawing takes.", true),
            Custom<T> ("bounds", "Bounding box on the layout.", true,
                [] (const T& s, GS::ObjectState& os, const GS::String& key) {
                    os.Add (key, GS::ObjectState ("xMin", s.bounds.xMin, "yMin", s.bounds.yMin, "xMax", s.bounds.xMax, "yMax", s.bounds.yMax));
                }, nullptr, "\"type\":\"object\""),
            Custom<T> ("scale", "Drawing scale denominator (100 for 1:100) = 1 / (viewScale x ratio). Write it to set ratio from the view scale; missing when viewScale is 0 (no scale).", false,
                [] (const T& s, GS::ObjectState& os, const GS::String& key) {
                    if (s.drawingScale > 0.0 && s.ratio > 0.0) {
                        os.Add (key, 1.0 / (s.drawingScale * s.ratio));
                    }
                },
                [] (T& s, const GS::ObjectState& os, const GS::String& key, GS::UniString& err) -> bool {
                    double denominator = 0.0;
                    if (!GetNumber (os, key, denominator) || denominator <= 0.0) {
                        err = "scale must be a positive number (the denominator, 100 for 1:100).";
                        return false;
                    }
                    if (s.drawingScale <= 0.0) {
                        err = "The drawing has no view scale (viewScale is 0), set ratio instead.";
                        return false;
                    }
                    s.ratio = 1.0 / (denominator * s.drawingScale);
                    return true;
                }, "\"type\":\"number\""),
        };
        AddHeadFields (r);
        return r;
    } ();
    return f;
}

// ---------------------------------------------------------------- 3D window and styles

inline const Fields<API_3DWindowInfo>& Window3DFields ()
{
    using T = API_3DWindowInfo;
    static const Fields<T> f = {
        Num ("hSize", &T::hSize, "Width of the 3D window [pixels]. Written together with vSize (sets setWindowSize)."),
        Num ("vSize", &T::vSize, "Height of the 3D window [pixels]."),
        Num ("zoomScaleX", &T::zoomScaleX, "Zoom scale X."),
        Num ("zoomScaleY", &T::zoomScaleY, "Zoom scale Y."),
        Num ("zoomDisplacementX", &T::zoomDispX, "Zoom displacement X."),
        Num ("zoomDisplacementY", &T::zoomDispY, "Zoom displacement Y."),
        Num ("setWindowSize", &T::setWindowSize, "Apply hSize/vSize (set automatically when they are given)."),
        Num ("setZoom", &T::setZoom, "Apply the zoom values (set automatically when one of them is given)."),
    };
    return f;
}

inline const Fields<API_3DStyle>& Style3DFields ()
{
    using T = API_3DStyle;
    static const Fields<T> f = {
        UStr ("name", &T::name, "Name of the style (identifies it; renaming is not supported).", true),
        Num ("engineId", &T::engineId, "3D engine id."),
        Enum ("model", &T::model3D, Model3DValues (), "Model display: Block, WireFrame, HiddenLine, Shading."),
        Num ("transparency", &T::transparency, "Transparency in the model."),
        Num ("monochromeEnabled", &T::monochromeEnabled, "Monochrome model (white model with monochromeSurfaceColor)."),
        Color ("monochromeSurfaceColor", &T::monochromeSurfaceRGB, "Surface color of the monochrome model."),
        Color ("monochromeContourColor", &T::monochromeContourRGB, "Contour color of the monochrome model."),
        Num ("backgroundAsInRendering", &T::bkgAsInRendering, "Background as in the rendering settings."),
        Num ("chainBackgroundColors", &T::chainBkgColors, "Sky and ground colors linked (one color)."),
        Color ("skyColor", &T::bkgSkyColor, "Sky color."),
        Color ("groundColor", &T::backGroundRGB, "Ground (background) color."),
        Enum ("contours", &T::shadCont, ShadingContoursValues (), "Contours of the shaded model: Draft, Off, Best."),
        Enum ("vectorialSunShadow", &T::vectSunShadow, VectorShadowValues (), "Vectorial sun shadows."),
        Num ("vectorialHatching", &T::vectHatchOn, "Vectorial 3D hatching."),
        Num ("contourThickness", &T::contourThickness, "Contour line thickness."),
        Num ("silhouetteThickness", &T::silhouetteThickness, "Silhouette line thickness."),
        Num ("vectorialHatchingThickness", &T::vectorialHatchingThickness, "Vectorial hatching line thickness."),
        Num ("shadowContourThickness", &T::shadowContourThickness, "Shadow contour thickness."),
        Num ("castShadowPercent", &T::castShadowPercent, "Cast shadow intensity [%]."),
        Num ("shadingPercent", &T::shadingPercent, "Shading intensity [%]."),
        Num ("shadowElevation", &T::shadowElevation, "Elevation of the one-level shadow plane."),
        Num ("show3DHotspotsOnly", &T::show3DHotSpotsOnly, "Show 3D hotspots only."),
    };
    return f;
}

} // namespace DocFields
