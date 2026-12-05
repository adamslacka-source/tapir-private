// Runs StairRailingGeometry on live stair data (fixtures written by private-tests/test_e50_fixtures.py)
// and prints the result, so the Python test can compare it with the modeller's lib50 reference.
//
// Input (text):   CASE <name>  /  RISER <h>  /  LINE <n> + n lines "x y"  /  TREAD <m> + m lines "x y z"
//                 (one TREAD block per tread body)  /  END
// Output (text):  CASE <name>  /  GOING <going> <spread>  /  ERROR <text>  /  NODE x y z  ...  /  END

#define _CRT_SECURE_NO_WARNINGS
#include "../../archicad-addon/Sources/StairRailingGeometry.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace StairRailingGeometry;

int main (int argc, char** argv)
{
    if (argc < 2) { std::fprintf (stderr, "usage: run_sloped_nodes <input>\n"); return 2; }
    FILE* f = std::fopen (argv[1], "r");
    if (f == nullptr) { std::fprintf (stderr, "cannot open %s\n", argv[1]); return 2; }
    char word[64];
    std::string name;
    double riser = 0.0;
    std::vector<P2> line;
    std::vector<Tread> treads;
    while (std::fscanf (f, "%63s", word) == 1) {
        if (std::strcmp (word, "CASE") == 0) {
            char buffer[256];
            if (std::fscanf (f, "%255s", buffer) != 1) return 3;
            name = buffer; line.clear (); treads.clear (); riser = 0.0;
        } else if (std::strcmp (word, "RISER") == 0) {
            if (std::fscanf (f, "%lf", &riser) != 1) return 3;
        } else if (std::strcmp (word, "LINE") == 0) {
            int n = 0;
            if (std::fscanf (f, "%d", &n) != 1) return 3;
            for (int i = 0; i < n; ++i) { P2 p; if (std::fscanf (f, "%lf %lf", &p.x, &p.y) != 2) return 3; line.push_back (p); }
        } else if (std::strcmp (word, "TREAD") == 0) {
            int m = 0;
            if (std::fscanf (f, "%d", &m) != 1) return 3;
            std::vector<P3> v;
            for (int i = 0; i < m; ++i) { P3 p; if (std::fscanf (f, "%lf %lf %lf", &p.x, &p.y, &p.z) != 3) return 3; v.push_back (p); }
            Tread t = MakeTread (v);
            if (PolygonArea (t.hull) > 0.05) treads.push_back (t);
        } else if (std::strcmp (word, "END") == 0) {
            std::printf ("CASE %s\n", name.c_str ());
            double spread = 0.0;
            const double going = GoingFromTreads (treads, riser, spread);
            std::printf ("GOING %.6f %.4f\n", going, spread);
            if (line.size () >= 2) {
                const SlopedLine r = SlopedNodesAlong (line, treads);
                if (!r.error.empty ()) std::printf ("ERROR %s\n", r.error.c_str ());
                for (const P3& p : r.nodes) std::printf ("NODE %.6f %.6f %.6f\n", p.x, p.y, p.z);
                std::printf ("PROFILE %.6f %.6f %.0f\n", r.riser, r.going, r.side);
            }
            std::printf ("END\n");
        }
    }
    std::fclose (f);
    return 0;
}
