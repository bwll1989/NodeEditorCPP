#include "PluginDefinition.hpp"

#include "ArtnetTimeCodeDecoderDataModel.hpp"

using namespace Nodes;

Plugin *Plugin::_this_plugin = nullptr;

Plugin::Plugin()
{
    _this_plugin = this;
}

Plugin::~Plugin()
{
    // TODO: Unregister all models here
}

void Plugin::registerDataModels(std::shared_ptr<QtNodes::NodeDelegateModelRegistry> &reg)
{
    assert(reg);

    reg->registerModel<ArtnetTimeCodeDecoderDataModel>(name(),tag());
}
