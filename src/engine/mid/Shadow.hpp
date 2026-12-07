#pragma once

namespace gck {

// Extension for Object3D controlling shadow map casting and shadow receiving.
struct Shadow {
    bool cast = true;
    bool receive = true;
    float bias = 0.0008f;
    float normalBias = 0.02f;
    float strength = 0.85f;
};

} // namespace gck
