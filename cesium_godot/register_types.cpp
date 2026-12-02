#include "register_types.h"

#include "Models/Cesium3DTile.h"
#include "Models/CesiumGDTileset.h"
#include "Models/CesiumGlobe.h"
#include "Models/CesiumPropertyInfo.h"
#include "Models/GeoreferencedNode.h"
#include "Utils/CesiumDebugUtils.h"

#if defined(CESIUM_GD_EXT)
#include <gdextension_interface.h>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
using namespace godot;
#elif defined(CESIUM_GD_MODULE)
#include <core/object/class_db.h>
#endif

void initialize_cesium_godot_module(ModuleInitializationLevel p_level) {
	if (p_level != ModuleInitializationLevel::MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	ClassDB::register_class<CesiumGeoreference>();
	ClassDB::register_class<Cesium3DTileset>();
	ClassDB::register_class<CesiumDebugUtils>();
	ClassDB::register_class<GeoreferencedMesh>();
	ClassDB::register_class<Cesium3DTile>();
	ClassDB::register_class<CesiumPropertyInfo>();
}

void uninitialize_cesium_godot_module(ModuleInitializationLevel p_level) {
}

extern "C" {
GDExtensionBool GDE_EXPORT test_cesium_init(GDExtensionInterfaceGetProcAddress p_get_proc_address, const GDExtensionClassLibraryPtr p_library, GDExtensionInitialization* r_initialization) {
	godot::GDExtensionBinding::InitObject init_obj(p_get_proc_address, p_library, r_initialization);
	init_obj.register_initializer(initialize_cesium_godot_module);
	init_obj.register_terminator(uninitialize_cesium_godot_module);
	init_obj.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);
	return init_obj.init();
}
}
