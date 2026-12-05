#pragma once

// Pure geometry of the stair / railing commands (no Archicad types), so it can be unit tested
// without Archicad: private-tests/cpp/test_stair_railing_geometry.cpp.
//
//  * MergeByPosition / RemoveStraight / InwardSign / Inset - the railing line of a stair side
//    (ComputeStairSideRailingLine, CreateRailings / ModifyRailings followStair).
//  * ExtendPolyline / IsTranslation - the baseline edits of ModifyStairs (extendBaseLine, the
//    in-place move of a translated baseline).

#include <algorithm>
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
