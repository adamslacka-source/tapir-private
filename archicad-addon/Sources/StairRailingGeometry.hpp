#pragma once

// Pure geometry of the stair / railing commands (no Archicad types), so it can be unit tested
// without Archicad: private-tests/cpp/test_stair_railing_geometry.cpp.
//
//  * MergeByPosition / RemoveStraight / InwardSign / Inset - the railing line of a stair side
//    (ComputeStairSideRailingLine, CreateRailings / ModifyRailings followStair).
//  * ExtendPolyline / IsTranslation - the baseline edits of ModifyStairs (extendBaseLine, the
//    in-place move of a translated baseline).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace StairRailingGeometry {

struct P2 { double x; double y; };
struct P3 { double x; double y; double z; };

// Each 2D position once (within sameXY), with the highest z of its points, in the order of the
// first appearance. A stair boundary has two vertices at every riser (bottom and top): the top
// one is the nosing.
inline std::vector<P3> MergeByPosition (const std::vector<P3>& raw, double sameXY)
{
    std::vector<P3> merged;
    for (const P3& p : raw) {
        bool found = false;
        for (P3& q : merged) {
            if (std::hypot (p.x - q.x, p.y - q.y) <= sameXY) {
                q.z = std::max (q.z, p.z);
                found = true;
                break;
            }
        }
        if (!found) merged.push_back (p);
    }
    return merged;
}

// A landing (or any tread longer than the going of the flight after it) between A and B: the
// merged line would climb along the whole landing from A to the first nosing B of the next flight.
// The handrail must stay horizontal on the landing and meet the slope of the next flight where that
// slope (through B and the nosing after it) comes down to the landing height - one going before
// B on a regular flight. That point C (at the height of A) is inserted between A and B.
inline std::vector<P3> InsertLandingTransitions (const std::vector<P3>& pts)
{
    std::vector<P3> out;
    for (size_t i = 0; i < pts.size (); ++i) {
        out.push_back (pts[i]);
        if (i + 2 >= pts.size ()) continue;
        const P3& a = pts[i];
        const P3& b = pts[i + 1];
        const P3& n = pts[i + 2];
        const double dAB = std::hypot (b.x - a.x, b.y - a.y);
        const double dBN = std::hypot (n.x - b.x, n.y - b.y);
        const double riseAB = b.z - a.z;
        const double riseBN = n.z - b.z;
        if (dAB <= 1e-9 || dBN <= 1e-9 || riseAB <= 1e-9 || riseBN <= 1e-9) continue;
        const double back = riseAB / (riseBN / dBN);     // horizontal run of the next slope down to a.z
        if (back < dAB - 1e-6) {
            const double t = (dAB - back) / dAB;
            out.push_back (P3 { a.x + t * (b.x - a.x), a.y + t * (b.y - a.y), a.z });
        }
    }
    return out;
}

// Removes the inner points that lie on the 3D segment of their neighbours (within tol): a flight
// of equal steps becomes one sloped segment, a landing one horizontal segment.
inline std::vector<P3> RemoveStraight (std::vector<P3> pts, double tol)
{
    bool removed = true;
    while (removed && pts.size () > 2) {
        removed = false;
        for (size_t i = 1; i + 1 < pts.size (); ++i) {
            const P3& a = pts[i - 1];
            const P3& b = pts[i];
            const P3& c = pts[i + 1];
            const double vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
            const double len2 = vx * vx + vy * vy + vz * vz;
            const double t = len2 > 0.0 ? ((b.x - a.x) * vx + (b.y - a.y) * vy + (b.z - a.z) * vz) / len2 : 0.0;
            if (t <= 0.0 || t >= 1.0) continue;
            const double ex = a.x + t * vx - b.x, ey = a.y + t * vy - b.y, ez = a.z + t * vz - b.z;
            if (std::sqrt (ex * ex + ey * ey + ez * ez) <= tol) {
                pts.erase (pts.begin () + static_cast<std::ptrdiff_t> (i));
                removed = true;
                break;
            }
        }
    }
    return pts;
}

inline double DistanceToPolyline2D (const P2& p, const std::vector<P3>& line)
{
    double best = 1e30;
    for (size_t i = 0; i + 1 < line.size (); ++i) {
        const double ax = line[i].x, ay = line[i].y;
        const double vx = line[i + 1].x - ax, vy = line[i + 1].y - ay;
        const double len2 = vx * vx + vy * vy;
        double t = len2 > 0.0 ? ((p.x - ax) * vx + (p.y - ay) * vy) / len2 : 0.0;
        t = std::max (0.0, std::min (1.0, t));
        best = std::min (best, std::hypot (p.x - (ax + t * vx), p.y - (ay + t * vy)));
    }
    return best;
}

// Left normal of every segment (zero for a degenerate one).
inline std::vector<P2> SegmentNormals (const std::vector<P3>& line)
{
    std::vector<P2> normals;
    for (size_t i = 0; i + 1 < line.size (); ++i) {
        const double vx = line[i + 1].x - line[i].x, vy = line[i + 1].y - line[i].y;
        const double len = std::hypot (vx, vy);
        normals.push_back (len > 1e-9 ? P2 { -vy / len, vx / len } : P2 { 0.0, 0.0 });
    }
    return normals;
}

// +1: the inside is on the left of the line, -1: on the right - the side of the first segment
// nearer the other boundary; fallbackSign without a usable other boundary.
inline double InwardSign (const std::vector<P3>& line, const std::vector<P3>& other, double fallbackSign)
{
    if (line.size () < 2 || other.size () < 2) return fallbackSign;
    const std::vector<P2> normals = SegmentNormals (line);
    const P2 mid { (line[0].x + line[1].x) / 2.0, (line[0].y + line[1].y) / 2.0 };
    const P2 plus { mid.x + normals[0].x * 0.05, mid.y + normals[0].y * 0.05 };
    const P2 minus { mid.x - normals[0].x * 0.05, mid.y - normals[0].y * 0.05 };
    return DistanceToPolyline2D (plus, other) < DistanceToPolyline2D (minus, other) ? 1.0 : -1.0;
}

// Moves the line `inset` towards side `sign` (+1 left, -1 right); mitred corners, z kept.
inline std::vector<P3> Inset (const std::vector<P3>& line, double inset, double sign)
{
    const size_t n = line.size ();
    if (n < 2 || inset == 0.0) return line;
    const std::vector<P2> normals = SegmentNormals (line);
    std::vector<P3> out;
    for (size_t i = 0; i < n; ++i) {
        P2 offset { 0.0, 0.0 };
        if (i == 0) {
            offset = normals[0];
        } else if (i == n - 1) {
            offset = normals[n - 2];
        } else {
            const P2& n1 = normals[i - 1];
            const P2& n2 = normals[i];
            const P2 m { n1.x + n2.x, n1.y + n2.y };
            const double ml = std::hypot (m.x, m.y);
            const double cosHalf = ml > 1e-9 ? (m.x * n1.x + m.y * n1.y) / ml : 0.0;
            offset = (ml > 1e-9 && cosHalf > 0.2) ? P2 { m.x / ml / cosHalf, m.y / ml / cosHalf } : n1;
        }
        out.push_back (P3 { line[i].x + sign * inset * offset.x, line[i].y + sign * inset * offset.y, line[i].z });
    }
    return out;
}

// Lengthens (positive) / shortens (negative) the first edge backwards by `start` and the last edge
// forwards by `end`. False (and the reason) when an edge would get shorter than minEdge.
inline bool ExtendPolyline (std::vector<P2>& pts, double start, double end, double minEdge, std::string& error)
{
    const size_t n = pts.size ();
    if (n < 2) { error = "the baseline has fewer than 2 points"; return false; }
    char buffer[160];
    if (start != 0.0) {
        const double ex = pts[0].x - pts[1].x, ey = pts[0].y - pts[1].y;
        const double len = std::hypot (ex, ey);
        if (len + start < minEdge) {
            std::snprintf (buffer, sizeof (buffer), "extendBaseLine.start %.4f leaves the first edge shorter than %.2f m.", start, minEdge);
            error = buffer;
            return false;
        }
        pts[0].x += ex / len * start;
        pts[0].y += ey / len * start;
    }
    if (end != 0.0) {
        const double ex = pts[n - 1].x - pts[n - 2].x, ey = pts[n - 1].y - pts[n - 2].y;
        const double len = std::hypot (ex, ey);
        if (len + end < minEdge) {
            std::snprintf (buffer, sizeof (buffer), "extendBaseLine.end %.4f leaves the last edge shorter than %.2f m.", end, minEdge);
            error = buffer;
            return false;
        }
        pts[n - 1].x += ex / len * end;
        pts[n - 1].y += ey / len * end;
    }
    return true;
}

// ---- treads measured from the 3D model ---------------------------------------------------------

// Convex hull (counter-clockwise, no repeated first point) of plan points.
inline std::vector<P2> ConvexHull (std::vector<P2> pts)
{
    std::sort (pts.begin (), pts.end (), [] (const P2& a, const P2& b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    if (pts.size () < 3) return pts;
    const auto cross = [] (const P2& o, const P2& a, const P2& b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); };
    std::vector<P2> hull (2 * pts.size ());
    size_t k = 0;
    for (size_t i = 0; i < pts.size (); ++i) {
        while (k >= 2 && cross (hull[k - 2], hull[k - 1], pts[i]) <= 0) --k;
        hull[k++] = pts[i];
    }
    for (size_t i = pts.size () - 1, t = k + 1; i > 0; --i) {
        while (k >= t && cross (hull[k - 2], hull[k - 1], pts[i - 1]) <= 0) --k;
        hull[k++] = pts[i - 1];
    }
    hull.resize (k - 1);
    return hull;
}

inline double PolygonArea (const std::vector<P2>& poly)
{
    double a = 0.0;
    for (size_t i = 0; i < poly.size (); ++i) {
        const P2& p = poly[i];
        const P2& q = poly[(i + 1) % poly.size ()];
        a += p.x * q.y - q.x * p.y;
    }
    return std::fabs (a) / 2.0;
}

// Strictly inside a counter-clockwise convex polygon.
inline bool InsideConvex (const std::vector<P2>& poly, const P2& p)
{
    if (poly.size () < 3) return false;
    for (size_t i = 0; i < poly.size (); ++i) {
        const P2& a = poly[i];
        const P2& b = poly[(i + 1) % poly.size ()];
        if ((b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x) <= 0.0) return false;
    }
    return true;
}

// A tread (or landing) finish as the 3D model has it: plan outline, top z, centre of its 3D box.
struct Tread {
    std::vector<P2> hull;
    double          top = 0.0;
    P3              boxCenter { 0.0, 0.0, 0.0 };
    double          boxSizeX = 0.0;
    double          boxSizeY = 0.0;
};

inline Tread MakeTread (const std::vector<P3>& vertices)
{
    Tread t;
    std::vector<P2> plan;
    double xMin = 1e30, xMax = -1e30, yMin = 1e30, yMax = -1e30, zMin = 1e30, zMax = -1e30;
    for (const P3& v : vertices) {
        plan.push_back ({ v.x, v.y });
        xMin = std::min (xMin, v.x); xMax = std::max (xMax, v.x);
        yMin = std::min (yMin, v.y); yMax = std::max (yMax, v.y);
        zMin = std::min (zMin, v.z); zMax = std::max (zMax, v.z);
    }
    t.hull = ConvexHull (plan);
    t.top = zMax;
    t.boxCenter = { (xMin + xMax) / 2.0, (yMin + yMax) / 2.0, (zMin + zMax) / 2.0 };
    t.boxSizeX = xMax - xMin;
    t.boxSizeY = yMax - yMin;
    return t;
}

inline double Median (std::vector<double> v)
{
    if (v.empty ()) return 0.0;
    std::sort (v.begin (), v.end ());
    const size_t n = v.size ();
    return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

// The going (tread depth) of a stair from its run treads: two treads one riser apart are the same
// body moved by one going (and up by one riser), so the plan distance of their box centres is the
// going. The median over all such pairs ignores the turns. 0 when no pair is found.
// API_StairType::treadDepth reads back 1.0 on every placed stair (live AC29, 2026-10-22 and
// 2026-12-05), so this is the only source of the real going.
inline double GoingFromTreads (std::vector<Tread> runTreads, double riserHeight, double& spread)
{
    spread = 0.0;
    std::sort (runTreads.begin (), runTreads.end (), [] (const Tread& a, const Tread& b) { return a.top < b.top; });
    std::vector<double> d;
    for (size_t i = 0; i + 1 < runTreads.size (); ++i) {
        const double dz = runTreads[i + 1].top - runTreads[i].top;
        if (std::fabs (dz - riserHeight) > 0.2 * riserHeight) continue;
        d.push_back (std::hypot (runTreads[i + 1].boxCenter.x - runTreads[i].boxCenter.x, runTreads[i + 1].boxCenter.y - runTreads[i].boxCenter.y));
    }
    if (d.empty ()) return 0.0;
    const double m = Median (d);
    size_t nearMedian = 0;
    for (double x : d) if (std::fabs (x - m) <= 0.001) ++nearMedian;
    spread = static_cast<double> (d.size () - nearMedian) / static_cast<double> (d.size ());   // share of pairs off the median (turns)
    return m;
}

// The shape of the flights and landings, independent of where the stair stands: the plan /
// height distance between consecutive treads (by height) and the plan size of every tread. A
// recreate must keep it (ModifyStairs compares before / after); `skipFirst` / `skipLast` leave out
// the tread at an end that was asked to change (extendBaseLine).
inline bool CompareTreadShape (std::vector<Tread> before, std::vector<Tread> after, double tol, bool skipFirst, bool skipLast, std::string& why)
{
    char buffer[200];
    const auto byTop = [] (const Tread& a, const Tread& b) { return a.top < b.top; };
    std::sort (before.begin (), before.end (), byTop);
    std::sort (after.begin (), after.end (), byTop);
    if (before.size () != after.size ()) {
        std::snprintf (buffer, sizeof (buffer), "%u treads / landings before, %u after", static_cast<unsigned> (before.size ()), static_cast<unsigned> (after.size ()));
        why = buffer;
        return false;
    }
    const size_t n = before.size ();
    for (size_t i = 0; i < n; ++i) {
        const bool skip = (skipFirst && i == 0) || (skipLast && i + 1 == n);
        const double sa = std::max (before[i].boxSizeX, before[i].boxSizeY), sb = std::max (after[i].boxSizeX, after[i].boxSizeY);
        const double ta = std::min (before[i].boxSizeX, before[i].boxSizeY), tb = std::min (after[i].boxSizeX, after[i].boxSizeY);
        if (!skip && (std::fabs (sa - sb) > tol || std::fabs (ta - tb) > tol)) {
            std::snprintf (buffer, sizeof (buffer), "tread %u (z %.4f) changed its plan size %.4f x %.4f -> %.4f x %.4f", static_cast<unsigned> (i), before[i].top, sa, ta, sb, tb);
            why = buffer;
            return false;
        }
        if (std::fabs ((after[i].top - after[0].top) - (before[i].top - before[0].top)) > tol) {
            std::snprintf (buffer, sizeof (buffer), "tread %u height changed by %.4f", static_cast<unsigned> (i), (after[i].top - after[0].top) - (before[i].top - before[0].top));
            why = buffer;
            return false;
        }
        if (i + 1 < n && !(skipFirst && i == 0) && !(skipLast && i + 2 == n)) {
            const double da = std::hypot (before[i + 1].boxCenter.x - before[i].boxCenter.x, before[i + 1].boxCenter.y - before[i].boxCenter.y);
            const double db = std::hypot (after[i + 1].boxCenter.x - after[i].boxCenter.x, after[i + 1].boxCenter.y - after[i].boxCenter.y);
            if (std::fabs (da - db) > tol) {
                std::snprintf (buffer, sizeof (buffer), "distance of treads %u-%u changed %.4f -> %.4f (a flight or landing got another length)", static_cast<unsigned> (i), static_cast<unsigned> (i + 1), da, db);
                why = buffer;
                return false;
            }
        }
    }
    return true;
}

// ---- the sloped line of a railing along a stair (port of the modeller's lib50.sloped_nodes) ----

inline std::vector<double> CumulativeLength (const std::vector<P2>& line)
{
    std::vector<double> s { 0.0 };
    for (size_t i = 0; i + 1 < line.size (); ++i) s.push_back (s.back () + std::hypot (line[i + 1].x - line[i].x, line[i + 1].y - line[i].y));
    return s;
}

// Point and unit direction of the polyline at station s.
inline void PointAt (const std::vector<P2>& line, const std::vector<double>& S, double s, P2& p, P2& u)
{
    for (size_t i = 0; i + 1 < line.size (); ++i) {
        if (s <= S[i + 1] + 1e-9 || i + 2 == line.size ()) {
            const double L = S[i + 1] - S[i];
            const double t = L <= 0.0 ? 0.0 : (s - S[i]) / L;
            const P2& a = line[i];
            const P2& b = line[i + 1];
            u = L > 0.0 ? P2 { (b.x - a.x) / L, (b.y - a.y) / L } : P2 { 0.0, 0.0 };
            p = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t };
            return;
        }
    }
    p = line.empty () ? P2 { 0.0, 0.0 } : line.back ();
    u = { 0.0, 0.0 };
}

inline double Interp (double x, const std::vector<double>& xp, const std::vector<double>& fp)
{
    if (x <= xp.front ()) return fp.front ();
    if (x >= xp.back ()) return fp.back ();
    const size_t j = static_cast<size_t> (std::upper_bound (xp.begin (), xp.end (), x) - xp.begin ()) - 1;
    const double dx = xp[j + 1] - xp[j];
    return dx <= 0.0 ? fp[j] : fp[j] + (fp[j + 1] - fp[j]) * (x - xp[j]) / dx;
}

inline long long Key4 (double x) { return std::llround (x * 1e4); }

struct SlopedLine {
    std::vector<P3> nodes;          // x, y, z of the nosing line (the railing adds its height)
    double          riser = 0.0;
    double          going = 0.0;
    double          side = 0.0;     // +1 / -1: the side of `line` the treads were found on
    int             profileIntervals = 0;
    std::string     error;
};

// Nodes of a railing reference line along the plan polyline `line` (e.g. a stair boundary): the
// tread under a probe `off` beside the line every `step` gives a step profile; the nodes run
// through the nosings, stay horizontal on a landing up to one going before the next flight and
// are merged where the line is straight. Same result as lib50.sloped_nodes (checked against it on
// live stairs in private-tests/test_e50_fixtures.py).
inline SlopedLine SlopedNodesAlong (const std::vector<P2>& line, const std::vector<Tread>& treads, double off = 0.12, double step = 0.01)
{
    SlopedLine result;
    if (line.size () < 2) { result.error = "the line has fewer than 2 points"; return result; }
    const std::vector<double> S = CumulativeLength (line);
    const int n = static_cast<int> (S.back () / step) + 1;
    struct Sample { double s; bool hit; double z; };
    std::vector<Sample> best;
    int bestHits = -1;
    for (const double sgn : { 1.0, -1.0 }) {
        std::vector<Sample> prof;
        int hits = 0;
        for (int k = 0; k <= n; ++k) {
            const double s = std::min (k * step, S.back ());
            P2 p, u;
            PointAt (line, S, s, p, u);
            const P2 q { p.x - u.y * off * sgn, p.y + u.x * off * sgn };
            bool hit = false;
            double z = -1e30;
            for (const Tread& t : treads) {
                if (InsideConvex (t.hull, q)) { hit = true; z = std::max (z, t.top); }
            }
            prof.push_back ({ s, hit, z });
            if (hit) ++hits;
        }
        if (hits > bestHits) { bestHits = hits; best = prof; result.side = sgn; }
    }
    // intervals of equal height: [start, end, z]
    std::vector<std::array<double, 3>> I;
    for (const Sample& p : best) {
        if (!p.hit) continue;
        if (!I.empty () && std::fabs (I.back ()[2] - p.z) < 0.003 && p.s - I.back ()[1] < 0.05) I.back ()[1] = p.s;
        else I.push_back ({ p.s, p.s, p.z });
    }
    result.profileIntervals = static_cast<int> (I.size ());
    if (I.size () < 2) { result.error = "the step profile beside the line has fewer than 2 heights (no treads found)"; return result; }
    std::vector<double> jumps, lens;
    for (size_t k = 0; k + 1 < I.size (); ++k) {
        const double j = I[k + 1][2] - I[k][2];
        const double l = I[k + 1][0] - I[k][0];
        if (j > 0.05) jumps.push_back (j);
        if (l > 0.15 && l < 0.45) lens.push_back (l);
    }
    if (jumps.empty () || lens.empty ()) { result.error = "no regular steps found in the step profile"; return result; }
    const double rh = Median (jumps);
    const double going = Median (lens);
    const double slope = rh / going;
    result.riser = rh;
    result.going = going;
    std::vector<std::pair<double, double>> N;   // (s, z)
    for (size_t k = 0; k < I.size (); ++k) {
        const double a = I[k][0], b = I[k][1], z = I[k][2];
        const double sa = k == 0 ? a : (I[k - 1][1] + a) / 2.0;
        const bool last = k + 1 == I.size ();
        const double sbNext = last ? 0.0 : (b + I[k + 1][0]) / 2.0;
        const double L = (last ? b : sbNext) - sa;
        const bool landing = L > 1.5 * going;
        if (k == 0) {
            if (landing) N.push_back ({ sa, z });
            else N.push_back ({ sa, z + rh - ((last ? b : sbNext) - sa) * slope });
        } else {
            N.push_back ({ sa, z });
        }
        if (!last) {
            if (landing) N.push_back ({ sbNext - going, z });
        } else {
            if (landing) N.push_back ({ b, z });
            else N.push_back ({ b, z + (b - sa) * slope });
        }
    }
    std::sort (N.begin (), N.end ());
    std::vector<double> xp, fp;
    for (const auto& p : N) { xp.push_back (p.first); fp.push_back (p.second); }
    std::vector<long long> keys;
    for (const auto& p : N) keys.push_back (Key4 (p.first));
    for (double x : S) if (x >= N.front ().first - 1e-6 && x <= N.back ().first + 1e-6) keys.push_back (Key4 (x));
    std::sort (keys.begin (), keys.end ());
    keys.erase (std::unique (keys.begin (), keys.end ()), keys.end ());
    struct Node { double x, y, z, s; };
    std::vector<Node> nodes;
    for (long long key : keys) {
        const double s = static_cast<double> (key) / 1e4;
        P2 p, u;
        PointAt (line, S, s, p, u);
        nodes.push_back ({ p.x, p.y, Interp (s, xp, fp), s });
    }
    std::vector<long long> corners;
    for (double x : S) corners.push_back (Key4 (x));
    const auto isCorner = [&] (double s) { return std::find (corners.begin (), corners.end (), Key4 (s)) != corners.end (); };
    std::vector<Node> out { nodes.front () };
    for (size_t i = 1; i + 1 < nodes.size (); ++i) {
        const Node& a = out.back ();
        const Node& b = nodes[i];
        const Node& c = nodes[i + 1];
        if (isCorner (b.s)) { out.push_back (b); continue; }
        const double t = (b.s - a.s) / (c.s - a.s);
        const double zi = a.z + (c.z - a.z) * t;
        if (std::fabs (zi - b.z) > 0.002) out.push_back (b);
    }
    if (nodes.size () > 1) out.push_back (nodes.back ());
    std::vector<Node> fin { out.front () };
    for (size_t i = 1; i < out.size (); ++i) {
        if (out[i].s - fin.back ().s > 0.02) fin.push_back (out[i]);
        else if (isCorner (out[i].s)) fin.back () = out[i];
    }
    for (const Node& p : fin) result.nodes.push_back ({ p.x, p.y, p.z });
    return result;
}

// True when `asked` is `current` moved by one vector (within tol); dx / dy is that vector.
inline bool IsTranslation (const std::vector<P2>& current, const std::vector<P2>& asked, double tol, double& dx, double& dy)
{
    dx = dy = 0.0;
    if (current.size () != asked.size () || current.empty ()) return false;
    dx = asked[0].x - current[0].x;
    dy = asked[0].y - current[0].y;
    for (size_t i = 1; i < asked.size (); ++i) {
        if (std::hypot (asked[i].x - current[i].x - dx, asked[i].y - current[i].y - dy) > tol) return false;
    }
    return true;
}

} // namespace StairRailingGeometry
