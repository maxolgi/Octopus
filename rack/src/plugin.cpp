#include "plugin.hpp"
#include "OctopusEngine.hpp"


Plugin* pluginInstance;


void init(Plugin* plugin) {
	pluginInstance = plugin;
	plugin->addModel(modelOctopus);
}


void destroy() {
	// Rack calls this at exit before unloading the plugin. Stops every
	// engine instance's threads; without this the joinable std::threads
	// would terminate the process at static destruction and Rack would
	// report a crash on the next start.
	octopus::shutdownAllEngines();
}
