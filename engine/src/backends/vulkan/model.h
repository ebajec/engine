#ifndef EV2_MODEL_H
#define EV2_MODEL_H

#include "ev2/core.h"

namespace ev2 {

struct Model
{
	std::vector<ModelDraw> draws;
	std::vector<ev2::DirLight> dir_lights;
	std::vector<ev2::LocalLight> loc_lights;

	std::vector<ev2::MeshID> meshes;
	std::vector<ev2::ImageID> images;
	std::vector<ev2::ImageAssetID> image_assets;
	std::vector<ev2::TextureID> textures;
	std::vector<ev2::MaterialID> materials;
	std::vector<ev2::TransformID> transforms;

	// Bounding radius about the model origin, after node transforms
	float radius = 1.f;
};

}
#endif //EV2_MODEL_H
