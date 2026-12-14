#pragma once
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
namespace tajs::assets {
void initialize_jolt();
struct CollisionShape {
    JPH::RefConst<JPH::Shape> shape;
};
}
