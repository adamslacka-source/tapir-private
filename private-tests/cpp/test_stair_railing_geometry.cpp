// Unit test of archicad-addon/Sources/StairRailingGeometry.hpp - runs without Archicad.
//
//   private-tests\cpp\build_and_run.bat
//
// Prints PASS / FAIL per check and exits with the number of failures.

#include "../../archicad-addon/Sources/StairRailingGeometry.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace StairRailingGeometry;

static int failures = 0;

static void Check (bool ok, const char* name, const std::string& detail = std::string ())
{
    std::printf ("%s  %s%s%s\n", ok ? "PASS" : "FAIL", name, detail.empty () ? "" : "  - ", detail.c_str ());
    if (!ok) ++failures;
}

static bool Near (double a, double b, double tol = 1e-9) { return std::fabs (a - b) <= tol; }

static std::string Describe (const std::vector<P3>& pts)
{
    std::string s;
    char buffer[96];
    for (const P3& p : pts) {
        std::snprintf (buffer, sizeof (buffer), "(%.3f %.3f %.3f) ", p.x, p.y, p.z);
        s += buffer;
    }
    return s;
}

// A straight flight along +y as a stair boundary would describe it: at every riser position two
// vertices (bottom and top of the riser), the tread top between them.
static std::vector<P3> StraightFlightBoundary (double x, int risers, double riser, double going)
{
    std::vector<P3> raw;
    for (int k = 0; k < risers; ++k) {
        const double y = k * going;
        raw.push_back ({ x, y, k * riser });
        raw.push_back ({ x, y, (k + 1) * riser });
    }
    raw.push_back ({ x, risers * going, risers * riser });   // end of the last tread
    // and the bottom of the structure back to the start (a side profile), lower z at the same xy
    for (int k = risers; k >= 0; --k) raw.push_back ({ x, k * going, k * riser - 0.2 });
    return raw;
}

int main ()
{
    // 1. Straight flight: 18 risers of 0.1722 m, going 0.29 m -> one sloped segment from the first
    //    nosing (0, 0, r) to the top (0, 17*g... the last riser position) with the right heights.
    {
        const double r = 3.10 / 18.0, g = 0.29;
        std::vector<P3> merged = MergeByPosition (StraightFlightBoundary (0.0, 18, r, g), 0.002);
        Check (merged.size () == 19, "merge: one point per riser position", Describe (merged).substr (0, 120));
        Check (Near (merged[0].z, r), "merge: first point is the first nosing (top of riser 1)");
        Check (Near (merged[17].z, 18 * r), "merge: last riser top = total height");
        std::vector<P3> line = RemoveStraight (InsertLandingTransitions (merged), 0.003);
        // nosings 1..18 are collinear; the last tread end (18*g, 18r) is horizontal -> 3 points
        Check (line.size () == 3, "straight: flight + top tread = 3 points", Describe (line));
        if (line.size () == 3) {
            Check (Near (line[0].y, 0.0) && Near (line[0].z, r), "straight: start at first nosing");
            Check (Near (line[1].y, 17 * g) && Near (line[1].z, 18 * r), "straight: end of the sloped run at the last nosing");
            Check (Near (line[2].z, 18 * r), "straight: top tread horizontal");
        }
    }

    // 2. Flight - landing - flight (U-turn not needed: a straight landing between two flights).
    {
        const double r = 0.17, g = 0.30;
        std::vector<P3> raw;
        for (int k = 0; k < 9; ++k) { raw.push_back ({ 0, k * g, k * r }); raw.push_back ({ 0, k * g, (k + 1) * r }); }
        const double yl0 = 8 * g, yl1 = 8 * g + 1.2;       // landing 1.2 m at height 9r
        raw.push_back ({ 0, yl1, 9 * r });
        for (int k = 0; k < 9; ++k) { raw.push_back ({ 0, yl1 + k * g, (9 + k) * r }); raw.push_back ({ 0, yl1 + k * g, (10 + k) * r }); }
        raw.push_back ({ 0, yl1 + 8 * g + 0.3, 18 * r });
        std::vector<P3> line = RemoveStraight (InsertLandingTransitions (MergeByPosition (raw, 0.002)), 0.003);
        // first nosing (0, r) -> landing start (yl0, 9r) -> horizontal to one going before the
        // first nosing of flight 2 (yl1 - g, 9r) -> along flight 2 -> top tread.
        const std::vector<P3> expected { { 0, 0, r }, { 0, yl0, 9 * r }, { 0, yl1 - g, 9 * r }, { 0, yl1 + 8 * g, 18 * r }, { 0, yl1 + 8 * g + 0.3, 18 * r } };
        bool same = line.size () == expected.size ();
        for (size_t i = 0; same && i < line.size (); ++i) same = Near (line[i].y, expected[i].y, 1e-6) && Near (line[i].z, expected[i].z, 1e-6);
        Check (same, "landing: horizontal on the landing, slope of flight 2 from one going before its first nosing", Describe (line));
        Check (line.size () <= 6, "landing: flights merged (<= 6 nodes)", Describe (line));
        bool monotonic = true;
        for (size_t i = 1; i < line.size (); ++i) monotonic = monotonic && line[i].z >= line[i - 1].z - 1e-9;
        Check (monotonic, "landing: heights never go down");
    }

    // 2b. L-shaped: flight along +y, square landing with a corner, flight along -x.
    {
        const double r = 0.17, g = 0.30, w = 1.2;
        std::vector<P3> raw;
        for (int k = 0; k < 9; ++k) { raw.push_back ({ 0, k * g, k * r }); raw.push_back ({ 0, k * g, (k + 1) * r }); }
        const double yl = 8 * g;
        raw.push_back ({ 0, yl + w, 9 * r });                                    // landing corner
        for (int k = 0; k < 9; ++k) { raw.push_back ({ -w - k * g, yl + w, (9 + k) * r }); raw.push_back ({ -w - k * g, yl + w, (10 + k) * r }); }
        std::vector<P3> line = RemoveStraight (InsertLandingTransitions (MergeByPosition (raw, 0.002)), 0.003);
        const std::vector<P3> expected { { 0, 0, r }, { 0, yl, 9 * r }, { 0, yl + w, 9 * r }, { -w + g, yl + w, 9 * r }, { -w - 8 * g, yl + w, 18 * r } };
        bool same = line.size () == expected.size ();
        for (size_t i = 0; same && i < line.size (); ++i) same = Near (line[i].x, expected[i].x, 1e-6) && Near (line[i].y, expected[i].y, 1e-6) && Near (line[i].z, expected[i].z, 1e-6);
        Check (same, "L-shape: corner on the landing kept horizontal, transition one going before flight 2", Describe (line));
    }

    // 3. Inset towards the other boundary, both orientations, mitred corner.
    {
        std::vector<P3> left { { 0, 0, 0 }, { 0, 3, 1 } };
        std::vector<P3> right { { 1.2, 0, 0 }, { 1.2, 3, 1 } };
        const double sLeft = InwardSign (left, right, -1.0);
        const std::vector<P3> in = Inset (left, 0.05, sLeft);
        Check (Near (in[0].x, 0.05) && Near (in[1].x, 0.05) && Near (in[1].z, 1.0), "inset: left boundary moves +x (towards the right one)", Describe (in));
        const double sRight = InwardSign (right, left, 1.0);
        const std::vector<P3> in2 = Inset (right, 0.05, sRight);
        Check (Near (in2[0].x, 1.15), "inset: right boundary moves -x", Describe (in2));
        std::vector<P3> corner { { 0, 0, 0 }, { 0, 2, 0 }, { 2, 2, 0 } };
        std::vector<P3> other { { 1, -1, 0 }, { 1, 1, 0 }, { 3, 1, 0 } };
        const std::vector<P3> c = Inset (corner, 0.1, InwardSign (corner, other, 1.0));
        Check (Near (c[1].x, 0.1, 1e-9) && Near (c[1].y, 1.9, 1e-9), "inset: mitred corner (0.1, 1.9)", Describe (c));
        Check (Inset (left, 0.0, 1.0)[0].x == 0.0, "inset: 0 leaves the line");
    }

    // 4. ExtendPolyline / IsTranslation (ModifyStairs).
    {
        std::vector<P2> pts { { 0, 0 }, { 0, 2 }, { -2.65, 2 } };
        std::string error;
        Check (ExtendPolyline (pts, 0.0, 0.05, 0.05, error) && Near (pts[2].x, -2.70) && Near (pts[2].y, 2.0), "extend: end flight +50 mm along its direction");
        Check (ExtendPolyline (pts, 0.1, 0.0, 0.05, error) && Near (pts[0].y, -0.1), "extend: start -> first point backwards");
        std::vector<P2> shortLine { { 0, 0 }, { 0, 0.1 } };
        Check (!ExtendPolyline (shortLine, 0.0, -0.08, 0.05, error) && !error.empty (), "extend: refuses an edge under 5 cm", error);
        double dx = 0, dy = 0;
        std::vector<P2> a { { 0, 0 }, { 0, 2 }, { 1, 2 } };
        std::vector<P2> b { { 0.025, 0.1 }, { 0.025, 2.1 }, { 1.025, 2.1 } };
        Check (IsTranslation (a, b, 0.0005, dx, dy) && Near (dx, 0.025) && Near (dy, 0.1), "translation: detected with its vector");
        b[2].x += 0.05;
        Check (!IsTranslation (a, b, 0.0005, dx, dy), "translation: a longer end edge is not a translation");
        Check (!IsTranslation (a, std::vector<P2> { { 0, 0 }, { 0, 2 } }, 0.0005, dx, dy), "translation: another point count is not");
    }

    std::printf ("\n%d failure(s)\n", failures);
    return failures;
}
