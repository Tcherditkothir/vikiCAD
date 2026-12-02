#include "pcb/Placement3d.h"

#include <cmath>

#include <BRepBuilderAPI_GTransform.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <gp_GTrsf.hxx>
#include <gp_Trsf.hxx>

// See pcb/Placement3d.h for what each composition means and how the bottom-side
// flip was measured. This file is the ONE definition of the arithmetic: LIB-5's
// FOOTPRINT3D and LIB-8's PCB3D both call it, so the body a footprint command
// writes and the body a board composition draws cannot drift apart.
namespace viki {
namespace pcb {

Placement3d compose(const Placement3d& a, const Placement3d& b)
{
    Placement3d r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            double sum = 0.0;
            for (int k = 0; k < 3; ++k)
                sum += a.l[i][k] * b.l[k][j];
            r.l[i][j] = sum;
        }
        double sum = a.t[i];
        for (int k = 0; k < 3; ++k)
            sum += a.l[i][k] * b.t[k];
        r.t[i] = sum;
    }
    return r;
}

Placement3d translation(double x, double y, double z)
{
    Placement3d m;
    m.t[0] = x;
    m.t[1] = y;
    m.t[2] = z;
    return m;
}

Placement3d scaling(double sx, double sy, double sz)
{
    Placement3d m;
    m.l[0][0] = sx;
    m.l[1][1] = sy;
    m.l[2][2] = sz;
    return m;
}

Placement3d rotationX(double deg)
{
    const double a = deg * M_PI / 180.0;
    const double c = std::cos(a);
    const double s = std::sin(a);
    Placement3d m;
    m.l[1][1] = c;
    m.l[1][2] = -s;
    m.l[2][1] = s;
    m.l[2][2] = c;
    return m;
}

Placement3d rotationY(double deg)
{
    const double a = deg * M_PI / 180.0;
    const double c = std::cos(a);
    const double s = std::sin(a);
    Placement3d m;
    m.l[0][0] = c;
    m.l[0][2] = s;
    m.l[2][0] = -s;
    m.l[2][2] = c;
    return m;
}

Placement3d rotationZ(double deg)
{
    const double a = deg * M_PI / 180.0;
    const double c = std::cos(a);
    const double s = std::sin(a);
    Placement3d m;
    m.l[0][0] = c;
    m.l[0][1] = -s;
    m.l[1][0] = s;
    m.l[1][1] = c;
    return m;
}

Placement3d modelPlacement(const FootprintModelRef& m)
{
    Placement3d r = rotationZ(m.rotateZ);
    r = compose(r, rotationY(m.rotateY));
    r = compose(r, rotationX(m.rotateX));
    r = compose(r, scaling(m.scaleX, m.scaleY, m.scaleZ));
    return compose(translation(m.offsetX, m.offsetY, m.offsetZ), r);
}

Placement3d componentPlacement(const Vec2d& origin, double rotationDeg, bool bottom)
{
    Placement3d r = compose(translation(origin.x, origin.y, 0.0), rotationZ(rotationDeg));
    if (bottom)
        r = compose(r, rotationX(180.0)); // turn the part over, onto the far side
    return r;
}

TopoDS_Shape transformed(const TopoDS_Shape& shape, const Placement3d& m)
{
    // Uniform scale (the common case) is a similarity, and gp_Trsf states it
    // exactly; a per-axis scale is not, and only gp_GTrsf can carry it.
    const double sx = std::sqrt(m.l[0][0] * m.l[0][0] + m.l[1][0] * m.l[1][0] + m.l[2][0] * m.l[2][0]);
    const double sy = std::sqrt(m.l[0][1] * m.l[0][1] + m.l[1][1] * m.l[1][1] + m.l[2][1] * m.l[2][1]);
    const double sz = std::sqrt(m.l[0][2] * m.l[0][2] + m.l[1][2] * m.l[1][2] + m.l[2][2] * m.l[2][2]);
    const bool uniform = std::abs(sx - sy) < 1e-12 && std::abs(sy - sz) < 1e-12;
    if (uniform) {
        gp_Trsf t;
        t.SetValues(m.l[0][0], m.l[0][1], m.l[0][2], m.t[0],
                    m.l[1][0], m.l[1][1], m.l[1][2], m.t[1],
                    m.l[2][0], m.l[2][1], m.l[2][2], m.t[2]);
        return BRepBuilderAPI_Transform(shape, t, Standard_True).Shape();
    }
    gp_GTrsf g;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j)
            g.SetValue(i + 1, j + 1, m.l[i][j]);
        g.SetValue(i + 1, 4, m.t[i]);
    }
    return BRepBuilderAPI_GTransform(shape, g, Standard_True).Shape();
}

} // namespace pcb
} // namespace viki
