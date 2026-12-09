/**
 * assets.cpp - exposes the repo's model headers (include/models/) as esr.h
 * meshes. The models are stored as esr::Vertex3D, which has exactly the same
 * layout as the public esr_vertex_t ({position, color}), so the arrays are used
 * in place (from flash on the ESP32) without copying.
 */
#include "engine.h"

#include "models/car.h"

static_assert(sizeof(esr::Vertex3D) == sizeof(esr_vertex_t), "vertex layout mismatch");

static Mesh from_model(const esr::Mesh3D& m) {
    Mesh out;
    out.v = reinterpret_cast<const esr_vertex_t*>(m.vertices);
    out.vc = m.vertex_count;
    out.i = m.indices;
    out.ic = m.index_count;
    mesh_compute_bounds(out);
    return out;
}

// car.h is wound counter-clockwise (the default front face). Note that
// models/lowpoly_car.h is wound clockwise, so it is not used here. The
// 1264-triangle models/drone.h is too heavy for a game scene on the ESP32;
// drone.cpp builds a ~150 triangle quad-copter instead.
const Mesh ASSET_CAR = from_model(CAR_MESH);
