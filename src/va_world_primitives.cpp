// AI-created

#include "va_world.h"

#include <utility>

#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/collision_object3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/convex_polygon_shape3d.hpp>
#include <godot_cpp/classes/cylinder_shape3d.hpp>
#include <godot_cpp/classes/height_map_shape3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/shape3d.hpp>
#include <godot_cpp/classes/sphere_shape3d.hpp>
#include <godot_cpp/classes/visual_instance3d.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/world_boundary_shape3d.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "va_conversions.h"
#include "va_engine_util.h"
#include "va_mesh_bvh_cache.h"

// Port of VAWorldPrimitives.cs. CSG box/cylinder/sphere, CollisionShape3D box/sphere/capsule/cylinder/world-boundary/concave-polygon/convex-polygon/height-map, MeshInstance3D and CSGMesh3D are covered. CSGPolygon3D isn't raytraced yet.

namespace va_godot
{

bool VAWorld::resolve_material(Node *node, std::optional<VAMaterialType> own_material, VAMaterialType &material, bool &use_flat_transmission, PropagateMode &propagate_mode)
{
    // A node's own material always wins
    if (own_material)
    {
        material = *own_material;
    }

    propagate_mode = read_propagate_mode(node, propagate_mode);

    // Use this specific transmission override rather than the parent's
    if (node->has_meta(UseFlatTransmissionMetaKey()))
    {
        use_flat_transmission = node->get_meta(UseFlatTransmissionMetaKey());
    }

    // Ignore nodes without materials
    if (material == VAMaterialAir)
        return false;

    if (own_material)
        return true;

    bool is_collider = Object::cast_to<CollisionShape3D>(node) != nullptr;

    if (propagate_mode == PropagateMode::Colliders)
        return is_collider;
    if (propagate_mode == PropagateMode::Visuals)
        return !is_collider;
    return true;
}

bool VAWorld::passes_layer_masks(Node *node)
{
    if (VisualInstance3D *visual = Object::cast_to<VisualInstance3D>(node))
        return (visual->get_layer_mask() & render_layers) != 0;

    if (Object::cast_to<CollisionShape3D>(node))
    {
        if (CollisionObject3D *body = Object::cast_to<CollisionObject3D>(node->get_parent()))
            return (body->get_collision_layer() & collision_layers) != 0;
    }

    return true;
}

VAPrimitiveRef *VAWorld::attach_watcher(Node3D *node, void *primitive, VAPrimitiveKind kind, std::function<void()> update)
{
    TransformWatcher *watcher = memnew(TransformWatcher);
    watcher->set_on_transform_changed(update);
    node->add_child(watcher);

    VAPrimitiveRef *ref = memnew(VAPrimitiveRef);
    ref->primitive = primitive;
    ref->kind = kind;
    ref->watcher = watcher;
    return ref;
}

void VAWorld::create_primitive(CSGBox3D *csg_box, VAMaterialType material)
{
    if (csg_box->has_meta(PrimitiveMetaKey()))
    {
        return;
    }

    Vector3 scale;
    Transform3D transform = RemoveScale(csg_box->get_global_transform(), scale);

    VAPrismPrimitive *prim = vaPrismPrimitiveCreate();

    VAResult material_result = vaPrismPrimitiveSetMaterial(prim, material);
    if (material_result != VA_SUCCESS)
    {
        VA_ERROR(
            "VAWorld::create_primitive(CSGBox3D) failed to set material for '",
            csg_box->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
    }

    VAVector size = ToVAudio(csg_box->get_size() * scale);
    vaPrismPrimitiveSetSize(prim, size);
    VAMatrix mat = ToVAudio(transform);
    vaPrismPrimitiveSetTransform(prim, &mat);

    VAResult add_result = vaWorldAddPrimitive_(world, prim);
    if (add_result != VA_SUCCESS)
    {
        VA_ERROR(
            "VAWorld::create_primitive(CSGBox3D) failed to add '",
            csg_box->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
        vaPrismPrimitiveDestroy(prim);
        return;
    }

    VAPrimitiveRef *ref = attach_watcher(csg_box, prim, VAPrimitiveKind::Prism, [this, csg_box, prim]()
    {
        Vector3 updated_scale;
        Transform3D updated_transform = RemoveScale(csg_box->get_global_transform(), updated_scale);
        VAVector updated_size = ToVAudio(csg_box->get_size() * updated_scale);

        // TransformWatcher only fires on an actual transform change, so VA_UNCHANGED just means this setter's value happened to stay the same - not an error.
        VAResult size_result = vaPrismPrimitiveSetSize(prim, updated_size);
        if (size_result != VA_SUCCESS && size_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CSGBox3D) failed to update size for '",
                csg_box->get_name(), "' (VAResult=", VAResultToString(size_result), ")");
        }

        VAMatrix updated_mat = ToVAudio(updated_transform);
        VAResult transform_result = vaPrismPrimitiveSetTransform(prim, &updated_mat);
        if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CSGBox3D) failed to update transform for '",
                csg_box->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
        }
    });

    csg_box->set_meta(PrimitiveMetaKey(), ref);
}

void VAWorld::create_primitive(CSGCylinder3D *csg_cylinder, VAMaterialType material)
{
    if (csg_cylinder->has_meta(PrimitiveMetaKey()))
    {
        return;
    }

    if (csg_cylinder->is_cone())
    {
        // Godot's CsgCylinder3D cone is centered at origin (base at -Height/2, apex at +Height/2); VAudio's ConePrimitive has base at Y=0, apex at Y=height - offset down by Height/2 so the base aligns.
        Transform3D offset_transform = csg_cylinder->get_global_transform().translated_local(Vector3(0, -csg_cylinder->get_height() / 2, 0));

        VAConePrimitive *prim = vaConePrimitiveCreate();

        VAResult material_result = vaConePrimitiveSetMaterial(prim, material);
        if (material_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CSGCylinder3D cone) failed to set material for '",
                csg_cylinder->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
        }

        vaConePrimitiveSetRadius(prim, csg_cylinder->get_radius());
        vaConePrimitiveSetHeight(prim, csg_cylinder->get_height());
        VAMatrix mat = ToVAudio(offset_transform);
        vaConePrimitiveSetTransform(prim, &mat);

        VAResult add_result = vaWorldAddPrimitive_(world, prim);
        if (add_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CSGCylinder3D cone) failed to add '",
                csg_cylinder->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
            vaConePrimitiveDestroy(prim);
            return;
        }

        VAPrimitiveRef *ref = attach_watcher(csg_cylinder, prim, VAPrimitiveKind::Cone, [this, csg_cylinder, prim]()
        {
            Transform3D updated_offset = csg_cylinder->get_global_transform().translated_local(Vector3(0, -csg_cylinder->get_height() / 2, 0));

            // TransformWatcher only fires on an actual transform change, so VA_UNCHANGED just means this setter's value happened to stay the same - not an error.
            VAResult radius_result = vaConePrimitiveSetRadius(prim, csg_cylinder->get_radius());
            if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::create_primitive(CSGCylinder3D cone) failed to update radius for '",
                    csg_cylinder->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
            }

            VAResult height_result = vaConePrimitiveSetHeight(prim, csg_cylinder->get_height());
            if (height_result != VA_SUCCESS && height_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::create_primitive(CSGCylinder3D cone) failed to update height for '",
                    csg_cylinder->get_name(), "' (VAResult=", VAResultToString(height_result), ")");
            }

            VAMatrix updated_mat = ToVAudio(updated_offset);
            VAResult transform_result = vaConePrimitiveSetTransform(prim, &updated_mat);
            if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::create_primitive(CSGCylinder3D cone) failed to update transform for '",
                    csg_cylinder->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
            }
        });

        csg_cylinder->set_meta(PrimitiveMetaKey(), ref);
    }
    else
    {
        VACylinderPrimitive *prim = vaCylinderPrimitiveCreate();

        VAResult material_result = vaCylinderPrimitiveSetMaterial(prim, material);
        if (material_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CSGCylinder3D) failed to set material for '",
                csg_cylinder->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
        }

        vaCylinderPrimitiveSetRadius(prim, csg_cylinder->get_radius());
        vaCylinderPrimitiveSetLength(prim, csg_cylinder->get_height());
        VAMatrix mat = ToVAudio(csg_cylinder->get_global_transform());
        vaCylinderPrimitiveSetTransform(prim, &mat);

        VAResult add_result = vaWorldAddPrimitive_(world, prim);
        if (add_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CSGCylinder3D) failed to add '",
                csg_cylinder->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
            vaCylinderPrimitiveDestroy(prim);
            return;
        }

        VAPrimitiveRef *ref = attach_watcher(csg_cylinder, prim, VAPrimitiveKind::Cylinder, [this, csg_cylinder, prim]()
        {
            // TransformWatcher only fires on an actual transform change, so VA_UNCHANGED just means this setter's value happened to stay the same - not an error.
            VAResult radius_result = vaCylinderPrimitiveSetRadius(prim, csg_cylinder->get_radius());
            if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::create_primitive(CSGCylinder3D) failed to update radius for '",
                    csg_cylinder->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
            }

            VAResult length_result = vaCylinderPrimitiveSetLength(prim, csg_cylinder->get_height());
            if (length_result != VA_SUCCESS && length_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::create_primitive(CSGCylinder3D) failed to update length for '",
                    csg_cylinder->get_name(), "' (VAResult=", VAResultToString(length_result), ")");
            }

            VAMatrix updated_mat = ToVAudio(csg_cylinder->get_global_transform());
            VAResult transform_result = vaCylinderPrimitiveSetTransform(prim, &updated_mat);
            if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::create_primitive(CSGCylinder3D) failed to update transform for '",
                    csg_cylinder->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
            }
        });

        csg_cylinder->set_meta(PrimitiveMetaKey(), ref);
    }
}

void VAWorld::create_primitive(CSGSphere3D *csg_sphere, VAMaterialType material)
{
    if (csg_sphere->has_meta(PrimitiveMetaKey()))
    {
        return;
    }

    VASpherePrimitive *prim = vaSpherePrimitiveCreate();

    VAResult material_result = vaSpherePrimitiveSetMaterial(prim, material);
    if (material_result != VA_SUCCESS)
    {
        VA_ERROR(
            "VAWorld::create_primitive(CSGSphere3D) failed to set material for '",
            csg_sphere->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
    }

    vaSpherePrimitiveSetCenter(prim, ToVAudio(csg_sphere->get_global_transform().origin));
    vaSpherePrimitiveSetRadius(prim, csg_sphere->get_radius());

    VAResult add_result = vaWorldAddPrimitive_(world, prim);
    if (add_result != VA_SUCCESS)
    {
        VA_ERROR(
            "VAWorld::create_primitive(CSGSphere3D) failed to add '",
            csg_sphere->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
        vaSpherePrimitiveDestroy(prim);
        return;
    }

    VAPrimitiveRef *ref = attach_watcher(csg_sphere, prim, VAPrimitiveKind::Sphere, [this, csg_sphere, prim]()
    {
        // TransformWatcher only fires on an actual transform change, so VA_UNCHANGED just means this setter's value happened to stay the same - not an error.
        VAResult center_result = vaSpherePrimitiveSetCenter(prim, ToVAudio(csg_sphere->get_global_transform().origin));
        if (center_result != VA_SUCCESS && center_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CSGSphere3D) failed to update center for '",
                csg_sphere->get_name(), "' (VAResult=", VAResultToString(center_result), ")");
        }

        VAResult radius_result = vaSpherePrimitiveSetRadius(prim, csg_sphere->get_radius());
        if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CSGSphere3D) failed to update radius for '",
                csg_sphere->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
        }
    });

    csg_sphere->set_meta(PrimitiveMetaKey(), ref);
}

void VAWorld::create_primitive(CollisionShape3D *collision_shape, VAMaterialType material)
{
    if (collision_shape->has_meta(PrimitiveMetaKey()))
    {
        return;
    }

    Ref<Shape3D> shape = collision_shape->get_shape();
    if (shape.is_null())
    {
        return;
    }

    Transform3D global_transform = collision_shape->get_global_transform();
    Vector3 position = global_transform.origin;

    // get_global_transform() bakes in non-uniform scale inherited from parent Node3Ds, not just this shape's own local scale, so RemoveScale must drive radius/length and the scale-free orthonormalized_transform must go to Set*Transform - passing a non-uniformly-scaled basis there caused VA_INVALID_VALUE.
    Vector3 scale;
    Transform3D orthonormalized_transform = RemoveScale(global_transform, scale);

    void *prim = nullptr;
    VAPrimitiveKind kind;
    SharedMesh *shared_mesh = nullptr;

    if (Ref<BoxShape3D> box = shape; box.is_valid())
    {
        Vector3 box_scale;
        Transform3D box_transform = RemoveScale(global_transform, box_scale);

        VAPrismPrimitive *p = vaPrismPrimitiveCreate();

        VAResult material_result = vaPrismPrimitiveSetMaterial(p, material);
        if (material_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D box) failed to set material for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
        }

        VAVector size = ToVAudio(box->get_size() * box_scale);
        VAResult size_result = vaPrismPrimitiveSetSize(p, size);
        if (size_result != VA_SUCCESS && size_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D box) failed to set size for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(size_result), ")");
        }

        VAMatrix mat = ToVAudio(box_transform);
        VAResult transform_result = vaPrismPrimitiveSetTransform(p, &mat);
        if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D box) failed to set transform for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
        }

        VAResult add_result = vaWorldAddPrimitive_(world, p);
        if (add_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D box) failed to add '",
                collision_shape->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
            vaPrismPrimitiveDestroy(p);
            return;
        }

        prim = p;
        kind = VAPrimitiveKind::Prism;
    }
    else if (Ref<SphereShape3D> sphere = shape; sphere.is_valid())
    {
        VASpherePrimitive *p = vaSpherePrimitiveCreate();

        VAResult material_result = vaSpherePrimitiveSetMaterial(p, material);
        if (material_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D sphere) failed to set material for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
        }

        VAResult center_result = vaSpherePrimitiveSetCenter(p, ToVAudio(position));
        if (center_result != VA_SUCCESS && center_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D sphere) failed to set center for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(center_result), ")");
        }

        VAResult radius_result = vaSpherePrimitiveSetRadius(p, sphere->get_radius() * scale.x);
        if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D sphere) failed to set radius for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
        }

        VAResult add_result = vaWorldAddPrimitive_(world, p);
        if (add_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D sphere) failed to add '",
                collision_shape->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
            vaSpherePrimitiveDestroy(p);
            return;
        }

        prim = p;
        kind = VAPrimitiveKind::Sphere;
    }
    else if (Ref<CapsuleShape3D> capsule = shape; capsule.is_valid())
    {
        // Godot's CapsuleShape3D height includes the hemispherical caps; vaudio's CapsulePrimitive length is the cylinder portion only, so cylinder length = total height - 2 * radius.
        float cylinder_length = capsule->get_height() - 2 * capsule->get_radius();
        if (cylinder_length < 0)
        {
            cylinder_length = 0;
        }

        VACapsulePrimitive *p = vaCapsulePrimitiveCreate();

        VAResult material_result = vaCapsulePrimitiveSetMaterial(p, material);
        if (material_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D capsule) failed to set material for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
        }

        VAResult radius_result = vaCapsulePrimitiveSetRadius(p, capsule->get_radius() * scale.x);
        if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D capsule) failed to set radius for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
        }

        VAResult length_result = vaCapsulePrimitiveSetLength(p, cylinder_length * scale.y);
        if (length_result != VA_SUCCESS && length_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D capsule) failed to set length for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(length_result), ")");
        }

        VAMatrix mat = ToVAudio(orthonormalized_transform);
        VAResult transform_result = vaCapsulePrimitiveSetTransform(p, &mat);
        if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D capsule) failed to set transform for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
        }

        VAResult add_result = vaWorldAddPrimitive_(world, p);
        if (add_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D capsule) failed to add '",
                collision_shape->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
            vaCapsulePrimitiveDestroy(p);
            return;
        }

        prim = p;
        kind = VAPrimitiveKind::Capsule;
    }
    else if (Ref<CylinderShape3D> cylinder = shape; cylinder.is_valid())
    {
        VACylinderPrimitive *p = vaCylinderPrimitiveCreate();

        VAResult material_result = vaCylinderPrimitiveSetMaterial(p, material);
        if (material_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D cylinder) failed to set material for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
        }

        VAResult radius_result = vaCylinderPrimitiveSetRadius(p, cylinder->get_radius() * scale.x);
        if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D cylinder) failed to set radius for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
        }

        VAResult length_result = vaCylinderPrimitiveSetLength(p, cylinder->get_height() * scale.y);
        if (length_result != VA_SUCCESS && length_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D cylinder) failed to set length for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(length_result), ")");
        }

        VAMatrix mat = ToVAudio(orthonormalized_transform);
        VAResult transform_result = vaCylinderPrimitiveSetTransform(p, &mat);
        if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D cylinder) failed to set transform for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
        }

        VAResult add_result = vaWorldAddPrimitive_(world, p);
        if (add_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D cylinder) failed to add '",
                collision_shape->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
            vaCylinderPrimitiveDestroy(p);
            return;
        }

        prim = p;
        kind = VAPrimitiveKind::Cylinder;
    }
    else if (Ref<WorldBoundaryShape3D> world_boundary = shape; world_boundary.is_valid())
    {
        // WorldBoundaryShape3D represents an infinite plane - approximate with a large finite plane sized to the raytracing world.
        Plane plane = world_boundary->get_plane();
        Vector3 normal = plane.normal;

        // vaudio.PlanePrimitive lies in the XZ plane at Y=0 in local space with Y-up as the normal, so basis_y must be the plane normal.
        Vector3 basis_y = normal;
        Vector3 basis_x = basis_y.cross(Vector3(0, 0, -1)).normalized();

        if (basis_x.length_squared() < 0.001f)
        {
            basis_x = basis_y.cross(Vector3(1, 0, 0)).normalized();
        }

        Vector3 basis_z = basis_x.cross(basis_y).normalized();

        // The plane position is: point on plane (normal * D) + the collision shape's global position.
        Vector3 plane_position = normal * plane.d + global_transform.origin;

        Basis plane_basis;
        plane_basis.set_column(0, basis_x);
        plane_basis.set_column(1, basis_y);
        plane_basis.set_column(2, basis_z);

        Transform3D plane_transform(plane_basis, plane_position);

        VAVector world_size = vaWorldGetSize(world);
        float world_magnitude = Vector3(world_size.x, world_size.y, world_size.z).length();

        VAPlanePrimitive *p = vaPlanePrimitiveCreate();

        VAResult material_result = vaPlanePrimitiveSetMaterial(p, material);
        if (material_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D world boundary) failed to set material for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(material_result), ")");
        }

        // Use the max world size to ensure the plane covers the raytracing scene, *2 in case the plane is positioned in the corner of the world.
        VAResult width_result = vaPlanePrimitiveSetWidth(p, world_magnitude * 2);
        if (width_result != VA_SUCCESS && width_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D world boundary) failed to set width for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(width_result), ")");
        }

        VAResult height_result = vaPlanePrimitiveSetHeight(p, world_magnitude * 2);
        if (height_result != VA_SUCCESS && height_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D world boundary) failed to set height for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(height_result), ")");
        }

        VAMatrix mat = ToVAudio(plane_transform);
        VAResult transform_result = vaPlanePrimitiveSetTransform(p, &mat);
        if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D world boundary) failed to set transform for '",
                collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
        }

        VAResult add_result = vaWorldAddPrimitive_(world, p);
        if (add_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_primitive(CollisionShape3D world boundary) failed to add '",
                collision_shape->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
            vaPlanePrimitiveDestroy(p);
            return;
        }

        prim = p;
        kind = VAPrimitiveKind::Plane;
    }
    else if (TriangleReader reader = get_triangle_reader(collision_shape); reader.read)
    {
        prim = add_shape_mesh_primitive(collision_shape, reader, material, ToVAudio(global_transform), shared_mesh);

        if (!prim)
            return;

        kind = VAPrimitiveKind::Mesh;
    }
    else
    {
        return;
    }

    VAPrimitiveRef *ref = memnew(VAPrimitiveRef);
    ref->primitive = prim;
    ref->kind = kind;
    ref->shared_geometry = shared_mesh;

    TransformWatcher *watcher = memnew(TransformWatcher);
    watcher->set_on_transform_changed([this, collision_shape, ref]()
    {
        update_collision_shape_primitive(collision_shape, ref);
    });
    collision_shape->add_child(watcher);
    ref->watcher = watcher;

    // Editing the shape resource (size, radius, points etc) doesn't move the node, so the watcher won't see it
    ref->shape_resource = shape;
    ref->on_shape_changed = [this, collision_shape]()
    {
        on_collision_shape_changed(collision_shape);
    };
    ref->shape_callable = callable_mp(ref, &VAPrimitiveRef::shape_changed);
    shape->connect("changed", ref->shape_callable);

    collision_shape->set_meta(PrimitiveMetaKey(), ref);
}

void VAWorld::on_collision_shape_changed(CollisionShape3D *collision_shape)
{
    if (!collision_shape || !collision_shape->has_meta(PrimitiveMetaKey()))
        return;

    // Held locally so the ref outlives remove_primitive clearing the meta below
    Ref<VAPrimitiveRef> ref = collision_shape->get_meta(PrimitiveMetaKey());
    if (ref.is_null())
        return;

    // Mesh triangles are baked into the shared mesh when it's created, so recreate it from scratch. Every node using this shape gets the changed signal, the first one invalidates the stale shared mesh and the rest pick up its replacement
    if (ref->kind == VAPrimitiveKind::Mesh)
    {
        VAMaterialType material = vaMeshPrimitiveGetMaterial((VAMeshPrimitive *)ref->primitive);
        invalidate_edited_mesh((SharedMesh *)ref->shared_geometry);
        remove_primitive(collision_shape, false);
        create_primitive(collision_shape, material);
    }
    else
        update_collision_shape_primitive(collision_shape, ref.ptr());
}

VAWorld::TriangleReader VAWorld::get_triangle_reader(Node *node)
{
    TriangleReader reader;

    if (MeshInstance3D *mesh_instance = Object::cast_to<MeshInstance3D>(node))
        reader.resource = mesh_instance->get_mesh();
    else if (CSGMesh3D *csg_mesh = Object::cast_to<CSGMesh3D>(node))
        reader.resource = csg_mesh->get_mesh();
    else if (CollisionShape3D *collision_shape = Object::cast_to<CollisionShape3D>(node))
        reader.resource = collision_shape->get_shape();

    if (Ref<Mesh> mesh = reader.resource; mesh.is_valid())
    {
        reader.read = [mesh](VAVector &min, VAVector &max)
        {
            return ConvertMeshToVAudio(mesh, min, max);
        };
    }
    else if (Ref<ConcavePolygonShape3D> concave_polygon = reader.resource; concave_polygon.is_valid())
    {
        reader.read = [concave_polygon](VAVector &min, VAVector &max)
        {
            return ConvertConcavePolygonToVAudio(concave_polygon, min, max);
        };
        reader.empty_reason = "it has no faces";
    }
    else if (Ref<ConvexPolygonShape3D> convex_polygon = reader.resource; convex_polygon.is_valid())
    {
        // The debug mesh has a lines surface (skipped) and a triangle surface of the hull Godot computed
        reader.read = [convex_polygon](VAVector &min, VAVector &max)
        {
            Ref<ArrayMesh> debug_mesh = convex_polygon->get_debug_mesh();
            return debug_mesh.is_valid() ? ConvertMeshToVAudio(debug_mesh, min, max) : std::vector<VAVector>();
        };
        reader.empty_reason = "Godot returned no hull triangles for it";
    }
    else if (Ref<HeightMapShape3D> height_map = reader.resource; height_map.is_valid())
    {
        reader.read = [height_map](VAVector &min, VAVector &max)
        {
            return ConvertHeightMapToVAudio(height_map, min, max);
        };
        reader.empty_reason = "its dimensions are less than 2x2";
    }

    return reader;
}

void VAWorld::create_mesh_node_primitive(Node3D *mesh_node, VAMaterialType material, bool use_flat_transmission)
{
    if (mesh_node->has_meta(PrimitiveMetaKey()))
        return;

    TriangleReader reader = get_triangle_reader(mesh_node);
    if (!reader.read)
    {
        VA_WARN(mesh_node->get_class(), " ", mesh_node->get_name(), " will not affect raytracing as it has no mesh");
        return;
    }

    VAMatrix mat = ToVAudio(mesh_node->get_global_transform());

    SharedMesh *shared_mesh = nullptr;
    VAMeshPrimitive *prim = create_shared_mesh_primitive(reader, material, mat, mesh_node, shared_mesh);

    if (!prim)
        return;

    VAResult permeation_result = vaMeshPrimitiveSetUseFlatTransmission(prim, use_flat_transmission);
    if (permeation_result != VA_SUCCESS && permeation_result != VA_UNCHANGED)
        VA_ERROR_RESULT(permeation_result, "Failed to set flat transmission for ", mesh_node->get_class(), " ", mesh_node->get_name(), ".");

    if (!add_shared_mesh_primitive(prim, shared_mesh, mesh_node, mesh_node->get_class()))
        return;

    VAPrimitiveRef *ref = attach_watcher(mesh_node, prim, VAPrimitiveKind::Mesh, [mesh_node, prim]()
    {
        VAMatrix updated_mat = ToVAudio(mesh_node->get_global_transform());

        // TransformWatcher only fires on an actual transform change, so VA_UNCHANGED is not expected here, but isn't an error either.
        VAResult transform_result = vaMeshPrimitiveSetTransform(prim, &updated_mat);
        if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
            VA_ERROR_RESULT(transform_result, "Failed to update the transform of ", mesh_node->get_class(), " ", mesh_node->get_name(), ".");
    });

    ref->shared_geometry = shared_mesh;

    // Editing the mesh resource (e.g. a BoxMesh's size) doesn't move the node, so the watcher won't see it
    ref->shape_resource = reader.resource;
    ref->on_shape_changed = [this, mesh_node, material, use_flat_transmission]()
    {
        on_node_mesh_changed(mesh_node, material, use_flat_transmission);
    };
    ref->shape_callable = callable_mp(ref, &VAPrimitiveRef::shape_changed);
    reader.resource->connect("changed", ref->shape_callable);

    mesh_node->set_meta(PrimitiveMetaKey(), ref);
}

// Like on_collision_shape_changed for a mesh: the triangles are baked into the shared mesh, so recreate it from scratch
void VAWorld::on_node_mesh_changed(Node3D *mesh_node, VAMaterialType material, bool use_flat_transmission)
{
    if (!mesh_node || !mesh_node->has_meta(PrimitiveMetaKey()))
        return;

    // Held locally so the ref outlives remove_primitive clearing the meta below
    Ref<VAPrimitiveRef> ref = mesh_node->get_meta(PrimitiveMetaKey());
    if (ref.is_null())
        return;

    invalidate_edited_mesh((SharedMesh *)ref->shared_geometry);
    remove_primitive(mesh_node, false);
    create_mesh_node_primitive(mesh_node, material, use_flat_transmission);
}

VAMeshPrimitive *VAWorld::create_shared_mesh_primitive(const TriangleReader &reader, VAMaterialType material, const VAMatrix &transform, Node *node, SharedMesh *&out_shared_mesh)
{
    out_shared_mesh = nullptr;

    const Ref<Resource> &resource = reader.resource;
    SharedMesh *shared_mesh;
    auto it = shared_meshes.find(resource->get_instance_id());

    if (it != shared_meshes.end())
    {
        shared_mesh = it->second;
    }
    else
    {
        VAVector min, max;
        std::vector<VAVector> triangles = reader.read(min, max);

        if (triangles.empty())
        {
            if (reader.empty_reason)
                VA_WARN(resource->get_class(), " ", node->get_name(), " will not affect raytracing as ", reader.empty_reason);

            return nullptr;
        }

        ::VAMesh *mesh = nullptr;
        VAResult mesh_result = vaMeshCreate(triangles.data(), (int)triangles.size(), min, max, &mesh);
        if (mesh_result != VA_SUCCESS)
        {
            VA_ERROR(
                "VAWorld::create_shared_mesh_primitive failed to create the mesh for '",
                node->get_name(), "' (VAResult=", VAResultToString(mesh_result), ")");
            return nullptr;
        }

        shared_mesh = new SharedMesh{ mesh, resource, 0 };
        shared_meshes[resource->get_instance_id()] = shared_mesh;

        if (edited_meshes.count(resource->get_instance_id()) == 0)
            mesh_bvh_cache::apply(resource, mesh, std::move(triangles));
    }

    // Counted before creating the primitive, so release_shared_mesh cleans up a mesh that was created above if this fails
    shared_mesh->reference_count++;

    VAMeshPrimitive *prim = nullptr;
    VAResult create_result = vaMeshPrimitiveCreateFromMesh(material, shared_mesh->mesh, &transform, &prim);
    if (create_result != VA_SUCCESS)
    {
        VA_ERROR(
            "VAWorld::create_shared_mesh_primitive failed to create the mesh primitive for '",
            node->get_name(), "' (VAResult=", VAResultToString(create_result), ")");
        release_shared_mesh(shared_mesh);
        return nullptr;
    }

    out_shared_mesh = shared_mesh;
    return prim;
}

bool VAWorld::add_shared_mesh_primitive(VAMeshPrimitive *prim, SharedMesh *shared_mesh, Node *node, const String &context)
{
    VAResult add_result = vaWorldAddPrimitive_(world, prim);
    if (add_result == VA_SUCCESS)
        return true;

    VA_ERROR(
        "VAWorld::create_primitive(", context, ") failed to add '",
        node->get_name(), "' to the world (VAResult=", VAResultToString(add_result), ")");
    vaMeshPrimitiveDestroy(prim);
    release_shared_mesh(shared_mesh);
    return false;
}

VAMeshPrimitive *VAWorld::add_shape_mesh_primitive(CollisionShape3D *collision_shape, const TriangleReader &reader, VAMaterialType material, const VAMatrix &transform, SharedMesh *&out_shared_mesh)
{
    VAMeshPrimitive *prim = create_shared_mesh_primitive(reader, material, transform, collision_shape, out_shared_mesh);

    if (!prim)
        return nullptr;

    if (!add_shared_mesh_primitive(prim, out_shared_mesh, collision_shape, String("CollisionShape3D ") + reader.resource->get_class()))
        return nullptr;

    return prim;
}

void VAWorld::release_shared_mesh(SharedMesh *shared_mesh)
{
    if (!shared_mesh || --shared_mesh->reference_count > 0)
        return;

    invalidate_shared_mesh(shared_mesh);

    // The SDK frees it once the world's raytracing threads have finished with it
    VAResult destroy_result = vaMeshDestroy(shared_mesh->mesh);
    if (destroy_result != VA_SUCCESS)
        VA_ERROR("VAWorld::release_shared_mesh failed to destroy a mesh (VAResult=", VAResultToString(destroy_result), ")");

    delete shared_mesh;
}

void VAWorld::invalidate_edited_mesh(SharedMesh *shared_mesh)
{
    if (!shared_mesh)
        return;

    edited_meshes.insert(shared_mesh->resource->get_instance_id());
    invalidate_shared_mesh(shared_mesh);
}

void VAWorld::invalidate_shared_mesh(SharedMesh *shared_mesh)
{
    if (!shared_mesh)
        return;

    // Only erase it if it's still the current entry, since an earlier invalidation may have already replaced it
    auto it = shared_meshes.find(shared_mesh->resource->get_instance_id());

    if (it != shared_meshes.end() && it->second == shared_mesh)
        shared_meshes.erase(it);
}

void VAWorld::update_collision_shape_primitive(CollisionShape3D *collision_shape, VAPrimitiveRef *ref)
{
    Transform3D global_transform = collision_shape->get_global_transform();

    // Same as create_primitive(CollisionShape3D): scale must be read off the global transform's basis (which bakes in inherited parent scale), and orthonormalized_transform is what's safe to pass to Set*Transform.
    Vector3 scale;
    Transform3D orthonormalized_transform = RemoveScale(global_transform, scale);
    Ref<Shape3D> shape = collision_shape->get_shape();

    switch (ref->kind)
    {
        case VAPrimitiveKind::Sphere:
        {
            VASpherePrimitive *p = (VASpherePrimitive *)ref->primitive;
            Ref<SphereShape3D> sphere = shape;

            // TransformWatcher only fires on an actual transform change, so VA_UNCHANGED just means this setter's value happened to stay the same - not an error.
            VAResult center_result = vaSpherePrimitiveSetCenter(p, ToVAudio(global_transform.origin));
            if (center_result != VA_SUCCESS && center_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(sphere) failed to update center for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(center_result), ")");
            }

            VAResult radius_result = vaSpherePrimitiveSetRadius(p, sphere->get_radius() * scale.x);
            if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(sphere) failed to update radius for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
            }
            break;
        }
        case VAPrimitiveKind::Prism:
        {
            VAPrismPrimitive *p = (VAPrismPrimitive *)ref->primitive;
            Ref<BoxShape3D> box = shape;
            Vector3 box_scale;
            Transform3D box_transform = RemoveScale(global_transform, box_scale);
            VAVector size = ToVAudio(box->get_size() * box_scale);

            VAResult size_result = vaPrismPrimitiveSetSize(p, size);
            if (size_result != VA_SUCCESS && size_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(box) failed to update size for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(size_result), ")");
            }

            VAMatrix mat = ToVAudio(box_transform);
            VAResult transform_result = vaPrismPrimitiveSetTransform(p, &mat);
            if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(box) failed to update transform for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
            }
            break;
        }
        case VAPrimitiveKind::Capsule:
        {
            VACapsulePrimitive *p = (VACapsulePrimitive *)ref->primitive;
            Ref<CapsuleShape3D> capsule = shape;
            float cylinder_length = capsule->get_height() - 2 * capsule->get_radius();
            if (cylinder_length < 0)
            {
                cylinder_length = 0;
            }

            VAResult radius_result = vaCapsulePrimitiveSetRadius(p, capsule->get_radius() * scale.x);
            if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(capsule) failed to update radius for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
            }

            VAResult length_result = vaCapsulePrimitiveSetLength(p, cylinder_length * scale.y);
            if (length_result != VA_SUCCESS && length_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(capsule) failed to update length for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(length_result), ")");
            }

            VAMatrix mat = ToVAudio(orthonormalized_transform);
            VAResult transform_result = vaCapsulePrimitiveSetTransform(p, &mat);
            if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(capsule) failed to update transform for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
            }
            break;
        }
        case VAPrimitiveKind::Cylinder:
        {
            VACylinderPrimitive *p = (VACylinderPrimitive *)ref->primitive;
            Ref<CylinderShape3D> cylinder = shape;

            VAResult radius_result = vaCylinderPrimitiveSetRadius(p, cylinder->get_radius() * scale.x);
            if (radius_result != VA_SUCCESS && radius_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(cylinder) failed to update radius for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(radius_result), ")");
            }

            VAResult length_result = vaCylinderPrimitiveSetLength(p, cylinder->get_height() * scale.y);
            if (length_result != VA_SUCCESS && length_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(cylinder) failed to update length for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(length_result), ")");
            }

            VAMatrix mat = ToVAudio(orthonormalized_transform);
            VAResult transform_result = vaCylinderPrimitiveSetTransform(p, &mat);
            if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(cylinder) failed to update transform for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
            }
            break;
        }
        case VAPrimitiveKind::Plane:
        {
            VAPlanePrimitive *p = (VAPlanePrimitive *)ref->primitive;
            Ref<WorldBoundaryShape3D> world_boundary = shape;
            Plane plane = world_boundary->get_plane();
            Vector3 normal = plane.normal;

            Vector3 basis_y = normal;
            Vector3 basis_x = basis_y.cross(Vector3(0, 0, -1)).normalized();
            if (basis_x.length_squared() < 0.001f)
            {
                basis_x = basis_y.cross(Vector3(1, 0, 0)).normalized();
            }
            Vector3 basis_z = basis_x.cross(basis_y).normalized();

            Vector3 plane_position = normal * plane.d + global_transform.origin;

            Basis plane_basis;
            plane_basis.set_column(0, basis_x);
            plane_basis.set_column(1, basis_y);
            plane_basis.set_column(2, basis_z);

            Transform3D plane_transform(plane_basis, plane_position);
            VAMatrix mat = ToVAudio(plane_transform);
            VAResult transform_result = vaPlanePrimitiveSetTransform(p, &mat);
            if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(plane) failed to update transform for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
            }
            break;
        }
        case VAPrimitiveKind::Mesh:
        {
            VAMeshPrimitive *p = (VAMeshPrimitive *)ref->primitive;
            VAMatrix mat = ToVAudio(global_transform);

            VAResult transform_result = vaMeshPrimitiveSetTransform(p, &mat);
            if (transform_result != VA_SUCCESS && transform_result != VA_UNCHANGED)
            {
                VA_ERROR(
                    "VAWorld::update_collision_shape_primitive(mesh) failed to update transform for '",
                    collision_shape->get_name(), "' (VAResult=", VAResultToString(transform_result), ")");
            }
            break;
        }
        default:
            break;
    }
}

void VAWorld::add_primitive(Node *node, VAMaterialType material, bool use_flat_transmission, PropagateMode propagateMode, bool recursive)
{
    std::optional<VAMaterialType> own_material;

    if (node->has_meta(MaterialMetaKey()))
    {
        own_material = get_material(node);
    }

    // The cascade into children still uses the material when it doesn't apply to this node - a filtered-out mesh can still have a collider descendant that should receive it
    if (resolve_material(node, own_material, material, use_flat_transmission, propagateMode) && (own_material || passes_layer_masks(node)))
    {
        if (CSGBox3D *csg_box = Object::cast_to<CSGBox3D>(node))
            create_primitive(csg_box, material);
        else if (CSGCylinder3D *csg_cylinder = Object::cast_to<CSGCylinder3D>(node))
            create_primitive(csg_cylinder, material);
        else if (CSGSphere3D *csg_sphere = Object::cast_to<CSGSphere3D>(node))
            create_primitive(csg_sphere, material);
        else if (CollisionShape3D *collision_shape = Object::cast_to<CollisionShape3D>(node))
        {
            // Godot has no signal for this changing, so toggling it at runtime needs a sync_primitive call
            if (!collision_shape->is_disabled())
                create_primitive(collision_shape, material);
        }
        else if (MeshInstance3D *mesh_instance = Object::cast_to<MeshInstance3D>(node))
            create_mesh_node_primitive(mesh_instance, material, use_flat_transmission);
        else if (CSGMesh3D *csg_mesh = Object::cast_to<CSGMesh3D>(node))
            create_mesh_node_primitive(csg_mesh, material, false); // Flat transmission metadata only applies to MeshInstance3D
    }

    if (recursive)
    {
        TypedArray<Node> children = node->get_children();
        for (int i = 0; i < children.size(); i++)
        {
            add_primitive(Object::cast_to<Node>(children[i]), material, use_flat_transmission, propagateMode, true);
        }
    }
}

void VAWorld::remove_primitive(Node *node, bool recursive)
{
    if (node->has_meta(PrimitiveMetaKey()))
    {
        Ref<VAPrimitiveRef> ref = node->get_meta(PrimitiveMetaKey());

        if (ref.is_valid())
        {
            if (ref->watcher)
            {
                // queue_free() only deletes the watcher at the end of the frame, and the node may still move before then (e.g. rebuild_primitives), so stop it calling into the primitive destroyed below
                ref->watcher->set_on_transform_changed(nullptr);
                ref->watcher->queue_free();
                ref->watcher = nullptr;
            }

            if (ref->shape_resource.is_valid() && ref->shape_resource->is_connected("changed", ref->shape_callable))
                ref->shape_resource->disconnect("changed", ref->shape_callable);

            // vaWorldRemovePrimitive_ failing with VA_NOT_ADDED_TO_WORLD means our bookkeeping disagrees with the SDK about this primitive's membership - still proceed to Destroy so we don't leak it, but surface the mismatch.
            switch (ref->kind)
            {
                case VAPrimitiveKind::Prism:
                {
                    VAResult remove_result = vaWorldRemovePrimitive_(world, ref->primitive);
                    if (remove_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(prism) failed to remove '",
                            node->get_name(), "' from the world (VAResult=", VAResultToString(remove_result), ")");
                    }

                    VAResult destroy_result = vaPrismPrimitiveDestroy((VAPrismPrimitive *)ref->primitive);
                    if (destroy_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(prism) failed to destroy '",
                            node->get_name(), "' (VAResult=", VAResultToString(destroy_result), ")");
                    }
                    break;
                }
                case VAPrimitiveKind::Cylinder:
                {
                    VAResult remove_result = vaWorldRemovePrimitive_(world, ref->primitive);
                    if (remove_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(cylinder) failed to remove '",
                            node->get_name(), "' from the world (VAResult=", VAResultToString(remove_result), ")");
                    }

                    VAResult destroy_result = vaCylinderPrimitiveDestroy((VACylinderPrimitive *)ref->primitive);
                    if (destroy_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(cylinder) failed to destroy '",
                            node->get_name(), "' (VAResult=", VAResultToString(destroy_result), ")");
                    }
                    break;
                }
                case VAPrimitiveKind::Cone:
                {
                    VAResult remove_result = vaWorldRemovePrimitive_(world, ref->primitive);
                    if (remove_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(cone) failed to remove '",
                            node->get_name(), "' from the world (VAResult=", VAResultToString(remove_result), ")");
                    }

                    VAResult destroy_result = vaConePrimitiveDestroy((VAConePrimitive *)ref->primitive);
                    if (destroy_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(cone) failed to destroy '",
                            node->get_name(), "' (VAResult=", VAResultToString(destroy_result), ")");
                    }
                    break;
                }
                case VAPrimitiveKind::Sphere:
                {
                    VAResult remove_result = vaWorldRemovePrimitive_(world, ref->primitive);
                    if (remove_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(sphere) failed to remove '",
                            node->get_name(), "' from the world (VAResult=", VAResultToString(remove_result), ")");
                    }

                    VAResult destroy_result = vaSpherePrimitiveDestroy((VASpherePrimitive *)ref->primitive);
                    if (destroy_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(sphere) failed to destroy '",
                            node->get_name(), "' (VAResult=", VAResultToString(destroy_result), ")");
                    }
                    break;
                }
                case VAPrimitiveKind::Capsule:
                {
                    VAResult remove_result = vaWorldRemovePrimitive_(world, ref->primitive);
                    if (remove_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(capsule) failed to remove '",
                            node->get_name(), "' from the world (VAResult=", VAResultToString(remove_result), ")");
                    }

                    VAResult destroy_result = vaCapsulePrimitiveDestroy((VACapsulePrimitive *)ref->primitive);
                    if (destroy_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(capsule) failed to destroy '",
                            node->get_name(), "' (VAResult=", VAResultToString(destroy_result), ")");
                    }
                    break;
                }
                case VAPrimitiveKind::Plane:
                {
                    VAResult remove_result = vaWorldRemovePrimitive_(world, ref->primitive);
                    if (remove_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(plane) failed to remove '",
                            node->get_name(), "' from the world (VAResult=", VAResultToString(remove_result), ")");
                    }

                    VAResult destroy_result = vaPlanePrimitiveDestroy((VAPlanePrimitive *)ref->primitive);
                    if (destroy_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(plane) failed to destroy '",
                            node->get_name(), "' (VAResult=", VAResultToString(destroy_result), ")");
                    }
                    break;
                }
                case VAPrimitiveKind::Mesh:
                {
                    VAResult remove_result = vaWorldRemovePrimitive_(world, ref->primitive);
                    if (remove_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(mesh) failed to remove '",
                            node->get_name(), "' from the world (VAResult=", VAResultToString(remove_result), ")");
                    }

                    VAResult destroy_result = vaMeshPrimitiveDestroy((VAMeshPrimitive *)ref->primitive);
                    if (destroy_result != VA_SUCCESS)
                    {
                        VA_ERROR(
                            "VAWorld::remove_primitive(mesh) failed to destroy '",
                            node->get_name(), "' (VAResult=", VAResultToString(destroy_result), ")");
                    }

                    // Must come after the primitive is destroyed, as vaMeshDestroy fails while a primitive still uses the mesh
                    release_shared_mesh((SharedMesh *)ref->shared_geometry);
                    ref->shared_geometry = nullptr;
                    break;
                }
            }
        }

        node->remove_meta(PrimitiveMetaKey());
    }

    if (recursive)
    {
        TypedArray<Node> children = node->get_children();
        for (int i = 0; i < children.size(); i++)
        {
            remove_primitive(Object::cast_to<Node>(children[i]), true);
        }
    }
}

} // namespace va_godot
